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
| Host ABI | 7（`required_abi=7`）；服务依赖 **MEM v1** |
| 文案 | 新增静态三语文案：`ZVC_TXT_DLNA_RAW` / `ZVC_TXT_DLNA_PATCH` / `ZVC_TXT_DLNA_STATUS` / `ZVC_TXT_DLNA_ST_{UNLOADED,ORIGINAL,ENABLED}`（在 `src/zvc_lang.h`） |
| 资源 | `panel_budget=0`、`label_budget=0`、`ram_budget=0`；当前容器 9160 B，md5 `4619d42b4f0e546849bfec5fda080927` |

## 功能

相机进入 **Send to Smartphone** 模式后，DLNA MediaServer（`http://192.168.122.1:64321`）会暴露照片目录；原厂固件对 `.ARW` 请求返回 404，且 `ContentHandlerPhotoImpl::Open` 的 `.ARW` 路径错误地读取了 `MpoInfo` 的文件名偏移。本模块在 `im.elf` 进程内（与 `libInfraDlnaControl.so` 同进程）通过 **MEM v1** 写入两处运行时补丁：

| 名称 | 运行期偏移（`libInfraDlnaControl.so` 基址 `0x0e266000`） | 原字节 | 改为 | 作用 |
|---|---|---|---|---|
| 工厂分派 | `base+0x3bd58` | `11 20`（`movs r0,#0x11`） | `ef e7`（`b 0x3bd3a`） | `.ARW` 命中后改走 `ContentHandlerPhotoImpl` 创建分支 |
| ARW 文件名偏移 | `base+0x3d530` | `04 f5 35 73`（`add.w r3,r4,#0x2d4` = profile+0x174） | `04 f5 0b 73`（`add.w r3,r4,#0x22c` = profile+0xcc） | 改用 `RawInfo` 文件名 |

命令页两行：

1. **DLNA RAW 支持**（`TOGGLE`，id=1）：开=施加两处补丁；关=恢复原字节。
2. **补丁状态**（`CYCLE`，id=2，只读显示）：`未加载`（库未映射/签名不符）/ `原版`（两处均为原字节）/ `已启用`（两处均为补丁字节）。

## 安全与回退

- 写入前读取 `base+0x3bd4c` 的 12 字节门禁（`c14928467944f0f74eeeb8b1`）以及两处补丁点原字节，全部匹配才允许写入；固件/映射不符时拒绝修改，状态显示 `未加载`。
- 写第二处失败或写入后回读校验不通过时，自动把第一处恢复为 `11 20`；撤销时若第二处写入失败，也会把第一处回写为补丁态，保持状态一致。
- 补丁仅驻留内存，**相机重启即复原**；`CMD` 模块没有 `leave` 卸载钩子，退出菜单不会回滚，便于随后进入 Send to Smartphone 模式使用；可在本页把开关关掉恢复原版。
- 运行库基址 `0x0e266000` 为 ILCE-7C 固件 **2.02** 固定映射；2.03 或其他固件若基址/门禁不一致，会自动拒绝写入。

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
python tools\test_dlna_raw.py                    # 主机单测（假 MEM v1）
python tools\build_all.py --prebuilt             # 全链重建并打包 prebuilt/sd/7CM/
```

注意：本模块新增了 `src/zvc_lang.h` 静态文案枚举，需连同 `libzvc_preload.so` / `zvc_boot.elf` 一起重建部署（旧基座没有这些文本 ID，模块文案会显示为空）。

## 文件职责

| 文件 | 职责 |
|---|---|
| `dlna_raw.c` | 模块描述符、page7 入口、命令定义、两处补丁状态机（MEM v1 read/write 与回滚） |
| `dlna_patch.h` | 固定基址、两处补丁偏移与长度常量 |
