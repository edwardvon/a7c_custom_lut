# A7C 离线拟合管线（training）

> 2026-12-04 整理，对应 v5/v6/v7 实际使用的代码。构建产物与一次性实验脚本留在 `tmp/`，
> 不进发布分支；本目录只保留可复现的四段拟合链。

## 目录

| 文件 | 作用 |
|---|---|
| `fit_look_a7c.py` | 单款拟合入口：合成样本、自由 3×3/gamma、逐级联合拟合、写出 `.zvelook` |
| `pipeline_model_a7c.py` | 四段前向模型（seed 矩阵 → 96 点 gamma → 8 系数色度 → 5×9×9 网格）、STOCK_GAMMA、色度压扩 |
| `retrain_18.py` | 18 款整批重训 + 打包；支持 `--calibration / --cube-space / --base-dcp / --slot-dcp / --fast / --polish / --pack` |
| `dcp_reader.py` | 便携 DCP 渲染：HueSatMap（单/双光源）、LookTable、ProfileToneCurve、BaselineExposureOffset |
| `a7c_grid_forward.py` | 405 节点网格表与查表实现 |
| `evaluate_fit.py` | 配方对目标的离线 ΔE00 评估 |
| `check_neutral.py` | 打印配方中性曲线，可对照 cube 目标 |
| `validate_bundle.py` | ZVLOOK01 包结构 / 条目 CRC / 18 槽校验（离线） |
| `test_grid_forward.py` | 网格前向单元测试 |
| `data/grid_tables.json` | 网格节点表 |
| `data/reference_calibration_a7c.json` | 旧标定（ZV-E10 seed）。**仍是默认值，直接跑会训练出 v7 那代错误白点**，只留作对照 |
| `data/seed_solved.json` | 用 A7C ARW 重解的 seed，白点 0.504414；**现行训练必须显式传入** |

## 四段前向模型

1. `st_seed_matrix_q10`：3×3 前段变换，q10 定点（÷1024）。
2. `gamma_axis_exponents`：96 点单调 gamma 轴（默认 `2,2,3,4,4,4,4,3,3`）。
3. `st_seed_coef`：8 系数色度混合（当前为 BT.601 恒等）。
4. 5×9×9 网格（405 节点）。默认 `grid_model=nonlinear`，即先按上游 Issue #4 做
   色度压扩（`compress_ycc`，a≈0.26、k≈2.73），再查表；`linear` 为旧行为。

拟合第一阶段是**自由 3×3 矩阵**（边界 -1.35..2.35），seed 只做初值，因此 seed 的
色度误差会被吸收成 `M_look ≈ M_target @ M_true⁻¹ @ M_seed`。这决定了：
**训练 ΔE 无法判断 seed 对错，只能靠同帧 ARW + ST JPG 验证。**

## 白点：管线里唯一不能弄错的常数

四段模型的白点不是 1.0，而是由 seed 派生：

```python
white = invert_st_to_base_linear([[1, 1, 1]], st_seed_matrix_q10, axis)[0, 0]
# 等价于 0.250015 * (inv(M_seed) @ 1)[0]
```

因为 STOCK_GAMMA 在归一化线性轴 0.250015 处就饱和到 1023，所以 seed 行和是否等于
1024 直接决定白点：

| seed | 行和 | `inv(M)@1` | white |
|---|---|---|---|
| ZV-默认 `[1241,-205,-12, 62,1116,-154, 30,-251,1245]` | 1024 / 1024 / 1024 | 1 / 1 / 1 | 0.250015 |
| A7C 重解 `[855,-326,-26, -136,784,-135, -51,-270,849]` | 503 / 513 / 528 | 2.0175 / 1.9938 / 1.9614 | **0.504414** |

A7C seed 的行和只有 1024 的 0.49–0.52，因为 `exposure_gain = 0.5039538` 已经折进矩阵；
三通道 white 为 `0.50441 / 0.49849 / 0.49038`（含约 5% 的冷偏）。

- `base_white()` 与 `target_from()` 里 `lin = clip(base_linear / white, 0, 1)` 都依赖它。
- 机内前向喂的是 `base = raw_wb × 0.504414`，所以 white 必须等于 0.504414。
  取 0.250015 时机内输入是训练域的 2.017 倍（约 +1 档）：偏亮、发灰、高光吹爆。
  v7 用 ZV seed 训练，离线 ΔE 仍只有 0.892，真实 ARW 实测却到 17.9 / 19.2。
- **把 A7C seed 按行缩放到 1024** 得
  `[1741,-664,-53, -271,1564,-269, -99,-524,1647]`（第二行取 1564 才能保持行和），
  white 回到 0.250015 且三通道相等。这等于把曝光增益从矩阵里拿掉；现有管线没有独立的
  `exposure_gain` 通道，单独这样用就是 v7。要等价必须另配 0.50395 的外部增益（ZV 参数化），
  没有实际收益。
- 结论：**white 必须 0.504414；seed 可以换，但换不出更好的成片**。在现有代码里
  「不改中性点」= 「不改 seed」。

## 目标域约定

- `cube_pp`（Sony 8 款，ProPhoto RGB / gamma 1.8）：
  `v = ((base_linear / white) @ SRGB_TO_PROPHOTO.T) ** (1/1.8)`，输出再 `**1.8` 转回。
- `cube`（富士 8 款，sRGB 风格 3D LUT）：`--cube-space srgb|display-p3|linear`。
  `display-p3` 走恒定亮度色域压缩；`linear` 直接喂场景线性再编码。
- `dcp`（理光 2 款）：线性 ProPhoto、5200 K 渲染，计入 BaselineExposureOffset。
  跨机型 look 加 `--base-dcp <A7C Camera Standard.dcp>`，两边共用同一场景线性，
  拟合只学相对变换；单槽可用 `--slot-dcp SLOT=PATH` 覆盖。

v3→v4 的教训：富士/理光两组曾把 **ST 码值**当成 cube/DCP 输入，导致整体偏暗、影调异常；
v4 修正后仅这两组变化，Sony 8 款逐字节不变。

## 版本对照

| 版本 | white | 离线 ΔE00 均值 | 包 MD5（38832 B） | 状态 |
|---|---|---|---|---|
| v1 | 0.250015（ZV） | 1.603 | `4D9B3AA4…` | ZV seed + 目标域错误，归档 |
| v2 | 0.250015（ZV） | 1.266 | `4A3284F1…` | 修正 cube_pp 白点，归档 |
| v3 | 0.504414 | 1.006 | `B29A49DC…` | A7C seed，当前 `looks/default-18.bin` |
| v4 | 0.504414 | 0.569 | `155A72DC…` | 修正富士/理光目标域 |
| **v5** | 0.504414 | **0.484** | `9F091A03…` | 非线性色度压缩；最佳离线包，**未装机** |
| v6 | 0.504414 | 0.536 | `F87D22B9…` | v5 + ClassicNeg 换 MTriton DCP 目标（实验） |
| v7 | 0.250015（ZV） | 0.892 | `C8990D37…` | white=0.25 负对照，机内实测失败 |

v5 分组：Sony 0.50–0.88，富士 0.30–0.51，理光 0.40 / 0.41。v6 只动 `fuji-nc`，
离线变差（0.51→1.44）但目标源不同，未定论。v7 的离线数字不低，正好证明训练 ΔE 判不了白点。

## 命令

基础 Python 缺 scipy，用工作区 venv：

```powershell
# 全量 18 款（必须显式指定重解 seed）
..\.venv\Scripts\python.exe -B training\retrain_18.py `
    --calibration training\data\seed_solved.json `
    --out tmp\retrain18_v5\out

# 单槽 / 冒烟
..\.venv\Scripts\python.exe -B training\retrain_18.py --slots 10 --fast `
    --calibration training\data\seed_solved.json --out tmp\smoke

# 打包（--out 与训练时一致）
..\.venv\Scripts\python.exe -B training\retrain_18.py --pack `
    --out tmp\retrain18_v5\out --pack-name a7c_retrained18_v5.bin

# 校验
..\.venv\Scripts\python.exe -B training\validate_bundle.py `
    tmp\retrain18_v5\out\looks\a7c_retrained18_v5.bin --recipes tmp\retrain18_v5\out

# 网格单测
..\.venv\Scripts\python.exe -B training\test_grid_forward.py
```

输出含每款 `<id>.json` / `<id>.zvelook` / `<id>.fit.json`（`fit.json` 记录 `base_white`，
可直接用来核对这批是 0.504414 还是 0.250015），以及 `looks/<pack-name>`。

## 产物识别

- 包级 CRC32 恒为 `5c6715ff`（catalog 算法对所有代都一样），**不能用来区代**。
- 一律用 `MD5 + 38832 B` 识别；槽位/条目 CRC 用 `validate_bundle.py` 离线校验。
- `--old-bundle` 只用来读已装包的 look id / 名称 / revision，不参与拟合。

## 状态与纪律

- v5 尚未装机；替换 `/setting/zvc/a7c_looks.bin` 属于 L4，需先备份 + sha256 + 回退方案并获批。
- 台架照片停在 ISO 2500 / 1/50 / f/8（DSC09317 那组）。
- 细节推导见 `docs/09-训练经验-cube域与白点.md`、`docs/11-seed重解与全量重训.md`（仅 `dev`）。
- `data/` 与整条管线只在 `dev`；`public` 不得包含 `training/`、`docs/`、`tmp/`。
