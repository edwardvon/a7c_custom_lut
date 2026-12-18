# new_training 待办清单

更新：2026-12-07。证据分级沿用 `docs/30-色彩与训练/14`：A 实测、B 推断、C 未验证。
结构说明见 [`ARCHITECTURE.md`](ARCHITECTURE.md)，使用方式见 [`README.md`](README.md)。

## P0 决策与实机

- [x] **new_v2 GR 两槽重训**（2026-12-07）。原条目的目标是 DCP 直喂线性 ProPhoto，
      与新 TARGET（Edit → DCP）语义不同；重训后 DSC09375 dE00 GR_Positive 8.06→0.90、
      GR_Negative 4.85→0.93，已拼回包（前 16 条字节不变，GR revision 7）。
      GR_Positive replay qualify 仍 FAIL，属资格判定，可接受。
- [ ] **new_v2 是否升为默认包**。实机 FL2/FL3 已验收：曝光正确（JPG 亮度 0.608/0.611
      vs 目标 0.599/0.603），离线渲染 vs 目标整体 ΔE76 0.87/0.90（A）。
      升默认只是改 `prebuilt/a7c_looks.bin`，不涉及相机；上机写包属 L4，需备份 +
      sha256 + 用户批准。
- [ ] **补场景实机验证**：当前只有 `DSC09770`（FL2）/ `DSC09771`（FL3）两帧，且偏日光静物。
      需补低光、高饱和、人像、混合光源，重点看高 C* 表现与中性 tint。

## P1 拟合能力（当前主要精度短板）

- [ ] **移植 `refine_grid_de00` 到新管线**。旧管线 `training/retrain_18.py` /
      `training/fit_look_a7c.py` 在 IRLS 后用 L-BFGS-B 直接以 ΔE00 精修 405×3 网格；
      `new_training/pipeline/fit.py` 只有加权最小二乘 + 平滑 + 整数搜索（A/B）。
      这是重训版追不上 v8 的结构性原因，不是数据域问题。
- [ ] 精修落地后重训 18 槽，与 `new_v2` 做同帧对比；目标：高 C* ΔE76 至少追平 v8
      （DSC09317 高 C* 4.09，v8 同帧 4.08）。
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
- [ ] `new_training/tests` 增加：18 槽槽表与包序、`white_point` 域换算、条目 R+1
      round-trip 回归用例。
- [ ] `tmp/newv2_pilot*`、`tmp/p2_check` 中间产物归档或清理（`tmp/` 不发布）。
- [ ] 文档同步：每次出包更新 `looks/README.md` 版本表与 `docs/30-色彩与训练/14` 对应小节。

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
