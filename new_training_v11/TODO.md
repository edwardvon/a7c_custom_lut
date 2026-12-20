# new_training_v11 待办清单

更新：2026-12-19。证据分级沿用 `docs/30-色彩与训练/14`：A 实测、B 推断、C 未验证。
结构说明见 [`ARCHITECTURE.md`](ARCHITECTURE.md)，使用方式见 [`README.md`](README.md)。

## P0 决策与实机

- [x] **new_v2 GR 两槽重训**（2026-12-07）。原条目的目标是 DCP 直喂线性 ProPhoto，
      与新 TARGET（Edit → DCP）语义不同；重训后 DSC09375 dE00 GR_Positive 8.06→0.90、
      GR_Negative 4.85→0.93，已拼回包（前 16 条字节不变，GR revision 7）。
      GR_Positive replay qualify 仍 FAIL，属资格判定，可接受。
- [x] **默认包决策已被后续版本取代**（2026-12-18）：当前默认包为 v17 混合基线
      `looks/a7c_retrained18_newsrc_v17_hybrid_v2-1215-601b20c6.bin`（槽 1–8 取 v14、
      槽 9–18 取 v17），同步 `prebuilt/sd/7CM/LUTSEL/a7c_looks.bin`；详见
      `looks/README.md` 与 `docs/30-色彩与训练/31` §8.6。
- [ ] **v17 混合基线实机验收**：离线 holdout/盲评已完成（docs/31 §8.6），待补机内实拍与
      逐槽对照；替换运行包前先备份并核对 SHA-256/MD5。
- [ ] **补场景实机验证**：当前验证帧仍偏日光静物，需补低光、高饱和、人像、混合光源，
      重点看高 C* 表现与中性 tint。

## P1 拟合能力（当前主要精度短板）

- [x] **`refine_grid_de00` 已移植**：`pipeline/grid_refine.py`（L-BFGS-B + ΔE00 解析梯度），
      由 `--refine-grid` 控制，默认 0 关闭；v11–v17 基线未启用。
- [ ] **对弱项槽 A/B `--refine-grid`**：v17 残留问题（Velvia 饱和保守、ProNegHi≈Provia、
      FL2/FL3 区分度、高光剪切区色相）先做单槽 A/B 再决定是否纳入下一版。
- [ ] **训练域/设备域统一**：新实验一律显式 `--white-point 0.250015`，并在
      `summary.json` / manifest 记录该值；不要再产出未标注域的包（v8 0.513957 的教训，
      见 `docs/30-色彩与训练/14` §6.11）。
- [ ] 合成高饱和加权路线已试且为负结果（A）：线性网格 + `--synthetic-chroma-weight`
      的高 C* ΔE76 8.81（new_v1 6.18），非线性格点 3.74（v8 1.41）。除非补上 ΔE00
      精修，否则不要重复该实验。

## P2 数据与验收

- [ ] 扩充场景组：当前 9 帧（baseline 6 + tmp/shots 3），5 train / 2 dev / 2 test；
      test 仅 2 组，只够发现大方向错误（B）。
- [ ] 补真实中间色温 / 钨丝灯帧，减少对 `ycc_params` 轴外推的依赖。
- [ ] `--protect` 集加入实拍 FL2/FL3 帧，形成“相机直出 → 离线渲染”回归口径。
- [ ] 机内 JPG 低饱和归因闭环：JPG 饱和度 15.1%/16.5% vs 目标 22.2%/24.2%、
      高 C* dC −9.4。现有证据指向相机 JPEG 色度抑制（`docs/30-色彩与训练/14` §6.10），需再确认
      是否与 JPEG 质量/压缩设置相关。

## P3 工程整理

- [ ] `fit_18.py` 默认 `--bundle-name` 仍是 `new1`，改为按版本/日期命名，避免手误覆盖。
- [x] `new_training_v11/tests` 已补：auto scene-map、row-band、DCP raw 约束、holdout、
      meta_gate 等（现 19 项通过）。
- [x] **v17 训练参数落盘**（2026-12-19）：`variants/v17.json`（COMMON + 18 槽逐项参数 +
      产物/混合基线哈希）与 `B_fit/run_v17.py`（`--dry-run/--only/--pack-only`）。
- [ ] `tmp/newv2_pilot*`、`tmp/p2_check` 中间产物归档或清理（`tmp/` 不发布）。
- [ ] 文档同步：每次出包更新 `looks/README.md` 版本表与 `docs/30-色彩与训练/14`/`31` 对应小节。

## 已完成（2026-12-14 ~ 2026-12-19）

- [x] v11 固定 camera-linear 基座 + 作者域目标；v12 Snapseed/MTriton 富士换源；
      v13 coef 控制带（shear ±192、gain [40,200]）；v14 显式 `grid_model=nonlinear`；
      v15/v16 `src18-fuji` 输入空间修正（v16 逐槽 ANCHORS 0.36–0.40）。
- [x] 目标自检、DCP 物理约束、`--base-matrix` 基座标定、`meta_gate`、`grid_refine`、
      `--holdout auto` 与端点指标/quality_gate（19 项单测通过）。
- [x] v17 富士 8 槽换新源（`newsrc-v17`）：17 帧 holdout 与风格盲评（3.1→3.6），
      暗部压死 3.9–4.9%→0%，全槽 `quality_gate=ok`；产物见 `tmp/grid_nz/final_v17_v2/`。
- [x] 混合基线冻结并发布为默认包：槽 1–8 取 v14、槽 9–18 取 v17，39696 B、MD5
      `7ddbe3d5…`、digest `0x601b20c6`（`docs/30-色彩与训练/31` §8.6）。

## 已完成（2026-12-07）

- [x] `new_v1`：本管线全量 18 槽重训（线性网格），`looks/a7c_retrained18_new_v1.bin`，
      `verify_new_v1.py` 18/18 通过。
- [x] `new_v2`：v8 配方 stage1 矩阵 ×2.055705 的设备域换算，颜色与 v8 等价
      （4 帧最大像素差 ≤0.007），`verify_new_v2.py` 18/18 通过；实机 FL2/FL3 曝光正确。
- [x] `fit_target` 新增 `--synthetic-chroma-weight/--synthetic-chroma-ref` 与
      `--white-point`；`fit_18` 支持 `--slots/--resume/--pack`。
- [x] 内置 Edit 4.1.00.03062 arm64 slice（`vendor/edit-4.1/`），不再依赖手工
      `SONY_EDIT_BINARY`。
- [x] coef8 设备域 R+1 口径统一到 `look_schema` 写入端 + `replay._rot_coef` 解码端，
      离线训练/评估一律模型域。
