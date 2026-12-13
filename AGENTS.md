# AGENTS.md — 二次开发指南（面向 AI 代理）

本文件给出的信息**只覆盖本仓库**。人类阅读版见 [README.md](README.md)。

## 0. 一句话

把外部 LUT/富士风格配方注入 Sony A7C（ILCE-7C，固件 **2.02**）的机内成像链路：`ld.so.preload` → 预加载器 → freestanding 启动器 → 内核模块 + 菜单/面板载荷。所有设备地址、原始字节、ABI 都按该固件版本固定，换固件必须重新定位。

## 1. 硬约束（先读，违反会砖机或破坏仓库）

1. **固件锁定 2.02**。`src/` 中的站点地址、SO 偏移、hook 签名只对该版本成立。任何"顺手升级/适配"都必须从对应的 `av-cam.bin` / `viewUnified2.so` 重新推导并逐字节校验，不得手抄或估算。
2. **仓库不含固件**。构建输入（`av-cam.bin`、`viewUnified2.so`、`string_simplifiedchinese.uxc`）由开发者自备，放在项目根目录 `source/` 下（`.gitignore` 已忽略）。构建失败先确认这三个文件，而不是改代码绕过校验。
3. **设备写入分级**：只读侦察 < 临时文件（`/tmp`） < 运行期内存补丁 < flash 写入（L4）。L4 之前必须备份 + 校验 + 唯一性核对 + 可执行回退；不可逆操作需人工明确批准。
4. **重启用 `busybox reboot -f`**：普通 `busybox reboot` 会等待 `im.elf` 退出并导致卡死；`-f` 强制重启，不会等待进程退出。
5. **文件传输完成判定**：文件名出现 → 短间隔后同名仍在 → 文件结构/尾标校验（如 JPEG `FFD9`）→ 能解码。**不要**用文件大小或 mtime 判断完成。
6. **测试残留**：`/tmp` 是持久 vfat，写过的测试文件必须显式删除并用只读复读确认；"每个 boot 唯一"的标记只能放 tmpfs。
7. **不要把蓝本（ZV-E10）数值当 A7C 结论**：算法可以复用，标定必须在本机重做；不同固件/机型间只共享格式，不共享常量。
8. 不要把本地产物、取证数据、内部笔记提交进仓库（见 `.gitignore`）。

## 2. 目录地图

| 路径 | 作用 | 关键点 |
|---|---|---|
| `src/zvc_boot/libzvc_preload.c` | `ld.so.preload` 拉起的最小 .so | 在 `im.elf` 早期入口 `SIGSTOP` 主线程，执行 `/setting/zvc/zvc_boot.elf`，超时放行；`/setting/zvc/a7c.disable` 存在时直接放行 |
| `src/zvc_boot/zvc_boot.c` | freestanding ARM 启动器/注入器 | 守卫记录（28 B，`pending_cnt>=2` 熔断）、逐产物长度+CRC、`gate_sites()`（av-cam 4 窗口）、`gate_ui()`（viewUnified2.so 8 窗口）、`SIGSTOP`+全 tid 轮询、journal 回滚（`UndoWrite[24]`，失败保持冻结）、原子写 |
| `src/zvc_boot/build_boot.py` | 生成 `boot_cfg.h` + `zvc_boot.elf` | 从 `src/sites/av-cam-sites.tsv`、固件与各组件 `build/*_manifest.json` 读取站点与 CRC；写入 `ZVC_HAVE_INJECT 1` |
| `src/zvc_boot/build_preload.py` | 构建 `libzvc_preload.so` | 工具链解析顺序：`ZVC_ARM_TOOLCHAIN` → `ZVC_ZIG` → PATH |
| `src/fl4_kmod/module_fl4.c` | 内核模块主体 | 四站点打补丁、双缓冲、参数混合、fd 通道 |
| `src/fl4_kmod/stub_fl4.c` | 站点旁路桩 | 站点原始字节的二次断言，漂移即编译失败 |
| `src/fl4_kmod/build_fl4.py` | 生成 `fl4_sites.h` + `zvc_fl4.ko` | 站点表与 `av-cam.bin` 逐字节比对；唯一性检查 |
| `src/fl4_kmod/build/fl4_sites.h` | 生成的站点常量 | 不要手改，由构建重写 |
| `src/fl4_kmod/dyn_look.h` | 运行期 ABI | fd 码、`ZvcLookSlotPacket`、`ZvcLookAdjust`、`ZvcLiveSnapshot` |
| `src/fl4_kmod/fl4_ctl.c` | 设备侧控制 CLI | `sel N` / `stat` / `mask` / `adj` / `tone` / `load` / `apply` / `catalog` |
| `src/fl4_kmod/load_looks.c` | 设备侧滤镜包加载器 | 解码 `ZVLOOK01` 并与 `catalog` 控制码交互 |
| `src/style_menu/` | 退役的原生菜单载荷 | 曾在 tab1 第 14 页追加两行；已不在构建链（被 `src/page7_menu` 取代），源码保留作对照 |
| `src/page7_menu/` | 设置菜单第 7 页签载荷 | 五个固定零洞的分片（`shim/`，`page7.bin`）；两行 `LUT选择`/`LUT刷新`，经 `g_cfg` 调面板 `fn_open_view` / `fn_reload` |
| `src/lut_view_v2/` | 微调面板 v2 | 18 槽 UI、提交写 `/setting/zvc/zvc.cfg`；`lut_view_v2.bin` 安装时改名为 `lut_view.bin` |
| `src/sd_import/` | SD 热导入源码 | **预留，未接入任何构建**；改动前先确认是否要正式接线 |
| `src/sites/av-cam-sites.tsv` | 站点表（VA/长度/原始字节/门禁签名） | 构建期唯一真源，boot 与模块共享 |
| `src/zvc_cfg.h` | 微调持久化 ABI | magic `ZVCA`、268 B、19 槽、CRC32 |
| `tools/look/look_schema.py` | `.zvelook`/`ZVLOOK01` 编解码与校验 | 所有配方字段的合法区间都在这里 |
| `tools/camera_install.py` | 设备布局、三种传输、原子安装/清理 | `FILES`、`DEVICE_DIR`、`device_path()` 的定义处（全部扁平写在 `/setting/zvc/`） |
| `tools/persist.py` | 持久化流程：install / uninstall / verify / status | 修改 `/setting/zvc` 与 preload；用 `install.json`（`zvc-install/2`）做增量/回滚；`verify` 只读设备 `/version.txt`（可选 `--expect-version` 子串），`--device` 追加运行期检查 |
| `tools/runtime.py` | 运行期流程：activate / recon / import | 不改持久化安装；默认 Wi-Fi，USB 走 `svc` 服务模式终端（`jiritsu` 仅供本地开发显式指定） |
| `tools/setup.py` | 交互式一键向导 | 启动时先选择 USB（默认）/ Wi-Fi 通道，再只读扫描残留（版本/条目/preload/模块/锁），然后执行持久化安装、运行期激活、体检或一键清理；默认载荷 `prebuilt/`，`--yes` 可无人值守 |
| `tools/look/pack_bundle.py` | 1..18 个 `.zvelook` → `ZVLOOK01` | 输出 CRC32/MD5 |
| `tools/make_prebuilt.py` | 把 `src/*/build/` 组装成 `prebuilt/` | 生成 `manifest.json`；用 boot 内嵌的 bytes+CRC 拒绝过期载荷；换包后用 `--refresh` 就地重封 manifest（不重建、不改载荷） |
| `tools/build_all.py` | 清空 `src/*/build/` 后全链重建并校验 boot 门禁 | 发布前唯一推荐入口；`--prebuilt` 顺带刷新 `prebuilt/` |

## 3. 构建链

```bash
pip install -r requirements.txt
export ZVC_ZIG=/path/to/zig          # 或 ZVC_ARM_TOOLCHAIN=/path/to/arm-none-eabi
python tools/build_all.py             # 清空 src/*/build，全链重建 + boot 门禁校验
python tools/build_all.py --prebuilt  # 校验通过后组装 prebuilt/ + manifest.json
```

单独构建时的依赖顺序（仅用于调单个模块；发布仍须走 `build_all.py`）：

```bash
python src/page7_menu/shim/build.py    # → regions/*.bin + shim_manifest.json（boot 并成 page7.bin）
python src/lut_view_v2/build.py       # → lut_view_v2.bin + manifest
python src/fl4_kmod/build_fl4.py      # → zvc_fl4.ko + fl4_sites.h（校验 av-cam.bin）
python src/zvc_boot/build_preload.py  # → libzvc_preload.so
python src/zvc_boot/build_boot.py     # → zvc_boot.elf（消费上面所有 manifest + 固件门禁）
python tools/make_prebuilt.py         # → prebuilt/ + manifest.json
```

`make_prebuilt.py` 会用 `boot_manifest.json` 里三个伴生载荷的 bytes+CRC 反查当前载荷；不一致说明 boot 是旧的，直接失败。

顺序不能乱：`build_boot.py` 会把菜单/面板/模块的字节数与 CRC 烧进 `boot_cfg.h`，任何上游产物变化都必须重跑它。所有构建都会对固件做门禁校验，校验失败即中止。

**载荷门禁**：boot 把 `zvc_fl4.ko` / `page7.bin` / `lut_view.bin` 的字节数与 CRC32 烧进 `boot_cfg.h`，启动时逐个比对；任何一项不符就拒绝加载并回滚。所有载荷与启动器都平铺在 `/setting/zvc/`，没有代际子目录。

## 4. 运行期拓扑

设备文件布局：

```
/etc/ld.so.preload                     # 只有一行：/setting/zvc/libzvc_preload.so
/setting/zvc/
├─ libzvc_preload.so  zvc_boot.elf
├─ a7c_looks.bin                       # ZVLOOK01 滤镜包（热导入替换的就是它）
├─ zvc.cfg                             # 微调持久化（268 B）
├─ install.json                        # 安装清单 zvc-install/2
├─ a7c_boot.guard                      # 28 B 启动守卫记录
├─ a7c.disable                         # 存在即整体旁路
├─ a7c.notri                           # 存在则 v2 包只开四路（不启用三组色度）
├─ zvc_fl4.ko  page7.bin  lut_view.bin
```

启动序列：`ld.so` 读 preload → `libzvc_preload.so` 在 `im.elf` 早期入口停住主进程 → 执行 `zvc_boot.elf` → 校验守卫/长度/CRC/站点 → 读取 `/setting/zvc/` 下的模块/菜单/面板 → `insmod` 模块并注入菜单与面板 → 恢复进程。任一步失败：反向回滚已写项，保持冻结，不继续启动。成功一轮后清除守卫。

**fd 控制通道**（`dyn_look.h`）：`0x7E57 SEL`、`0x7E58 MASK`、`0x7E59 STAT`、`0x7E5A ADJ`、`0x7E5B TONE`、`0x7E5C LOAD`、`0x7E5D APPLY`、`0x7E5E CATALOG`；catalog 控制码 `0x100 COMMIT` / `0x101 ABORT` / `0x102 MATCH`。

**四个 hook**（枚举顺序 `ZVC_COORD / ZVC_PHOTO_GAMMA / ZVC_PREVIEW_GAMMA / ZVC_GRID`）：站点在 `av-cam.bin` 中，地址/长度/原始字节由 `src/fl4_kmod/build/fl4_sites.h` 生成（VA `0x63DFD206` 12 B、`0x63C43778` 14 B、`0x63E2F24C` 14 B、`0x63E00E84` 12 B），`MASK` 位与枚举顺序一一对应。UI 侧另有 8 个窗口在 `viewUnified2.so`（运行期基址 `0x16529000`，无 ASLR），由 `gate_ui()` 校验。

## 5. 数据格式（ABI）

**配方 `.zvelook`（`zve10-look/1`）**：`matrix` 9 个 int16 ∈[-4096,4096]；`coef` 8 项，前 4 项 ∈[-256,255]，后 4 项 ∈[0,255]；`gamma96` 96 点 0..1023 且单调不减（**10-bit**）；`grid_1620` 405 个打包 7-bit 三元组（保留位必须为 0）；`defaults` 里 contrast/saturation/highlights/shadows ∈[-9,9]、fade ∈[0,9]、strength10 ∈[1,10]。`payload_sha256` 是规范化后的载荷指纹。

**包条目（2156 B）**：

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 32 | look id（ASCII，可为空） |
| 32 | 64 | name（UTF-8，可为空） |
| 96 | 4+4 | revision / 载荷长度（u32） |
| 104 | 6 | adjust：contrast, saturation, highlights, shadows（int8）、fade、strength10（uint8） |
| 110 | 2 | 对齐填充 |
| 112 | 20 | matrix：`<9h2x` |
| 132 | 16 | coef：`<8h` |
| 148 | 384 | gamma96：`<96I`（值域 0..1023） |
| 532 | 1620 | grid：`<405I`，每项 3×7-bit 打包 |
| 2152 | 4 | 条目 CRC32 |

**包容器 `ZVLOOK01`**：`<8sIII` = magic + version(1) + count + entry_size(2156)，随后 count 个条目，最后整体 CRC32。

**槽包（2048 B，模块 fd `LOAD/APPLY` 用）**：`slot_idx u32 | grid_enabled u32 | matrix[9] i16 | coef[8] i16 | pad u16 | gamma96[96] u32 | grid1620[405] u32`。

**adjust 打包**：`contrast+9 | (saturation+9)<<5 | (highlights+9)<<10 | (shadows+9)<<15 | fade<<20 | strength10<<24`，每项 5/5/5/5/4/4 bit。

**`zvc.cfg`（268 B）**：`magic "ZVCA" | version 1 | selected_id u32 | count u32 | looks[19]（id u32 + adjust 6 B + pad 2 B）| sharpness[19] i8 | sel_slot u8 | crc32`；magic/version 不符即丢弃，原子替换写入。

**网格索引**：405 节点顺序为 `y*81 + u*9 + v`（y/u/v 各 9 级）。这是蓝本继承的物理置换约定，已对本机固件复核过，不要在未验证的情况下改序。

## 6. 常见修改路线

- **新增一个配方字段**：`look_schema.py`（校验 + 规范化 + 指纹）→ 条目布局（偏移表与 2156 尺寸）→ `dyn_look.h`（槽包/快照）→ `module_fl4.c`（下发给管道）→ 面板与 `zvc.cfg`（持久化）→ `tools/test_look_v2.py` → 重建全链（含 boot，因 CRC 变）。
- **改面板 UI**：只动 `src/lut_view_v2/`，重建面板与 boot；`tools/persist.py install` 会逐文件比对并替换 `/setting/zvc/` 下变化的载荷。
- **开放更多槽位**：当前可见 18、动态 24、`zvc.cfg` 19（含关闭）。三处常量必须一起改，并检查面板布局与 `look_id` 表长度。
- **提升配方精度**：离线拟合管线在 `training/`（`training/output/` 为本地产物，不跟踪）；改机内参数时不要假设 `405` 顺序、9/32 轴采样、`/256` 缩放、limited601 半格偏移等常量一定成立，必须用实拍复核。
- **新增传输方式**：在 `camera_install.py` 的 `camera_for()` 与传输类里实现最小接口（`shell`/`digest`/`put`/`get`/`ls`），并让 `persist.py` 各子命令的 `--transport` 接受新值（`runtime.py import` 的传输另在 `hot_import.build_shell()`）。

## 7. 测试

```bash
python -m unittest discover -s tools -p "test_*.py"   # 包格式/CRC/安装器静态检查（27 项）
```

改 ABI 时优先跑 `tools/test_look_v2.py`（包格式/CRC/字段对齐）；改站点时重建即会触发字节校验。

## 8. 已知陷阱

- **Gamma 是 10-bit（0..1023），不是 16-bit**。按 16-bit 写会 64 倍超量程，表现为整幅彩虹伪色；即使强度降到 1 仍会崩。基线取 `STOCK_GAMMA`，混合后再单调收口。
- **coef 前 4 项有符号**。统一截到 0..255 会抹平默认包 9/18 款的负系数。
- **矩阵是 Q10**（单位阵 1024），饱和度重混合用 `gain = 1024 + sat*64`、权重 `{306,601,117}`。
- **分段验证用 `mask`**：`1` 矩阵、`3` 矩阵+coef、`5` 矩阵+Gamma、`8` 网格、`0xB` 矩阵+coef+网格。`mask=f` 才是全开。
- **A/B 对比用 `fl4_ctl sel N` + 正常快门**；不要用 `shot_bg`（静默无效），也不要以"设备掉线"作为成功证据。
- **物理地址 ≠ 内核虚拟地址**：`/dev/mem` 只能按 `VA-0x60000000` 访问 av-cam 所在的物理空间；对内核 VA 直接读会触发异常重启。
- **槽名是动态的**：面板 blob 的 names 区（`+0x2F4`）初始为空，boot 的 `feed_names()` 在 `feed_catalog()` 校验包后写入；换包后重启即更新标题，不需要重烘面板。
- 站点表与固件门禁是最后一道保险，**不要为了"先跑起来"注释掉校验**。

## 9. 已知缺口

- 拟合精度：内置 18 条已于 2026-12-03 按 `training/` 管线用重解 seed 全量重训（离线 ΔE00 0.57–1.94，真实 ARW 物理域均值 16.78 → 5.06）；FL2/FL3/IN/SH 等原厂强交叉曲线款仍偏高，机内实拍复核与高饱和段修正待补。
- 机内 PP（Picture Profile）互斥尚未处理。
- 离线前向模型对机内结果仍有系统性偏差，尚未定位。
- `src/sd_import/` 尚未接入构建与启动链。
- 面板 UI 的两项视觉延后项（雾化与残影样式）尚未排期。

## 10. 术语

| 词 | 含义 |
|---|---|
| 蓝本 | 上游 ZV-E10-Custom-LUT 工程；只复用算法与容器格式 |
| 站点 | 需要在运行期改写的最小指令窗口（VA/长度/原始字节/签名） |
| 门禁（gate） | 构建期/启动期对固件与产物字节的校验 |
| 槽（slot） | 一个滤镜配方的运行期编号，0 = 关闭，1..18 可见 |
| anchor 网格 | 相机原生 405 节点色彩映射，标定时作为未知量估计 |
