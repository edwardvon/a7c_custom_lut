# tools/look：配方、标定与 look 包工具

本目录提供 `ZVLOOK01` look 包（v1/v2 容器）与 `.zvelook` 配方的离线打包、校验、v1→v2 升级、
A7C 标定和上游包转换工具。包格式与字段约束的权威规格见
[25-A7C-v2-look包数据规格](../../docs/30-色彩与训练/25-A7C-v2-look包数据规格.md)；
训练管线口径见 [frozen_base/README.md](../../frozen_base/README.md) 与
[37-目标输入链处理规范](../../docs/30-色彩与训练/37-目标DCP与cube输入类型使用说明-2026-12-22.md)；
旧 [26-训练管线与标定统一笔记](../../docs/30-色彩与训练/26-训练管线与标定统一笔记.md) 已退役（历史）；
现有包版本记录见 [looks/README.md](../../looks/README.md)。

## 脚本一览

| 脚本 | 作用 | 典型用法 |
|---|---|---|
| `look_schema.py` | 配方/容器的权威实现：`zve10-look/1`、`zve10-look/2` 字段与范围校验、`ZVLOOK01` v1/v2 打包/解包、条目与整包 CRC32、`coef24`/`REFERENCE_T` 约束、`bundle_digest()` | 被其它脚本与 `tools/check_look_bundle.py` 导入 |
| `pack_bundle.py` | 把 1..18 个 `.zvelook` 按命令行顺序打成 `ZVLOOK01` v1/v2 包；支持 `--upgrade-v1-bundle` 将旧 v1 包公式化升为 v2（Δ=0，参考态逐字节等价）；输出并打印 catalog digest | `python -B tools/look/pack_bundle.py -o looks\my_looks.bin looks\*.zvelook` |
| `calibrate_a7c.py` | 按 `a7c_calibration.json` 将 v1 包转换为 v2 容器：`coef24[:8] = 有效 coef - REFERENCE_T`，Δ1/Δ2 按标定写入（当前 A7C 标定为 0），并逐槽校验参考态等价 | `python tools/look/calibrate_a7c.py --v1 in_v1.bin --out out_v2.bin` |
| `upgrade_v1_to_v2.py` | 整包 v1→v2 升级；`--mode calibrated`（默认，同 `calibrate_a7c.py`）或 `--mode reference`（只扩容器、Δ 全 0），可输出 JSON 明细 | `python tools/look/upgrade_v1_to_v2.py --v1 looks\old_v1.bin --out looks\new_v2.bin` |
| `import_upstream_bundle.py` | 把上游 ZV-E10 v2 包转换成 A7C 可直接加载的包：对 `base`、Δ1、Δ2 三块补一次 `R_{+1}`；可选同时产出只保留参考态的 v1 版 | `python tools/look/import_upstream_bundle.py up.bin --out tmp\upstream_import` |
| `cube_import.py` | 将直出用 sRGB 3D `.cube` 导入为 A7C 的网格型 look 包：前三级沿用原厂 Standard，把 `.cube` 与输出的差交给 5×9×9 网格；仅作离线自洽误差，机内仍需 A/B 验收 | `python tools/look/cube_import.py pack -o out.bin my.cube[:显示名]` |
| `a7c_calibration.json` | A7C v2 标定向量（`reference_t` / `delta1` / `delta2`），按机型/固件实测，不可跨机型复用 | 被 `calibrate_a7c.py` / `upgrade_v1_to_v2.py` 读取 |

相关工具：`tools/check_look_bundle.py` 离线校验 v1/v2 包（头/长度/整包与条目 CRC/字段重打包/唯一 id/打印 digest），
加 `--manifest prebuilt/manifest.json` 可同时核对 prebuilt 字节数与 SHA-256；`tools/test_look_v2.py` 为 v2 格式离线测试。

## 数据流与约束

```text
.cube / .dcp / 配对 TIFF/PNG
        │  training/fit_look.py（训练管线）
        ▼
.zvelook（zve10-look/2；matrix + coef/gamma96/grid_1620，v2 额外 coef24）
        │  tools/look/pack_bundle.py（或 calibrate_a7c.py / upgrade_v1_to_v2.py）
        ▼
ZVLOOK01 .bin（v1 条目 2156 B / v2 条目 2204 B，整包尾部 CRC32）
        │  tools/check_look_bundle.py 校验
        ▼
SD B:/7CM/LUTS/*.bin 或 /setting/a7c/import/ → 相机「LUT管理」导入/切换
```

- **容器**：头 `magic "ZVLOOK01" + version(1/2) + count + entry_size(2156/2204)`，后接条目，末尾 4 B CRC32。
  相机多包限制：SD `B:/7CM/LUTS/*.bin` 最多 18 个唯一包名，每个包最多 18 款；包内 id/name 为 UTF-8。
- **识别码**：包尾 CRC32 是结构残差（v1/18 槽恒 `5c6715ff`，v2/18 槽恒 `bf02c312`），内容去重看
  `catalog digest = crc32(头 12 B + 各条目尾 CRC 字)`，PC 侧用 `look_schema.bundle_digest()` 核对。
- **v2 三组色度**：`coef24 = base[8] (模型域实际值 - REFERENCE_T) + Δ1[8] + Δ2[8]`；设备重建
  `effective = coef24[:8] + REFERENCE_T`，参考态与 v1 逐字节等价；当前 A7C 标定 Δ1/Δ2 为 0。
- **设备域旋转**：A7C 的 8 条 coef lane 与上游参数顺序差一次 `R_{+1}`；上游包必须经
  `import_upstream_bundle.py` 旋转后再用，不能直接拷入相机。
- **当前默认包**：`looks/a7c_retrained18_newsrc_v17_hybrid_v2-1215-601b20c6.bin`（`newsrc_v17_hybrid`，39696 B，MD5 `7ddbe3d5…`，digest `0x601b20c6`），已同步到 prebuilt SD 单包/回退路径。
- **部署**：默认单包/回退包放 SD `B:/7CM/LUTSEL/a7c_looks.bin`；日常用包放 `B:/7CM/LUTS/*.bin`
  在「LUT管理」页导入或直接放入；活动包由 `/setting/a7c/look.conf` 指向。完整使用说明见
  [47-LUT选择与LUT管理说明](../../docs/40-UI与菜单/47-LUT选择与LUT管理说明.md)。
- **验证纪律**：离线打包通过只代表格式/自洽误差；机内效果仍需实拍/A-B 验收，不以「无报错/未掉线」作为成功证据。

## 常用校验

```powershell
python tools\check_look_bundle.py looks\*.bin prebuilt\sd\7CM\LUTSEL\a7c_looks.bin
python tools\check_look_bundle.py --manifest prebuilt\manifest.json
python -m unittest discover -s tools -p "test_look*.py"
```
