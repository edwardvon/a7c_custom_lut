# A7C 离线拟合管线（training）

- 范围：只保留 A7C 现役四段拟合链；ZV-E10 移植期的响应标定 / 原生网格路线已移除。
- 模块：`fit_look_a7c.py`（拟合入口）、`pipeline_model_a7c.py`（四段前向模型）、
  `a7c_grid_forward.py`（405 节点网格表）、`cube_parser.py`、`evaluate_fit.py`、
  `dcp_reader.py`（DCP look 渲染，取自蓝本）。
- 工具脚本：`retrain_18.py`（18 款整批重训 + 打包，`--slots/--fast/--out/--calibration/--pack/--pack-name`）、
  `check_neutral.py`（中性曲线与新/旧 cube 目标对比）、`validate_bundle.py`（包结构与条目 CRC 校验）。
- 数据：
  - `data/grid_tables.json`：网格节点表。
  - `data/reference_calibration_a7c.json`：旧标定（ZV-E10 seed）。**训练输入仍默认用它，会整体偏色**，只留作对照。
  - `data/seed_solved.json`：用真实 ARW（rawpy 相机白平衡做物理锚点）重解的 A7C seed，
    白点 0.504414；现行训练输入，须用 `--calibration` 显式指定。

## 训练结论（2026-12-03）

- 修正 DXO cube 输入约定（`base_linear` 按白点归一化，详见
  [docs/09-训练经验-cube域与白点.md](../docs/09-训练经验-cube域与白点.md)）：
  未修正时目标白点只到 0.906，成片整体偏亮。
- 重解 A7C seed（ZV seed 作废）后全量重训 v3：Sony 8 款离线 ΔE00 0.57–1.14，
  富士 1.10–1.94；真实 ARW 物理域 18 款均值 16.78 → 5.06。
  方法与对比见 [docs/11-seed重解与全量重训.md](../docs/11-seed重解与全量重训.md)。
- 产物：`looks/default-18.bin` = `looks/a7c_retrained18_v3.bin`
  （38832 B，MD5 `b29a49dc8023e6427b66d4ea3c3eb7a2`），当前唯一正确包；
  v1/v2 归档在 `looks/zve10_seed/`，偏色，仅作回退。v3 尚未上机。
- 构建源：`tmp/retrain18_v3/out/`（本地，不跟踪）。
- 现有数值中仍沿用蓝本的部分（5×9×9 网格、405 节点、置换表、1280/1620 字节布局）**不可当作 A7C 结论**。

## 测试（在本目录下运行）

```bash
python -B test_grid_forward.py
```

## 拟合

`fit_look_a7c.py --help` 查看参数（`--cube`、`--cube-space`、`--id`、`--name`、`-o` 等）；
目标 cube 统一放在工作区 `tools/cubes/`。

```bash
# 单款
python -B fit_look_a7c.py --cube ../../tools/cubes/fuji-srgb/classic_chrome_sRGB.cube \
    --id classic-chrome --name "Classic Chrome" -o output/classic_chrome.zvelook

# 18 款整批（Sony cube_pp / 富士 sRGB / 理光 DCP）
# 必须显式指定重解 seed，否则沿用 ZV-E10 seed 会整体偏色
python -B retrain_18.py --calibration data/seed_solved.json --fast
python -B retrain_18.py --pack
python -B validate_bundle.py output/retrain18/looks/a7c_retrained18.bin \
    --recipes output/retrain18
python -B check_neutral.py --recipe output/retrain18/zv1m2-st.json \
    --cube ../../tools/cubes/sony-creative-look/sony-A7M5-Look-ST.cube
```

- `--out` 可改输出目录（v3 构建源即 `--out ../tmp/retrain18_v3/out`）；
  `--pack-name` 改包文件名。
- 输出含每款的 `<id>.json` / `<id>.zvelook` / `<id>.fit.json`，以及 `looks/` 下的整包。
- `output/` 为默认输出目录，仅留在 `dev`，不进入公开分支。
