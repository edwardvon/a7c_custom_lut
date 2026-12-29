<h1 align="center">A7C Custom LUT</h1>

<p align="center">
  <strong>给 Sony A7C 加上机内自定义 LUT</strong><br>
  原生菜单直选 · 实时取景预览 · JPEG 直出 · 18 款滤镜 · 触屏操作
</p>

<p align="center">
  <img alt="支持机型" src="https://img.shields.io/badge/Camera-A7C-2563eb?style=flat-square">
  <img alt="固件" src="https://img.shields.io/badge/Firmware-2.02-f59e0b?style=flat-square">
  <a href="LICENSE"><img alt="GPLv3" src="https://img.shields.io/badge/License-GPLv3-16a34a?style=flat-square"></a>
  <a href="https://github.com/edwardvon/a7c_custom_lut/stargazers"><img alt="GitHub Stars" src="https://img.shields.io/github/stars/edwardvon/a7c_custom_lut?style=flat-square"></a>
  <a href="https://github.com/edwardvon/a7c_custom_lut/issues"><img alt="GitHub Issues" src="https://img.shields.io/github/issues/edwardvon/a7c_custom_lut?style=flat-square"></a>
</p>

> [!WARNING]
> **开发中，仅供学习研究测试。** 安装会向相机 `/setting/zvc` 写入载荷、改写开机预加载入口，并在运行期修改成像与菜单进程内存；异常时可能导致重启、菜单异常或无法正常启动。请仅在自己拥有或经机主同意的相机上使用，并先阅读 [INSTALL.md](INSTALL.md)。

## 它是什么

A7C 官方不支持机内自定义 LUT。本项目在不修改固件、不替换系统界面的前提下，为 A7C 增加一个原厂菜单里的「扩展模块」入口，让实时取景和 JPEG 直出都能直接用上自定义色彩风格。

- **原生菜单操作**：设置菜单第 7 页签「扩展模块」进入，复用原厂选择面板与按键逻辑。
- **所见即所得**：滚动滤镜即可在取景画面预览，确定后同时作用于取景预览与 JPEG 直出。
- **18 款预置滤镜**：Sony Creative Look 8 款、富士 8 款、理光 GR 2 款；每款支持独立微调，按槽位记忆。
- **多包管理**：SD 卡放置多个 look 包，在相机里直接浏览、导入、切换、删除，无需连电脑；配合「手机直连」还可在手机/浏览器 7790 管理页上传或删除 SD 卡上的包（支持中文等 UTF-8 包名）。
- **Wi-Fi 管理**：相机内可扫描/连接网络、管理已保存网络、开关后台服务与端口，并带休眠保护；模块内嵌 `wifi_shell` 后端，首次打开页面自动拉起。
- **触屏与软键盘**：自绘菜单（模块入口 hub、通用命令页、Wi-Fi 页）支持触屏点按、上下滑动与二次确认；Wi-Fi 密码和端口可用屏上全屏软键盘输入，方向键/OK 同样可用。
- **手机直连与 DLNA 导出 RAW**：page7「手机直连」按 OK，或已配对手机通过 BLE 写入 `CC02` 触发，相机自动打开原厂「发送到智能手机」、拉起热点、启用 DLNA RAW 并启动 7790 网页管理；手机连接相机热点后可同时在 7790 管理 SD 包，并通过 DLNA/HTTP 拉取机内原生 `.ARW`。补丁仅驻留内存，退出原厂页面、页面停止或重启即恢复原厂。**注意：需要接收端应用同步适配**——原厂 Imaging Edge Mobile 等客户端按目录列表只显示/传输 JPG，需客户端自行把 `/ORG_<name>.JPG` 资源改用 `.ARW` 路径请求（并沿用原查询串）才能取到 RAW。
- **可扩展功能**：基于通用 UI 核心与 Host 服务，同一入口可加载 LCD 校准、Wi-Fi 管理页、手机直连等模块；支持简体中文、繁体中文与 English。
- **可恢复**：不刷固件；支持软停用、运行期试用与卸载恢复原厂。

## 界面预览

<p align="center">
  <img src="picture/page7.jpg" alt="设置菜单第 7 页签「扩展模块」" width="48%">
  <img src="picture/lut_selector.jpg" alt="原生风格 LUT 选择界面" width="48%">
</p>
<p align="center"><sub>左：第 7 页签「扩展模块」 · 右：原生风格 LUT 选择与实时微调</sub></p>

<p align="center">
  <img src="picture/lut_manage.jpg" alt="LUT 管理界面" width="48%">
  <img src="picture/function_menu.jpg" alt="模块功能菜单" width="48%">
</p>
<p align="center"><sub>左：LUT 管理界面（包列表 / 导入 / 删除） · 右：模块功能菜单</sub></p>

<p align="center">
  <img src="picture/lcd_cal.jpg" alt="LCD 校准界面" width="48%">
</p>
<p align="center"><sub>LCD 校准界面</sub></p>

## 快速开始

仅支持 **Sony A7C（ILCE-7C）固件 2.02**。首次安装需要可用的 Wi-Fi 或 USB 服务模式命令通道，并准备一张 SD 卡。

1. 阅读 [安装指南](INSTALL.md)，先做只读检查并确认风险。
2. 用 `prebuilt/` 中的载荷完成安装（或按需从源码构建）。
3. 将 `prebuilt/sd/7CM/` 整体复制到 SD 卡（含 `LUTSEL/` 运行文件、`MODS/` 功能模块（`LUTSEL`/`LUTMGR`/`LCDCAL`/`PHONELINK`/`SHELL`）与 7790 网页管理静态页 `WEB/`）；在 `7CM/LUTS/` 放入 look 包；旧 `DLNARAW.7CM` 需删除。
4. 手动关机再开机，按 `MENU` → 设置菜单第 7 页签「扩展模块」。

进入菜单后可以：

- 打开「LUT选择」：选择「关闭」或 18 款滤镜，实时预览并按确定应用；可对当前滤镜做对比度、高光、阴影、饱和度等微调。
- 打开「LUT管理」：切换 SD/缓存中的 look 包、从 `7CM/LUTS/` 导入新包，或删除不用的包。
- 打开「手机直连」：按 OK 或由已配对手机通过 BLE 触发，相机自动进入原厂「发送到智能手机」并拉起热点；手机连接 `DIRECT-*` 后，在同一热点内使用照片接收/RAW（64321/60151）与 7790 LUT 网页管理（`http://192.168.122.1:7790/`，6 位口令显示在相机屏幕/原厂页底部 HUD）。7790 上传支持中文等 UTF-8 包名（1..56 字节，中文约 18 字以内）。退出原厂页面、页面按 OK 或 10 分钟无 7790 请求后自动收尾。
- 通过「更多功能」进入其余模块页（「LCD校准」「手机直连」「Wi-Fi」等）。Wi-Fi 页提供首页及网络（扫描/连接/密码键盘）、已保存网络、后台服务（开关/端口软键盘/重启）、设置（允许休眠等开关）四个子页，内嵌的 `wifi_shell` 后端会在首次进入时自动部署并拉起。

## 默认滤镜

| 来源 | 数量 | 滤镜 |
|---|---:|---|
| Sony Creative Look | 8 | ST / PT / NT / FL / FL2 / FL3 / IN / SH |
| Fujifilm | 8 | ClassicChrome / ClassicNeg / NostalgicNeg / Astia / Velvia / ProNegHi / ProNegStd / Provia |
| Ricoh GR III | 2 | GR Positive / GR Negative |

默认包随 `prebuilt/sd/7CM/LUTSEL/a7c_looks.bin` 提供；也可以自行训练、打包并导入自己的 look 包。这些滤镜是针对 A7C 成像管线离线拟合的近似效果，无法与对应品牌的原始机型或目标 LUT 完全一致。

## 兼容性与注意事项

- **固件**：仅支持 A7C 2.02；2.03 尚未完整验证。
- **图片配置文件**：使用自定义 LUT 时请关闭机内「图片配置文件（PP）」。
- **SD 卡**：`zvc_fl4.ko` 与默认/回退包从 SD `7CM/LUTSEL/` 加载；包库在 `7CM/LUTS/`，功能模块在 `7CM/MODS/`，7790 网页管理静态资源在 `7CM/WEB/`。
- **首次进入菜单时加载**：冷开机后要等第一次打开设置菜单，LUT 功能才会完成加载；这是当前已知行为。
- **LCD 校准**：只修改显示页运行期内存，配置保存到 SD 并由模块在后续启动时恢复；不改写固件，停用模块后即回原厂。
- **DLNA RAW / 手机直连**：仅对 A7C 2.02 的 `libInfraDlnaControl.so` 打两处运行时内存补丁，写入前校验固件门禁字节，失败自动回滚；不修改任何固件或库文件，退出会话或重启即复原。由「手机直连」会话启动时自动 arm，原厂打开 `0x141` 模块后生效，无需再单独进 DLNA RAW 开关页；`Content-Type` 仍为 `image/jpeg`，请按 `.ARW` 扩展名与 TIFF 魔数 `II*\0` 判断。固件或地址不符时模块会拒绝写入并提示错误。
- **Wi-Fi 页面**：`WIFI.7CM` 内嵌 `wifi_shell` 后端，首次进入时解压到 `/tmp/wifi_shell/` 并自动拉起，无需单独部署守护进程；页面内提供后台服务开关与「允许休眠」保护（默认开启）。已知限制：相机休眠唤醒后后端不会自动重连，需在页面手动重连。
- **7790 网页管理 / 手机直连**：由「手机直连」会话临时启动 7790（`http://192.168.122.1:7790/`），不常驻，退出会话或 10 分钟无 7790 请求自动停止；只管理 SD `7CM/LUTS/`，不暴露其他目录；口令连续失败 5 次锁定 10 s。完整 HTTP/BLE 接口见 [PHONELINK API](src/mods/phonelink/API.md)。
- **触屏**：仅当页面注册触摸交互时读取触摸状态，不影响原厂取景与回放的触摸操作。
- **风险**：这是非官方研究项目，可能触发相机重启或系统异常；完整步骤与恢复方式见 [INSTALL.md](INSTALL.md)。

## 进一步了解

| 想了解 | 文档 |
|---|---|
| 安装、构建、换包与恢复 | [INSTALL.md](INSTALL.md) |
| 第 7 页签入口 | [src/page7\_menu/README.md](src/page7_menu/README.md) |
| LUT 职责划分 | [LUTSEL](src/mods/lutsel/README.md) · [LUTMGR](src/mods/lutmgr/README.md) |
| LCD 校准 / Wi-Fi 模块 | [LCDCAL](src/mods/lcd_cal/README.md) · [WIFI](src/mods/wifi_shell/README.md) |
| 手机直连 / 7790 API | [PHONELINK](src/mods/phonelink/README.md) · [接口文档](src/mods/phonelink/API.md) |
| 四大功能实现路径 / DLNA RAW 补丁 | [IMPLEMENTATION](src/mods/phonelink/IMPLEMENTATION.md) · [PATCH_PATH](src/mods/phonelink/PATCH_PATH.md) |
| 成像管线与色彩补丁 | [src/fl4\_kmod/README.md](src/fl4_kmod/README.md) |
| look 包生成与校验 | [tools/look/README.md](tools/look/README.md) · [looks/README.md](looks/README.md) |
| UI 核心与 Host 服务 | [src/ui\_core/README.md](src/ui_core/README.md) · [src/host\_svc/README.md](src/host_svc/README.md) |
| 模块与二次开发 | [src/mods/README.md](src/mods/README.md) · [AGENTS.md](AGENTS.md) |

训练管线、完整设计记录与内部笔记保留在开发分支的 `training/` 与 `docs/` 中，不随公开快照发布。

## 致谢与许可

| 贡献 | 来源 |
|---|---|
| 架构与容器格式 | [dino2048/ZV-E10-Custom-LUT](https://github.com/dino2048/ZV-E10-Custom-LUT) |
| 色彩科学与目标源 | [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) |
| USB 服务模式协议参考 | [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) |
| 默认滤镜 | 项目内离线拟合管线（Sony Creative Look / 富士 sRGB / 理光 GR III DCP） |

本项目以 **GNU General Public License v3.0（GPL-3.0）** 发布，见 [LICENSE](LICENSE)。索尼、富士、理光等商标归其各自权利人所有。

> **免责声明**：本项目与索尼无隶属、授权或合作关系，所有代码按 GPL-3.0“按原样”提供，不附带任何担保。安装与使用风险由用户自行承担；因使用本项目造成的设备损坏、数据丢失、保修失效或其他损失，作者不承担责任。仓库不包含索尼固件、厂商二进制，也不提供获取设备侧命令通道的方法；请遵守当地法律法规与软件许可条款。
