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
| 只读诊断  | `python tools/diagnose.py` | 不写入相机，可输出 JSON / 文件                 | —         |
| 持久化安装 | `--mode install`        | `/setting/zvc` + `/etc/ld.so.preload`  | 手动关机再开机   |
| 运行期激活 | `--mode runtime`        | `/setting/zvc`（不写 preload）             | 仅当前这次开机   |
| 软停用   | `python tools/uninstall.py` | 写 `/setting/zvc/a7c.disable`            | 下次开机      |
| 分级卸载  | `uninstall.py --remove-preload` / `--purge` | 删 preload 行 / 删 `/setting/zvc` 用户数据 | 关机再开机后回原厂 |
| 一键清理  | `--mode cleanup`        | 删除 `/setting/zvc`、preload 行与运行期残留      | 关机再开机后回原厂 |

安装、运行期激活和清理在执行前都会先做一轮只读扫描，并打印风险提示；默认需要输入 `yes` 才继续。`--yes` 只适合你已完全确认的自动化场景，不建议在首次安装或 AI 协助时使用。

## 快速安装（使用 prebuilt）

如果 `prebuilt/` 中已有与固件 2.02 匹配的预构建载荷，可以跳过固件解包与编译，直接按下面执行。首次使用 USB 服务模式前，请先按第 1 节处理 libusb 驱动。

1. 确认 `prebuilt/` 中存在 `manifest.json` 与 4 个持久化载荷，且 `prebuilt/sd/7CM/LUTSEL/` 下有 `zvc_fl4.ko`、`a7c_looks.bin`；缺失时转到第 2 节自行构建。
2. 安装 Python 依赖：

```bash
python -m pip install -r requirements.txt
```

3. 只读体检，不写入相机：

```bash
python tools/setup.py --mode check                # USB 服务模式
python tools/setup.py --mode check --ip <相机IP>   # Wi-Fi
```

4. 准备 SD 卡：把 `prebuilt/sd/7CM/` 整体复制到 SD 卡的 `7CM/`——`LUTSEL/` 含 `zvc_fl4.ko` 与 `a7c_looks.bin`，`MODS/` 含 `LUTSEL.7CM`/`LUTMGR.7CM`/`LCDCAL.7CM`/`PHONELINK.7CM`/`SHELL.7CM`（原独立 `DLNARAW.7CM` 已合并进 `PHONELINK.7CM`，旧文件需删除），`WEB/` 为 PHONELINK 7790 网页管理静态页；包库放 `7CM/LUTS/`。
5. 持久化安装（会提示风险，输入 `yes` 确认）：

```bash
python tools/setup.py --mode install               # USB 服务模式
python tools/setup.py --mode install --ip <相机IP>  # Wi-Fi
```

6. **重启相机**：使用 `busybox reboot -f`（强制重启，不等待 `im.elf` 退出），或手动关机再开机。
7. 按 `MENU` 进入设置菜单，切到第 7 个页签（最右侧），确认动态入口（如「LUT选择」「LUT管理」「LCD校准」「手机直连」「Wi-Fi」）按已装模块显示并可进入；入口超过 3 条时末行「更多功能」进入其余项。

后续换滤镜、临时试用与恢复见第 6、7 节。

## 持久化安装写入哪些位置

本项目不刷写固件，也不修改相机只读的 `/`、`/usr` 分区。持久化安装只做两件事：把载荷放进可写的 `/setting/zvc/`，再向 `/etc/ld.so.preload` 追加一行开机入口。相机开机后由这行配置拉起预加载器，菜单与成像改动在运行内存中生效。

| 写入位置 / 文件 | 作用 |
| --- | --- |
| `/etc/ld.so.preload` | 追加本项目一行开机入口，保留已有其他行 |
| `/setting/zvc/libzvc_preload.so` | 开机入口：45 秒门控、单次 claim、在 `/setting/zvc` 拉起启动器 |
| `/setting/zvc/zvc_boot.elf` | 启动器：校验载荷长度与 CRC、门禁、守卫、journal 回滚、注入菜单与面板 |
| `/setting/zvc/`（不再包含 FL4/looks） | `zvc_fl4.ko` 与 `a7c_looks.bin` 已改为 SD 目录 `B:/7CM/LUTSEL/` 部署；安装器不再写入两者，并会清理旧的 `/setting/zvc/zvc_fl4.ko`、`/setting/zvc/a7c_looks.bin`（旧单包先迁移到 `/setting/a7c/` 用于默认包生成） |
| `/setting/zvc/page7.bin` | 菜单载荷：设置菜单第 7 页签「扩展模块」（图标 `image_cmn_43` 四宫格 `0x0205CB1B`，105×66；分隔线底图用原厂 6 页签帧），按模块动态入口表最多直列 3 行（`LUTSEL.7CM` 提供 `LUT选择`，`LUTMGR.7CM` 提供 `LUT管理`，`LCDCAL.7CM` 提供 `LCD校准`，`WIFI.7CM` 提供 `Wi-Fi`）；超过 3 条时显示前 2 条 + 末行「更多功能」走 hub 兜底（hub 仅列 PAGE 模块，不显示 VIEW-only 的 `LUT选择`） |
| `/setting/zvc/lut_view.bin` | 通用 VIEW 转发壳：仅保留通用路由状态 `zvc_ui_route_state`（36 B，`armed`/`diag`）与 viewUnified2 五站点薄转发桩；LUT 面板选择/微调状态为 `LUTSEL.7CM` 私有（`lutsel_state.h`），原生 LUT 选择与面板站点注入由 `LUTSEL.7CM` 负责，管理页由 `LUTMGR.7CM` 负责；需与 Host ABI v7 模块配套，旧 v5/v6 `.7CM` 经只读兼容视图零重编运行，更早/越界版本会被拒绝 |
| `B:/7CM/LUTSEL/`（SD 卡） | 选择器运行目录：需放入 `zvc_fl4.ko` 与 `a7c_looks.bin`（构建产物 `prebuilt/sd/7CM/LUTSEL/` 整体复制）；LUTSEL 只从 `B:/7CM/LUTSEL/zvc_fl4.ko` 加载 FL4、`look.conf` 缺失/非法/损坏时回退 `B:/7CM/LUTSEL/a7c_looks.bin`，缺失则保持原厂关闭态 |
| `B:/7CM/LUTS/`（SD 卡） | LUT 包库：最多 18 个唯一包名的 `*.bin`（v1/v2 `ZVLOOK01` 均可识别），包名取文件名（支持 UTF-8，≤56 字符）；管理页合并显示 SD 与机身缓存，同名以 SD 为准（不再放 `zvc_fl4.ko`） |
| `/setting/a7c/packs/` | 机身包缓存/老包：导入时复制到这里并原子替换；切换 SD 包时 `look.conf` 指向 SD 路径 |
| `/setting/a7c/import/` | 临时收件箱：PC 上传的候选包可放这里；管理页「待导入」合并列出 SD 与收件箱，导入成功后删除收件箱暂存文件 |
| `/setting/a7c/look.conf` | **活动包唯一契约**：UTF-8 单行设备路径（≤80 B，如 `B:/7CM/LUTS/GLOAM.bin`），由 LUTMGR 原子写（tmp+rename），LUTSEL 在 init/每次进入选择器时读；缺失/非法/包损坏回退 `a7c_looks.bin`，**存在但为空文件表示显式原厂关闭**（不加载 FL4） |
| `/setting/a7c/a7c.cfg` | 选择器微调/选中记忆：`ZVCA` v1，268 B，按 `look_id` 索引；旧 `/setting/zvc/zvc.cfg` 由安装器迁移复制 |
| `/setting/a7c/last-sd-lut`、`look_adj.bin`、`pack_sel.bin` | 旧版 LUT 状态：新模块不再读写，保留不动（微调/选中统一由 `a7c.cfg` 持久化） |
| `/setting/zvc/a7c_boot.guard` | 启动守卫记录：连续两次未完成激活后跳过注入 |
| `/setting/zvc/install.json` | 安装清单：文件列表（逐文件 md5）、备份与回滚信息 |
| `/setting/zvc/a7c.disable` | 软禁用标记：存在时预加载器直接放行，不注入 |

安装/升级只维护 4 个持久化载荷（`page7.bin`、`lut_view.bin`、`zvc_boot.elf`、`libzvc_preload.so`）；`zvc_fl4.ko` 与 `a7c_looks.bin` 改为 SD 目录 `7CM/LUTSEL/` 部署（构建产物 `prebuilt/sd/7CM/LUTSEL/`），旧 `/setting/zvc/` 同名文件会作为废弃残留清理（旧单包先复制到 `/setting/a7c/` 并在无多包状态时生成 `packs/Default.bin`）。安装同时把旧 `/setting/zvc` 下的 LUT 数据（`packs/`、`import/`、`last-sd-lut`、`look_adj.bin`、`pack_sel.bin`、`zvc.cfg`→`a7c.cfg`）复制迁移到 `/setting/a7c/`（不覆盖已有、不删旧文件），并在 `look.conf` 不存在时由 `last-sd-lut`/`Default` 迁移活动包指针；**不会删除** `/setting/a7c/` 下的用户状态。冷启动后若 boot 连续两次进入启用阶段但未完成，启动守卫会在后续启动跳过激活。停用、卸载与恢复步骤见第 7 节。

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

`--mode check` 会先扫描 `/version.txt`、`/setting/zvc`、preload、模块与临时残留，再报告结果。安装、运行期激活和清理在执行前也会先做同一轮只读扫描。如需留存现场，可运行 `python tools/persist.py status --output diag.json`（按通道追加 `--ip`）；专用只读诊断可运行 `python tools/diagnose.py --ip <相机IP>`（支持 `--json` / `--output`），除常规项外还会报告 `packs/`、`import/`、活动包、状态文件 MD5 与 Wi-Fi agent 目录。两者都不写相机。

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
| `--replace-bundle`            | 兼容保留：`a7c_looks.bin` 已改为 SD `B:/7CM/LUTSEL/a7c_looks.bin`，不再写入 `/setting/zvc/`；`/setting/a7c/` 状态始终保留 |
| `--yes`                       | 跳过输入 `yes` 的人工确认                                 |

持久化安装会先打印风险提示，要求输入 `yes` 才继续；`--yes` 仅用于你已完全确认的自动化场景。安装会逐文件比对后只改写有差异的载荷；全部一致时不做任何写入。写入失败会按备份逐文件回滚，并恢复 `/etc/ld.so.preload` 原内容（不会动其他预加载行与 `/setting/wifi_agent`）。升级/重装会清理 stage、备份、临时文件与运行期残留，但保留 `/setting/a7c/` 下的 `packs/`、`import/`、`last-sd-lut`、`look_adj.bin`、`pack_sel.bin`、`a7c.cfg` 与 `/setting/zvc/a7c_boot.guard` 等用户与状态数据。

USB 服务模式写入时会打印逐文件进度条；相机在此期间反复在相册（MTP）与服务模式之间切换属正常现象，请勿拔线或断电。`/setting/zvc/backup-<tx>` 只保存本次被覆盖文件的旧版本用于回滚，下一次安装或清理会删除。

安装完成后**重启相机**（`busybox reboot -f` 或手动关机再开机）。

## 5. 冷启动验收

开机后按 `MENU` 进入设置菜单，切到第 7 个页签；页签标题应显示「扩展模块」，图标为四宫格（不与原厂 6 个页签重复），分隔线对齐。当 SD 同时放入 ABI v7 的 `LUTSEL.7CM`、`LUTMGR.7CM` 与 `LCDCAL.7CM` 时，应直接看到三行动态入口（不再常驻「功能菜单」）：

```text
LUT选择     [调整 / 取消]
LUT管理     [调整 / 取消]
LCD校准     [调整 / 取消]
```

若再放入 `WIFI.7CM`（共 4 条入口），前两行仍为 `LUT选择` / `LUT管理`，末行变为「更多功能」进入 hub，再到 `LCD校准` / `Wi-Fi`；hub 中只应有 `LUT管理`/`LCD校准`/`Wi-Fi`，不应出现 `LUT选择`。确认「LUT选择」打开原生 LUT 面板，第 1 项为「关闭」、其后 18 款名称正常，标题显示 `槽名 [短码]`，退出回到第 7 页签；「LUT管理」直接进入四代菜单风格管理页（左侧三色页签块、6 行列表、右上页码与底部双软键），左右键在包列表、待导入、删除三页间循环，按 `MENU` 退出回到第 7 页签；「LCD校准」进入 LCD 校准 HUD；「Wi-Fi」进入 Wi-Fi Shell 管理页（状态/网络/操作/端口/功能五页签，经 Host FS/IPC 服务访问机内 `wifi_shell` 守护进程）。仅装一个模块时显示对应入口；没有任何模块时第 7 页签仍保留，仅显示一行不可操作的「未检测到7CM模块」提示。入口超过 3 条时按上述规则走 hub 兜底。

> `LUTSEL.7CM`（boot）与 `LUTMGR.7CM`（on_demand）为独立模块：`LUTSEL` 负责 `look.conf`、FL4/catalog 与 viewUnified2 五站点注入；`LUTMGR` 只负责包库/管理页并原子写 `look.conf`，不加载 FL4。详见 [47-LUT选择与LUT管理说明](docs/40-UI与菜单/47-LUT选择与LUT管理说明.md)。
>
> 冷开机首个 UI 帧由 preload 帧泵自动 `ensure_boot()` 装载 boot 模块（`LUTSEL`/`LCDCAL`/`WIFI` 等），无需打开菜单即可完成五站点注入与 `B:/7CM/LUTSEL/zvc_fl4.ko` 加载；on_demand 模块（`LUTMGR`/`DLNARAW`）在首次打开第 7 页签时加载。加载后可用 shell 查看 `grep zvc_fl4 /proc/modules` 与 `dmesg | grep zvc_fl4`（应见 `zvc_fl4: patched 5/5 sites ...`）验收；`/tmp` 是持久 vfat，`page7.log` 的旧记录可能来自上一次开机，判断本次菜单操作以新记录或 `dmesg` 为准。

## 6. 多包管理、导入与临时试用

### 6.1 多包模型

LUT 包库位于 SD 卡 `B:/7CM/LUTS/*.bin`，最多 **18 个**唯一包名，每个包最多 18 款 look。机身 `/setting/a7c/packs/` 保留缓存与机身老包；活动包由 `/setting/a7c/look.conf`（单行设备路径，≤80 B）指向，由 LUTMGR 原子写、LUTSEL 在 init/每次进入时读取；每个包的微调与上次选中槽由选择器按 `look_id` 记在 `/setting/a7c/a7c.cfg`。单包回退为 SD `B:/7CM/LUTSEL/a7c_looks.bin`（`look.conf` 缺失/非法/损坏时使用）；旧 `/setting/a7c/a7c_looks.bin` 仅作升级迁移源，在安装后且尚无多包状态时初始化为 `packs/Default.bin`。旧 `last-sd-lut`/`look_adj.bin`/`pack_sel.bin` 保留不动，但新模块不再读写。

### 6.2 包格式与校验

- 容器 `ZVLOOK01`：头 `<8sIII` = magic `ZVLOOK01` + version（当前 2）+ count + entry_size（2204），随后 `count` 个 2204 B 条目，最后 4 B 整包 CRC32。
- 条目：前 2152 B 与 v1 相同（look id / UTF-8 name / revision / adjust / matrix / coef8 / gamma96 / grid1620），v2 追加 48 B `coef24`（三组 24×int16，偏移 2152），末尾 4 B 条目 CRC32 移到偏移 2200。
- 由多个 `.zvelook` 打包：`python tools/look/pack_bundle.py --out <包.bin> <a.zvelook> ...`；校验：`python tools/check_look_bundle.py <包.bin>`（加 `--manifest` 连同 `prebuilt/manifest.json` 校验）。
- 包名取文件名（UTF-8，支持长中文名，管理页自动截断显示）；v1 旧包不能进入多包目录，需要先转换：`python tools/look/calibrate_a7c.py --v1 <旧包> --out <新 v2 包>`。

### 6.3 导入 LUT 包（SD 卡 `B:/7CM/LUTS/*.bin` 与内部收件箱）

1. 把 v2 `.bin` 包放到 SD 卡 `7CM/LUTS/` 子目录（保持 `.bin` 结尾）；或上传到相机内部 `/setting/a7c/import/`（Wi-Fi 通道用 TCP 7777 代理推送，如 `cam.py push`；USB 服务模式用服务 shell 的 `cp` 写入该目录）。SD 卡经固件 Fsys 读取（不依赖 Linux 挂载，文件名超 8.3 时建议使用短名）。
2. 相机上 `MENU` → 设置菜单第 7 页签 → 「LUT管理」→ 左右键翻到「导入」页（若入口超过 3 条，则先经末行「更多功能」→ hub 中的「LUT管理」进入）。
3. 「待导入」页合并列出 SD 包库与内部收件箱 `/setting/a7c/import/` 中的 `.bin`；按 OK 校验后复制到机身缓存并原子写 `look.conf`（SD 来源指向 `B:/7CM/LUTS/<name>.bin`；收件箱来源指向缓存路径并删除暂存文件）；缓存写入失败不动旧缓存，`look.conf` 失败时回滚缓存。满 18 个提示「包已满(18)」，损坏包被过滤/提示「包损坏」。
4. 「包列表」页合并显示 SD 包库与机身缓存（v1/v2 均可识别，同名以 SD 为准），按 OK 校验后原子写 `look.conf` 切换（`*` 标记当前包）；「删除」页按 OK 二次确认后删除（SD 有则同时删 SD 与机身缓存），删掉活动包会自动切换到剩余首包，无剩余包时写空 `look.conf`（选择器识别为显式原厂关闭态，不加载 FL4）。

### 6.4 运行期激活与旧热导入工具

运行期激活适合临时试用：它会把载荷写入 `/setting/zvc`，但不写 `/etc/ld.so.preload`，仅当前这次开机生效；要求当前不存在 zvc preload 行，重启后恢复原厂 UI。

```bash
python tools/setup.py --mode runtime --ip <相机IP>
```

`python tools/runtime.py import <包.bin> --transport wifi --ip <相机IP>` 仍保留为底层调试入口：只把 `ZVLOOK01` 灌入当前开机的成像模块（不写 `packs/`），重启即复原；日常换包请用上面的多包管理页。

## 7. 停用、卸载与恢复

分级处理，按需要选择：

| 档位 | 命令 | 效果 |
| --- | --- | --- |
| 软停用 | `python tools/uninstall.py --ip <相机IP>` | 写 `/setting/zvc/a7c.disable`，下次开机跳过注入；载荷、包与设置全保留，删标记即恢复 |
| 停用并移除 preload 行 | `python tools/uninstall.py --remove-preload --ip <相机IP>` | 写 `a7c.disable` 并从 `/etc/ld.so.preload` 删除本项目一行；**保留**其他预加载行（如 Wi-Fi agent）与 `/setting/wifi_agent` |
| 彻底清理 | `python tools/uninstall.py --purge --dry-run --ip <相机IP>` 预览，再 `--purge` 执行 | 删除整个 `/setting/zvc` 与 `/setting/a7c`（含 `packs/`、`import/`、`a7c.cfg`、旧 `a7c_looks.bin`、备份；SD 卡 `B:/7CM/LUTS` 与 `B:/7CM/LUTSEL` 不受影响）并移除 preload 行，**不可撤销** |

`tools/uninstall.py` 与 `setup.py --mode cleanup` 等价：默认都需要先看 dry-run 清单，清理执行前会打印将删除项并要求确认；任何档位都不触碰 `/etc/ld.so.preload` 中其他行，也不删除 `/setting/wifi_agent`。

```bash
python tools/uninstall.py --ip <相机IP>                        # 软停用
python tools/uninstall.py --remove-preload --ip <相机IP>       # 停用 + 移除 preload 行
python tools/uninstall.py --purge --dry-run --ip <相机IP>      # 预览彻底清理
python tools/uninstall.py --purge --ip <相机IP>                # 彻底清理
```

交互式一键清理同样可用：

```bash
python tools/setup.py --mode cleanup --ip <相机IP>
```

等价的底层命令：

```bash
python tools/persist.py verify --expect-version 39119 --transport wifi --ip <IP>
python tools/persist.py install --payload-dir prebuilt --transport wifi --ip <IP>
python tools/persist.py status --output diag.json --transport wifi --ip <IP>
python tools/diagnose.py --ip <IP> --output diag.json
python tools/persist.py uninstall --purge --dry-run --transport wifi --ip <IP>
python tools/persist.py uninstall --remove-preload --transport wifi --ip <IP>
python tools/persist.py uninstall --purge --transport wifi --ip <IP>
```

卸载或移除预加载行后，手动关机再开机即可恢复原厂菜单与成像行为。

## 8. 故障处理

- 若相机已无法正常启动，避免反复重启。启动守卫会在连续两次未完成后跳过激活。
- 相机能连上时，先运行 `python tools/diagnose.py --ip <IP>` 或 `uninstall --purge --dry-run` 核对现状，再决定清理步骤；诊断输出里重点看 `/setting/a7c/packs/` 数量、活动包名、`a7c_boot.guard` 与 preload 行。
- 需要重启时请手动关机再开机；强制重启用 `busybox reboot -f`。
- 卸载或移除预加载行后，冷启动即可恢复原厂菜单与成像行为。
- 完整旧版回装演练见 `tools/test_install.py`（离线 FakeCamera 覆盖升级保留状态、失败回滚、旧版全量回装、停用/卸载/purge 不触 Wi-Fi agent）。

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

写入前必须先向我说明：持久化安装会写 /setting/zvc 和 /etc/ld.so.preload，并把旧 LUT 数据迁移到 /setting/a7c，需要手动关机再开机；默认保留 /setting/a7c 下的 a7c.cfg、旧 a7c_looks.bin 与多包状态，--replace-bundle 仅为兼容保留且不再写 /setting/zvc/，选择器运行文件需自行把 prebuilt/sd/7CM/LUTSEL/ 复制到 SD 卡 7CM/LUTSEL/；运行期激活只对本次开机生效，但仍会写 /setting/zvc；软停用只写 a7c.disable；--remove-preload 只删本项目 preload 行并保留 Wi-Fi agent；--purge / cleanup 会删除整个 /setting/zvc 与 /setting/a7c，不可撤销。等我明确同意后，再执行 python tools/setup.py --mode install（或 --mode runtime），不要加 --yes。

安装过程中如果我要插拔 USB、操作相机或冷启动，先停下来提示我。写入或回读异常时立即停写，运行 python tools/diagnose.py 或 python tools/persist.py uninstall --purge --dry-run 核对现状，重启用 busybox reboot -f。

安装完成后，告诉我如何手动关机再开机、如何在设置菜单第 7 页签打开「LUT选择」「LUT管理」「LCD校准」、如何把 v2 包放到 SD 卡 B:/7CM/LUTS/ 或上传到 /setting/a7c/import/ 并在管理页导入，以及如何用 tools/uninstall.py 软停用、移除 preload 或 purge 恢复原厂。
```

### 9.3 Agent 必须遵守的边界

- **先只读后写入**：任何持久化操作前先运行 `--mode check` 或 `python tools/persist.py status`，并报告机型、版本、通道与现有安装。
- **写入前必须确认**：说明写入位置、保留/覆盖规则、生效方式与回退方法，得到用户明确同意后才执行；不得自行添加 `--yes`。
- **不刷固件**：不得下载、解包或刷写索尼固件，不得修改只读分区；只允许使用仓库工具写入 `/setting/zvc`、`/setting/a7c` 与 `/etc/ld.so.preload`。
- **不提供命令通道**：不得协助获取或绕过设备侧命令通道；用户必须自备 Wi-Fi 或 USB 服务模式通道。
- **不自动安装 USB 驱动**：Zadig / `libusb-win32` 的安装与替换必须由用户手动完成；AI 只提供步骤、核对设备是否被识别，不得下载或静默安装驱动。
- **重启**：使用 `busybox reboot -f`，或提示用户手动关机再开机。
- **出错立即停写**：写入或回读异常时先保存现场，运行 `python tools/persist.py status` 或 `python tools/persist.py uninstall --purge --dry-run`，不要连续重试。
- **不擅自覆盖用户数据**：除非用户明确要求，不得使用 `--replace-bundle` 覆盖 `a7c_looks.bin`，也不得使用 `--reinstall` 强制重写。
- **清理前先预览**：`cleanup` 或 `uninstall --purge` 前必须先执行 dry-run 并列出将删除的内容。
- **保护其他持久化**：任何安装/卸载操作都不得覆盖 `/etc/ld.so.preload` 中其他行，也不得删除 `/setting/wifi_agent`。
