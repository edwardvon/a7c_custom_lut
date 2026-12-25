# dlna_raw 模块文档（`DLNARAW.7CM`）

> 补丁实现路径（固件定位 → 方案取舍 → 模块状态机 → 端到端验证与回退）见 [PATCH_PATH.md](PATCH_PATH.md)。

## 基本信息

| 项目 | 值 |
|---|---|
| 模块 id / 符号 | `dlna_raw` / `zvc_mod_dlna_raw` |
| SD 文件 | `B:/7CM/MODS/DLNARAW.7CM`（统一成品 `prebuilt/sd/7CM/MODS/DLNARAW.7CM`，中间产物 `build/ui_mods/dlna_raw.7CM`） |
| 形态 | **命令型 `CMD`**（核心通用命令页渲染，无模块控件/控件池预算） |
| 加载策略 | **on_demand**（`flags=0`），首次打开菜单时由核心装载 |
| page7 入口 | 「DLNA RAW」`PAGE`，`route=0`，order=50 |
| Host ABI | 7（`required_abi=7`）；服务依赖 **MEM v2 + HOOK v1** |
| 原生钩子 | `a7c_mod_hooks` 1 条：`ABS 0x0000b7b0`（im.elf IMDB 模块打开入口，Thumb 12 B 序言，REPLACE）；`a7c_mod_init` 缓存回放桩地址 |
| 文案 | 新增静态文案（简中单语）：`ZVC_TXT_DLNA_RAW` / `ZVC_TXT_DLNA_PATCH` / `ZVC_TXT_DLNA_STATUS` / `ZVC_TXT_DLNA_ST_{UNLOADED,ORIGINAL,ENABLED}`（在 `src/zvc_lang.h`） |
| 资源 | `panel_budget=0`、`label_budget=0`、`ram_budget=0`；当前容器 10940 B，md5 `58fdfcddbd536a6800672b509bc159cc` |

## 功能

相机进入 **Send to Smartphone** 模式后，DLNA MediaServer（`http://192.168.122.1:64321`）会暴露照片目录；原厂固件对 `.ARW` 请求返回 404，且 `ContentHandlerPhotoImpl::Open` 的 `.ARW` 路径错误地读取了 `MpoInfo` 的文件名偏移。本模块在 `im.elf` 进程内（与 `libInfraDlnaControl.so` 同进程）通过 **MEM v2** 写入两处运行时补丁：

| 名称 | 库内偏移（相对 `r-xp` 基址） | 原字节 | 改为 | 作用 |
|---|---|---|---|---|
| 工厂分派 | `+0x3bd58` | `11 20`（`movs r0,#0x11`） | `ef e7`（`b 0x3bd3a`） | `.ARW` 命中后改走 `ContentHandlerPhotoImpl` 创建分支 |
| ARW 文件名偏移 | `+0x3d530` | `04 f5 35 73`（`add.w r3,r4,#0x2d4` = profile+0x174） | `04 f5 0b 73`（`add.w r3,r4,#0x22c` = profile+0xcc） | 改用 `RawInfo` 文件名 |

`libInfraDlnaControl.so` 不是开机常驻库，由固件经 im.elf 的 IMDB 模块打开入口（`0x940021` → `0xb7b0(id, a1, a2)`）按需 `dlopen`，运行期基址随加载顺序变化（实测见过 `0x0e266000` 与 `0x0fd14000`）。模块不做轮询、不写死基址：

- 声明式原生钩子挂在 im.elf `0xb7b0`（**事件型**）：先经回放桩执行原模块打开入口，返回后若 `id == 0x141`（DlnaControl）且开关已打开，则经 MEM v2 `module_base("libInfraDlnaControl.so", &base)` 解析当前 `r-xp` 段基址，校验门禁并写两处补丁；
- 开关表示**启用意图**（armed）：库尚未加载时只记录意图（状态「未加载」），等下一次固件打开 DlnaControl 模块的事件到达时自动施加，无持续检测；
- 退出模式库被卸载、或重载到新基址后，再次进入时同一次打开事件会重新解析基址并自动重打；
- 关闭开关立即撤销当前基址上的补丁。

命令页两行：

1. **DLNA RAW 支持**（`TOGGLE`，id=1）：开=记录启用意图（显示「开」）；关=撤销当前基址补丁。
2. **补丁状态**（`CYCLE`，id=2，只读显示）：`未加载`（库未映射 / 门禁不符 / 未解析）/ `原版`（库已映射，两处均为原字节）/ `已启用`（两处均为补丁字节）。

## 使用流程

1. 打开菜单「DLNA RAW」，把「DLNA RAW 支持」切到「开」；此时库通常尚未加载，状态显示「未加载」，属正常等待态，模块不会后台轮询。
2. 退出菜单，进入 Send to Smartphone；固件打开 DlnaControl 模块（`0x141`）时钩子被触发，在返回前完成基址解析与补丁，状态转「已启用」。
3. 退出 Send to Smartphone 后库可能被卸载，状态回到「未加载」；开关保持「开」，下次进入模式时自动重打。
4. 需要恢复原厂行为时，在菜单把开关关掉（撤销当前基址上的补丁），或直接关机重启（内存补丁全部消失）。

> 若库已映射但门禁字节不符（固件/库版本不支持），开关会自动弹回「关」并保持「未加载」，不会写入任何字节。

**实机验证（ILCE-7C fw 2.02，2026-12-25）**：冷启动后先进「DLNA RAW」把开关拨到「开」，状态显示「未加载」；退出菜单进入 Send to Smartphone，im.elf 打开 `0x141` 模块时钩子触发，自动解析基址并施加补丁，状态转「已启用」，DLNA 侧 `/ORG_<name>.ARW` 可正常下载。无需先启动过 Send to Smartphone 再回来开开关。

## 安全与回退

- 写入前读取 `base+0x3bd4c` 的 12 字节门禁（`c14928467944f0f74eeeb8b1`）以及两处补丁点原字节，全部匹配才允许写入；固件/库不符时拒绝修改并解除意图。
- MEM v2 `read` 先按 `/proc/self/maps` 校验区间可读，基址未映射时返回错误而不是解引用，避免打崩 `im.elf`。
- 原生钩子安装前核心按 im.elf `0xb7b0` 原 12 字节做门禁；不符则拒绝安装，装载器回滚整模块（不会留下半套钩子）。`a7c_mod_init` 若取不到回放桩返回 -1，同样整模块回滚并卸载钩子。
- 写第二处失败或写入后回读校验不通过时，自动把第一处恢复为 `11 20`；撤销时若第二处写入失败，也会把第一处回写为补丁态，保持状态一致。施加失败时保持「开」，等下一次打开事件重试。
- 补丁仅驻留内存，**相机重启即复原**。

## 与 PC 端配合

相机已启用补丁并在 Send to Smartphone（热点）模式时，PC 连相机热点后走 DLNA：

1. `Browse(0)` → `PhotoRoot` → `Date` → 日期容器 → JPG item；
2. 取该 item 的 `/ORG_<name>.JPG?...` URL，把路径里的 `.JPG` 改为 `.ARW`，沿用原查询串；
3. 服务器返回 `200`、`Content-Type: image/jpeg`（沿用 RAW 资源模板），内容为 `II*\0` 开头的原生 ARW；需按扩展名/TIFF 魔数判断，不要依赖 Content-Type。

实测（离线 `sony_ptp_ip/examples/offline_test_dlna_arw_patch.py`）：`DSC00450.ARW` 24,910,592 字节，与相机 FTP 原件 SHA256 完全一致；协议细节见 `sony_ptp_ip/docs/DLNA_MEDIASERVER_NOTES.md` §7。

## 构建与测试

```powershell
python tools\build_ui_mod.py src\mods\dlna_raw   # 中间产物 build/ui_mods/dlna_raw.7CM
python tools\check_ui_modules.py                 # 静态门禁
python tools\test_dlna_raw.py                    # 主机单测（假 MEM v2 + HOOK + 打开事件）
python tools\build_all.py --prebuilt             # 全链重建并打包 prebuilt/sd/7CM/
```

注意：本模块依赖 **MEM v2**（`module_base`）、**HOOK v1**（回放桩）与 `src/zvc_lang.h` 静态文案，必须连同新的 `libzvc_preload.so` / `zvc_boot.elf` 一起部署；旧基座只有 MEM v1，模块装载时服务门禁不满足，开关会直接失败（状态「未加载」）。

## 文件职责

| 文件 | 职责 |
|---|---|
| `dlna_raw.c` | 模块描述符、page7 入口、命令定义、原生钩子包装与回放、动态基址解析 + 补丁/撤销状态机（MEM v2/HOOK v1） |
| `dlna_patch.h` | 目标库名、门禁/两处补丁库内偏移与长度、im.elf 模块打开入口与模块号常量 |
