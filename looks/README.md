# look 包说明

本目录公开两个 18 槽滤镜包（`ZVLOOK01`）：v1 容器 38832 B、v2 容器 39696 B，两者槽名与色彩数据同源。
其余历史版本（v1–v8、new_v1/new_v2、newV3.2 初版及早期 v2 包）均已弃用，不再随仓库发布。

**识别一律用 MD5**：包尾 CRC32 只是结构残差（v1 / 18 槽恒为 `5c6715ff`，v2 / 18 槽恒为 `bf02c312`），
换内容也不会变。相机刷新去重从 2026-12-09 起改用 `catalog digest =
crc32(头 12 B + 每条 entry 的尾 CRC 字)`；PC 侧用 `tools/look/look_schema.bundle_digest()` 复核。

## 当前正式版本

| 项 | 值 |
|---|---|
| 文件 | `a7c_retrained18_newV3.2-gr4-v2-1209-18b3efbf.bin` |
| 大小 | 39696 B |
| MD5 | `f650412366f9ecdd7d9b4ead2622df74` |
| 版本 | v2 容器（24 项动态色度） |
| 状态 | **当前正式版本（newV3.2 v2）**，与 `prebuilt/a7c_looks.bin` 逐字节一致，随一键安装写入机内 |

## 两个公开包

| 版本 | 文件 | 大小 | MD5 | 容器 |
|---|---|---|---|---|
| v1 | `a7c_retrained18_newV3.2-gr4-1209-6f363b71.bin` | 38832 B | `364d06016e1845bf56a83a254186f237` | v1，8 项固定色度 |
| v2 | `a7c_retrained18_newV3.2-gr4-v2-1209-18b3efbf.bin` | 39696 B | `f650412366f9ecdd7d9b4ead2622df74` | v2，24 项动态色度 |

两包槽名一致：1–8 Sony（ST/PT/NT/FL/FL2/FL3/IN/SH）、9–16 富士、17–18 Ricoh GR_Positive/Negative。
v2 的 gamma、grid 与 v1 逐字节相同（v2 仅把 entry 内 8 项 coef 清零、改在 entry 尾部携带 24 项 coef24），
参考态下两者渲染等价；v2 额外带 `base / Δ1 白炽灯 / Δ2 阴影` 三组色度，由 `zvc_fl4` 按本帧原生色度自动选组。
`zvc_boot` 灌入 v2 包后自动置 `mask=0x2f`（四路 + 三组），存在 `/setting/zvc/a7c.notri` 时只置 `0x0f`（退回固定组）。

## 生成与标定

- v1 包由训练管线产出；v2 包在 v1 上叠加本机标定生成：
  `python tools/look/calibrate_a7c.py --v1 looks/a7c_retrained18_newV3.2-gr4-1209-6f363b71.bin --out <v2 包>`
- 标定常量见 `tools/look/a7c_calibration.json`，参考向量与 Δ1/Δ2 是 A7C 本机实测值，**不可跨机型或固件复用**。
- 训练管线现状见主 [README](../README.md#关于训练)。

## 上机与回退

- 换包属 L4 写入：替换 `/setting/zvc/a7c_looks.bin` 前必须备份 + sha256 校验并获批准。
- 日常改包优先用热导入（只写 `/tmp`，重启即回退）：

```bash
python tools/runtime.py import looks/a7c_retrained18_newV3.2-gr4-v2-1209-18b3efbf.bin --transport wifi --ip <相机IP>
```

- 回退：用 v1 包 `a7c_retrained18_newV3.2-gr4-1209-6f363b71.bin` 覆盖即可退回 8 项固定色度版本（GR 两槽与 v2 同源）。
- 换包后重启，boot 的 `feed_names()` 会按包内 name 更新面板槽名。
