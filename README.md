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

## 核心特性

- **原生菜单集成**：菜单入口在**设置菜单第 7 个页签**（旧版嫁接在「创意风格」第 14 页的方案已退役），页签内为「LUT选择 / LUT刷新」两行，不替换系统 UI。
- **18 个可见槽位**：面板为「关闭 + 18 款」，槽名随滤镜包更新，支持 UTF-8 名称与稳定的 `look_id`。
- **七项独立微调**：对比度、高光、阴影、褪色、饱和度、锐度、强度；每槽独立保存。其中锐度直接调用原厂「创意风格」锐度控件，因此幅度只有 **±5**。
- **相机原生 ISP 处理**：3×3 矩阵、8 项色度系数（v2 包为 24 项动态三组）、96 点预览／照片 Gamma、405 节点色彩网格共同作用，机内不运行 `.cube`。
- **持久化与运行期双流程**：持久化安装写开机预加载；运行期激活只对本次开机生效，重启即恢复原厂。
- **Wi-Fi / USB 热导入**：不重启即可换滤镜包，只写 `/tmp`，重启后回到已安装的滤镜包；导完进菜单按「LUT刷新」即生效，按 OK 后结果直接显示在该行右侧（刷新成功 / 已是最新 / 未找到），不弹二级菜单。
- **安全与回滚**：安装清单、启动门禁、启动守卫、逐文件回滚、`a7c.disable` 软禁用与完整卸载。

## 当前状态

- **预置滤镜包已换为 v17 混合基线**（`prebuilt/a7c_looks.bin`，39696 B，MD5 `7ddbe3d5112a52c777767e9a8105d576`，源文件 `looks/a7c_retrained18_newsrc_v17_hybrid_v2-1215-601b20c6.bin`）：18 槽、v2 容器 24 项动态色度（base / Δ1 白炽灯 / Δ2 阴影），按机身原生色度自动选组以适配白平衡；槽 1–8 取 v14 配方，槽 9–16 为 v17 新源富士（lichtzeichner / Seim / MTriton / Stuart 目标源），槽 17/18 为 v17 理光 GR。
- **富士目标源重训**：富士 9–16 换用新目标源重训，改善旧版暗部压死与反差过大；`looks/` 仅保留该基线包，旧候选包已移出仓库。
- **ISO 低于 100 的曝光异常已修复**（2026-12-11）：look 曲线改为重锚到相机原生 tone 曲线，ISO 50/80 的成片亮度恢复正常且与 look 互不干扰。
- **菜单入口迁到设置菜单第 7 页签（12-13）**：不再是旧版「创意风格」第 14 页的嫁接，两行为「LUT选择 / LUT刷新」，`LUT刷新` 按 OK 直接显示结果；微调里的锐度复用原厂创意风格锐度控件，幅度 ±5。
- **仅支持固件 2.02**；2.03 尚未完成整链实机验证。
- **一键安装入口**：`tools/setup.py` 提供只读体检、持久化安装、运行期激活与清理。

## 测试安装

### - 本项目因涉及设备内部储存写入及开机配置修改，异常时可能导致重启或无法正常启动，仅建议有备份恢复能力再尝试测试，风险自负。

完整的前置条件、构建、安装、冷启动验收、换滤镜、恢复与 AI 安装说明见 **[INSTALL.md](INSTALL.md)**。若已有匹配固件 2.02 的 `prebuilt/`，可直接按其中的快速安装开始；没有则先按构建章节准备固件。

- 完整安装 ——写 `/setting/zvc` 与 `/etc/ld.so.preload`，需手动关机再开机
- **测试安装** —— 只写 `/setting/zvc`，不写 preload，仅当前这次开机生效（拔电池就失效）
- 清理恢复 —— 删除安装载荷与 preload 行，回到原厂状态 |

开始前请确认：

- 机型为 **ILCE-7C**，固件为 **2.02**（`/version.txt` 含 `39119_07.2025061901`）。
- 已有 Wi-Fi（TCP 7777）或 USB 服务模式命令通道；USB 首次使用需先处理 libusb 驱动，见 [INSTALL 第 1 节](INSTALL.md#1-前置条件)。
- **PP 互斥尚未实现**：使用自定义 LUT 时请手动将「图片配置文件（PP）」设为关。

持久化安装不刷写固件，也不修改只读分区；完整写入清单与回滚语义见 [INSTALL 的写入位置说明](INSTALL.md#持久化安装写入哪些位置)。

## 机内使用

<p align="center">
  <img src="picture/menu1.jpg" alt="在设置菜单第 7 页签选择 LUT选择" width="48%">
  <img src="picture/menu2.jpg" alt="进入后选择滤镜并查看预览" width="48%">
</p>
<p align="center"><sub>左：「LUT选择」入口；右：进入后选择滤镜并查看预览（示例）</sub></p>

- **打开面板**：`MENU` → 设置菜单第 7 页签 → 「LUT选择」→ 进入菜单。
- （一个小问题）无法选到「LUT选择」？按 MENU 关闭菜单重新打开就会正常。
- **热导入后刷新**：把新包推到 `/tmp` 后，选「LUT刷新」按 OK，结果直接显示在行右侧（不弹「关闭/取消」副菜单）。
- **选择滤镜**：面板第 1 项为「关闭」，其后为 18 款滤镜；滚动选择时实时下发预览。按「确定」才生效。
- **七项微调**：按「确定」提交并保存；按 `MENU`、半按快门或左键取消本次修改并回滚到已保存值。锐度按槽保存（**±5**，调用原厂「创意风格」锐度控件，所以幅度不能像普通锐化那样更大），选「关闭」时恢复原厂锐度。

## 滤镜与色彩

相机不在机内加载 `.cube`。电脑端先标定 A7C 的前向色彩模型，再把目标风格拟合为 ISP 可直接读取的参数，打包为 `ZVLOOK01`，开机时灌入 catalog，由内核模块在四个站点接管。

请合理预期还原度：

- **硬件上限**：A7C 属于 BIONZ X 三代机，只有一组静态 3×3 矩阵，表达能力主要依赖 Gamma 与 405 节点网格，整体弱于四代机（BIONZ XR）的分区扩展矩阵。
- **拟合近似**：默认 18 款只是对目标风格的近似；传感器、测光、白平衡与图像管线差异都会带来偏差，无法与真正的富士、理光相机或目标 LUT 完全一致。

### 默认 18 款

| 组                  | 槽位    | 名称                                                                                         |
| ------------------ | ----- | ------------------------------------------------------------------------------------------ |
| Sony Creative Look | 1–8   | ST / PT / NT / FL / FL2 / FL3 / IN / SH                                                    |
| Fujifilm           | 9–16  | ClassicChrome / ClassicNeg / NostalgicNeg / Astia / Velvia / ProNegHi / ProNegStd / Provia |
| Ricoh GR III       | 17–18 | GR\_Positive / GR\_Negative                                                                |

### 关于训练

> **训练管线现状**：已在另一套代码基上另行搭建训练管线，精度尚未确认，暂不随仓库发布；仓库内 `training/` 属旧管线，**暂时保留但不再维护**。需要自行训练可参考 zve10 custom lut 项目的训练部分。

默认 18 款由 A7C 四段拟合流水线生成。v5 相对 v4 的配方矩阵、gamma 与 8 项色度系数均未变，只重拟合了第 4 段 405 节点网格：在查表前先做一次固定参数的色度压扩（a≈0.26、k≈2.73），抑制高饱和段的色度过冲。分组离线 ΔE00：Sony 0.50–0.88、富士 0.30–0.51、理光 0.40 / 0.41。训练目录、白点约定与各代指标见 [`training/README.md`](training/README.md)。

### v2（24 项动态色度）落地（2026-12-08）

- **容器升级**：`ZVLOOK01` 升到 version 2，条目 2204 B（v1 为 2156 B），新增 24×int16 的 `coef24`；模块槽包 2096 B。v1 旧包仍可用。
- **三组色度**：`coef24 = base[8] + Δ1[8] + Δ2[8]`（基准 / 白炽灯 / 阴影）；每帧读取机身原生 8 项色度，与参考模板算 L1 距离，最近者胜出（边际 16）。
- **参考态等价**：参考态下输出与 v1 的 8 项逐字节相同，原有配方的颜色不因升级改变。
- **mask 位**：`0x1` 矩阵、`0x2` 色度、`0x4` Gamma、`0x8` 网格、`0x10` 自适应、`0x20` 三组；`0x10` 与 `0x20` 互斥（同时置位报 `-EINVAL`），`0x2f` 为四路 + 三组。
- **持久开关**：启动时灌入 v2 包并提交后自动写 `MASK=0x2f`，每次开机重放；`/setting/zvc/a7c.notri` 存在时只开四路（退回固定 8 项，包仍为 v2）。面板没有开关。
- **标定向量**：参考向量与 Δ1/Δ2 是 A7C 本机实测值（`tools/look/a7c_calibration.json`、`src/fl4_kmod/dyn_look.h`），换机型或固件须考虑重测。
- **包与生成**：当前基线包 `looks/a7c_retrained18_newsrc_v17_hybrid_v2-1215-601b20c6.bin`（39696 B，MD5 `7ddbe3d5…`），即 `prebuilt/a7c_looks.bin`；由 `new_training_v11` 管线按槽生成（槽 1–8 取 v14、槽 9–18 取 v17）后放入 prebuilt，换包后运行 `python -B tools/make_prebuilt.py --refresh` 重封 manifest。
- **验证状态**：格式与离线 27 项单测（`tools/test_look_v2.py`）全绿，三态读回 `delta=0/1/2` 符合预期，v1 兼容通过；逐槽、色卡三光源、长时稳定、取景/直出对比等实拍项尚未做。

## 兼容性与已知限制

- **仅支持 A7C 固件 2.02**（`39119_07.2025061901`）。2.03 的 `libObj.so` 中项目使用的 7 个入口已核对为字节一致，但整链尚未实机验证，请勿直接套用 2.02 的地址与字节。
- **菜单注入行为两行（LUT选择 / LUT刷新）**；「LUT刷新」只在本次开机首次导入后可用，重启回到已安装包。
- **仓库不含索尼固件、厂商二进制和设备命令通道**；构建需要你自行准备 `source/` 下的固件文件。

## 文档

| 文档                       | 说明                             |
| ------------------------ | ------------------------------ |
| [INSTALL.md](INSTALL.md) | 安装、构建、冷启动验收、热导入、停用恢复与 AI 安装    |
| [AGENTS.md](AGENTS.md)   | 面向 AI 代理与开发者的仓库地图、构建链、ABI 与不变量 |

组件级说明在源码目录内：

| 文档                                                       | 组件                                    |
| -------------------------------------------------------- | ------------------------------------- |
| [src/zvc\_boot/README.md](src/zvc_boot/README.md)        | 预加载器 + 启动器：门控、guard / journal、菜单与面板注入 |
| [src/fl4\_kmod/README.md](src/fl4_kmod/README.md)        | 内核模块 + 控制工具：四个色彩站点、双缓冲发布、FD 通道        |
| [src/page7\_menu/README.md](src/page7_menu/README.md)    | 菜单载荷：设置菜单第 7 页签、五分片落点、钩子与恢复点          |
| [src/lut\_view\_v2/README.md](src/lut_view_v2/README.md) | 面板载荷：原生面板接管、提交 / 取消语义                 |
| [src/sd\_import/README.md](src/sd_import/README.md)      | SD 热导入（预留）：FAT32 只读层与 ZVLOOK01 校验     |

## 仓库结构

- `src/`：预加载器、启动器、内核模块、菜单与面板载荷、SD 导入预留层、构建期站点表。
- `tools/`：`setup.py` 交互式安装、`persist.py` 持久化、`runtime.py` 运行期、热导入、构建与打包。
- `looks/`：当前基线滤镜包（v17 混合包）。
- `prebuilt/`：预编译载荷（`a7c_looks.bin` 即当前 v2 滤镜包）与安装清单。
- `training/`：A7C 四段拟合与重训流水线，说明见 [training/README.md](training/README.md)。
- `docs/`：原理、站点、验收与训练笔记（仅本地开发分支，不随发布同步）。
- `INSTALL.md` / `AGENTS.md` / `README.md`：安装、开发与项目说明。

## 致谢与许可证

| 类别         | 项目 / 贡献者                                                                    | 参考与贡献                                                                    |
| ---------- | --------------------------------------------------------------------------- | ------------------------------------------------------------------------ |
| 架构与容器格式    | [dino2048/ZV-E10-Custom-LUT](https://github.com/dino2048/ZV-E10-Custom-LUT) | `ld.so.preload` → boot → 内核模块的常驻链思路、`ZVLOOK01` 容器、四管道算法与安装 / 回滚语义        |
| 色彩科学与目标源   | [751K/sony-look-bridge](https://github.com/751K/sony-look-bridge)           | Sony Creative Look DXO cube 目标源、成像管线步骤与色彩域对照                             |
| USB 服务模式协议 | [ma1co/Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE)                 | 索尼固件与 USB 服务协议研究；`pmca_control.py` 作为 `svc` 传输的参考实现                      |
| 默认滤镜来源     | 项目内 `training/` 管线                                                          | Sony 8 款对齐 Creative Look DXO cube，富士 8 款对齐 sRGB cube，理光 2 款对齐 GR III DCP |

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
