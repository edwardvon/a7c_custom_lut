# new_training_v11

A7C 的目标拟合与 18 槽训练管线（上游移植后的现行版本，与旧 `new_training/`、`training/`
独立）。只读：不写相机、不改 ARW。

分层架构、与 M4 的差异和分阶段计划见 [`ARCHITECTURE.md`](ARCHITECTURE.md)；
**拿到新 cube / DCP 后如何训练、如何判定**见 [`GUIDE.md`](GUIDE.md)；
分析背景、逐段管线与实测数据见
[`docs/30-色彩与训练/14-Edit旧路径-色彩管线分析与移植.md`](../docs/30-色彩与训练/14-Edit旧路径-色彩管线分析与移植.md)、
[`docs/30-色彩与训练/31-训练管线色彩科学审计-2026-12-15.md`](../docs/30-色彩与训练/31-训练管线色彩科学审计-2026-12-15.md)。

## 当前状态（2026-12-19）

- **当前默认包：v17 混合基线** `looks/a7c_retrained18_newsrc_v17_hybrid_v2-1215-601b20c6.bin`
  （39696 B、MD5 `7ddbe3d5…`、catalog digest `0x601b20c6`，与 `prebuilt/a7c_looks.bin` 同文件）：
  槽 1–8 取 `snap_v14_v2`，槽 9–18 取 `newsrc_v17`，逐条目字节拼接、无重新量化；
  组成、holdout 与盲评见 `looks/README.md` 与 `docs/30-色彩与训练/31` §8.6。
- **训练管线版本**：`B_fit/fit_18.py` 逐槽拟合打包，`B_fit/run_18.py` 固化 v4–v16 预设，
  `B_fit/run_v17.py` 读取 `variants/v17.json` 复现 v17。v11 起目标基座统一为注入点入口
  camera-linear，v12 起富士换 Snapseed/MTriton，v13 加 coef 控制带（shear ±192、gain [40,200]），
  v14 显式 `--grid-model nonlinear`。
- **v17 参数落盘**：`variants/v17.json` 保存 COMMON 与 18 槽逐项参数（目标源、输入空间、
  `cube_base/dcp_base`、`white_point`、`target_sat`、`exposure_ev`）及产物/混合基线哈希；
  `B_fit/run_v17.py` 是该配置的唯一驱动（历史临时脚本 `tmp/train_v17.py` 已清理）。
- **v17 全槽产物**：`tmp/grid_nz/final_v17_v2/looks/a7c_retrained18_newsrc_v17.bin`（39696 B、
  MD5 `08459aa1…`、digest `0xfb1bd13c`），全槽 `quality_gate=ok`；发布用混合基线按槽取 1–18。
- 单槽/18 槽拟合、整数搜索、v2 2204 B 重放、打包链路均已跑通；9 帧训练集约 2–4 分钟/槽。
- 主要缺口：高光剪切区色相、FL2/FL3 区分度、Velvia 饱和保守等风格问题与机内实拍验收，
  见 [`TODO.md`](TODO.md) 与 `docs/30-色彩与训练/31` §8.6。

### 复现 v17

```powershell
# 只打印每槽与打包命令（不依赖训练帧/bridge）
python -B new_training_v11/B_fit/run_v17.py --dry-run
# 全 18 槽训练 + 汇总打包到 tmp\grid_nz\final_v17_v2\looks\a7c_retrained18_newsrc_v17.bin
python -B new_training_v11/B_fit/run_v17.py
# 单槽补训 / 仅打包
python -B new_training_v11/B_fit/run_v17.py --only 9 10
python -B new_training_v11/B_fit/run_v17.py --pack-only
```

v17 各槽与 COMMON 参数直接查 `variants/v17.json`；其他版本（v4–v16）用
`B_fit/run_18.py --variant v14 --schema v2` 等预设。混合基线由
`B_fit/ops/make_v17_hybrid.py` 按槽拼接生成，不属于训练步骤。

### 训练评估与审计脚本（2026-12-20 从 tmp 归整）

| 位置 | 用途 |
|---|---|
| `B_fit/eval_sources.py`、`B_fit/eval_opt4.py` | 多源评估性训练驱动（v7/§8.2 opt4） |
| `B_fit/render_v17_style_ai.py` | v17 四列审阅图与 AI 风格盲评输入图 |
| `B_fit/ops/make_v17_hybrid.py` | v14 + v17 混合基线逐条目拼接与校验 |
| `B_fit/ops/eval_holdout_v16.py`、`B_fit/ops/import_holdout_2026.py` | v16 holdout 离线评分、holdout 集导入 |
| `B_fit/ops/crop_style_blind.py` | style_ai 两列图裁出纯渲染列供盲评 |
| `analysis/analyze_eval_sources.py` 等 | 多源风格还原度分析、v17 对比、源筛选、v13–v16 版本对照与基座/饱和探针分析 |
| `analysis/calibrate_tone_sat.py` 等 | 逐槽曝光/饱和标定（EXPOSURE_EV 来源） |

## 文件

A 线（target 生成与对拍）在 `A_target/`；B 线（拟合、出包、验收）在 `B_fit/`，包级操作在
`B_fit/ops/`；以下共用基座留在根目录。

| 文件 | 作用 |
|---|---|
| `ARCHITECTURE.md` | 管线架构笔记：分层、数据规则、拟合/指标/重放、与 M4 差距、阶段计划 |
| `GUIDE.md` | 新 cube / DCP 接入训练流程、参数速查、评价体系与验收标准 |
| `edit_truth.py` | 读取 Edit 常量表与 ARW 标签，产出 `matrix_q10 / gamma96 / white / coef8`，并提供分阶段数学与指标 |
| `eval_edit_vs_model.py` | 在同一批像素上比较四段模型与 Edit legacy 链，输出 MAE8 / ΔE76 |
| `grid405.py` | 自包含 405 网格数学（压扩、三线性设计、平滑、`apply_grid`）与 IRLS 拟合 |
| `B_fit/fit_grid_teacher.py` | 以 Edit full 为目标拟合 stage-4 网格，输出 train/tune 指标与 JSON |
| `B_fit/fit_grid_synthetic.py` | 用合成密采样（sRGB 全色域 → camera RGB）联合拟合 coef8 与 405 网格，真实帧只作留出验证 |
| `B_fit/fit_coef8_wb.py` | 把 coef8 拟合成 `ycc_params` 一维投影 `t` 的低阶多项式（默认一阶），在中间点与真实帧上验证；`--extra` 用四组锚点之外的真实 ARW 做端到端留出，`--shared-grid` 验证整条轴共用一张 405 网格 |
| `render_wb.py` | 运行时参考链路：ARW 的 `ycc_params` → `t` → 一阶多项式 → coef8 → 共用 405 网格 → 渲染，并与 Edit 对比 |
| `A_target/compare_tif_teacher.py` | 教师渲染 vs Edit 导出 16-bit TIF，按 crop 对齐、平坦区掩码与偏移搜索 |
| `A_target/compare_dcp_tif.py` | 离线 raw+DCP 渲染 vs Lightroom 导出 16-bit TIF，四种变体残差与颜色/tone 口径判决 |
| `B_fit/fit_target.py` | 面向外部目标（`.cube` / `.dcp`）拟合 coef8 + 405 网格，场景组级 train/dev/test 与 ΔE00 报告 |
| `B_fit/fit_18.py` | 18 槽批量重训驱动：按槽位表逐款调用 `fit_target`，打包 `ZVLOOK01` 与 `summary.json` |
| `B_fit/run_18.py` | 预设版本驱动：`VARIANTS` 固化 v4–v16 的 `fit_18` 参数（如 v14 nonlinear、v16 `src18-fuji`），逐槽执行并复制整包 |
| `B_fit/run_v17.py` | v17 驱动：读取 `variants/v17.json`，逐槽训练并汇总打包 |
| `variants/v17.json` | **v17 训练参数落盘**：COMMON、逐槽目标源与 `white_point/target_sat/exposure_ev/cube_base/dcp_base`，以及产物与混合基线哈希 |
| `look_layout.py` | 18 槽 `(slot, look_id, name, source)` 表、布局 `LAYOUTS`（含 `snap-v12`/`src18-fuji`/`newsrc-v17`）与已安装包 revision 读取（不依赖 `training/`） |
| `B_fit/render_18_sheets.py` | 18 槽三联图（CAMERA JPG / SOURCE / TARGET / RENDERED）与 FL2 新旧对照，证据落到 `tmp/` |
| `B_fit/ops/` | 包级操作：v8→new_v2 域换算、包校验、GR 两槽拼接与指标、v8 输入域扫描 |
| `pipeline/` | 分层实现：`params` 风格包 / `forward` 冻结前向 / `targets` 目标 / `split` 场景组划分 / `fit` 拟合 / `grid_refine` 网格 ΔE00 精修 / `target_audit` 目标自检 / `meta_gate` 元数据门禁 / `metrics` 指标 / `replay` 机内条目重放 / `manifest` 记录 |
| `B_fit/calibrate_base.py`、`calibration/a7c_base_matrix.json` | 基座矩阵标定（当前 `recommended=false, selected="identity"`，接口默认不生效） |
| `analysis/` | 离线对照分析：ZVE10 v2 包对照、`audit_frontend_meta.py` 前端元数据审计 |
| `vendor/edit-4.1/` | 本地经 junction 复用 `new_training/vendor/edit-4.1/` 的 Edit 4.1.00.03062 arm64 slice（Sony 数据，不跟踪、不发布） |
| `TODO.md` | 待办与已知缺口（按优先级） |

依赖：numpy、scipy、rawpy、tifffile，`tmp/sony-look-bridge/sonylook`（桥，仍必需），以及
`vendor/edit-4.1/slice_arm64.bin`（Edit 4.1.00.03062 arm64 slice；本目录 `vendor/` 与
`real_frames/` 在本地是指向 `new_training/` 同名目录的 junction，git 不跟踪，公开快照不含）。

## 环境

```powershell
# Edit 的 arm64 slice：本地已随 new_training/vendor 提供（v11 经 junction 共用），无需手工设置
#   new_training_v11/vendor/edit-4.1/slice_arm64.bin（SHA-256 c250f466…，edit_truth.py 自动使用；
#   SONY_EDIT_BINARY 显式设置时优先于它）

# 可选：没有 Edit 的机器用导出的表文件（含 Sony 数据，不要提交）
# python tmp\sony-look-bridge\sonylook\edit_binary.py --export-tables tmp\edit_tables.bin
# $env:SONY_EDIT_TABLES='E:\coding\sony\a7c_custom_lut\tmp\edit_tables.bin'

# 可选：bridge 位置
# $env:SONY_LOOK_BRIDGE='E:\coding\sony\a7c_custom_lut\tmp\sony-look-bridge\sonylook'
```

`edit_binary` 会校验 arm64 SHA-256；未识别版本默认报错。
`SONY_EDIT_SKIP_CHECK=1` 可绕过，但表地址极可能错。

## 用法

在 `a7c_custom_lut` 下：

```powershell
..\.venv\Scripts\python.exe -B new_training_v11\edit_truth.py tmp\shots\DSC09287.ARW --style Standard --out tmp\new_training
..\.venv\Scripts\python.exe -B new_training_v11\eval_edit_vs_model.py tmp\shots\DSC09287.ARW --style Standard --scale 8 --out tmp\new_training
..\.venv\Scripts\python.exe -B new_training_v11\eval_edit_vs_model.py E:\coding\sony\a7c_native_cl\picture\DSC09219.ARW --style Vivid --scale 8 --out tmp\new_training
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_grid_teacher.py tmp\shots\DSC09287.ARW --style Standard --scale 8 --out tmp\new_training
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_grid_teacher.py E:\coding\sony\a7c_native_cl\picture\DSC09219.ARW --style Vivid --scale 8 --out tmp\new_training
..\.venv\Scripts\python.exe -B new_training_v11\A_target\compare_tif_teacher.py baseline\iso100.arw --style Standard --out tmp\new_training
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_grid_synthetic.py --style Standard --samples 160000 --out tmp\new_training
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_grid_synthetic.py --style Standard --samples 160000 --tables baseline\iso100_lowlight.arw --tag tungsten --out tmp\new_training\wb
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_coef8_wb.py --style Standard --samples 60000 --out tmp\new_training\wb
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_coef8_wb.py --style Standard --extra E:\coding\sony\a7c_native_cl\picture\DSC09159.ARW --out tmp\new_training\wb
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_coef8_wb.py --style Standard --shared-grid --out tmp\new_training\wb
..\.venv\Scripts\python.exe -B new_training_v11\render_wb.py baseline\iso100.arw tmp\shots\DSC09317.ARW --out-json tmp\new_training\wb\render_check.json
# 外部目标：目标是必需的（Edit 教师路径已移除），至少给 3 个场景组做 train/dev/test
# cube：target = cube(camera-linear)，--cube-input display|linear|prophoto|camera 声明 LUT 输入空间
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_target.py --arw tmp\shots\DSC09375.ARW tmp\shots\DSC09317.ARW tmp\shots\DSC09287.ARW --style Standard --cube tmp\cubes\test_warm.cube --cube-input camera --group warm --out tmp\new_training\target
# DCP：camera-linear -> XYZ(D50) via ColorMatrix1/2 -> 线性 ProPhoto -> DCP 便携 look
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_target.py --arw tmp\shots\DSC09375.ARW tmp\shots\DSC09317.ARW tmp\shots\DSC09287.ARW --style Standard --dcp ..\tools\a7c2-dcp-profiles\Fuji-MTriton\Sony_ILCE-7CM2_Classic_Negative_MTriton.dcp --out tmp\new_training\target
```

- `--scale 8`：CFA 8×8 块平均；全分辨率更慢，通常不需要。
- `--no-full`：跳过整条 Edit 链，只跑 stage 1–3。
- `--out`：只允许落在仓库根目录内；JSON 文件名分别为
  `truth_<stem>_<style>.json`、`eval_<stem>_<style>.json`、`grid_<stem>_<style>.json`。
- `--extra ARW ...`（仅 `fit_coef8_wb.py`）：额外真实帧，只做留出验证、不参与拟合；
  输出与该帧 WB 上的逐点最优 coef8 的差、以及端到端 +grid ΔE76。帧的 `0x7805/0x7806`
  与基准不同（`gamma_ok=False`）时结果不可用。
- `--shared-grid`（仅 `fit_coef8_wb.py`）：把全部 WB 点的样本池化后只拟合一张 405 网格，
  打印它与逐点网格的 ΔE76 对比；用于确认固件可以整条轴共用一张网格。

`render_wb.py`（运行时参考链路）：
- 模型默认读 `tmp/new_training/wb/coef8_wb_<style>.json`，必须由 `--shared-grid` 生成；该
  JSON 是自包含风格包（`table.matrix_q10` 9 + `table.gamma96` 96 + `axis` 17 + `poly` 16 +
  `shared_grid` 405×3），运行时不再从 ARW/Edit 提取任何表；
- 每帧打印 `t`、离轴残差、运行时算出的 coef8、`pre`/`+grid` ΔE76，以及矩阵/gamma 是否
  与基准一致（`matrix_ok`/`gamma_ok`）；不一致说明帧内滑杆改了曲线，结果不可直接比较；
- `--out-json` 写每帧结果，路径同样限制在仓库根内。

`B_fit/fit_target.py`（M4 式目标拟合）：
- 冻结 `matrix_q10` 与 `gamma96`，只拟合 `coef8`（连续最小二乘，取整）与 405 网格；
  最后再做一次联合整数搜索（见下）；目标是必需的：`--cube` 或 `--dcp`，Edit 教师路径已移除。
- 目标基座是显式的白平衡后 camera-linear（`lin14/16383`），不经过 Edit 渲染。
  `--cube-input` 声明 `.cube` 的输入空间：`display`（默认，当作线性 sRGB 后显示编码）、
  `linear`（线性域应用、输出再编码）、`prophoto`（线性 ProPhoto(D50)+γ1.8，DXO cube）、
  `camera`（白平衡 camera-linear 直接喂 LUT）。
- DCP 走 DNG 标准 `camera-linear → XYZ(D50) → linear ProPhoto(D50) → DCP look`：
  ColorMatrix1/2 按 `--dcp-kelvin` 双光源混合并按 D50 归一化；随后只取便携 look
  （HueSatMap / LookTable / ProfileToneCurve），`--dcp-tone full|color-only` 控制是否叠加
  ToneCurve。`full` 只作用一次曲线（新基座无前置 tone）。
- **场景组级划分**（M4 规则）：一个 ARW 即一个场景组，整组落到 train / dev / test，
  像素不跨组；`--train-frac/--dev-frac/--min-groups` 控制比例，至少 3 个场景组。
  `test` 只报告、不参与任何拟合或选择。`--protect ARW ...` 仅评测、不参与拟合。
- 可选上限 `--max-train/--max-dev/--max-test` 只截断各自 split，不改变分组；
  `--min-pixels` 保证每个 split 有足够像素。`--group` 只是运行标签。
- `--pack` 默认读风格包 `tmp/new_training/wb/coef8_wb_<style>.json`；`--lams` 为网格平滑候选。
- 网格先按 IRLS + 平滑拟合整数解，再用无正则连续解取整做 dev 资格校验；连续解领先
  超过 1e-4 才替换，`fit.chosen` 记录最终来源。
- **整数搜索（C）**：连续解取整后，对 coef8（8）与网格（405×3）逐参数测 ±1 响应
  （网格用三线性设计解析、coef8 用差分），在小样本上解有符号 L1 MILP 得到联合整数步，
  仅在真实 train ΔE00（含 `mean + 0.12*p95`）改善时接受，信赖域半径默认 1。
  `--no-int-search` 关闭；`--milp-samples/--milp-rounds/--milp-radius/--milp-time` 控制
  样本数、轮数、半径与单次求解秒数。`fit.integer_search` 记录每轮接受情况与 ΔE00 变化。
- 指标以 **ΔE00** 为主（同时保留 ΔE76）：train/dev/test 各自 pre→post 与资格判定，
  另含 P95/P99/max、RGB RMSE、中性 Lab（L*a*b*C*）、色相轨道、直方图。
- **正式重放**：每次拟合后把参数打包成机内 2156 字节 `ZVLOOK01` 条目（`tools/look/look_schema`），
  用独立解码器读回并重算 train/dev/test；四个参数块不全等、ΔE00 与拟合报告差 ≥1e-9、
  或资格失败即 `replay FAIL`。`--out` 同时写出 `pack_<style>_<label>.zvelook.bin`。
- coef8 在拟合时已裁剪到机内范围（4 个 shear `[-256,255]`、4 个 gain `[0,255]`），
  报告指标对应可部署值；触界说明冻结基座在该目标上已饱和。
- P1 诊断开关 `--fit-matrix` / `--fit-gamma`（默认关闭）：先冻结基座拟合，再以连续最小
  二乘重构 matrix/gamma、在其上重拟合 coef8+grid，打印 `frozen -> retrained` 对照。
  实测（旧 Edit 目标）：0.212→0.216；DCP full 5.378→2.321（gamma 移动约 11%）。
- 输出 `targetfit_<style>_<group|cube|dcp>.json`：输入/目标/风格包哈希、`data`（分组与
  像素数）、配方、逐帧指标、`metrics`（train/dev/test + qualify）、`replay`（条目 CRC/
  哈希/解码相等性/复测）、`fit` 与 `export`。
- `--white-point none|auto|<float>`：cube 目标的曝光锚点，target 输入先除以该值再进
  LUT（DCP 路径不受影响）。`auto` 取 9 帧 `ET.white_for_matrix` 均值；设备域定值用
  **0.250015**（new_v1 起），v8 旧包训练域是 0.513957，二者差 2.055705×，详见
  `docs/30-色彩与训练/14` §6.11。不加该参数即旧口径（无锚点），跨包比较前先确认域一致。
- `--synthetic-chroma-weight k` / `--synthetic-chroma-ref ref`：给合成样本按
  `1 + k*(C*/ref)^2` 加权（`C*` 由 `srgb_to_lab(srgb*255)` 计算），用于加强高饱和色域；
  `ref` 默认 50。pilot 结果见 `TODO.md`（单纯加权未追上 v8）。

### 18 槽重训与打包（`B_fit/fit_18.py`）

槽位表（`look_layout.py`）：1–8 固定为 Sony A7M5 Look（DXO `.cube`，`--cube-input prophoto`）；
9–16 与 17–18 随 `--layout` 切换：

| `--layout` | 9–16（富士） | 17–18（理光） | 对应版本 |
|---|---|---|---|
| `cube` | `tools/luts/cubes/fuji-srgb/*.cube` | Ricoh GR III DCP | 旧基线 / v11 前 |
| `snap-v12` | Snapseed sRGB cube（11/14 用 MTriton DCP） | GR4 sRGB cube | v12 / v13 / v14 |
| `src18-fuji` | `tools/looks-src-18/*.cube`（abpy，display 输入） | GR4 sRGB cube | v15 / v16 |
| `newsrc-v17` | lichtzeichner DCP（9/12/13/16）· Seim cube（10）· MTriton DCP（11/14）· Stuart cube（15） | GR4 sRGB cube | **v17（当前）** |

DCP 目标默认走 Edit 渲染 + `--dcp-tone color-only`；`cube_base` 取值见 `look_layout.cube_base_for()`
（`snap-v12` / `newsrc-v17` 为 linear 基座，9–16 新源按作者域落 edit/linear）。

```powershell
# 当前基线 v17：参数与逐槽 sat/ev 见 variants\v17.json，直接跑驱动
python -B new_training_v11\B_fit\run_v17.py --dry-run   # 先看每槽命令
python -B new_training_v11\B_fit\run_v17.py             # 全 18 槽 + 打包

# 版本预设 v4–v16（如 v14 = snap-v12 + nonlinear 网格）
python -B new_training_v11\B_fit\run_18.py --variant v14 --schema v2

# 手写 fit_18：全 18 槽（约 134 s/槽；输出 targetfit_*.json、<look_id>.json、
# <look_id>.fit.json、looks/<包>、summary.json。凑满 18 条才会自动打包）
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_18.py --out tmp\retrain18_linear\out `
  --synthetic 12000 --synthetic-weight 5.0 --polish-rounds 1 --polish-samples 6000 `
  --milp-samples 2048 --base-rounds 2 --white-point 0.250015 `
  --highlight-weight 1.0 --highlight-luma 0.8 --bundle-name a7c_retrained18_new_v1.bin

# 先跑部分槽做 pilot（不足 18 条会打印 "pack skipped"）
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_18.py --slots 5,6 --out tmp\pilot

# 补齐并打包：对同一 --out 跑全槽 + --resume，已有 manifest 直接复用，缺的才拟合
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_18.py --resume --out tmp\pilot `
  --bundle-name a7c_retrained18_new_v1.bin
```

- 上面 `fit_18` 长命令是 **new_v1** 的历史复现配置（`grid_model=linear`）；现行版本差异集中在
  `run_18.py` 的 `VARIANTS` 与 `variants/v17.json`（`grid_model=nonlinear`、coef 控制带、
  `base-matrix` 等）。`--old-bundle` 默认读 `tmp/a7c_looks.installed.bak`，用于 revision +1。
- `fit_18` 用 `replay.build_recipe` + `look_schema.pack_bundle` 按槽序打包并写包尾 CRC32，
  同时写 `summary.json`（含本次拟合参数与 `white_point`）。`--pack` 是转发给
  `fit_target` 的**风格包 JSON 路径**（默认 `tmp/new_training/wb/coef8_wb_<style>.json`），
  不是打包开关；一般不用显式传。
- 关键约束：`coef8` 在 recipe 是**模型域**，`look_schema.pack_recipe_entry` 写条目时做
  R_{+1}；解码端 `replay._rot_coef` 逆变换。离线评估/训练一律用模型域，不要重复旋转。
- v2 包（现在是默认）：`fit_18`/`fit_target`/`run_18` 默认 `--schema v2`，仍只拟合模型域 `C`，打包时按
  `base = C - rot_model(D_ref)` 与标定 `Δ1/Δ2` 生成 24 项 `coef24`，条目 2204 B、
  18 槽包 39696 B（规格见 `docs/30-色彩与训练/25`）。参考态下 `base + D_ref == C`，与 v1 逐字节等价；
  `replay` 会同时校验 `coef24` 与重建的 `coef8`。需要旧的 8 项条目时显式传 `--schema v1`。
- 已知短板：新管线网格只有加权最小二乘（+ 整数搜索），没有 v8 旧管线的
  `refine_grid_de00` 直接 ΔE00 精修；这是重训版目前追不上 v8 的主要原因，见 `TODO.md`。

### 包级操作与验证（`B_fit/ops/`）

```powershell
# 校验 looks/a7c_retrained18_new_v2.bin：包 CRC + 与 v8 的矩阵缩放/其余三段一致
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\ops\verify_new_v2.py

# v8 → new_v1 曝光域换算（矩阵 × 0.513957/0.250015，其余三段不变）
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\ops\make_v8_scaled.py

# 多帧扫描 v8 输入域系数，确认 ΔE76 最小点稳定在 2.0557 附近
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\ops\v8_scale_sweep.py

# 把 tmp/retrain18_grfix/out 里重训的 GR 两槽拼进 new_v2，前 16 条必须逐字节不变
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\ops\splice_grfix.py

# GR 两槽：原条目 vs 拼接候选，对同一 TARGET 的 ΔE/luma 对照
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\ops\gr_metrics.py
```

### ZVE10 对照分析（`analysis/`）

```powershell
# 默认找同级仓库 ..\ZV-E10-Custom-LUT；不在同级时用环境变量指定
$env:ZVE10_REPO='e:\coding\sony\ZV-E10-Custom-LUT'
..\.venv\Scripts\python.exe -B new_training_v11\analysis\zve10_v2_analyze.py
```

- 输出落在 `tmp/p2_check/`：旋转判定 JSON、v1/v2 三联图、旋转面板、与 A7C 包的对照。
- 结论（2026-12）：ZVE10 的 coef8 存的是模型域，离线渲染不需要额外 R 旋转；v2 的
  24 项色度靠原厂动态链路在 `base/+Δ1/+Δ2` 三态间选择，不是本管线每帧自适应。

`B_fit/fit_grid_teacher.py` 的其他参数：

- `--train-frac`（默认 0.5）：可用像素中划给 train 的比例；其余为 tune。
- `--max-train / --max-tune`（默认 120000 / 60000）：确定性降采样上限。
- `--seed`（默认 0）：train/tune 划分随机种子。
- `--lams`（默认 `0.12,0.22,0.34,0.49`）：平滑强度候选，按 tune 分数选最优。
- `--grid-model`：`linear`（默认，探针定标域：gamma 后 full-range BT.601 YUV）或 `nonlinear`（旧假设，带色度压扩，仅用于回归对比）。

`A_target/compare_tif_teacher.py`：

- `--tif`（默认同 stem 的 `.TIF`）：必须是 Edit 导出的 16-bit RGB TIF（值恒为 4 的倍数）。
- `--flat-std`（默认 60，14-bit）：块内逐通道空间 std 的上限，用于筛平坦块。
- `--max-offset`（默认 2）：块偏移搜索半径；A7C 实测最优为 `(0,0)`。
- 输出 `tifcmp_<stem>_<style>.json`，含偏移、平坦块比例、bias 与分阶段指标。

`B_fit/fit_grid_synthetic.py`：

- `--tables`：生成合成目标的 look 表来源，可给多个 ARW（只用表、不用像素）；默认仅 `--arw`。
  多个来源会合并训练一套 coef8+网格；实测跨 WB 合并会互相拖累（日光组 0.24 → 0.72），
  正确用法是**每组 WB 单独跑一次**，组内 ΔE76 0.24–0.50，网格 ±8..16。
- `--tag`：输出文件名后缀，用于区分 WB 组，如 `--tag tungsten` → `synthetic_Standard_tungsten.json`。
- `--samples`（默认 160000）：合成样本总数，多个来源时平均分配。
- `--train-frac / --max-train / --max-tune / --seed / --lams / --grid-model`：同 `fit_grid_teacher.py`。
- `--validate`（默认 9 帧）：留出验证帧，只用它们自己的表与像素，像素从不参与训练。
- 采样：HSV（36 色相箱、饱和度低/高各半、对数明度）× 中性轴，经 `inv(matrix)` 回到 camera RGB，
  越界样本丢弃；teacher 输出触到 14-bit 上下限的样本也会被剔除。
- 输出 `synthetic_<style>.json`，含每个表来源的 `matrix_q10/gamma96`、`coef8`、`grid` 与验证行。

`B_fit/fit_coef8_wb.py`：

- 思路：`axis = ycc_tung - ycc_day`，`t = <ycc - ycc_day, axis> / <axis, axis>`，
  在 t=0/0.192/0.255/0.4/0.6/0.8/1.0 七个点上用教师重拟 coef8 与网格。
- 按一阶/二阶分别在 4 个实测 WB 上做 LOO，**自动选 LOO 更小的一阶**（二阶端点外推不可辨识）。
- 用选中阶数预测中间点 coef8 并端到端拟合网格，最后在 9 个真实帧上验证。
- `--samples`（默认 60000）：每点合成样本数；`--coef-sample`（默认 40000）：coef8 最小二乘采样数。
- 输出 `coef8_wb_<style>.json`：`axis`、每组 `coef8` 与 `frames_eval`、`observed/intermediate`、
  `models`（各阶 LOO 与多项式系数）、`deg2_all_poly` 与 `deployed_deg`。

## 输出字段

`truth_*.json`

- `matrix_q10`：stage-1 矩阵（行主序，`/1024`）。
- `white`：由 `matrix_q10` 重算的白点，**不是** `0.504414`。
- `gamma96`：MainGamma 在模型 96 点轴上的 10-bit 采样。
- `edit_version / edit_arm64_sha256`：真值来源。

`eval_*.json`

- `matrix_q10 / white / gamma96`：同上。
- `coef8`：8 项等效色度系数（4 shear + 4 gain），`fit_rms` 为归一化拟合残差。
- `stages[]`：`stage 1 / stage 2 / stage 3 / full (pre-grid)` 的
  `mae8`、`de76_mean`、`de76_p95`、`de76_p99`。

`grid_*.json`

- `matrix_q10 / gamma96 / coef8`：拟合网格时使用的 stage 1–3 参数。
- `grid`：405×3 整数网格（与 `pipeline_model_a7c.py` 的 405 节点顺序一致）。
- `best_lam / grid_model`：选中的平滑强度与网格模型。
- `pixels`：total / train / tune 数量。
- `stages[]`：`full pre-grid` 与 `full + grid` 在全部像素和 tune 子集上的
  `mae8`、`de76_mean`、`de76_p95`、`de76_p99`。

## 指标

- MAE8：14-bit 值 `/64` 后的 0..255 尺度。
- ΔE76：sRGB → XYZ(D65) → Lab 的欧氏距离。
- `full (pre-grid)` 是 405 网格需要吸收的残差；它把 YGamma / YCC2RGB 也算在内。

## 约束

- 只读侦察，不向相机写入。
- 每张 ARW 的 DRO 必须为 Off（JPEG MakerNote `0xb025 == 0`）；DRO 无法由 ARW 复现。
- 教师固定 `dro=False, lens=False`，避免把空间域操作带进逐点模型。
- 不要把 Edit 表文件、样张或 `tmp/` 产物提交到公开分支。
