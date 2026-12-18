<h1 align="center">A7C Custom LUT</h1>

<p align="center">
  <strong>把 ZV-E10-Custom-LUT 移植到 Sony A7C（ILCE-7C，固件 2.02）</strong><br>
  <strong>开发中 · 未完成</strong><br>
  设置菜单第 7 页签入口 · 实时取景预览 · JPEG 直出 · 18 槽独立微调
</p>

<p align="center">
  <img alt="支持机型" src="https://img.shields.io/badge/Camera-A7C-2563eb?style=flat-square">
  <img alt="固件" src="https://img.shields.io/badge/Firmware-2.02-f59e0b?style=flat-square">
  <a href="LICENSE"><img alt="GPLv3" src="https://img.shields.io/badge/License-GPLv3-16a34a?style=flat-square"></a>
  <a href="https://github.com/edwardvon/a7c_custom_lut/stargazers"><img alt="GitHub Stars" src="https://img.shields.io/github/stars/edwardvon/a7c_custom_lut?style=flat-square"></a>
  <a href="https://github.com/edwardvon/a7c_custom_lut/issues"><img alt="GitHub Issues" src="https://img.shields.io/github/issues/edwardvon/a7c_custom_lut?style=flat-square"></a>
</p>

> \[!WARNING]
> **开发中，未完成。** 本项目是把 **ZV-E10-Custom-LUT** 移植到 Sony A7C（ILCE-7C，固件 2.02）的实验项目，功能、稳定性与色彩还原度都可能随时变化，仅供学习研究测试。
>
> 安装会向相机 `/setting/zvc` 写入载荷，并向 `/etc/ld.so.preload` 追加开机入口；运行期还会改写成像进程内存。异常时可能导致相机重启、菜单异常甚至无法正常启动。请仅在自己拥有或经机主同意的相机上安装，风险自负。完整步骤见 [安装指南](INSTALL.md)，完整免责条款见文末[免责声明](#免责声明)。

## 我们做了什么

A7C 固件 2.02 本身不支持机内自定义 LUT。本项目在**不修改固件分区**的前提下，在相机运行期搭起一套完整的机内自定义 LUT 系统：

- **色彩管线**：内核模块在取景/照片 Gamma、EC Gamma/返回、协调器与 405 节点网格等 **7 个成像站点**注入 LUT 管线，支持 3×3 矩阵、8 项色度（v2 包为 24 项动态三组）、96 点 Gamma 与 405 节点网格；实时取景与 JPEG 直出同时生效，机内不运行 `.cube`。
- **原生菜单与交互**：设置菜单新增第 7 页签「扩展模块」，应用内选择器复用原厂 `ViewCreativeStyle` 面板，提供「关闭 + 18 款」槽位及 7 项独立微调（对比度/高光/阴影/褪色/饱和度/锐度/强度），不替换系统 UI。
- **多包管理**：SD 卡 `B:/7CM/LUTS/*.bin` 作为包库（最多 18 个唯一包名），三页签管理页支持浏览、导入、切换、删除与失败回滚；三语界面；活动包契约 `/setting/a7c/look.conf`，各槽微调/选中记忆按 `look_id` 持久化到 `a7c.cfg`。
- **可持续的 UI 模块平台**：基座只保留预加载门控、boot 注入、通用 UI 框架/Host 服务；`LUTSEL`、`LUTMGR`、`LCDCAL`（LCD 校准 HUD）、`WIFI`（Wi-Fi Shell 管理页）均为 SD 上的 `.7CM` 动态模块，可独立构建、加载与热插拔。
- **安全与可恢复**：安装逐字节校验并备份；boot 以长度+CRC 门禁加载，guard/journal 原子提交与回滚；支持运行期激活（仅本次开机）、`a7c.disable` 软禁用、分级卸载、只读诊断与离线回归测试。

## 当前状态（2026-12-18）

- **架构拆分已完成**：单一 `LUT.7CM` 拆为 `LUTSEL.7CM`（boot，负责活动包、FL4/catalog、原生面板五站点注入与选择/微调）与 `LUTMGR.7CM`（on_demand，只负责包管理与 `look.conf`）；基座移除 LUT 业务，仅保留通用 UI 核心、路由状态与通用服务；`zvc_fl4.ko` 与单包回退 `a7c_looks.bin` 改为 SD `B:/7CM/LUTSEL/` 部署。
- **第 7 页签已实机验收**：标题「扩展模块」，四宫格图标 `0x0205CB1B`（105×66，不与原厂 6 页签重复），分隔线底图改用原厂 6 页签帧 `0x020CC146`；按模块动态直列 1~3 行，4 个入口时显示前 2 条 +「更多功能」hub 兜底；无模块保留页签并显示一行不可操作提示。容量优化后 `page7.bin` 4858 B（`rd` 余 399 B，`PAGE7_ROWS=3`，`PAGE7_DIAG` 默认关闭）。
- **四入口与 hub 已验收**：冷启动首次打开菜单显示 `LUT选择`、`LUT管理`、「更多功能」；hub 仅列 PAGE 模块（`LUT管理`/`LCD校准`/`Wi-Fi`），不显示 VIEW-only 的 `LUT选择`。`LUTSEL` 注入 viewUnified2 五站点并加载 SD `zvc_fl4.ko`，切换包后进入选择器重新灌入生效。
- **默认包**：`prebuilt/sd/7CM/LUTSEL/a7c_looks.bin` 已切换为 `newsrc_v17_hybrid` v2 包（39696 B，MD5 `7DDBE3D5…`，digest `0x601b20c6`，源文件 `looks/a7c_retrained18_newsrc_v17_hybrid_v2-1215-601b20c6.bin`）：槽 1–8 沿用 v14、槽 9–18 采用 v17 新源富士/理光；18 槽、24 项动态色度（base / Δ1 白炽灯 / Δ2 阴影）；ISO 低于 100 的曝光异常已通过原生 tone 曲线重锚修复。
- **已知行为/限制**：仅支持固件 2.02（2.03 未整链实机验证）；PP 互斥尚未实现，使用前请手动关闭图片配置文件；冷开机不进菜单时因 deferred preload 不加载 `LUTSEL`/FL4，首次打开菜单后才完整激活；Wi-Fi 页面需机内 `wifi_shell` 守护进程运行。

## 系统架构

```text
/etc/ld.so.preload
  └─ libzvc_preload.so          45 s 门控、单次 claim、preload 基座（ui_core + host_svc + 通用服务）
       └─ zvc_boot.elf          守卫/journal、门禁；注入第 7 页签五分片 + 通用 VIEW 转发壳
            └─ 第 7 页签查询   首次打开菜单触发 deferred preload 与 SD 模块装载
                 ├─ LUTSEL.7CM（boot）       look.conf、FL4/catalog、viewUnified2 五站点注入、原生选择/微调
                 ├─ LUTMGR.7CM（on_demand）  包库/收件箱/管理页，跨模块只原子写 look.conf
                 ├─ LCDCAL.7CM（on_demand）  LCD 校准 HUD，配置存 SD B:/7CM/LCDCAL.CFG
                 └─ WIFI.7CM（on_demand）    Wi-Fi Shell 管理页（经 FS/IPC 服务访问 wifi_shell 守护进程）
```

| 部分 | 位置 / 产物 | 职责 |
|---|---|---|
| 基座 | `libzvc_preload.so`、`zvc_boot.elf`、`page7.bin`、`lut_view.bin` | 预加载与门禁注入、UI 核心/装载器、通用路由状态（36 B）、通用 Host 服务；不承载 LUT 业务 |
| 第 7 页签 | `src/page7_menu/shim/` → `page7.bin` 4858 B | 原厂菜单适配、动态入口 1~3 行、溢出 hub、无模块提示、标题/图标/分隔线修复 |
| 通用 VIEW 转发壳 | `src/lut_view_v2/` → `lut_view.bin` 1684 B | 五站点薄转发与 deferred preload 引导；无 `LvState`/`LUT2` 业务状态 |
| `LUTSEL.7CM` | `src/mods/lutsel/` | 读 `look.conf`、加载 FL4、灌 catalog、注入原生面板五站点、选择/微调与 `a7c.cfg` |
| `LUTMGR.7CM` | `src/mods/lutmgr/` | SD/缓存/收件箱包管理、导入/切换/删除与 `look.conf` 原子写；不加载 FL4 |
| `LCDCAL.7CM` | `src/mods/lcd_cal/` | LCD 校准 HUD 与校准引擎，SD 持久化，不落 flash |
| `WIFI.7CM` | `src/mods/wifi_shell/` | Wi-Fi Shell 五页签管理 UI，经 Host FS/IPC 访问守护进程 |
| FL4 内核模块 | `src/fl4_kmod/` → SD `B:/7CM/LUTSEL/zvc_fl4.ko` 25384 B | 7 站点补丁、双缓冲/seqlock、v2 三组动态色度、FD 控制通道 |

### 设备布局

```text
/setting/zvc/           libzvc_preload.so  zvc_boot.elf  page7.bin  lut_view.bin  install.json
                        a7c_boot.guard  a7c.disable  backup-<tx>/
/setting/a7c/           look.conf  a7c.cfg  packs/  import/  a7c.notri(可选)
B:/7CM/LUTSEL/          zvc_fl4.ko  a7c_looks.bin（单包回退）
B:/7CM/LUTS/            *.bin（SD LUT 包库，最多 18 个唯一包名）
B:/7CM/MODS/            LUTSEL.7CM  LUTMGR.7CM  LCDCAL.7CM  WIFI.7CM
```

- `/setting/a7c/look.conf`：活动包唯一契约（单行设备路径，≤80 B，LUTMGR 原子写、LUTSEL 读取）；缺失/非法/损坏回退 SD `a7c_looks.bin`，显式空文件表示原厂关闭。
- `/setting/a7c/a7c.cfg`：选择器微调/选中记忆（`ZVCA` v1，268 B，按 `look_id`）。
- 旧 `/setting/zvc/zvc_fl4.ko`、`a7c_looks.bin` 不再部署，安装器会清理；旧版单包/配置迁移到 `/setting/a7c/`。

## 安装与恢复

完整前置条件、构建、安装、冷启动验收、换包与恢复见 **[INSTALL.md](INSTALL.md)**；已有匹配 2.02 的 `prebuilt/` 可直接按快速安装开始。

| 流程 | 行为 |
|---|---|
| 持久化安装 | 写 `/setting/zvc` 4 个载荷并追加 `/etc/ld.so.preload`，手动关机再开机生效；逐字节校验、旧文件备份到 `backup-<tx>`（下次安装清理） |
| 测试安装 | 只写 `/setting/zvc`，不写 preload，仅本次开机生效（重启恢复原厂） |
| 运行期激活 | 仅对当前开机生效，不改开机入口；回退重启即可 |
| 软停用 | 写 `/setting/zvc/a7c.disable`，下次开机跳过插件，保留文件与用户数据 |
| 卸载恢复 | 删除安装载荷与 preload 行，回到原厂；可选择保留或彻底删除用户数据 |

前提：机型 **ILCE-7C**、固件 **2.02**（`/version.txt` 含 `39119_07.2025061901`）；已有 Wi-Fi（TCP 7777）或 USB 服务模式命令通道；使用自定义 LUT 时请将「图片配置文件（PP）」设为关。持久化安装不刷写固件，也不修改只读分区；写入位置与回滚语义见 [INSTALL](INSTALL.md)。

## 机内使用

<p align="center">
  <img src="picture/menu1.jpg" alt="在设置菜单第 7 页签选择 LUT选择" width="48%">
  <img src="picture/menu2.jpg" alt="进入后选择滤镜并查看预览" width="48%">
</p>
<p align="center"><sub>左：「LUT选择」入口；右：进入后选择滤镜并查看预览（示例）</sub></p>

- **菜单入口**：`MENU` → 设置菜单第 7 页签「扩展模块」。四个模块齐备时显示 `LUT选择`、`LUT管理` + 末行「更多功能」；在 hub 中选择 `LUT管理`/`LCD校准`/`Wi-Fi`。少装模块时入口 ≤3 条直接展开；没有任何模块时保留页签并显示一行提示。
- **LUT 选择与微调**：进入「LUT选择」后第 1 项为「关闭」，其后为 18 款滤镜；滚动即实时预览，按「确定」提交并下发 FL4，标题显示 `槽名 [短码]`。7 项微调每槽独立保存；`MENU`/半按/左键取消并回滚到已保存值。锐度复用原厂创意风格控件，幅度 **±5**。
- **LUT 管理**：四代新菜单风格（纯黑底、三色页签块、6 行滚动列表、橙色选中行、页码与底部双软键），左右键循环三页：
  - **包列表**：合并 SD `B:/7CM/LUTS/*.bin` 与 `/setting/a7c/packs/*.bin`（v1/v2 均识别，同名 SD 优先），`*` 标记活动包；按 OK 校验切换并原子写 `look.conf`，下次进入选择器生效。
  - **待导入**：合并 SD 包库与 `/setting/a7c/import/`，按 OK 校验后复制到缓存并切换；失败回滚缓存；最多 18 个唯一包名。
  - **删除**：二次确认后同时删除同名 SD 与缓存；删活动包自动切换剩余首包，无剩余则写空 `look.conf`（显式原厂关闭）。
- **导入新包**：把 `ZVLOOK01` v1/v2 `.bin` 放到 SD `7CM/LUTS/`（推荐）或上传到 `/setting/a7c/import/`（Wi-Fi 7777 `push` / USB 服务模式），再进「LUT管理 → 待导入」。每个包最多 18 款；包名取文件名（支持 UTF-8）。
- **LCD 校准**：进入「LCD校准」打开独立 HUD，方向键调值并立即应用，OK 确认，恢复原厂需二次确认；按 `MENU` 退出 HUD（重复退出验证见模块文档）。
- **Wi-Fi**：进入 Wi-Fi Shell 管理页（状态/网络/操作/端口/功能五页签），可查看连接/扫描、投递连接/断开/重启后台等命令；需机内 `wifi_shell` 守护进程运行。

## 色彩管线与 look 包

### 色彩管线

相机不在机内加载 `.cube`。电脑端先标定 A7C 前向色彩模型，把目标风格拟合为 ISP 可读参数，打包为 `ZVLOOK01`，由 `LUTSEL.7CM` 在初始化时灌入 catalog，FL4 内核模块在 7 个站点接管成像：

- **3×3 矩阵 + 8 项色度**（v2 包另带 24 项动态三组）→ **96 点预览/照片 Gamma**（含 12-bit EC Gamma 路径）→ **405 节点 5×9×9 网格**。
- **v2 三组色度**：`coef24 = base[8] + Δ1[8] + Δ2[8]`（基准/白炽灯/阴影），每帧按机身原生 8 项色度与参考模板的 L1 距离选组（边际 16）；参考态输出与 v1 逐字节等价。
- **mask**：`0x1` 矩阵、`0x2` 色度、`0x4` Gamma、`0x8` 网格、`0x10` 自适应、`0x20` 三组（`0x2f` = 四路 + 三组）；存在 `/setting/a7c/a7c.notri` 时只开四路 `0x0f`。
- **容器与识别**：`ZVLOOK01` v1 条目 2156 B / v2 条目 2204 B；包尾 CRC32 是结构残差，内容去重看 `catalog digest = crc32(头 12 B + 各条目尾 CRC 字)`；当前默认包 39696 B、MD5 `7ddbe3d5…`、digest `0x601b20c6`。

请合理预期还原度：

- **硬件上限**：A7C 属 BIONZ X 三代机，只有一组静态 3×3 矩阵，表达能力主要依赖 Gamma 与 405 节点网格，弱于四代机（BIONZ XR）的分区扩展矩阵。
- **拟合近似**：默认 18 款是目标风格的离线近似，传感器、测光、白平衡与图像管线差异都会带来偏差，无法与真正的富士、理光相机或目标 LUT 完全一致。

### 默认 18 款

| 组 | 槽位 | 名称 |
|---|---|---|
| Sony Creative Look | 1–8 | ST / PT / NT / FL / FL2 / FL3 / IN / SH |
| Fujifilm | 9–16 | ClassicChrome / ClassicNeg / NostalgicNeg / Astia / Velvia / ProNegHi / ProNegStd / Provia |
| Ricoh GR III | 17–18 | GR\_Positive / GR\_Negative |

### 训练与打包工具

训练与标定代码位于本地开发目录 `training/`（及 `new_training/`），默认 18 款是离线拟合产物的快照；是否随公开快照发布以发布清单为准。完整链路与规范见：

- [training/README.md](training/README.md)：四管道前向模型、`.cube`/`.dcp`/配对 TIFF → `.zvelook` 训练、前向标定与离线测试；
- [26-训练管线与标定统一笔记](docs/30-色彩与训练/26-训练管线与标定统一笔记.md)：A7C 训练口径、目标输入域三分法、白点/锚点、路线与验收阈值；
- [25-A7C-v2-look包数据规格](docs/30-色彩与训练/25-A7C-v2-look包数据规格.md)：`ZVLOOK01` v1/v2 容器、条目字段、`coef24` 与标定换算；
- [31-训练管线色彩科学审计](docs/30-色彩与训练/31-训练管线色彩科学审计-2026-12-15.md)：审计结论与差异来源；
- [tools/look/README.md](tools/look/README.md)：打包、v1→v2 升级、A7C 标定转换、上游包 `R_{+1}` 导入与校验；
- [looks/README.md](looks/README.md)：默认 18 款的版本迭代、MD5/识别码与上机/回退记录。

常用命令：

```powershell
# 训练单条配方（.cube / .dcp / 配对 TIFF）
python -B training\fit_look.py --cube my_film.cube --id my-film --name "My Film" -o my_film.zvelook

# 打包 v2 包并校验
python -B tools\look\pack_bundle.py -o my_looks.bin my_film.zvelook
python tools\look\calibrate_a7c.py --v1 in_v1.bin --out out_v2.bin
python tools\check_look_bundle.py looks\*.bin prebuilt\sd\7CM\LUTSEL\a7c_looks.bin
```

## 构建与测试

构建输入（`source/av-cam.bin`、`viewUnified2.so`、`string_simplifiedchinese.uxc`）不在仓库内，需按 [INSTALL](INSTALL.md) 自行准备。构建链与 ABI 不变量详见 [AGENTS.md](AGENTS.md)。

```powershell
python tools\build_all.py --prebuilt            # 清空 src\*\build，重建 preload/VIEW/FL4/boot 并刷新 prebuilt/
python tools\build_ui_mod.py src\mods\lutsel    # 构建单个 SD .7CM 模块（lutmgr/lcd_cal/wifi_shell 同理）
python tools\check_ui_modules.py                # 模块静态门禁
python tools\check_look_bundle.py --manifest prebuilt\manifest.json
python -m unittest discover -s tools -p "test_*.py"
```

重建顺序固定：`page7_menu → preload → lut_view_v2 → gen_lutsel_plan.py → fl4_kmod → zvc_boot`；SD `.7CM` 模块独立构建后放到 `B:/7CM/MODS/`。工具链还包括 `tools/setup.py`（只读体检/持久化/运行期/清理）、`tools/persist.py`（持久化）、`tools/diagnose.py`（只读诊断）、`tools/uninstall.py`（分级卸载）与 `tools/build_release.py`（离线测试与发布打包）。

## 文档

### 入门与总览

| 文档 | 说明 |
|---|---|
| [INSTALL.md](INSTALL.md) | 安装、构建、冷启动验收、多包管理与导入、停用卸载与 AI 安装 |
| [AGENTS.md](AGENTS.md) | 面向 AI 代理与开发者的仓库地图、构建链、ABI 与不变量 |
| [01-总览与实现状态](docs/10-总览与状态/01-总览与实现状态.md) | 当前架构、产物指纹、设备布局、构建安装与已知限制 |
| [05-风险与蓝本对照](docs/10-总览与状态/05-风险与蓝本对照.md) | 风险状态、开放问题与蓝本差异 |

### 架构与模块

| 文档 | 说明 |
|---|---|
| [40-自绘菜单核心与模块接口设计](docs/40-UI与菜单/40-自绘菜单核心与模块接口设计.md) | `ui_core` + `host_svc` + page7 适配层设计 |
| [41-自绘菜单模块接口说明](docs/40-UI与菜单/41-自绘菜单模块接口说明.md) | Host ABI v7、服务表、控件原语与模块开发手册 |
| [42-自绘模块动态加载与解耦方案](docs/40-UI与菜单/42-自绘模块动态加载与解耦方案.md) | `.7CM` 动态加载、资源配额与模块接入规范 |
| [43-动态菜单与page7直列入口方案](docs/40-UI与菜单/43-动态菜单与page7直列入口方案.md) | page7 直列容量、hub 兜底与热插拔 |
| [46-LUT架构划分与基座边界方案](docs/40-UI与菜单/46-LUT架构划分与基座边界方案.md) | 基座/模块拆分边界与迁移结果 |
| [47-LUT选择与LUT管理说明](docs/40-UI与菜单/47-LUT选择与LUT管理说明.md) | `LUTSEL`/`LUTMGR` 加载策略、`look.conf` 契约、选择/微调/包管理语义 |
| [03-常驻链与UI注入](docs/20-设备与注入链/03-常驻链与UI注入.md) | preload/boot、page7、通用 VIEW 壳与注入参数 |

### 模块与组件说明

| 文档 | 组件 / 模块 |
|---|---|
| [src/zvc\_boot/README.md](src/zvc_boot/README.md) | 预加载器 + 启动器：门控、guard/journal、page7 与 VIEW 壳注入 |
| [src/ui\_core/README.md](src/ui_core/README.md) | UI 核心：路由/生命周期、控件原语、模块注册表、`.7CM` 装载器、原生钩子与命令页 |
| [src/host\_svc/README.md](src/host_svc/README.md) | 通用 Host 服务：FS/TIME/IPC/LOG/SD/KMOD/MEM/HOOK 服务注册表 |
| [src/mods/README.md](src/mods/README.md) | SD `.7CM` 动态模块索引与接入/部署约定 |
| [src/page7\_menu/README.md](src/page7_menu/README.md) | 第 7 页签菜单载荷：分片落点、动态入口、标题/图标/分隔线、恢复点 |
| [src/lut\_view\_v2/README.md](src/lut_view_v2/README.md) | 通用 VIEW 转发壳：五站点薄转发、deferred preload 与通用路由状态 |
| [src/mods/lutsel/README.md](src/mods/lutsel/README.md) | `LUTSEL.7CM`：活动包/FL4/catalog、原生选择器五站点注入、微调与记忆 |
| [src/mods/lutmgr/README.md](src/mods/lutmgr/README.md) | `LUTMGR.7CM`：SD/缓存/收件箱包管理、三页签管理页、`look.conf` 原子写 |
| [src/mods/lcd\_cal/README.md](src/mods/lcd_cal/README.md) | `LCDCAL.7CM`：LCD 校准 HUD、SD 持久化与按键/帧泵生命周期 |
| [src/mods/wifi\_shell/README.md](src/mods/wifi_shell/README.md) | `WIFI.7CM`：Wi-Fi Shell 管理页（状态/网络/操作/端口/功能），经 FS/IPC 服务访问守护进程 |
| [src/fl4\_kmod/README.md](src/fl4_kmod/README.md) | FL4 内核模块：7 个色彩补丁站点、双缓冲发布、v2 三组色度与 FD 通道 |
| [src/sd\_import/README.md](src/sd_import/README.md) | SD 数据层：固件 Fsys 枚举/读写/流式拷贝与包解析辅助 |

### 色彩、训练与 look 包

| 文档 | 说明 |
|---|---|
| [25-A7C-v2-look包数据规格](docs/30-色彩与训练/25-A7C-v2-look包数据规格.md) | `ZVLOOK01` v1/v2 容器、条目字段、`coef24`、识别码与标定换算 |
| [26-训练管线与标定统一笔记](docs/30-色彩与训练/26-训练管线与标定统一笔记.md) | A7C 训练入口、目标输入域、白点/锚点、路线与验收口径 |
| [31-训练管线色彩科学审计](docs/30-色彩与训练/31-训练管线色彩科学审计-2026-12-15.md) | 训练/标定管线审计结论与差异来源 |
| [training/README.md](training/README.md) | 训练管线：四管道前向模型、拟合/标定入口与离线测试 |
| [tools/look/README.md](tools/look/README.md) | look 包工具：打包、v1→v2 升级、A7C 标定、上游包转换与校验 |
| [looks/README.md](looks/README.md) | look 包版本记录：正式包、历史版本、MD5/识别码与回退 |

## 兼容性与已知限制

- **仅支持 A7C 固件 2.02**（`39119_07.2025061901`）；2.03 的 `libObj.so` 中项目使用的 7 个入口已核对为字节一致，但整链尚未实机验证，请勿直接套用 2.02 的地址与字节。
- **PP 互斥尚未实现**：使用自定义 LUT 时请手动将「图片配置文件（PP）」设为关。
- **deferred preload**：冷开机不进设置菜单时 `libzvc_preload.so` 不会提前映射，`LUTSEL`/FL4 也不加载；首次打开菜单后才完成五站点注入与活动包应用。
- **SD 依赖**：`zvc_fl4.ko` 与回退包只从 `B:/7CM/LUTSEL/` 读取；缺失时 LUT 功能保持原厂关闭态，但基座、原厂 UI 与其他模块正常。SD 包库与 `.7CM` 模块位于 `B:/7CM/`。
- **Wi-Fi 依赖**：`WIFI.7CM` 只提供管理 UI，需机内 `wifi_shell` 守护进程提供状态目录与 IPC 通道。
- **LCD 校准**：只改显示页运行期内存并持久化到 SD `B:/7CM/LCDCAL.CFG`，不落 flash；重启后由模块自动恢复已保存配置。
- **仓库不含索尼固件、厂商二进制和设备命令通道**；构建需要自行准备 `source/` 下的固件文件。

## 仓库结构

- `src/`：预加载器与启动器、FL4 内核模块、第 7 页签与通用 VIEW 壳、UI 核心（`ui_core`）与通用 Host 服务（`host_svc`）、4 个 SD `.7CM` 动态模块（`mods/`）、三语语言表、SD/Fsys 数据层与构建期站点表。
- `tools/`：安装/持久化/运行期/卸载/诊断/发布打包、look 包与站点校验、离线测试与 `testdata/`；`tools/look/` 为打包、v1→v2 升级、A7C 标定与上游包转换工具。
- `looks/`：默认滤镜包与历史版本；`training/`：四管道训练与前向标定管线（本地开发目录）。
- `prebuilt/`（发布包附带）：4 个持久化载荷与 `manifest.json`，`prebuilt/sd/7CM/LUTSEL/` 为 SD 选择器运行文件（`zvc_fl4.ko`、默认单包 `a7c_looks.bin`）；源码仓库本身不跟踪。
- `INSTALL.md` / `AGENTS.md` / `README.md`：安装、开发与项目说明。
- `docs/`、`training/`、`tmp/`、`baseline/`、`reports/`：仅本地开发分支使用，不随公开快照与发布包同步。

## 致谢与许可证

| 类别 | 项目 / 贡献者 | 参考与贡献 |
|---|---|---|
| 架构与容器格式 | [dino2048/ZV-E10-Custom-LUT](https://github.com/dino2048/ZV-E10-Custom-LUT) | `ld.so.preload` → boot → 内核模块的常驻链思路、`ZVLOOK01` 容器、四管道算法与安装/回滚语义 |
| 色彩科学与目标源 | [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge) | Sony Creative Look DXO cube 目标源、成像管线步骤与色彩域对照 |
| USB 服务模式协议 | [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) | 索尼固件与 USB 服务协议研究；`pmca_control.py` 作为 `svc` 传输的参考实现 |
| 默认滤镜来源 | 项目内离线拟合管线 | Sony 8 款对齐 Creative Look DXO cube，富士 8 款对齐 sRGB cube，理光 2 款对齐 GR III DCP |

本项目以 **GNU General Public License v3.0（GPL-3.0）** 发布，全文见 [LICENSE](LICENSE)。第三方固件、厂商二进制与商标归其各自权利人所有。

二次开发（AI 代理或自动化工具）请先读 [AGENTS.md](AGENTS.md)：仓库地图、构建链、运行期拓扑、ABI 与不变量都在那里。

## 免责声明

> **本项目为非官方研究项目，与索尼（Sony）无任何隶属、授权或合作关系。使用本项目的全部风险由使用者自行承担。**
>
> - 本项目按 **GPL-3.0** 许可“按原样”提供，不附带任何明示或暗示的担保，包括但不限于适销性、特定用途适用性与不侵权担保。
> - 安装会向相机 `/setting/zvc` 写入载荷，并向 `/etc/ld.so.preload` 追加开机入口；运行期还会改写成像进程内存。异常时可能导致相机重启、菜单异常、功能故障甚至无法正常启动。
> - 请仅在自己拥有或已获得机主明确同意的相机上安装。因使用本项目造成的设备损坏、数据丢失、保修失效或其他损失，作者不承担责任。
> - 仓库**不包含**索尼固件、厂商二进制，也**不提供**获取设备侧命令通道的方法。请遵守当地法律法规与索尼的软件许可条款。
> - 安装前请阅读 [INSTALL.md](INSTALL.md)，并确认你已有可用的 Wi-Fi 或 USB 服务模式通道。
