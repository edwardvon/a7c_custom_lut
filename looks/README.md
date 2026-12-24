# look 包版本迭代记录

> 历史版本记录。现行训练输入链规范以
> [37-目标输入链处理规范手册](../docs/30-色彩与训练/37-目标DCP与cube输入类型使用说明-2026-12-22.md)
> 与 `frozen_base/README.md` 为准；本文中的旧 `prophoto`/白点/锚点仅对应当时版本。

本目录保存相机可用的滤镜包（`ZVLOOK01`，18 槽）：v1 包每包 38832 B，v2（24 项色度）包 39696 B。
**识别一律用 MD5**：包尾 CRC32 只是结构残差（v1/18 槽恒为 `5c6715ff`，v2/18 槽恒为 `bf02c312`），
换内容也不会变。相机刷新去重从 2026-12-09 起改用 `catalog digest =
crc32(头 12 B + 每条 entry 的尾 CRC 字)`；PC 侧用 `look_schema.bundle_digest()` 或
`tools/look/pack_bundle.py` 的输出复核。

## 当前正式版本

| 项 | 值 |
|---|---|
| 文件 | `a7c_retrained18_newsrc_v17_hybrid_v2-1215-601b20c6.bin`（24 项色度，详见下节） |
| 大小 | 39696 B |
| MD5 | `7ddbe3d5112a52c777767e9a8105d576` |
| 版本 | v2 容器（2026-12-15 hybrid；槽 1–8 取 v14、槽 9–18 取 v17 新源富士/理光） |
| 状态 | **当前正式默认包（newsrc_v17_hybrid）**；已同步进 `prebuilt/sd/7CM/LUTSEL/a7c_looks.bin`（2026-12-18）。前一代默认 `a7c_retrained18_newV3.2-gr4-v2-1213-8c915a62.bin` 保留为历史/回退包 |

## v2 容器（24 项色度）

| 项 | 值 |
|---|---|
| 文件 | `a7c_retrained18_newsrc_v17_hybrid_v2-1215-601b20c6.bin` |
| 大小 | 39696 B（`ZVLOOK01` version 2、entry 2204 B、18 槽） |
| MD5 | `7ddbe3d5112a52c777767e9a8105d576` |
| sha256 | `7de3d7178869ec89e069208d78916e5cae4a24ffe5a5b2418db7f9e8df5c478a` |
| 包尾 CRC | `bf02c312`（结构残差，不随内容变化） |
| catalog digest | `0x601b20c6`（头字段 + 18 条 entry 尾 CRC 派生，模块用它做去重） |
| 槽来源 | 槽 1–8 取 `snap_v14_v2`；槽 9–18 取 `newsrc_v17`（逐条目字节拼接、无重新量化） |
| 生成 | `tmp/make_v17_hybrid.py`（见下文 newsrc_v17_hybrid 与 docs/30-色彩与训练/31 §8.6） |
| 参考点 | `reference_t = [-32,-32,-32,-32,128,128,128,128]`（上游同款），Δ1=Δ2=0；条目 `coef24[:8] = 有效 coef − reference_t` |
| 状态 | 2026-12-15 冻结为训练基线；2026-12-18 起提升为仓库默认包并同步 `prebuilt/sd/7CM/LUTSEL/a7c_looks.bin` |

v2 在参考态下与基包渲染等价；额外携带 `base/Δ1/Δ2` 三组，由 `zvc_fl4`
按本帧原生色度选择。`LUTSEL.7CM` 灌入 v2 包后会自动置 `mask=0x2f`
（四路 + 三组）；存在 `/setting/a7c/a7c.notri` 时只置 `0x0f`，退回固定组。
标定常量见 `tools/look/a7c_calibration.json`，**不可跨机型复用**。
包格式、打包/升级工具与部署说明见
[25-A7C-v2-look包数据规格](../docs/30-色彩与训练/25-A7C-v2-look包数据规格.md) 与
[tools/look/README.md](../tools/look/README.md)。

## 版本表

| 版本 | 生成日期 | 文件 | MD5 | 状态 |
|---|---|---|---|---|
| v1 | 2026-12-02 | `zve10_seed/a7c_retrained18_v1.bin` | `4d9b3aa47805a38e4cfae9b8f873a216` | ZV-E10 seed 代，偏色，仅归档/回退 |
| v2 | 2026-12-03 | `zve10_seed/a7c_retrained18_v2.bin` | `4a3284f1f4584c20fab349a8525c3526` | ZV-E10 seed + cube 白点修正，仍偏色，仅归档/回退 |
| v3 | 2026-12-03 | ~~`a7c_retrained18_v3.bin`~~ | `b29a49dc8023e6427b66d4ea3c3eb7a2` | 富士/理光目标域错误（偏暗），文件已移除（仅历史记录） |
| v4 | 2026-12-04 | ~~`a7c_retrained18_v4.bin`~~ | `155a72dc055d8d77cb32b44299d08161` | 修正富士/理光输入域，精度次优，文件已移除（仅历史记录） |
| v5 | 2026-12-04 | `a7c_retrained18_v5.bin` | `9f091a030fbcfe376127f4968d6293d4` | 仅归档/回退（曾是默认包，2026-12-08 起由 v2 容器包接替；第 4 段网格加色度压扩） |
| v8 | 2026-12-04 | `a7c_retrained18_v8_daylow.bin` | `75e7115ee7bd3db7f0ea1528f748edb3` | 跨光源联合 seed 全量重训，候选，未上机 |
| v8-rot | 2026-12-07 | `a7c_retrained18_v8_daylow_rot.bin` | `3880f732e5a6dc5e928995e4d16ae98f` | v8 全 18 槽 coef 补做设备域 R+1，上机验证用 |
| new_v1 | 2026-12-07 | `a7c_retrained18_new_v1.bin` | `72645141d2750c7f7df71a2a4ce54edc` | 新训练管线第一代有效结果（rot18），线性网格，候选，未上机 |
| new_v2 | 2026-12-07 | `a7c_retrained18_new_v2.bin` | `a25b4ea50ade14c5ed0060d982a8813e` | v8 配方 + stage1 矩阵×2.055705（曝光域换算），16 条与 v8 等价；GR 两槽 2026-12-07 改用新管线重训，候选，未上机 |
| newV3.2 | 2026-12-09 | `a7c_retrained18_newV3.2-1209-529fb574.bin` | `eeaa6b84809c6b18c053a6ec3f9329e2` | 调整训练权重后全 18 槽重训；GR 两槽仍为 gr4 前旧数据，**弃用，不发布** |
| newV3.2-gr4 | 2026-12-09 | `a7c_retrained18_newV3.2-gr4-1209-6f363b71.bin` | `364d06016e1845bf56a83a254186f237` | 修正 GR_Positive / GR_Negative；公开 v1 包，也是 v2 的基包 |
| newV3.2-gr4-v2 | 2026-12-09 | ~~`a7c_retrained18_newV3.2-gr4-v2-1209-18b3efbf.bin`~~ | `f650412366f9ecdd7d9b4ead2622df74` | **作废**：旧 A7C 参考点（`D_ref`）构建，与上游同形内核不兼容，已移入 `backup/void-bundles/`（仅归档） |
| newV3.2-gr4-v2 | 2026-12-13 | `a7c_retrained18_newV3.2-gr4-v2-1213-8c915a62.bin` | `46f28e07fd7eae377c9ca45a4a422dc1` | 前一代正式版本（2026-12-13～12-18，已被 v17 hybrid 取代），24 项色度，参考点 `REFERENCE_T`、Δ=0 |
| up_v1 | 2026-12-14 | ~~`a7c_retrained18_up_v1-1214-491cb524.bin`~~ | `61c240ff5765bf96f6fea722d6d95a32` | **作废**：曝光锚点用了白点 0.250015（整体偏亮/发灰）+ 槽 17/18 用旧 GR III DCP，文件已移除（仅历史记录） |
| up_v1 | 2026-12-14 | `a7c_retrained18_up_v1-1214-8ac6651e.bin` | `b96503ad33f97d1258e20c023e4a21d8` | 上游 `training/` 管线（A7C 硬参数版）+ 逐槽实帧曝光锚点 + 理光 GR4 cube，24 项色度，候选，未上机 |
| snap_v14 | 2026-12-15 | `a7c_retrained18_snap_v14_v2-1215-c06fe6d0.bin` | `87bfe468b321efc9e371b88279d5774a` | v13 配方 + `grid_model=nonlinear`（设备饱和探针判定）；18 槽平均 dE00 0.902（v13 0.985），候选，未上机 |
| src18_v15 | 2026-12-15 | `a7c_retrained18_src18_v15_v2-1215-844dd8bb.bin` | `56bb26523f1db8e75ab6dfdbbc6a0c76` | **作废口径**：富士 9–16 用 abpy cube 但误按 gamma=1 线性域喂入（整体压暗 0.7–1 EV），已被 v16 取代，未上机 |
| src18_v16 | 2026-12-15 | `a7c_retrained18_src18_v16_v2-1215-b6372016.bin` | `40d243d16be315c3cb99926c02a5d6d2` | v15 输入空间修正：富士 9–16 改 display sRGB 输入 + 逐槽 ANCHORS 曝光锚点（0.36–0.40）；其余 10 槽与 v14 逐字节一致，富士 8 槽 replay 8/8，候选，未上机 |
| newsrc_v17_hybrid | 2026-12-15 | `a7c_retrained18_newsrc_v17_hybrid_v2-1215-601b20c6.bin` | `7ddbe3d5112a52c777767e9a8105d576` | **当前默认包**（2026-12-18 起同步 `prebuilt/sd/7CM/LUTSEL/a7c_looks.bin`）：槽 1–8 取 v14、槽 9–16 取 v17 新源富士、槽 17/18 取 v17 理光，逐条目字节拼接；富士换 licht/Seim/Stuart 新源并修正 v14 暗部压死；见 docs/30-色彩与训练/31 §8.6 |

v1/v2 已移入 `zve10_seed/`，只作回退档案，不要作为默认包。

## 各版说明

### v1（2026-12-02）

用 `training/` 管线首次全量重训 18 款（Sony 8 / 富士 8 / 理光 2）。
DXO cube 按错误域喂入（未按模型白点归一化），目标白点只到 0.906，
成片整体偏亮；训练 dE 低不代表目标正确。离线 ΔE00 约 0.55–3.93。

### v2（2026-12-03）

修正 DXO `cube_pp` 输入：`base_linear` 先按白点归一化再进 ProPhoto γ1.8，
白点回到 1.00。Sony 组离线 ΔE00 约 1.1–1.9，富士/理光组不变。
seed 仍沿用 ZV-E10 的 `st_seed_matrix_q10`，属于其他传感器的前段变换，
真实 ARW 物理域偏差仍然很大（18 款均值约 16.8）。

### v3（2026-12-03）

从真实 ARW 重解 A7C seed（`rawpy.camera_whitebalance` 作物理锚点，
`st_seed_matrix_q10 = [855,-326,-26, -136,784,-135, -51,-270,849]`，
base 白点 0.504414），再用新 seed 全量重训 18 款：

- 离线 ΔE00：Sony 8 款 0.57–1.14；富士 8 款 + 理光 2 款 0.98–1.94。
- 真实 ARW 物理域 A/B（DSC09317）：18 款均值 16.78 → **5.06**，
  Sony 6.5–11.1 → 3.2–5.5，富士/理光 21–24 → 4.2–6.1。
- 18 槽 `validate_bundle` 全通过（`crc=OK recipe=OK`）。
- 2026-12-04 复跑核验：同一 seed、同一参数重训并打包，产出与 v3 **逐字节一致**
  （38832 B，MD5 `b29a49dc…`，diff 0 字节）。
- 复现须用默认参数（**不加 `--fast`**）；`--fast` 会得到近似但不同的网格与包。
- 复现命令（dev 环境）：
  `python -B training/retrain_18.py --calibration training/data/seed_solved.json`
  然后 `--pack --pack-name a7c_retrained18_seed.bin`。
- **名称提醒**：「seed 包」= `a7c_retrained18_seed.bin` = v3 本身（同 MD5 `b29a49dc…`），
  二者不是不同版本，不要再混为一谈；`prebuilt/a7c_looks.bin` 已升级到 v5，不再是 v3。

### v4（2026-12-04）

修正富士 8 款 + 理光 2 款的目标构造域。v3 里这两组的 `target_from` 把
相机 ST 码值 `all_srgb`（中位数约 0.21）直接当作 .cube / DCP 的输入，
而这两类输入需要的是**场景线性** `base_linear / white`：

- `cube`（富士 sRGB LUT）：v3 喂 `cube.sample(all_srgb)`；v4 喂
  `cube.sample(srgb_encode(base_linear / white))`。旧域相当于把 ST 的
  色调曲线再叠加进目标，导致中低调压暗约 0.6 档、S 曲线过强——即实拍
  "很暗、影调怪"。Sony 8 款走 `cube_pp` 分支，一直是线性域，所以正常。
- `dcp`（理光）：v4 喂 `render((base_linear / white) → ProPhoto)`，
  同样去掉多余的 ST 曲线叠加。
- `cube_pp`（Sony）不变；1–8 号配方直接复用 v3，逐字节一致。

验证（DSC09375 实拍，按相机域 `base×0.504414` 前向）：

| look | v3 mean / p50 | v4 mean / p50 | p95 |
|---|---|---|---|
| fuji-nc | 0.313 / 0.170 | 0.349 / 0.267 | 0.901 → 0.832 |
| fuji-provia | 0.307 / 0.211 | 0.348 / 0.305 | 0.820 → 0.742 |
| fuji-cc | 0.292 / 0.171 | 0.340 / 0.287 | 0.833 → 0.762 |
| ricoh-gr-pos | 0.230 / 0.124 | 0.250 / 0.184 | 0.708 → 0.633 |

v3 前向与相机 JPEG（mean 0.311 / p50 0.175）几乎重合，确认相机跑的就是 v3；
v4 抬高中低调、压回高光，亮度与 Sony 组一致。

- 重训命令（dev 环境，复现 v4 的富士/理光 10 槽）：

```bash
python -B training/retrain_18.py --slots 9,10,11,12,13,14,15,16,17,18 \
  --calibration training/data/seed_solved.json --out <dir> --old-bundle <bak>
# 再把 v3 的 1–8 号 .json 复制进同一 <dir> 后：
python -B training/retrain_18.py --pack --out <dir> --pack-name a7c_retrained18_v4.bin
```
- 离线 ΔE00：富士 8 款 + 理光 2 款 0.28–0.58；`validate_bundle` 18 槽全通过。

### v5（2026-12-04）

只在 v4 基础上重拟合第 4 段 405 节点网格，前 3 段（3×3 矩阵、96 点 Gamma、
8 项色度系数）18 款与 v4 逐字节一致。改动是给网格查表补上相机原生的
**非线性色度压扩**（上游 Issue #4）：在 YCbCr 域先按固定参数
`a≈0.2601 / 0.2539`、`k≈2.7235 / 2.7382` 压缩色度，查完表再对称膨胀回来，
用于抑制高饱和段的色度过冲。

- 白点约定不变（`base_white` 仍为 0.504414），目标源与 v4 相同。
- 离线 ΔE00 均值：18 款 0.569 → **0.484**。
  分组：Sony 0.50–0.88 / 富士 0.30–0.51 / 理光 0.40 / 0.41。
- `validate_bundle` 18 槽全通过（`crc=OK recipe=OK`）；尚未实拍复核。
- 复现须用默认参数（不加 `--fast`）；`--fast` 会得到近似网格与不同的包。

### v8（2026-12-04）

换 seed，不是换第 4 段：用日光组 3 帧 + 钨丝灯低光组 3 帧联合重解
`st_seed_matrix_q10 = [852,-352,0,-84,665,-86,11,-361,846]`，
白点 spread 0.01403 → 0.00273，18 款全部重训（含网格）。

- 色卡 dE00：日光 1.19/1.20/2.77 → 0.88/0.95/2.73；低光 1.32/1.38/2.62 → 1.04/1.11/2.37。
- 训练 final dE00 0.32–0.92；`validate_bundle` 18 槽全通过。
- 真实帧（ST 款）端到端 dE00 比 v5 全面低 0.27–0.47：paper 6 帧 7.36→7.05、
  monitor 3 帧 9.58→9.19、holdout 19.77→19.36。
- 18 款配方层差异 0.49–2.18；中性 tint 多数改善；整体亮度低 0.3–0.6 L*。
- 高光削顶有实际变化：`zv1m2-pt` 1.000→0.426、`fuji-nc` 1.000→0.546、
  `zv1m2-in` 0.974→0.615；`fuji-velvia` 0.393→1.000、`sony-fl2` 0.634→1.000。
- 新 seed 白点比旧值高约 1.9%，机内若整体偏亮按 0.9814 回缩后重训。
- 细节与数据见 `docs/30-色彩与训练/13-跨光源seed与v8重训.md`。

### v8-rot（2026-12-07）

v8 原包内的 coef 是模型域值，未经设备域旋转；上机后相机在运行期再套一次
`coef[i]=bundle[(i-1)%4]`，导致色相偏移。本包只改每条目 +132 的 8 个 int16
coef 为 `R_{+1}`（两半区各循环 +1），重算条目与包 CRC，其余字节与 v8 逐字节一致。

- 上机应复现离线「v8 原参数」列（FL2 对 TARGET 逐色相段 ΔE76 0.73–1.51）。
- 生成脚本：`tmp/p2_check/rot_all_v8.py`，日志 `tmp/p2_check/rot_all_v8.log`。

### new_v1（2026-12-07）

新训练管线（`new_training/`）的第一代有效结果，代号从 new_v1 开始（`v` 为版本，不含旋转含义；
设备域旋转已在打包层完成）；此前各轮
中间结果已清理。18 条配方来自 `tmp/retrain18_linear/out/targetfit_Standard_*.json`，
`grid_model=linear`，打包时已按设备域旋转 coef。

- 校验：`tmp/p2_check/verify_new_v1.py` 用 `pipeline.replay.decode_entry` 逐条读回，
  18 条的 matrix / coef（回转模型域）/ gamma96 / grid（逻辑域）/ grid_enabled
  与对应 `export` 全等，条目 CRC 与包尾 CRC 均通过。
- 38832 B；sha256 `ecd4133fd0b57a828b16d68ceeecb0a6e4b6f76d0597ffdf8eb16a1e12eeba2e`。
- 与 v8 的方向性差异（离线，DSC09762）：绿/青绿 −5 C*（ΔE76 6.6–6.7），
  红/橙 +2.7~3.8 C*、红相 +9°，整体 −1.7 L*；V8 与 new_v1 的 ΔE76 均值 4.38、p95 9.83。
- 尚未上机；默认包仍为 v5。

### new_v2（2026-12-07）

v8 配方的**设备域等价包**：颜色继承 v8，曝光落在 new_v1 的设备域（修掉 `v8_rot` 偏暗）。
不是重新拟合——stage 1 是纯线性矩阵，v8 训练域白点 `0.513957` 与设备域
`0.250015` 相差 `2.055705×`，故 `v8(2.055705·x) ≡ (2.055705·M_v8)(x)`。只把每槽 stage 1
矩阵乘 2.055705（Q10 取整），gamma96 / coef8 / 405 网格与 v8 逐字节一致。

- 38832 B；MD5 `a25b4ea50ade14c5ed0060d982a8813e`；
  sha256 `1a22f2e478f1afcd5d130536dd7752a0c478b4b6df01bcd8aaebb4f1ef195312`；包尾 CRC `5c6715ff`。
- 矩阵最大绝对值 2592（schema 允许 ±4096）；条目 revision = v8+1，name/id 不变
  （GR 两槽重训后 revision 6 → 7）。
- 校验：`tmp/p2_check/verify_new_v2.py` 逐条比对 v8 — matrix == `clip(rint(M_v8×F))`、
  coef/gamma96/原始 405 打包字全等、Gamma 单调、条目与包 CRC，`ALL 18 OK`
  （该脚本对应 GR 重训前的初版；GR 两槽现为新管线配方）。
- 离线 4 帧 vs `v8(输入×F)` 最大像素差 0.002–0.007（仅矩阵取整）；dE76 整体/高 C*：
  DSC09762 0.78/1.43（v8 0.78/1.41）、DSC09317 1.33/4.09（1.33/4.08）、
  DSC09375 0.74/1.60（0.74/1.59）、iso100 0.77/2.02（0.78/2.02）。
- **GR 两槽重训（2026-12-07）**：初版 GR 直接继承 v8，其目标是「DCP 作用于归一化线性
  ProPhoto」，与新管线 TARGET（Edit Standard 渲染 → DCP）语义不同，对比图明显偏灰偏暗。
  用新管线重训第 17/18 槽（`tmp/retrain18_grfix/out`），拼回时前 16 条字节不变。
  DSC09375 vs TARGET：GR_Positive dE76 10.77 → 1.18、dE00 8.06 → 0.90；
  GR_Negative 6.17 → 1.11、4.85 → 0.93；平均 L* 与目标差 <0.3。
  拼包 / 校验脚本 `tmp/p2_check/splice_grfix.py`、`gr_metrics.py`；对比图
  `tmp/p2_check/newv2_grfix_sheets/`。GR_Positive 的 replay 资格判定仍为 FAIL
  （train/test qualify 未过，但字段往返全等、max ΔΔE00 = 0）。
- 生成脚本 `tmp/p2_check/make_v8_scaled.py`；域扫描 `v8_scale_sweep.py`（最优稳定在 2.05–2.0557）。
- 未走「DXO cube 重训 + 高饱和加权」：new_v1 已用同一 cube，pilot 反而更差
  （高 C* dE76 8.81 / 非线性格点 3.74，v8 为 1.41），差距来自新管线缺 ΔE00 网格精修。
- 实机（2026-12-07，`DSC09770` FL2 / `DSC09771` FL3）：**曝光已正确**——JPG 亮度
  0.608/0.611 vs 目标 0.599/0.603；离线渲染 vs TARGET 整体 dE76 0.87/0.90、高 C*
  1.48/1.90。机内 JPG 仍低饱和（15.1%/16.5% vs 22.2%/24.2%，dC −9.4），与 §6.10
  的机内低饱和同现象，非本包回归。产物 `tmp/p2_check/newv2_shot/`。
- 默认包仍为 v5；new_v2 待用户决定是否升默认。

### up_v1（2026-12-14）

上游 v0.4.1 `training/fit_look.py` 的 A7C 硬参数版：管线逻辑（4 段结构、`nonlinear`
网格模型、405 节点限幅 40/45/45 · 20/23/23 · 9/12/12、权重与迭代次数）全部沿用上游默认，
只把机身硬参数放进 `training/data/reference_calibration_a7c.json`——`st_seed_matrix_q10`
（0x7800 行和归一到 1024）、`stock_gamma`（A7C Standard 96 点部署曲线）、
`chroma_luma_weights`（[19.25, 37.5, 7.25]）、`gamma_axis_exponents`、Δ1=Δ2=0。

**目标构造**按 cube 自身色域喂入（`fit_look.py` 的 `cube_target_from_scene()`）：

- `--cube-space prophoto`（槽 1–8，Sony A7M5 Look `.cube`）：输入是 ProPhoto **γ1.8 码值**，
  `scene = (base_linear / white) → ProPhoto 矩阵 → ^(1/1.8)`；出 cube 后 `^1.8` 解回线性，
  再转 sRGB 编码。
- `--cube-space srgb`（槽 9–18）：输入是 sRGB 编码码值 `srgb_encode(base_linear / white)`，
  出 cube 即 sRGB 码值。
- 槽 17/18 的滤镜源是 **理光 GR4**：`tools/looks-src-external/ricoh-gr4/GR4_PositiveFilm.cube`
  与 `GR4_NegativeFilm.cube`（33³、sRGB 显示域、cube 自身白点 1.0→0.85）。不再使用旧
  `a7c2-dcp-profiles/Ricoh-GRIII` 的 DCP——那批数据是 GR III 代，色相与 GR4 不同。

**逐槽曝光锚点 `--white`**：`scene = base_linear / white`，white 越小 → 喂进 cube 的场景越亮
→ 输出越亮。锚点不是经验值，由实帧扫描定（`tmp/up_v1/tune_white.py`：两帧 × 0.05 步长，
最小化 |target L* − 原图 L*|），目标是不改变曝光。

| 槽 | 1–3 | 4 | 5 | 6 | 7 | 8 | 9 | 10 | 11 | 12 | 13 | 14 | 15 | 16 | 17 | 18 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| white | 0.40 | 0.55 | 0.60 | 0.60 | 0.70 | 0.80 | 0.36 | 0.40 | 0.40 | 0.38 | 0.38 | 0.36 | 0.40 | 0.40 | 0.16 | 0.22 |

首版 `491cb524` 全部用 calibration 白点 `white_point = 0.250015`，结果 Sony 组偏亮发灰
（实帧 L* 73–75、clip 12.5%）——各 cube 自带色调压缩差异很大，必须逐槽锚点。

GR_Positive 取 0.16 的依据（`tmp/up_v1/compare_gr.py`）：两帧 dL* 为 −1.2 / −0.9（曝光中性），
cube 输入削顶 0.00%；取 0.22 则整体暗 6.8 L*（DSC00082 平均 L* 56.5 → 49.7）。
此前「0.16 有 24% 像素饱和」的判断来自合成 lattice（覆盖到 sRGB 1.0），实帧不成立：实帧
base 上限只有 0.25 / 0.45，仅零星镜面高光撞到上限。
GR_Positive 的固有限制：cube 自身把 1.0 映到 0.85，配方白点上限 L*≈88，显示码 >0.88 的段落
被压缩（相邻档 dL* 降到 1 以下）——这是 GR4 LUT 的设计，不是拟合残差。

- 18 槽全量重训（未加 `--fast`）。valid ΔE00（p95）：

| 组 | 槽 | ΔE00 |
|---|---|---|
| Sony（prophoto，目标削顶多） | 1–8 | ST 1.70(7.14) / PT 1.82(7.69) / NT 1.52(5.59) / FL 0.95(3.52) / FL2 0.99(3.10) / FL3 1.02(3.17) / IN 1.05(3.54) / SH 1.19(4.16) |
| 富士（sRGB） | 9–16 | CC 0.58(1.59) / NC 0.78(2.13) / NN 0.61(1.44) / Astia 0.68(1.96) / Velvia 0.74(2.14) / ProNH 0.62(1.75) / ProNS 0.47(1.26) / Provia 0.58(1.60) |
| 理光（GR4 cube） | 17/18 | GR_Pos 1.19(4.46) / GR_Neg 0.71(2.33) |

- Sony 组残差的来源仍是**目标被 sRGB 硬裁**：槽 1 / 2 / 3 分别有 33.9% / 32.3% / 27.4% 的
  valid 样本目标削顶到 1.0。削减顶权重属于改上游权重逻辑，本轮未动；Sony 组 ΔE 只作参考。
- 实帧评估（`tmp/up_v1/eval_looks.py`，`baseline/iso100_crop.TIF` + `tmp/shots/DSC00082.JPG`）：
  dE00 0.22–1.32；dL* 除 SH 外都在 ±2.4 内（SH 是 `zv1m2-sh` 高调款，暗景下 +11 L* 属设计）；
  单帧 clip ≤3.3%。效果图 `tmp/up_v1/render/{frame_sheet,chart_sheet,photo_dsc00082}.png`。
- 39696 B（`ZVLOOK01` v2、entry 2204 B）；MD5 `b96503ad33f97d1258e20c023e4a21d8`；
  sha256 `b94c8e9526e0ea464e36d86ab88b8c866003ddfab4187a33128d7455be3b64aa`；
  包尾 CRC `bf02c312`；catalog digest `0x8ac6651e`；18 条 entry CRC 与包 CRC 全部通过。
- 复现（dev 环境，`tmp/up_v1/run_all.ps1` 即逐槽表）：

```powershell
# 槽 1-8: --cube tools\looks-src-18\<NN>-*.cube --cube-space prophoto
# 槽 9-16: --cube tools\looks-src-18\<NN>-*.cube            (srgb)
# 槽 17/18: --cube tools\looks-src-external\ricoh-gr4\GR4_*.cube (srgb)
python training\fit_look.py --cube <src> --cube-space <prophoto|srgb> --white <anchor> `
  --calibration training\data\reference_calibration_a7c.json `
  --id <look_id> --name <name> -o tmp\up_v1\recipes_v4\<NN>-<look_id>.zvelook
python tools\look\pack_bundle.py <18 个 .zvelook 按槽序> -o <bundle>.bin
```

- 与 newV3.2 未做配方层逐项对比，仅作管线换代候选，未上机验证。

### snap_v14（2026-12-15）

`frozen_base` 固定基座管线（layout `snap-v12`、coef 控制带同 v13）的候选包，与 v13 唯一差异是
显式 `--grid-model nonlinear`（2026-12-15 设备饱和探针判定 A7C 网格带色度压扩，`docs/30-色彩与训练/14` §6.13–§6.14；
`grid405.DEFAULT_GRID_MODEL` 同步切为 `nonlinear`）。`CHROMA_COMPAND_A/K` 保持现值。

- 39696 B（`ZVLOOK01` v2、entry 2204 B、18 槽）；MD5 `87bfe468b321efc9e371b88279d5774a`；
  sha256 `c381aaf3b64ec374d7926cf4cfd6625a4ea6e1f503fc050861b9c2ef18c6e833`；
  包尾 CRC `bf02c312`；catalog digest `0xc06fe6d0`。
- 对比 v13（linear）：18 槽平均 ΔE00 all **0.985 → 0.902**、test **0.920 → 0.818**，test 更优 16/18
  （变差：槽 5 zv1m2-in +0.049、槽 17 ricoh-gr-pos +0.016；槽 6 SH test −0.011）。
  逐槽明细见 `docs/30-色彩与训练/14` §6.14 与 `tmp/grid_model_audit/compare_v13_v14.py`。
- replay 通过 15/18（失败同为 fuji-nc / fuji-pnh / fuji-velvia）；槽 13 pnh qualify 因
  `de00_max` 33.67 > 基线 32.84 转 False（均值/p95/rmse 均通过，该槽两版 replay 均 FAIL）。
- 复现：`python -B frozen_base/B_fit/run_18.py --variant v14`，产物 `tmp/grid_nz/final_v14_v2/`，
  由 `run_18` 自动复制到本目录。**候选，未上机；正式包仍为 newV3.2-gr4-v2，未写入 `prebuilt/`。**

### src18_v15（2026-12-15）

与 v14 做富士 8 槽 A/B 的候选包：槽 1–8、17–18 与 v14 逐字节一致，仅槽 9–16 改由
`tools/looks-src-18` 的 abpy cube 重训（layout `src18-fuji`，`--cube-input linear` +
scene-linear 基座 + 固定白点 `RAW_WHITE`，修复 v11 把显示编码直接喂 cube 的 +1EV 过曝；
见 `docs/30-色彩与训练/14` §6.15）。`grid_model` 仍为 `nonlinear`，coef 控制带同 v14。

- 39696 B（`ZVLOOK01` v2、entry 2204 B、18 槽）；MD5 `56bb26523f1db8e75ab6dfdbbc6a0c76`；
  sha256 `87a001cc78de48588e7682202c66c72138e15bdca3e9c559968854ca511f3049`；
  包尾 CRC `bf02c312`；catalog digest `0x844dd8bb`。
- 富士 8 槽（对各自目标的残差）：平均 `de00_all` 1.1341→**0.8548**、`de00_test`
  1.0629→**0.7526**；replay 5/8→**8/8**（v14 失败的 nc/pnh/velvia 均转 PASS），qualify 全 True。
  槽 11 fuji-nn test 略升（0.945→1.058）。逐槽见 `docs/30-色彩与训练/14` §6.15。
- 渲染对照（DSC09374）：v15 高光 p95 0.861–0.908（v14 0.752–0.847、目标 0.859–0.916），
  阴影端 p05 贴合 abpy 目标，改善 v14 的高光发闷与阴影抬平/压死；图在
  `tmp/grid_nz/final_v15_v2/sheets_v15/`。
- 复现：`python -B frozen_base/B_fit/run_18.py --variant v15`，产物 `tmp/grid_nz/final_v15_v2/`，
  由 `run_18` 自动复制到本目录。**候选，未上机；正式包仍为 newV3.2-gr4-v2，未写入 `prebuilt/`。**

### src18_v16（2026-12-15）

v15 输入空间修正：abpy cube 要求「无 S 曲线的显示编码 sRGB 输入、直接输出显示 sRGB」，
`look_layout._SRC18_FUJI` 9–16 改回 `kind=cube`，`fit_18` 传 `--cube-input display`，`run_18.v16` 用
`cube_base="linear"` + `fixed_white=False`（逐槽 `ANCHORS` 0.36–0.40 对齐 Edit Standard 亮度）。
槽 1–8、17/18 复用 v14 manifest，仅 9–16 重训；与 v14 包 AB 隔离后仅 9–16 字节变化。

- 39696 B（`ZVLOOK01` v2、entry 2204 B、18 槽）；MD5 `40d243d16be315c3cb99926c02a5d6d2`；
  sha256 `780a80467104dc3c43497b3cd63a9bb0113d1e483801e6709c81d7a3bf595cc4`；
  包尾 CRC `bf02c312`；catalog digest `0xb6372016`。
- 富士 8 槽 `de00_all / de00_test`：9 0.288/0.274、10 0.537/0.457、11 0.499/0.479、12 0.427/0.406、
  13 0.614/0.578、14 0.433/0.409、15 0.293/0.265、16 0.302/0.280；replay 8/8 PASS；qualify 全 True。
- 渲染对照（`tmp/grid_nz/final_v16_v2/sheets_v16/`）：fit ΔE00 0.43–0.75（v14 0.85–1.61），逐槽改善。
- **复现陷阱**：`--variant v16` 从零重跑会连 1–8 一起按 `ANCHORS`（0.40–0.80）重训，与 shipped 包不等价
  （shipped 的 1–8 来自 v14 manifest、白点 `RAW_WHITE`）。
- **候选，未上机；当时正式包为 newV3.2-gr4-v2（2026-12-18 起仓库默认包已切至 v17 hybrid）。**

### newsrc_v17_hybrid（2026-12-15，训练基线）

v17 用 `--layout newsrc-v17` 把富士 9–16 换为 lichtzeichner Adobe DCP（9 CC sat0.70、12 Astia 0.65、
13 Velvia 0.65、16 Provia 0.65）、Seim Effects Classic Neg cube（10 sat1.0）、MTriton DCP（11 NN sat0.78、
14 PNH 0.78）、Stuart Sowerby ProNegStd cube（15 ev −0.25）；1–8、17/18 与 v14 同源。
17 帧 holdout 上富士暗部压死从 v14 的 3.9–4.9% 降到 0%（仅 15 槽 2.7%），风格盲评均分 3.1→3.6。
因 Sony 1–8 同目标重训反而有轻微回退（如 04 FL 0.90→1.26、05 FL2 0.95→1.10、06 FL3 0.94→1.11），
基线包按槽混合：**槽 1–8 取 v14 条目（`snap_v14_v2`），槽 9–18 取 v17 条目（`newsrc_v17`）**，
由 `tmp/make_v17_hybrid.py` 逐条目字节拼接并校验，无重新量化。完整 v17 包仅在 `tmp/grid_nz/final_v17_v2/`。

- 39696 B（`ZVLOOK01` v2、entry 2204 B、18 槽）；MD5 `7ddbe3d5112a52c777767e9a8105d576`；
  sha256 `7de3d7178869ec89e069208d78916e5cae4a24ffe5a5b2418db7f9e8df5c478a`；
  catalog digest `0x601b20c6`；槽 1–8 与 v14 逐字节一致、槽 9–18 与 v17 逐字节一致。
- 用途：后续逐槽优化与上机验证的对照基线；**2026-12-18 起已提升为仓库默认包并同步 `prebuilt/sd/7CM/LUTSEL/a7c_looks.bin`**；机内逐槽/实拍验收记录后续补充。

## 上机与回退

- 当前默认包 `a7c_retrained18_newsrc_v17_hybrid_v2-1215-601b20c6.bin` 随 `prebuilt/sd/7CM/LUTSEL/a7c_looks.bin` 作为 SD 单包/回退；日常换包优先通过 SD `B:/7CM/LUTS/*.bin` 或 `/setting/a7c/import/` 在「LUT管理」导入；直接替换运行文件前必须备份并核对 SHA-256/MD5，涉及 L4 写入时需先获批。
- 回退：可用前一代默认 `a7c_retrained18_newV3.2-gr4-v2-1213-8c915a62.bin` 或 gr4 v1 包（8 项固定色度，`a7c_retrained18_newV3.2-gr4-1209-6f363b71.bin`）；更早的 v5、`zve10_seed/` 下 v2/v1 仅作档案（v3/v4 文件已移除）。
- 换包后重启，LUTSEL 会按包内 name 更新面板槽名并重新灌 catalog。
- 校验方式（dev 环境）：`python tools/check_look_bundle.py <包>`；同序 `.zvelook` 可用 `python tools/look/pack_bundle.py` 重打包比对 MD5/CRC。
  `tools/test_look_v2.py` 的包格式用例以 `looks/a7c_looks_v2.bin` 为夹具，本仓库未保留该文件名，
  需先把待测包复制成该名字再跑。
