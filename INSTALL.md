# A7C Custom LUT 安装指南

> **开发中，未完成。** 本项目是把 **ZV-E10-Custom-LUT** 移植到 Sony A7C（ILCE-7C，固件 2.02）的实验项目，目前仍在测试与验证，尚未达到可日常使用的程度。

面向 Sony A7C（ILCE-7C，固件 2.02）的构建、安装、验收、换滤镜与恢复说明。项目概览见 [README.md](README.md)，二次开发见 [AGENTS.md](AGENTS.md)。

> **安装前请读**
> 这是非官方研究项目，与索尼无隶属关系。请仅在自己的相机或经机主同意的相机上安装。
> 安装会向 `/setting/zvc` 写入载荷，并向 `/etc/ld.so.preload` 追加开机入口；运行期还会改写成像进程内存。异常时可能导致相机重启、菜单异常或无法正常启动。
> 本项目不刷写固件，也不修改相机只读的 `/`、`/usr` 分区。仓库不包含索尼固件、厂商二进制，也不提供获取设备侧命令通道的方法。

## 安装方式一览

| 方式    | 命令                      | 写入范围                                   | 生效时机      |
| ----- | ----------------------- | -------------------------------------- | --------- |
| 交互式菜单 | `python tools/setup.py` | 按所选动作决定                                | 按所选动作决定   |
| 只读体检  | `--mode check`          | 不写入相机                                  | —         |
| 持久化安装 | `--mode install`        | `/setting/zvc` + `/etc/ld.so.preload`  | 手动关机再开机   |
| 运行期激活 | `--mode runtime`        | `/setting/zvc`（不写 preload）             | 仅当前这次开机   |
| 一键清理  | `--mode cleanup`        | 删除 `/setting/zvc`、preload 行与 `/tmp` 残留 | 关机再开机后回原厂 |

安装、运行期激活和清理在执行前都会先做一轮只读扫描，并打印风险提示；默认需要输入 `yes` 才继续。`--yes` 只适合你已完全确认的自动化场景，不建议在首次安装或 AI 协助时使用。

## 快速安装（使用 prebuilt）

如果 `prebuilt/` 中已有与固件 2.02 匹配的预构建载荷，可以跳过固件解包与编译，直接按下面执行。首次使用 USB 服务模式前，请先按第 1 节处理 libusb 驱动。

1. 确认 `prebuilt/` 中存在 `manifest.json`、`a7c_looks.bin` 等载荷；缺失时转到第 2 节自行构建。
2. 安装 Python 依赖：

```bash
python -m pip install -r requirements.txt
```

3. 只读体检，不写入相机：

```bash
python tools/setup.py --mode check                # USB 服务模式
python tools/setup.py --mode check --ip <相机IP>   # Wi-Fi
```

4. 持久化安装（会提示风险，输入 `yes` 确认）：

```bash
python tools/setup.py --mode install               # USB 服务模式
python tools/setup.py --mode install --ip <相机IP>  # Wi-Fi
```

5. **重启相机**：使用 `busybox reboot -f`（强制重启，不等待 `im.elf` 退出），或手动关机再开机。
6. 按 `MENU` 进入设置菜单，切到第 7 个页签（最右侧），确认「LUT选择」能打开面板。

后续换滤镜、临时试用与恢复见第 6、7 节。

## 持久化安装写入哪些位置

本项目不刷写固件，也不修改相机只读的 `/`、`/usr` 分区。持久化安装只做两件事：把载荷放进可写的 `/setting/zvc/`，再向 `/etc/ld.so.preload` 追加一行开机入口。相机开机后由这行配置拉起预加载器，菜单与成像改动在运行内存中生效。

| 写入位置 / 文件 | 作用 |
| --- | --- |
| `/etc/ld.so.preload` | 追加本项目一行开机入口，保留已有其他行 |
| `/setting/zvc/libzvc_preload.so` | 开机入口：45 秒门控、单次 claim、在 `/setting/zvc` 拉起启动器 |
| `/setting/zvc/zvc_boot.elf` | 启动器：校验载荷长度与 CRC、门禁、守卫、journal 回滚、注入菜单与面板 |
| `/setting/zvc/zvc_fl4.ko` | 成像模块：在四个调用点接管矩阵／色度、预览 Gamma、照片 Gamma、色彩网格 |
| `/setting/zvc/page7.bin` | 菜单载荷：设置菜单第 7 页签，两行 `LUT选择` / `LUT刷新` |
| `/setting/zvc/lut_view.bin` | 面板载荷：18 槽选择、实时预览与七项微调 |
| `/setting/zvc/a7c_looks.bin` | 滤镜包：默认 `a7c_retrained18_newsrc_v17_hybrid_v2-1215-601b20c6`（18 款，v2 容器），升级默认保留 |
| `/setting/zvc/zvc.cfg` | 微调配置：`ZVCA` v1，268 B，逐槽持久化，升级默认保留 |
| `/setting/zvc/install.json` | 安装清单：文件列表（逐文件 md5）、备份与回滚信息 |
| `/setting/zvc/a7c.disable` | 软禁用标记：存在时预加载器直接放行，不注入 |

冷启动后若 boot 连续两次进入启用阶段但未完成，启动守卫会在后续启动跳过激活。停用、卸载与恢复步骤见第 7 节。

## 1. 前置条件

- 机型必须是 **ILCE-7C**。
- 固件必须是 **2.02**，设备 `/version.txt` 应包含 `39119_07.2025061901`。
- 电脑需要 **Python 3.9+**。
- 已有可用的设备命令通道，二选一：
  - **Wi-Fi 命令代理**：TCP 7777 的 RUN/PUSH 代理，通过 `--ip` 或环境变量 `CAM_IP` 指定地址。
  - **USB 服务模式终端**：需要本机已有 Sony-PMCA-RE 的 `pmca_control.py`，用 `--transport svc` 指定；`auto` 在无 IP 时会自动选择。
- 其他固件会被门禁或启动守卫拒绝，**不要**把为 2.02 推导的地址与字节套用到其他版本。

**USB 服务模式首次使用：处理 libusb 驱动**

首次让相机进入服务模式前，需要先给相机的 USB 接口绑定 libusb 驱动，否则主机端的 `pmca_control.py` 可能看不到服务态设备，表现为切换超时或设备掉线。

Windows 使用 [Zadig](https://zadig.akeo.ie/)：

1. 打开 Zadig，勾选 `Options → List All Devices`。
2. 为相机的两个 USB 身份安装 **`libusb-win32`** 驱动：
   - 大容量存储接口：A7C 为 `054C:0D29`；相机以「大容量存储」模式连接电脑时出现。
   - 服务接口：A7C 为 `054C:0336`；首次切换到服务模式后才会出现。若首次切换超时，先在 Zadig 中给 `054C:0336` 安装 `libusb-win32`，再重新插拔相机并重试。
3. 安装后相机不再作为普通 U 盘挂载。需要恢复普通存储功能时，在 Windows **设备管理器 → libusb-win32 devices** 中右键相机 → **卸载设备**（勾选「尝试删除此设备的驱动程序」），再重新插拔相机，让系统恢复默认驱动。
4. 若 PyUSB 提示找不到 `libusb0.dll`，可把环境变量 `LIBUSB0_PATH` 指向本机已安装驱动的 DLL 完整路径；不要把其他机器的 DLL 复制进仓库。

Linux 需要安装 `libusb`，并按参考文档的脚本处理 Python 环境与设备权限。完整步骤与截图级说明见 [zv-e10-toolkit 的 USB 服务模式说明](https://github.com/dino2048/zv-e10-toolkit/blob/main/linux/README.zh-CN.md)；该文档以 ZV-E10 为例，A7C 的 PID 以 Zadig 或设备管理器中实际显示为准。

USB 服务模式每条命令约 10 秒，完整持久化安装会明显更慢。交互式入口（`python tools/setup.py`）启动时会先让你选择通道：`1) USB 服务模式`（默认，直接回车）或 `2) Wi-Fi`（输入 IP，或直接回车复用已有的 `--ip` / `CAM_IP`）；有 Wi-Fi 通道时建议选 `2`。

## 2. 准备固件或构建载荷

如果 `prebuilt/` 中已有与固件 2.02 匹配的预构建载荷，可以跳过本节，直接按快速安装或第 3 节开始；只有需要自行构建时才继续。

```bash
python -m pip install -r requirements.txt
```

ARM 交叉工具链二选一：设置 `ZVC_ZIG` 指向 `zig`（推荐），或设置 `ZVC_ARM_TOOLCHAIN` 指向 `arm-none-eabi-*`。

发布仓库不附带固件，也不跟踪 `prebuilt/`。请自行解包 A7C 2.02 固件，把下列文件放到项目根目录的 `source/`（该目录仅用于本地构建，不随发布同步）：

```text
a7c_custom_lut/source/
├─ av-cam.bin                     # 0700_part_image/dev/nflasha3_unpacked/av-cam.bin
├─ viewUnified2.so                # 0700_part_image/dev/nflasha15_unpacked/lib/viewUnified2.so
├─ string_simplifiedchinese.uxc   # 0700_part_image/dev/nflasha15_unpacked/share/app/string_simplifiedchinese.uxc
└─ libObj.so                      # 可选，仅用于入口对照；缺失时跳过
```

然后全量重建并组装 `prebuilt/`：

```bash
python tools/build_all.py --prebuilt
```

`build_all.py` 会按依赖顺序清空并重建 5 个模块，再校验 `zvc_boot.elf` 内嵌的 bytes+CRC 与三个运行载荷是否一致。某个模块在 boot 之后被单独重建时，门禁校验会直接报错，不会产出“能装但会被设备守卫拒绝”的包。

## 3. 只读体检

先做一次只读检查，不写入相机：

```bash
python tools/setup.py --mode check                # USB 服务模式
python tools/setup.py --mode check --ip <相机IP>   # Wi-Fi
```

`--mode check` 会先扫描 `/version.txt`、`/setting/zvc`、preload、模块与临时残留，再报告结果。安装、运行期激活和清理在执行前也会先做同一轮只读扫描。如需留存现场，可运行 `python tools/persist.py status --output diag.json`（按通道追加 `--ip`）。

也可以不带参数运行 `python tools/setup.py`：先选择通道（默认 USB），再查看扫描结果，最后选择操作。会话中可用菜单 `5) 切换连接通道` 随时切换 USB / Wi-Fi。该菜单要求交互式终端；在 AI Agent、CI 等非交互环境会直接退出，请改用 `--mode`。

## 4. 持久化安装

```bash
python tools/setup.py --mode install               # USB 服务模式
python tools/setup.py --mode install --ip <相机IP>  # Wi-Fi
```

常用参数：

| 参数                            | 说明                                               |
| ----------------------------- | ------------------------------------------------ |
| `--transport auto\|wifi\|svc` | 传输方式；`auto` 有 IP 走 Wi-Fi，否则走 USB 服务模式；交互式菜单的选择优先 |
| `--ip <IP>` / `CAM_IP`        | Wi-Fi 命令代理地址                                     |
| `--payload-dir <dir>`         | 载荷目录，默认 `prebuilt/`                              |
| `--replace-bundle`            | 用随附滤镜包覆盖机内 `a7c_looks.bin`；默认保留用户包               |
| `--yes`                       | 跳过输入 `yes` 的人工确认                                 |

持久化安装会先打印风险提示，要求输入 `yes` 才继续；`--yes` 仅用于你已完全确认的自动化场景。安装会逐文件比对后只改写有差异的载荷；全部一致时不做任何写入。写入失败会按备份逐文件回滚。

USB 服务模式写入时会打印逐文件进度条；相机在此期间反复在相册（MTP）与服务模式之间切换属正常现象，请勿拔线或断电。`/setting/zvc/backup-<tx>` 只保存本次被覆盖文件的旧版本用于回滚，下一次安装或清理会删除。

安装完成后**重启相机**（`busybox reboot -f` 或手动关机再开机）。

## 5. 冷启动验收

开机后按 `MENU` 进入设置菜单，切到第 7 个页签，应看到两行：

```text
LUT选择     [调整 / 取消]
LUT刷新     [执行，右侧显示结果]
```

确认「LUT选择」能打开 LUT 面板，且第 1 项为「关闭」、其后 18 款名称正常；对「LUT刷新」按 OK 应直接在该行右侧显示结果、不弹「关闭/取消」副菜单。

## 6. 换滤镜与临时试用

热导入只写 `/tmp`，不修改持久化安装；重启后自动回到机内已安装的滤镜包。推送完成后到 `MENU`
设置菜单第 7 页签选「LUT刷新」并按 OK，行右侧直接显示「刷新成功 / 已是最新 / 未找到」（不弹副菜单）；同一开机周期只接受一次导入。Wi-Fi 通道：

```bash
python tools/runtime.py import looks/a7c_retrained18_newsrc_v17_hybrid_v2-1215-601b20c6.bin --transport wifi --ip <相机IP>
```

USB 服务模式（需要本机已有 `pmca_control.py`）：

```bash
python tools/runtime.py import looks/a7c_retrained18_newsrc_v17_hybrid_v2-1215-601b20c6.bin --transport svc
```

运行期激活适合临时试用：它会把载荷写入 `/setting/zvc`，但不写 `/etc/ld.so.preload`，仅当前这次开机生效；要求当前不存在 zvc preload 行，重启后恢复原厂 UI。

```bash
python tools/setup.py --mode runtime --ip <相机IP>
```

## 7. 停用与恢复

软禁用：创建标记后手动关机再开机，预加载器直接放行。

```bash
touch /setting/zvc/a7c.disable
```

完整清理：先预览将删除的内容，再确认执行。清理会删除整个 `/setting/zvc`（含 `zvc.cfg`、`a7c_looks.bin` 与全部备份），并移除 preload 行，**不可撤销**；执行前会打印清单并要求输入 `yes`。

```bash
python tools/setup.py --mode cleanup --ip <相机IP>
```

等价的底层命令：

```bash
python tools/persist.py verify --expect-version 39119 --transport wifi --ip <IP>
python tools/persist.py install --payload-dir prebuilt --transport wifi --ip <IP>
python tools/persist.py status --output diag.json --transport wifi --ip <IP>
python tools/persist.py uninstall --purge --dry-run --transport wifi --ip <IP>
python tools/persist.py uninstall --remove-preload --transport wifi --ip <IP>
python tools/persist.py uninstall --purge --transport wifi --ip <IP>
```

## 8. 故障处理

- 若相机已无法正常启动，避免反复重启。启动守卫会在连续两次未完成后跳过激活。
- 相机能连上时，先执行 `status` 或 `uninstall --purge --dry-run` 核对现状，再决定清理步骤。
- 需要重启时请手动关机再开机。
- 卸载或移除预加载行后，冷启动即可恢复原厂菜单与成像行为。

## 9. 用 AI Agent 协助安装

适用于 Codex、Claude Code、Cursor 等能读写仓库并执行终端命令的 AI 助手。AI 只能协助执行仓库里的工具，**不能**替你准备固件或命令通道，也不能替你承担安装风险。

### 9.1 开始前

- 确认机型为 **ILCE-7C**、固件 **2.02**（`/version.txt` 含 `39119_07.2025061901`）。
- 优先使用现成 `prebuilt/`：若目录内已有 `manifest.json` 与完整载荷，可跳过固件解包、ARM 工具链和编译，直接从只读体检开始；只有缺失时才按第 2 节构建。公开仓库不附带固件与预编译包，**不要**让 AI 从第三方下载固件或 `prebuilt/`。
- 准备 Wi-Fi（TCP 7777）或 USB 服务模式通道；USB 需要本机已有 Sony-PMCA-RE 的 `pmca_control.py`。
- 若使用 USB，首次进入服务模式前必须完成 libusb 驱动绑定：Windows 用 Zadig 给 `054C:0D29` 与 `054C:0336` 安装 `libusb-win32`，详见第 1 节。让 AI 提示你操作，**不要**让 AI 自动安装或替换 USB 驱动。
- AI 的终端通常不可交互：不要运行无参数的 `python tools/setup.py`，改用 `--mode check|install|runtime|cleanup`。
- 不要在提示词里要求 AI 加 `--yes`；AI 应先报告风险，等你确认后再执行。
- AI 必须能访问相机所在的 USB 或 Wi-Fi 网络；云端 Agent 无法直连时，让它只生成命令和检查步骤，由你在本地终端执行。

### 9.2 可直接复制的提示词

```text
请先阅读 README.md、INSTALL.md 和 AGENTS.md，按其中的安全约束，协助我在 Sony ILCE-7C（固件 2.02，/version.txt 应包含 39119_07.2025061901）上安装 A7C Custom LUT。

开始前先做只读检查：
1. 确认当前目录是仓库根目录、Python 3.9+ 与依赖可用；如果 prebuilt/ 完整，跳过固件解包与 ARM 工具链检查，不要运行 build_all.py；
2. 检查 prebuilt/ 与 manifest.json 是否存在；存在就直接使用，缺失才按 INSTALL.md 第 2 节指导我构建，不要从第三方下载固件或预编译包；
3. 询问我使用 USB 服务模式还是 Wi-Fi。若选 USB，先让我按 INSTALL.md 第 1 节用 Zadig 给 054C:0D29 和 054C:0336 安装 libusb-win32，并确认 pmca_control.py 路径；首次切换若超时，提醒我重新插拔后再试。若选 Wi-Fi，确认相机 IP；
4. 运行 python tools/setup.py --mode check（或 python tools/persist.py status）核对机型、版本、通道和现有安装，把结果告诉我。

写入前必须先向我说明：持久化安装会写 /setting/zvc 和 /etc/ld.so.preload，需要手动关机再开机；默认保留 zvc.cfg 与 a7c_looks.bin，只有 --replace-bundle 才会覆盖滤镜包；运行期激活只对本次开机生效，但仍会写 /setting/zvc；清理会删除整个 /setting/zvc，不可撤销。等我明确同意后，再执行 python tools/setup.py --mode install（或 --mode runtime），不要加 --yes。

安装过程中如果我要插拔 USB、操作相机或冷启动，先停下来提示我。写入或回读异常时立即停写，运行 python tools/persist.py status 或 python tools/persist.py uninstall --purge --dry-run 核对现状，重启用 busybox reboot -f。

安装完成后，告诉我如何手动关机再开机、如何在设置菜单第 7 页签打开「LUT选择」，以及如何用 runtime.py import 换滤镜、用 a7c.disable 或 setup.py --mode cleanup 恢复原厂。
```

### 9.3 Agent 必须遵守的边界

- **先只读后写入**：任何持久化操作前先运行 `--mode check` 或 `python tools/persist.py status`，并报告机型、版本、通道与现有安装。
- **写入前必须确认**：说明写入位置、保留/覆盖规则、生效方式与回退方法，得到用户明确同意后才执行；不得自行添加 `--yes`。
- **不刷固件**：不得下载、解包或刷写索尼固件，不得修改只读分区；只允许使用仓库工具写入 `/setting/zvc` 与 `/etc/ld.so.preload`。
- **不提供命令通道**：不得协助获取或绕过设备侧命令通道；用户必须自备 Wi-Fi 或 USB 服务模式通道。
- **不自动安装 USB 驱动**：Zadig / `libusb-win32` 的安装与替换必须由用户手动完成；AI 只提供步骤、核对设备是否被识别，不得下载或静默安装驱动。
- **重启**：使用 `busybox reboot -f`，或提示用户手动关机再开机。
- **出错立即停写**：写入或回读异常时先保存现场，运行 `python tools/persist.py status` 或 `python tools/persist.py uninstall --purge --dry-run`，不要连续重试。
- **不擅自覆盖用户数据**：除非用户明确要求，不得使用 `--replace-bundle` 覆盖 `a7c_looks.bin`，也不得使用 `--reinstall` 强制重写。
- **清理前先预览**：`cleanup` 或 `uninstall --purge` 前必须先执行 dry-run 并列出将删除的内容。
