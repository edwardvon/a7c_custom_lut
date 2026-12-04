# look 包版本迭代记录

本目录保存相机可用的滤镜包（`ZVLOOK01`，18 槽，每包 38832 B）。
**识别一律用 MD5**：各代包末尾的 catalog CRC 都是 `5c6715ff`，无法区分代际。

## 当前默认

| 项 | 值 |
|---|---|
| 文件 | `a7c_retrained18_v5.bin` |
| 大小 | 38832 B |
| MD5 | `9f091a030fbcfe376127f4968d6293d4` |
| 版本 | v5（2026-12-04，第 4 段网格加入非线性色度压扩） |
| 状态 | **当前默认**，即 `prebuilt/a7c_looks.bin`；前 3 段 18 款与 v4 逐字节一致；**尚未写入相机** |

## 版本表

| 版本 | 生成日期 | 文件 | MD5 | 状态 |
|---|---|---|---|---|
| v1 | 2026-12-02 | `zve10_seed/a7c_retrained18_v1.bin` | `4d9b3aa47805a38e4cfae9b8f873a216` | ZV-E10 seed 代，偏色，仅归档/回退 |
| v2 | 2026-12-03 | `zve10_seed/a7c_retrained18_v2.bin` | `4a3284f1f4584c20fab349a8525c3526` | ZV-E10 seed + cube 白点修正，仍偏色，仅归档/回退 |
| v3 | 2026-12-03 | `a7c_retrained18_v3.bin` | `b29a49dc8023e6427b66d4ea3c3eb7a2` | 富士/理光目标域错误（偏暗），仅归档/回退 |
| v4 | 2026-12-04 | `a7c_retrained18_v4.bin` | `155a72dc055d8d77cb32b44299d08161` | 修正富士/理光输入域，精度次优，可回退 |
| v5 | 2026-12-04 | `a7c_retrained18_v5.bin` | `9f091a030fbcfe376127f4968d6293d4` | **当前默认**，第 4 段网格加色度压扩，未上机 |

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

## 上机与回退

- v5 替换 `/setting/zvc/a7c_looks.bin` 属 L4，写入前必须备份 + sha256 校验并获批。
- 回退：用 `a7c_retrained18_v4.bin` 覆盖即回到上一版，再往前依次 `a7c_retrained18_v3.bin`、`zve10_seed/` 下的 v2/v1。
- 换包后重启，boot 的 `feed_names()` 会按包内 name 更新面板槽名。
- 校验方式（dev 环境）：`python -B training/validate_bundle.py <包> --recipes <配方目录>`。
