# 新 cube / DCP 接入训练指南

拿到一个新的 `.cube` 或 `.dcp`，从零到产出一个可上机的 look 条目的完整流程。
管线原理见 [`ARCHITECTURE.md`](ARCHITECTURE.md)，历史分析见
[`docs/30-色彩与训练/14`](../docs/30-色彩与训练/14-Edit旧路径-色彩管线分析与移植.md)；
v17 换源训练与当前基线的完整记录见
[`docs/30-色彩与训练/31`](../docs/30-色彩与训练/31-训练管线色彩科学审计-2026-12-15.md) §8.6。

## 0. 总览

```
选 ARW（场景组） ─┐
                  ├─> B_fit/fit_target.py ─> targetfit_*.json（指标 + 配方）
确认目标输入空间 ─┘                     └─> pack_*.zvelook.bin（2204B v2 条目，v1 为 2156B）
                                             │
                          ΔE00 / qualify / replay 判定
                                             │
                          视觉验收（B_fit/render_18_sheets.py / 实拍 JPG）
                                             │
                     并入 18 槽：look_layout + B_fit/fit_18.py ─> 整包 .bin
                                             │
                                 上机写入（L4，需用户批准）
```

机内条目默认 v2 为 2204 字节（v1 为 2156 字节）：`matrix_q10`（9×int16）、`coef8`（8×int16，模型域，
打包时做 R₊₁）、`gamma96`（96×uint32）、405 点三线性网格（405×uint32），以及 v2 新增的 24×int16
`coef24`（base / Δ1 / Δ2 三组色度）。
18 槽整包为 `ZVLOOK01` + 18 条 + 尾部 CRC32（v2/18 槽 39696 B）。

## 1. 前置条件

在 `a7c_custom_lut` 目录下运行，Python 用 `..\.venv\Scripts\python.exe`（依赖
numpy / scipy / rawpy / tifffile / Pillow）。另外需要：

1. **风格包 JSON**：默认读 `tmp/new_training/wb/coef8_wb_<style>.json`，它提供冻结的
   `matrix_q10 / gamma96` 基座。缺失时先生成（只需一次）：

   ```powershell
   ..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_coef8_wb.py --style Standard --shared-grid --out tmp\new_training\wb
   ```

2. **Edit 4.1 arm64 slice**：本地工作区通过 `new_training_v11/vendor` junction 复用
   `new_training/vendor/edit-4.1/slice_arm64.bin`（该二进制不随公开快照发布），不需要手工配置。

3. **目标文件**放在工作区（`e:\coding\sony`）内，推荐 `tools\cubes\<来源>\` 或
   `tools\a7c2-dcp-profiles\<来源>\`，便于 `look_layout.py` 引用与复现。

## 2. 准备 ARW 与目标

### 2.1 ARW 场景组

- 划分单位是**场景组**（默认一个 ARW 一组），整组落到 train / dev / test，像素不跨组；
  至少 `--min-groups 3` 个可训练组，否则直接报错。
- 同一场景的多档曝光可用 `--scene-map` 指定同一 label，避免同场景泄漏到不同 split。
- 经验配置（也是 new_v1 的复现集，见 `fit_18.py` 的 `DEFAULT_ARWS`）：
  6 帧 baseline（iso100/200/6400 的正常光与低光）+ 3 帧实拍，覆盖高光、高饱和、
  肤色、暗部中性。画面全是大面积中灰时，高饱和区域的拟合没有约束。
- `--protect` 指定**只看不训**的验收帧：不进拟合、不进任何 split，单独重放报告。
- 白平衡一致性：帧的 `0x7805/0x7806` 与基准不同时 `gamma_ok=False`，结果不可直接比较。

### 2.2 目标输入空间（决定 `--cube-input`）

| 目标 | 参数 | 说明 |
|---|---|---|
| 富士 recipes、常见摄影 LUT（sRGB 显示编码） | `--cube-input display` | 默认；输入按显示 sRGB 解释 |
| 线性 sRGB LUT | `--cube-input linear` | 线性域应用、输出再编码 |
| 直接吃相机 raw 的 LUT | `--cube-input camera` | 白平衡后 camera-linear，不做 sRGB 假设 |
| DXO / Sony A7M5 Look（ProPhoto，γ1.8） | `--cube-input prophoto` | 18 槽 1–8 用此口径 |
| DCP（camera → XYZ → ProPhoto，含 look 表） | `--dcp` | 走 Edit 渲染基座，见下 |

判断不准时看 `.cube` 头部注释或生成工具；仍不确定，用一张色卡图分别按 `display` 与
`prophoto` 训练，比较 `test post ΔE00` 与中性块偏差，选明显更低者。

DCP 参数：
- `--dcp-kelvin 5200`：双光源 DCP 的两组表按该色温混合（默认 5200）。
- `--dcp-tone color-only`（默认）：只取 HueSatMap / LookTable，因为 Edit 基座已带曲线；
  `full` 会再叠一次 ProfileToneCurve，仅当目标 DCP 自带独立影调且 Edit 基座关闭了曲线时使用。
- DCP 目标依赖 Edit 渲染，`--synthetic` 会被强制为 0（平铺色块没有可定义的 target）。

### 2.3 曝光域（最容易错的地方）

`--white-point` 是 cube 目标输入前的曝光锚点：

- 设备域口径（new_v1 / new_v2 起）：`--white-point 0.250015`
- v8 旧包是训练域口径 `0.513957`，两者差 **2.055705×**
- 不传 = 旧口径（无锚点）

**跨包比较前必须确认域一致**，否则整套结果会整体偏亮或偏暗（`docs/30-色彩与训练/14` §6.11）。
DCP / Edit 渲染路径不受该参数影响。

### 2.4 布局选择与当前基线（v17 / `newsrc-v17`）

槽位表在 `look_layout.py`；1–8 固定 Sony A7M5 Look（ProPhoto cube），9–18 随 `--layout` 切换：

- `snap-v12`：v12–v14，富士 9–16 用 Snapseed sRGB cube（11/14 用 MTriton DCP），17/18 用 GR4 cube。
- `src18-fuji`：v15/v16，富士 9–16 用 `tools/looks-src-18` 的 abpy display cube，9–16 逐槽白点锚点。
- `newsrc-v17`：**v17 当前基线**，富士 8 槽换新筛选源；1–8、17/18 与 v14 同源。

v17 逐槽目标与参数已落盘在 `new_training_v11/variants/v17.json`，完整复现直接用
`B_fit/run_v17.py`（见 5.2）：

| 槽 | 滤镜 | v17 目标源 | 参数 |
|---|---|---|---|
| 1–8 | Sony ST/PT/NT/FL/FL2/FL3/IN/SH | A7M5 Look cube（`--cube-input prophoto`） | 线性基座、white 0.250015、sat 1.0、ev 0 |
| 9 | ClassicChrome | lichtzeichner A7C Adobe Standard classic_chrome DCP | `--dcp-base edit --dcp-tone color-only`、sat 0.70 |
| 10 | ClassicNeg | Seim Effects Classic Neg cube 1.1 | `--cube-base edit`（display 输入）、white 0.250015、sat 1.0 |
| 11 | NostalgicNeg | MTriton A7C NostalgicNeg DCP | edit + color-only、sat 0.78 |
| 12 | Astia | lichtzeichner A7C astia DCP | edit + color-only、sat 0.65 |
| 13 | Velvia | lichtzeichner A7C velvia DCP | edit + color-only、sat 0.65 |
| 14 | ProNegHi | MTriton A7C ProNegHi DCP | edit + color-only、sat 0.78 |
| 15 | ProNegStd | Stuart Sowerby X-Trans III pro_neg_std cube | `--cube-base edit`、white 0.250015、ev −0.25 |
| 16 | Provia | lichtzeichner A7C provia DCP | edit + color-only、sat 0.65 |
| 17–18 | GR Positive / Negative | GR4 sRGB cube | 线性基座、white 0.250015、sat 1.0 |

COMMON（全部槽）：`--grid-limits 63 --base-rounds 1 --polish-rounds 1 --coef-prior identity
--coef-shear 192 --coef-gain 40,200 --schema v2 --seed 0 --grid-model nonlinear --holdout auto
--base-matrix new_training_v11/calibration/a7c_base_matrix.json`。发布用的混合基线取槽 1–8 的
v14 条目 + 槽 9–18 的 v17 条目（逐条目拼接，见 `looks/README.md`）。

## 3. 单 look 训练（`B_fit/fit_target.py`）

```powershell
# cube 目标
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_target.py `
  --arw tmp\shots\DSC09375.ARW tmp\shots\DSC09317.ARW tmp\shots\DSC09287.ARW `
        baseline\iso100.arw baseline\iso200.arw baseline\iso6400.arw `
  --style Standard --cube tools\cubes\fuji-srgb\classic_chrome_sRGB.cube --cube-input display `
  --white-point 0.250015 --group fuji-cc --out tmp\new_training\fit_fuji_cc

# DCP 目标
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_target.py `
  --arw <同上> --style Standard `
  --dcp tools\a7c2-dcp-profiles\Ricoh-GRIII\<xxx>.dcp --dcp-tone color-only `
  --group ricoh-gr-pos --out tmp\new_training\fit_gr_pos
```

拟合顺序固定：`coef8`（连续最小二乘）→ 405 网格（IRLS + 平滑，dev 选 `--lams`）→
可选联合 ΔE00 polish → 整数搜索。常用开关：

| 开关 | 默认 | 用途 |
|---|---|---|
| `--samples` | 40000 | coef8 最小二乘采样像素数 |
| `--synthetic` | 0 | 追加合成 sRGB 覆盖样本（只进 train），弥补实拍色域不足 |
| `--synthetic-weight` | 1.0 | 合成样本相对真实像素的权重 |
| `--synthetic-chroma-weight` | 0 | 高饱和加权 `1 + k*(C*/50)²` |
| `--highlight-weight` / `--highlight-luma` | 1.0 / 0.8 | 高光像素加权 |
| `--fit-matrix` / `--fit-gamma` | 关 | 重训基座（`fit_18` 默认开），P1 诊断 |
| `--polish-rounds` | 1 | matrix+coef8+gamma 联合 ΔE00 精修轮数（需上两项） |
| `--no-int-search` | 开搜索 | 关闭 ±1 整数联合搜索 |
| `--train-frac/--dev-frac/--min-groups` | 0.6/0.2/3 | 场景组级划分 |
| `--protect` | — | 只评测、不拟合的留出帧 |
| `--scale` | 8 | CFA 8×8 块平均；全分辨率更慢，一般不需要 |

### 输出与读法

`--out` 下生成：

- `targetfit_<style>_<label>.json`：完整 manifest，主要字段
  - `data.pixels`：train/dev/test 像素数与组数
  - `metrics.{all,train,dev,test}.{pre,post}`：`de00_mean/p95/p99/max`、`de76_*`、
    `rmse`、`mae8`、`de*_hist`、`neutral_dark`、`skin`、`hue_track`、`neutral_lab`
  - `metrics.*.qualify`：与 pre 逐项对比（容差 1e-4）
  - `replay.passed/equal/max_de00_delta/entry_bytes/crc32`：机内条目重放结果
  - `fit.grid_range / best_lam / chosen / integer_search`、`export`
  - `provenance`：git 状态、每个 ARW / 目标 / 风格包的 sha256
- `pack_<style>_<label>.zvelook.bin`：单条目 2156 B，可直接用于测试槽或后续拼接

### 最低判定标准

1. `replay.passed == true` 且 `equal == true`、`max_de00_delta < 1e-9`（四参数块解码一致、
   指标复算一致）；
2. `train/dev/test` 的 `qualify.passed` 全为 true（ΔE00 均值、P95、max、RMSE 均不比 pre 差
   超过 1e-4）；
3. `test.post.de00_mean` 相比 `pre` 明显下降，且 `test` 与 `train` 不出现数量级差距
   （差距大通常说明场景组分布不均或组数太少）；
4. 视觉验收通过（见第 5 节）。

## 4. 视觉验收

- **18 槽整包**：`B_fit/render_18_sheets.py` 按 `look_layout.LAYOUT` 逐槽输出
  `CAMERA JPG | SOURCE | TARGET | RENDERED` 四列对照：

  ```powershell
  ..\.venv\Scripts\python.exe -B new_training_v11\B_fit\render_18_sheets.py `
    --out tmp\retrain18_vX\out --vis tmp\retrain18_vX\compare `
    --frame tmp\shots\DSC09375.ARW --grid-model linear
  ```

  `--only <look_id,...>` 只渲染指定槽，`--cs8` 追加真实 8 参数 ChromaSuppress 列，
  `--baseline <旧out目录>` 额外生成 FL2 新旧对照。

- **单个新目标**：该脚本以 `look_layout.LAYOUT` 为索引，需先把新 look 加进表里（见 5.1），
  或临时加一条；否则 `--only` 找不到它。
- 重点看：高光是否剪切/发灰、暗部中性是否偏色（`neutral_dark` 指标的视觉对应）、
  肤色、目标最标志性的色相（如 GR Negative 的蓝→紫问题）。
- 实拍验收：把候选条目装到测试槽后拍同一场景，和相机直出 JPG 并排看；该步骤涉及
  机内写入，属于 L4，需事先批准。

## 5. 并入 18 槽整包

### 5.1 登记槽位

编辑 [`look_layout.py`](look_layout.py) 的 `LAYOUT`（固定 18 条，顺序即可上机槽序）：

```python
(17, "ricoh-gr-pos", "GR_Positive", ("dcp", RICOH_DCP / "xxx.dcp")),
(11, "fuji-nn", "NostalgicNeg", ("cube", FUJI_CUBES / "nostalgic_neg_sRGB.cube")),
(5,  "sony-fl2", "FL2", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-FL2.cube")),
```

三种源类型：`cube`（display sRGB）、`cube_pp`（ProPhoto γ1.8）、`dcp`。`look_id` 是机内
条目名（≤31 字节），改名会改变槽位匹配。

### 5.2 批量训练与打包（`B_fit/fit_18.py`）

```powershell
# 当前基线 v17（参数见 variants\v17.json；先 --dry-run 可只看每槽命令）
python -B new_training_v11\B_fit\run_v17.py --dry-run
python -B new_training_v11\B_fit\run_v17.py
python -B new_training_v11\B_fit\run_v17.py --only 9 10   # 单槽补训
python -B new_training_v11\B_fit\run_v17.py --pack-only   # 仅汇总打包

# 旧版本预设（v4–v16，见 B_fit/run_18.py 的 VARIANTS）
python -B new_training_v11\B_fit\run_18.py --variant v14 --schema v2

# 手写 fit_18：全 18 槽；不足 18 条会打印 "pack skipped"
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_18.py --out tmp\retrain18_vX\out `
  --synthetic 12000 --synthetic-weight 5.0 --polish-rounds 1 --polish-samples 6000 `
  --milp-samples 2048 --base-rounds 2 --white-point 0.250015 `
  --highlight-weight 1.0 --highlight-luma 0.8 `
  --bundle-name a7c_retrained18_vX.bin

# 单槽 pilot，之后 --resume 补齐
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_18.py --slots 17,18 --out tmp\retrain18_vX\out
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\fit_18.py --resume --out tmp\retrain18_vX\out `
  --bundle-name a7c_retrained18_vX.bin
```

- 每槽输出 `targetfit_*.json`、`<look_id>.json`（recipe）、`<look_id>.fit.json`（摘要）；
  凑满 18 条后写 `out\looks\<bundle-name>` 与 `summary.json`。
- `--old-bundle`（默认 `tmp/a7c_looks.installed.bak`）用于读已装 revision，新包 revision +1。
- 只改个别槽时：重新拟合该槽后，用 `B_fit/ops/splice_grfix.py` 式拼接（前 16 条逐字节不变），
  或全量 `--resume`。

### 5.3 包级校验

```powershell
# 对 v8 派生包：CRC + 1..16 槽矩阵缩放 2.055705、其余三段逐项一致；重训槽自动 SKIP
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\ops\verify_new_v2.py
```

拼接产物另可跑 `B_fit/ops/gr_metrics.py`：同一 TARGET 下对比各版本条目的 ΔE、L*、矩阵首项。

## 6. 评价体系

### 6.1 指标层级

1. **像素级**（`pipeline/metrics.py::evaluate`）：以 **ΔE00** 为主，ΔE76 保留用于历史
   对比；同时给 `rmse`、`mae8`、P95/P99/max 与误差直方图。另有三项“头指标”，
   对应常见对照表的口径：
   - `lab_shift.dL / dC`：全局带符号明度、色度偏移（看整体偏亮偏暗、偏浓偏淡）；
   - `sat_ratio.ratio`：彩色区色度比 pred/target（1.0 一致，0.54× 表示偏淡一半）；
   - `hue_track.max_abs_deg / p95_abs_deg`：Lab 色相偏移（max 对离群像素敏感，
     判断整体偏移优先看 mask 后的 P95）。
2. **split 级**：`all / train / dev / test` 各自 `pre`（仅 stage1–2）与 `post`（+405 网格）；
   `pre → post` 的下降说明网格贡献了多少。`test` 只报告、从不参与拟合或选参。
3. **子集**：
   - `neutral_dark`：近中性暗部（RGB 极差 ≤3、Y ≤60），偏色最敏感处；
   - `skin`：BT.601 肤色框内的方向性检查；
   - `hue_track`：目标为彩色（C* > 10）像素上的 Lab 色相偏移 mean / P95（度）；
   - `neutral_lab`：近中性目标的 dL / da / db / dC。
4. **qualify**（`metrics.qualify`）：固定容差验收，`de00_mean / de00_p95 / de00_max /
   rmse` 任一项比同 split 的 `pre` 退化超过 `1e-4` 即 FAIL；容差不跨轮累积。
5. **protect 留出帧**：不进拟合、不进 split，按运行时链路（`render_wb.score_frame`）
   单独报告 pre/ΔE00/P95。
6. **replay**（`pipeline/replay.py`）：把配方按机内格式打包成 2156 B 条目，用独立解码器
   读回后重算 train/dev/test；要求四个参数块与拟合值全等、复算 ΔE00 与报告差 <1e-9、
   qualify 仍通过，否则 `replay FAIL`。
7. **视觉与实拍**：第 4 节的四列图；最终以实拍 JPG 对照为准。

### 6.2 结果解读

| 现象 | 优先检查 |
|---|---|
| 整体偏暗/偏亮 | `--white-point` 域是否与目标包一致（0.250015 vs 0.513957） |
| 高饱和色差大 | `--synthetic` 样本量、`--synthetic-chroma-weight`；看 `hue_track` |
| 暗部中性偏色 | `neutral_dark.de00_mean`、`neutral_lab.da/db` |
| 肤色不自然 | `skin.de00_mean`、实拍对照 |
| dev 好、test 差很多 | 场景组太少/分布不均；加 `--protect` 帧做留出验证 |
| 重训版追不上 v8 | 新管线网格没有 `refine_grid_de00` 的 ΔE00 直接精修（见 `TODO.md`） |
| DCP 反差过强 | `--dcp-tone color-only` 与 `full` 对比试一次 |

### 6.3 配套脚本索引

| 脚本 | 作用 |
|---|---|
| `B_fit/fit_target.py` | 单 look 拟合 + 指标 + replay + 单条目导出 |
| `B_fit/fit_18.py` | 18 槽批量驱动、recipe 生成、整包 CRC 打包、`summary.json` |
| `B_fit/render_18_sheets.py` | 逐槽四列对照图与 FL2 新旧对照 |
| `B_fit/ops/verify_new_v2.py` | 包结构、CRC、槽级一致性校验 |
| `B_fit/ops/splice_grfix.py` | 局部重训槽拼回整包（前 16 条不变） |
| `B_fit/ops/gr_metrics.py` | 指定槽的多版本 ΔE / L* / 矩阵对照 |
| `B_fit/ops/slot_report.py` | 逐槽版本对照表：ΔE00 / dL / 饱和度比 / 最大色相偏 |
| `pipeline/metrics.py` / `pipeline/replay.py` | 指标与机内重放的唯一实现 |

### 6.4 逐槽版本对照表

对外汇报或对比新旧包时用 `B_fit/ops/slot_report.py`，输出与常见第三方对照表同构的四项
头指标，参考可以是本机目标渲染，也可以是实拍 JPG（“对比真机”口径）：

```powershell
# 参考 = 目标渲染（cube / DCP 在本机基座上的输出）
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\ops\slot_report.py `
  --bundle looks\a7c_retrained18_new_v2.bin looks\a7c_retrained18_v8_daylow.bin `
  --label new_v2 v8 --slots 1,9,12,13,16 --out tmp\slot_report

# 参考 = 实拍 JPG：文件名按 <look_id>.JPG / <slot>.JPG / <name>.JPG 匹配
..\.venv\Scripts\python.exe -B new_training_v11\B_fit\ops\slot_report.py `
  --bundle looks\a7c_retrained18_new_v2.bin --jpg-dir tmp\ref_jpg --out tmp\slot_report
```

输出 `slot_report.md`（表格）与 `slot_report.json`（原始数值）：

| 槽位/风格 | 参考 | new_v2 | v8 |
|---|---|---|---|
| 05 FL2 | target | ΔE00 0.62 · dL -0.02 · 饱 1.01× · 色相 46.3° | … |

读法：ΔE00 看总体；dL 看曝光（±2 内通常可接受，±10 说明域或基座不对）；饱和比看
色彩浓度（<0.8 偏淡、>1.2 过浓）；色相看最坏像素（离群点多时结合 `p95_abs_deg`）。
四项都应与参考同域，否则数值不可横向比较（见 2.3）。

## 7. 上机

当前部署走 SD：`B:/7CM/LUTSEL/a7c_looks.bin`（默认单包）或 `B:/7CM/LUTS/*.bin` 经「LUT管理」导入，
不再把包写进 `/setting/zvc/`。热导入/替换运行文件前仍需备份并核对 SHA-256/MD5；涉及 L4 flash 写入时
必须写明回退路径并取得明确批准。本文档只描述训练与验收，不包含写入步骤。
