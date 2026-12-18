# look 包

本目录只保留当前基线滤镜包（`ZVLOOK01`，18 槽）：v1 包每包 38832 B，v2（24 项色度）包 39696 B。
**识别一律用 MD5**：包尾 CRC32 只是结构残差（v1/18 槽恒为 `5c6715ff`，v2/18 槽恒为 `bf02c312`），
换内容也不会变。相机刷新去重使用 `catalog digest =
crc32(头 12 B + 每条 entry 的尾 CRC 字)`；PC 侧用 `look_schema.bundle_digest()` 或
`tools/look/pack_bundle.py` 的输出复核。

## 当前基线（v17 混合包）

| 项 | 值 |
|---|---|
| 文件 | `a7c_retrained18_newsrc_v17_hybrid_v2-1215-601b20c6.bin` |
| 角色 | 预置包：与 `prebuilt/sd/7CM/LUTSEL/a7c_looks.bin` 同文件 |
| 大小 | 39696 B（`ZVLOOK01` version 2、entry 2204 B、18 槽） |
| MD5 | `7ddbe3d5112a52c777767e9a8105d576` |
| sha256 | `7de3d7178869ec89e069208d78916e5cae4a24ffe5a5b2418db7f9e8df5c478a` |
| 包尾 CRC | `bf02c312`（结构残差，不随内容变化） |
| catalog digest | `0x601b20c6`（头字段 + 18 条 entry 尾 CRC 派生，模块用它做去重） |
| 组成 | 槽 1–8 取 v14（`snap_v14_v2`）条目，槽 9–18 取 v17（`newsrc_v17`）条目，逐条目字节拼接，无重新量化 |
| 状态 | **当前基线**；已写入 `prebuilt/sd/7CM/LUTSEL/a7c_looks.bin`（SD 单包/回退路径），尚未上机实拍验证 |

- v2 容器携带 `base / Δ1 / Δ2` 三组色度（共 24 项），由 `zvc_fl4` 按本帧原生色度选择；
  `LUTSEL.7CM` 灌入 v2 包后自动置 `mask=0x2f`（四路 + 三组），存在 `/setting/a7c/a7c.notri` 时只置 `0x0f`。
  标定常量见 `tools/look/a7c_calibration.json`，**不可跨机型复用**。

## 槽位与目标源

槽位沿用 18 款配方顺序（Sony 1–8 / 富士 9–16 / 理光 GR 17–18）：

- 槽 1–8（Sony 系）：沿用 v14 配方（`new_training_v11` 固定基座管线，`grid_model=nonlinear`）。
- 槽 9–16（富士系）：v17 换用新目标源重训——lichtzeichner Adobe DCP（9 CC sat0.70、12 Astia 0.65、
  13 Velvia 0.65、16 Provia 0.65）、Seim Effects Classic Neg cube（10 sat1.0）、MTriton DCP（11 NN sat0.78、
  14 PNH 0.78）、Stuart Sowerby ProNegStd cube（15 ev −0.25）。
- 槽 17–18（理光 GR Positive / Negative）：v17 条目，与 v14 同源目标。

之所以做混合而不是整包用 v17：17 帧 holdout 上富士 9–16 的暗部压死从 v14 的 3.9–4.9% 降到 0%
（仅 15 槽 2.7%），风格盲评均分 3.1→3.6；但 Sony 1–8 同目标重训略有回退
（如 04 FL 0.90→1.26、05 FL2 0.95→1.10、06 FL3 0.94→1.11），故 1–8 保留 v14，9–18 取 v17。

## 上机与回退

- 替换 `/setting/zvc/a7c_looks.bin` 属 L4 写入，写入前必须备份 + sha256 校验并获批；日常换包优先热导入
  （`tools/runtime.py import`，只写 `/tmp`，重启回到已安装包）。
- 换包后重启，boot 的 `feed_names()` 会按包内 name 更新面板槽名。
- 换包后（例如覆盖 `prebuilt/a7c_looks.bin`）用 `python -B tools/make_prebuilt.py --refresh` 重封
  `prebuilt/manifest.json`，不要手改 manifest。
