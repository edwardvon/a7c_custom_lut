# A7C 训练管线架构笔记（对照 M4）

本文是 `new_training_v11/` 的架构说明与差距清单，不是使用手册。使用方式见 `README.md`。

目标：最终从 DCP 或 `.cube` 训练出机内可承载的参数包
（`matrix_q10` + `gamma96` + `coef8` + 405 网格），Imaging Edge Edit 只作为模型常量来源，
不再作为验收中心。

## 0. 现行主线（2026-12-19）

- **`new_training_v11/` 是 v11–v17 的现行训练主线**；`new_training/` 停在 v10 之前（无
  `snap-v12`/`src18-fuji`/`newsrc-v17` 布局与后续审计/门禁模块），仅作历史目录并持有
  `vendor/` 二进制（v11 本地经 junction 复用，公开快照不含）。
- 布局：`cube`、`dcp`、`adobe`、`adobe-gr4`（v1–v10）；`snap-v12`（v12–v14）；`src18-fuji`（v15/v16）；
  `newsrc-v17`（v17，富士 9–16 换 lichtzeichner/Seim/MTriton/Stuart 新源）。
- 预设与参数：`B_fit/run_18.py` 的 `VARIANTS` 固化 v4–v16；**v17 参数落盘在
  `variants/v17.json`**，由 `B_fit/run_v17.py` 驱动。当前发布包是 v17 混合基线
  （槽 1–8 取 v14、槽 9–18 取 v17），见 `looks/README.md` 与 `docs/30-色彩与训练/31` §8.6。
- v11 起新增的主要能力：`--cube-base auto` 按作者域逐槽选基座、`--base-matrix` 基座标定、
  DCP raw 物理约束与 `--base-dcp`、`--scene-map auto`、`--holdout auto`、`target_audit`、
  `meta_gate`、`grid_refine`（ΔE00 网格精修）与端点指标 `quality_gate`；网格默认
  `grid_model=nonlinear`。

## 1. 分层

| 层 | 职责 | 实现 | 状态 |
|---|---|---|---|
| 数据 | 场景组级 train/dev/test，像素不跨组 | `pipeline/split.py` | 已完成 |
| 前向模型（冻结） | camera-linear → 四段模型 → display sRGB | `pipeline/forward.py`、`edit_truth.py` | 已完成 |
| 目标 | `.cube` / DCP look → 目标 display sRGB；支持 `cube_base edit/linear`、`dcp_base edit/raw`、`base-matrix`、目标自检 | `pipeline/targets.py`、`pipeline/target_audit.py` | 已完成（`--white-point` 曝光锚点；`--holdout` 留出集） |
| 拟合 | coef8 + 405 网格整数解 + 联合 ΔE00 polish + `grid_refine` 网格精修 | `pipeline/fit.py`、`pipeline/basefit.py`、`pipeline/jointfit.py`、`pipeline/intsearch.py`、`pipeline/grid_refine.py` | 已完成（基座重训仅 P1 诊断；`grid_model` 默认 `nonlinear`） |
| 正式重放 | 导出 → 重读 → encode → 129³ → 复测 | `pipeline/replay.py`（2156B v1 / 2204B v2 条目） | 已完成 |
| 指标 | ΔE00 为主 + 子集 + 资格判定 | `pipeline/metrics.py` | 已完成 |
| 记录 | 包哈希、git 状态、输入/目标 SHA256、数据划分、逐组指标 | `pipeline/manifest.py` | 已完成 |

入口：单 look 用 `B_fit/fit_target.py`，18 槽批量/打包用 `B_fit/fit_18.py`（按 `look_layout.py` 槽表
逐槽调用前者）；`B_fit/fit_grid_teacher.py` / `B_fit/fit_grid_synthetic.py` 是旧的 Edit teacher
路径，已不在主管线中，仅保留作历史参考。

产物链路：`targetfit_*.json`（逐槽审计记录）→ `fit_18` 凑满 18 条后自动用
`replay.build_recipe` + `look_schema.pack_bundle` 打包，同时写
`summary.json`（逐槽 train/dev/test 指标与包哈希；`--pack` 是选填的风格包 JSON 路径，
不是打包开关）。

`--schema v2`（现为默认）时 `build_recipe` 输出 `zve10-look/2` + `coef24`（24 项），条目 2204 B；
训练/渲染仍只用模型域 `coef8`，`coef24[:8] = coef8 - rot_model(D_ref)`，参考态由
`base + D_ref` 复原 `coef8`。需要 v1 的 8 项条目时显式传 `--schema v1`。

## 2. 数据规则

- 一个 ARW 即一个场景组，整组落到 train / dev / test 之一，像素绝不跨组。
- 至少 3 个场景组；不足直接报错，不退化成随机像素划分。
- 角色固定：
  - `train`：拟合 coef8 与 405 网格；
  - `dev`：只用于选择网格平滑系数 / 候选，不参与拟合；
  - `test`：只报告一次，不参与任何拟合或选择。
- `--max-train/--max-dev/--max-test` 只截断各自 split；`--min-pixels` 保证每组有足够像素。
- `--protect ARW ...`（也可直接给目录，递归展开 `*.arw`）不参与拟合与划分，按
  `render_wb.score_frame` 的运行时链路逐帧重放（stage-2 → coef8 → 网格 → 参考目标），
  逐帧结果写入 manifest 的 `metrics.protect`，帧记录标 `trainable=false`。

限制：同场景不同 ISO 默认仍按不同组处理；用 `--scene-map` 提供 `ARW → scene`
显式映射即可并组。真实中间色温帧目前只有 `tmp/shots` 的 3 个 ARW，补足新帧需先导入素材。

## 3. 前向模型（冻结）

四段，全部是整数参数，运行时只读风格包：

1. `matrix_q10`：9 个 int，按 `/1024` 解释；
2. `gamma96`：96 点单调表，10-bit；
3. `coef8`：8 个 int（4 个 shear `/256`，4 个 gain `/128`），由 WB 轴上的
   `t = <ycc - y_day, direction> / denom` 经多项式求值；
4. 405×3 网格：Y≤40、Cb/Cr≤45；前 81 节点 20/23/23；中性节点（索引 40）9/12/12。

默认**只拟合 coef8 与网格**；`matrix_q10`、`gamma96`、WB 轴来自风格包，视为相机响应模型。
`--fit-matrix/--fit-gamma` 是 P1 诊断开关：允许重训基座并重拟合，打印 frozen → retrained。
重训基座会改变前缀输出，已有 `coef8_wb_*.json` 的 WB 轴需重标定。

## 4. 目标

目标是必需的，不给 `--cube/--dcp` 直接报错。

基座是显式的白平衡后 camera-linear（`lin14 / 16383`，`LinearBase.camera01`）。目标语义：

- `--cube`：`--cube-input` 声明 `.cube` 期望的输入空间：
  - `display`（默认）：camera-linear 当作线性 sRGB，显示编码后喂 LUT；
  - `linear`：LUT 在 `srgb_decode` 后的线性域应用，输出再显示编码；
  - `prophoto`：camera-linear → 线性 ProPhoto(D50) → 按 gamma 1.8 编码后喂 LUT
    （DXO ProPhoto cube，Sony 1–8 槽用）；
  - `camera`：白平衡 camera-linear 直接喂 LUT，不做 sRGB 假设（相机原生 LUT）。
- `--dcp`：走 DNG 标准 `camera-linear → XYZ(D50) → linear ProPhoto(D50) → DCP look`。
  ColorMatrix1/2 按 `--dcp-kelvin` 双光源混合，再按 D50 归一化（`np.diag(D50/(M·1)) @ M`），
  保证相机中性映射到 D50；随后应用 HueSatMap/LookTable，`--dcp-tone full|color-only`
  控制是否叠加 ProfileToneCurve。

**曝光锚点**：`--white-point none|auto|<float>` 在 target 构建时把输入显式除以该白点
（`none` 为旧口径，不加锚点；DCP 路径不受影响）。设备域定值用 **0.250015**（new_v1 起），
v8 旧包训练域是 0.513957，比值 2.055705×；换算推导与实机数据见 `docs/30-色彩与训练/14` §6.11。
不同 white point 训出的包不能直接横向比较，重训/打包前先确认域一致。

**v11 起的基座与门禁**：`--cube-base auto` 按 `look_layout.SLOT_DOMAIN` / `LAYOUT_CUBE_BASE`
逐槽决定 cube 挂 camera-linear（`linear`）还是 Edit 渲染（`edit`）；`--base-matrix` 可加载
`calibration/a7c_base_matrix.json` 标定相机基色（默认 identity）；`target_audit` 在目标入口检查
灰阶/Log 曲线，`meta_gate` 在 fit_18 读取元数据阶段拦截滑块/DRO 等异常帧，`--holdout auto`
解析 `baseline/holdout_2026` 作为只报告不训练的留出集。

`full` 语义已修正：新基座没有前置 tone，ProfileToneCurve 只在 DCP 渲染里作用一次。
`display/linear` 两种 cube 输入仍隐含「白平衡 camera-linear ≈ 线性 sRGB」的近似（非 DCP
路径），这是显式假设，不是遗漏：target 构建时会发 warning。DCP 路径把 ColorMatrix 归一化
到 D50、应用 BaselineExposure，若中性不落 D50 也会告警。

## 5. 拟合

1. `fit_coef8`：在 train 像素上做连续最小二乘，然后取整为机内 8 个整数。
2. `fit_grid_checked`：在 train 上做 IRLS + 平滑，遍历 `--lams` 候选；用 dev 的
   `mean + 0.12 * p95` 选择平滑解。
3. 无正则连续解取整作为备选；只有它在 dev 上领先超过 1e-4 ΔE 才替换。
4. 网格按节点限幅硬投影。

**网格 ΔE00 精修**：`pipeline/grid_refine.py` 已移植旧管线 `refine_grid_de00` 的 L-BFGS-B
直接 ΔE00 精修，经 `--refine-grid`（`fit_target`/`fit_18`，默认 0 关闭）启用；
v11–v17 的基线命令均未启用精修，仍以加权最小二乘 + 平滑 + 整数搜索为主。
是否对 v17 的弱项槽开启精修需作为独立 A/B，见 `TODO.md`。

整数搜索（`pipeline/intsearch.py`）已实现，替代逐节点取整：

1. 在可部署整数向量上测 ±1 单位响应：网格用三线性设计解析（`design/256` × 扩展导数），
   coef8 用 ±1 差分（两端都在容器内时取中心差分）；
2. 在 train 小样本（默认 512 像素）上解有符号 L1 MILP（`scipy.optimize.milp`，HiGHS），
   整数步受信赖域约束，变量为 coef8（8）+ 网格（405×3）；
3. 只用真实 train ΔE00（`mean + 0.12*p95`，与报告同口径的 luma 掩码）判断接受；
   接受后刷新线性化，拒绝则缩小信赖域（初始 1）。
4. 结果写入 manifest 的 `fit.integer_search`（每轮 MILP 状态、接受与否、ΔE00/ΔE76 变化）。

A7C 的方向数是 1223（8 + 1215），不是 M4 的 116；116 对应 M4 的基座参数化，A7C 的
matrix/gamma 默认冻结，不进入搜索。

## 6. 指标与资格

- 主指标 ΔE00（CIEDE2000）；ΔE76 保留用于与旧 manifest 对照。
- 每组报告 pre → post：均值、P95、P99、max、RGB RMSE、MAE8、ΔE00 直方图。
- 子集：中性暗部、肤色、色相轨道（目标 chroma > 10 的平均绝对色相偏移）、
  中性 L\*a\*b\*C\* 残差（目标 chroma ≤ 3）。
- `qualify`：固定 1e-4 容差，逐项比较 post 与 pre，不随轮次累计。
- train/dev/test 各自出结果；test 结果不参与任何回写。

## 7. 正式重放（已完成）

M4 要求候选产物必须走完整重放才算通过。A7C 没有 M4 的 129³ 表 / 32768 分块 /
RGB16 链路，对应的机内载体是固定 2156 字节的 `ZVLOOK01` 条目（9×matrix_q10、
8×coef8、96×gamma96、405 个 signed-7 网格字）。`pipeline/replay.py` 实现：

```
取整参数 → look_schema 校验/打包 → 2156B 条目 → 独立 struct 解码（头/CRC/四块）
        → 用解码值走 student_prefix + apply_grid → train/dev/test 复测
```

合格条件：四个字段逐值相等、复测 ΔE00 与拟合报告差 < 1e-9、train/dev/test 资格全部
PASS；任何一条不满足即 `replay FAIL`，并在 manifest 的 `replay` 块记录原因。`--out` 同时
写出 `pack_<style>_<label>.zvelook.bin`。

网格按固件逻辑→物理表打包：`pipeline/grid_perm.py` 内置 405 项 av-cam 置换，
`pack_grid` 写 `words[PERM[i]] = logical_i`，解码反向；字节与已部署 look 的编码路径
逐字一致（`tmp/m9` 的 `a7c_grid_forward.encode_packed`）已做交叉校验。另一个边界是
coef8 在 `pipeline.fit.fit_coef8` 内已裁剪到容器范围 `[-256,255]/[0,255]`，触界时指标反映的是
可部署值，但说明冻结基座在该目标上已饱和。

## 8. 与 M4 的差异

| 维度 | M4 | 当前 A7C | 处理 |
|---|---|---|---|
| 数据划分 | 场景组 train/dev/test | 已改为场景组（一 ARW 一组） | A 已完成；`--scene-map` 可并组 |
| 指标 | ΔE00 + 多子集 + 资格 | 已改为 ΔE00 + 子集 + 1e-4 资格 | A 已完成 |
| 正式重放 | 强制全链路重放 | 2156B 条目打包 → 独立解码 → 复测 | B 已完成 |
| 整数搜索 | ±1 响应 + 有符号 MILP | 1223 方向响应 + L1 MILP + 信赖域 | C 已完成 |
| 参数限幅 | 统一 signed7（−64..63） | 按节点不同（40/45、暗部、中性） | 机内硬约束，拟合器需正确投影 |
| 目标语义 | 同源 RAW 的正确输入空间 | DCP 走 ColorMatrix1/2→XYZ(D50)→ProPhoto；cube 声明 display/linear/prophoto/camera | D 已完成；`--white-point` 已接（new_v1=0.250015） |
| 多 WB | 同一风格一组系数联合拟合 | 像素级联合拟合 + 中间点择优 | E2 已完成 |
| 保护集 | 固定参考并真实帧重放 | 已接 `render_wb.score_frame` 逐帧重放 | E1 已完成 |
| 可追溯性 | 输入/产物哈希 + 版本 | manifest 记录 git commit/dirty、逐 ARW SHA256、目标与包 SHA256 | E6 已完成 |

## 9. 分阶段计划

- **A 数据 + 指标地基**（已完成）
  场景组划分、独立 test、ΔE00 与完整指标、Edit teacher 从主管线移除。
- **B 正式重放**（已完成）
  参数 → v1 2156B / v2 2204B `ZVLOOK01` 条目 → 独立解码 → 复测；字段不全等或 ΔE00
  漂移即不合格。405 网格按固件逻辑→物理表打包，与已部署 look 的编码路径一致。
- **C 整数搜索**（已完成）
  1223 个可部署方向（coef8 8 + 网格 1215）的 ±1 响应，有符号 L1 MILP 求联合整数步，
  信赖域控制步长，只在真实 train ΔE00 改善时接受。smoke 中改善量很小（train ΔE00
  5.969 → 5.962），说明连续解取整在该目标上已接近局部最优；MILP 线性化与 ΔE00 的
  失配是主要限制。
- **D 目标语义**（已完成）
  DCP 接 DNG ColorMatrix1/2（双光源混合、D50 归一化）→ XYZ(D50) → ProPhoto(D50)；
  cube 增加 `--cube-input camera`，显式区分 display/linear/prophoto/camera；`full` 的
  ProfileToneCurve 只作用一次。DCP 与 cube-camera 两条路径均通过重放 smoke。
- **E 收尾**
  - E1（已完成）：`--protect` 接受 ARW 或目录（递归 `*.arw`），走
    `render_wb.score_frame` 真实帧重放，逐帧结果进 manifest 的 `metrics.protect`。
  - E2（已完成）：`fit_coef8_wb.py` 在系数回归之外增加**像素级联合拟合**——同一多项式
    直接对全部 WB 点的 stage-3 像素残差求最小二乘；阶数/方法用未参与拟合的合成中间点
    择优（`deployed_method`）。`--no-joint` 可退回纯回归。
  - E3（条件触发，无独立代码）：换基座表或新增 WB 端点时
    1. 更新 `DEFAULT_GROUPS`（或传 `--groups groups.json`）的 daylight/tungsten 表 ARW，
       保留「同表同 matrix/gamma」校验；
    2. 重跑 `fit_coef8_wb.py`：轴 = `y_tung - y_day` 重新投影，t 端点恒为 0/1；
    3. 用 `--extra` 看真实帧的 t 与 off-axis：t 越出 [0,1] 或 off 偏大即新增端点。
  - E4（已完成）：`fit_target --scene-map` 按场景并组；`fit_coef8_wb --groups` 把 WB 组
    端点外置为 JSON；`requirements.txt` 补 numpy/scipy；`new_training_v11/tests` 加 pytest
    快速回路（网格置换 round-trip、split 整组规则、design 形状）。
  - E5（已完成）：cube/DCP 曝光假设显式校验——见第 4 节与第 10 节。
  - E6（已完成）：manifest 增加 `provenance`：git commit + dirty、每个输入 ARW 的
    SHA256、目标 DCP/cube 与风格包的 SHA256、重放条目 SHA256；配合既有 `frames`
    的 `trainable` 标记即可判断某帧是否进过拟合。
- **F 联合 polish**（已完成）
  分阶段 RGB 最小二乘之上，`pipeline/jointfit.py` 以加权 ΔE00 联合精修
  matrix(9)+shear(4)+gains(4)+gamma(18 knots)（网格冻结），每轮后重拟网格再整数搜索。
  `--polish-rounds/--polish-samples` 控制；`--synthetic/--synthetic-weight` 用 Sobol
  + 9³ 晶格补全色域。fuji-nc 真实帧由 1.37 降到 0.71（无合成）；全色域合成残差 3.1
  （旧管线 0.55 仅作方向参考），见 `docs/30-色彩与训练/13` new1 章节。
- **G 18 槽重训与打包**（已完成）
  `B_fit/fit_18.py` 按 `look_layout.py` 槽表逐槽驱动 `fit_target`，支持 `--slots/--resume`，凑满
  18 条自动打包（`--pack` 只是透传给 `fit_target` 的风格包 JSON 路径）；
  产物为 `new_v1`（线性网格）。`new_v2` 不是全量重训：它是 v8 配方 stage1 矩阵 ×2.055705 的
  设备域换算（`docs/30-色彩与训练/14` §6.11）；其中第 17/18 槽（GR）因目标语义不同，已用
  `B_fit/fit_18.py --slots 17,18 --white-point 0.250015` 单独重训并拼回。
- **H 后续**：网格 ΔE00 精修、场景帧补充、new_v2 默认决策等见 `TODO.md`。

## 10. 已知风险

- DCP 暴露已显式归一化：ColorMatrix 归一化到 D50，BaselineExposure 在 `render` 中应用一次，
  中性未落 D50 会告警；剩余风险是 BaselineExposure 因 profile 而异，跨 DCP 比较前先看 `describe`。
- `display`/`linear` 两种 cube 输入仍把白平衡 camera-linear 近似为线性 sRGB，构建时会发
  warning；只有 `camera` 输入与 DCP 路径不受这个假设影响。
- 整数搜索的 MILP 用 RGB L1 线性化代理，接受判据是 ΔE00，两者可能不一致；小步长下
  增益有限，若需更大收益要放宽信赖域或改用 ΔE00 代理，但会显著增加求解成本。
- 默认 9 帧（baseline 6 + tmp/shots 3）按场景分成 5 训练 / 2 dev / 2 test 组；
  test 已不是单组，但 2 组仍只够发现大方向错误，probe 级小差异不要当真。
  想判断 C 阶段收益，应继续补场景帧而不是反复切分。
- 网格限幅非均匀，触顶时应先测原生方向余量，再决定调基座还是接受瓶颈。
- **网格 ΔE00 精修默认关闭**：`pipeline/grid_refine.py` 已提供 `--refine-grid`，但
  v11–v17 基线均未启用，主干仍是加权最小二乘 + 平滑 + 整数搜索；高饱和场景是否因此
  仍有短板需单独 A/B（见 §5、`TODO.md`）。
- **训练域与设备域必须显式对齐**：v8 训练域白点 0.513957、设备域 0.250015（2.055705×）。
  换域但不换算 stage1 矩阵会造成整包偏亮/偏暗（`v8_rot` 偏暗即此原因）；打包前核对
  manifest / 配方里的 `white_point`，跨包比较前先确认域一致。
- 正式重放的网格已按固件逻辑→物理表打包，但与已部署 look 的字节一致性是交叉校验，
  机内写入前仍建议按常规流程做一次实机复测。
- 重训基座（P1）会让已部署的 coef8(t) 失效，必须重跑 `fit_coef8_wb.py` 联合拟合；
  WB 轴本身由 MakerNote `ycc_params` 决定，不受矩阵/伽马重训影响。
- 同场景多曝光默认不合并成组；用 `--scene-map` 显式并组，否则 test 指标会偏乐观。
