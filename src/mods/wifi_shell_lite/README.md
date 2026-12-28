# wifi_shell_lite 模块文档（`SHELL.7CM`）

> 状态：**Host ABI v7 / boot 策略 / 单页 3 行 + 紧凑数字键盘 / 独立副本**。
> 2026-12-27 新增：从 `wifi_shell` 拆出的精简独立模块，**不再纳入 Wi-Fi 管理**：
> - **只提供 Wi-Fi Shell**：仅保留「后台服务」启停、「Shell 端口」（1–65535）、「开机自启」；
>   不包含网络扫描、已保存网络、Wi-Fi 连接/断开、Shell 命令、保存密码、自动重连、允许休眠等页面/设置；
> - **不受 `wifi_mgmt` 控制**：不读取也不判断 `wifi_shell.conf` 的 `wifi_mgmt`，关闭「Wi-Fi 管理」仍可使用本模块启停 Shell；
> - **独立入口**：作为 page7 独立 `PAGE` 入口（复用静态文案 `ZVC_TXT_WIFI`「Wi-Fi」，模块内部标题为「Wi-Fi Shell」），route=0，模块/入口 order=35；与开发用 `wifi_shell`（`WIFI.7CM`，DEV_ONLY）并存；
> - **精简后端（无 Wi-Fi 管理栈）**：lite 专用后端只保留 TCP Shell 协议（`PING`/`RUN`/`PULL`/`PUSH`/`WIFI config`）+ 控制面（`config get/set/list` 的 port/bind/shell/autostart、`status`/`version`、`start/run/stop/shutdown/restart`）+ PM 休眠应答 + 精简状态快照；已移除 wpa_supplicant、扫描/连接/断开/up/down、`profiles`、Wi-Fi 状态采集、自动重连、60s 未连接自动关闭与异步 job 队列（`wifi_core.c` 未引用符号由 `--gc-sections` 裁剪）；`config set` 原位改写 `wifi_shell.conf` 保留未知键/注释，`stop/shutdown` 后刷新 `state/status` 为离线，`PUSH` 拒绝 `..` 路径段，超长协议头直接断开；raw **22048 B** → LZ4 **15049 B**（crc `75279253`）；状态/配置仍位于 `/tmp/wifi_shell`（`state/status`、`wifi_shell.conf/port/bind`）；
> - **产物**：`SHELL.7CM` **43004 B**、md5 `7319cd274e6ace3f2a094a33259dc8f8`（payload 42956 B，span 45056，relocs 29，`stack_max=592 B`，`flags=1` boot，`ram_budget=12288`）；
> - **控件预算**：9 Panel + 24 Label（主页面 3 行 + 模态键盘固定几何，无 WIDGET 依赖；模块合计满足 48 Panel / 96 Label 门禁）；
> - **服务依赖**：FS v2、IPC v1（WIFI）、MEM v1、PROC v1、PM v1（无 WIDGET）；文案为模块私有简中直出，不占 `A7C_TITLE_MAX=48` 动态标题池。

## 页面与交互

**主页面（单页 3 行，`上下选择 OK切换/编辑 MENU退出`）**

| 行 | 名称 | 值/行为 |
|---|---|---|
| 0 | 后台服务 | 运行中 / 已停止 / 启动中 / 停止中；OK：运行中停止（写 `state/daemon_off` 并 spawn `wifi_shell shutdown`，进入「停止中」等待 status 离线确认，超时提示「操作失败」）；已停止启动（清 `daemon_off`，`FRAME_PUMP` 分步 `prepare→spawn`，spawn 成功后等待 status ONLINE 确认才切「运行中」，超时提示「操作失败」；启动中/停止中再次 OK 只保持提示不重复调度） |
| 1 | Shell 端口 | 显示 `wifi_shell.conf` 的 `port`（默认 7778）；在线 OK 进入数字键盘；离线 OK 提示后台未运行。端口与生效值不一致时底栏提示「已保存　重启后台后生效」（停止后再启动应用） |
| 2 | 开机自启 | 开/关；在线走 IPC `config set autostart 0|1`（后端原位改写配置），离线经 FS v2 原位改写 `wifi_shell.conf` 保留未知键/注释；开启时清除 `daemon_off` |

**端口键盘（模态，5 行紧凑布局）**

- `1 2 3 / 4 5 6 / 7 8 9 / 删除 0 清空` + 底部 `返回 / 保存`；键盘页隐藏主页面三行行背景（返回时恢复）；
- 最多 5 位；保存校验 1–65535，在线经 IPC `config set port <value>`，成功后关闭键盘并提示「已保存」；
- 支持方向键（左右循环、上下换行、列夹紧）与触屏点按（点按选中、抬起触发；移动取消）；
- 触屏也支持主页面点行选中/点按触发。

## 开机自启与运行策略

- 模块为 boot 策略（`A7C_UI_MOD_POLICY=1`，`flags=1`，导出 `a7c_mod_init`）；A7C deferred preload 下触发点为**首次进入菜单/首次 UI 钩子**，不是上电瞬间，不打开菜单不会启动；
- `autostart=1` 时 `a7c_mod_init` 清 `daemon_off`、装 PM 休眠保护钩子并延迟 15 tick 预约 `FRAME_PUMP` 分步启动；钩子不可用时回退同步 ensure；
- lite 后端没有 Wi-Fi 连接状态，**不执行 60s 未连接自动关闭**：daemon 启动后保持运行，直到用户行 0 停止/`shutdown`；`autostart` 仅决定首次进菜单是否自动拉起；
- 进入页面/刷新只同步只读快照，不自动解压/拉起。

## 文件职责

| 文件 | 职责 |
|---|---|
| `ui_wsh.c` | 模块描述符、boot `a7c_mod_init`、单页三行 UI、紧凑端口键盘、启停确认状态机（start/stop 等 status 确认 + 超时）、FRAME_PUMP 节流刷新、提示自动消退、触屏 |
| `wifi_snap.h/.c` | 服务解析与 status/config 快照解析（仅 schema/seq/ONLINE/job_seq，已删 wifi 对象与 state/job 回退）、离线配置原位改写（超限拒绝写入；服务声明去 WIDGET） |
| `wifi_embed.h/.c` | 内嵌后端 LZ4 解码/CRC/MEM/FS v2 落盘/PROC spawn（`prepare`/`spawn` 分步，校验 `out_pid>0`）与 `daemon_off` 开关（无 remove 能力时校验标记不存在）、`shutdown`（返回 spawn 结果，退出由 UI 确认） |
| `embed.py`、`backend/` | lite 专用精简后端 `backend/wifi_shell.c`（`--gc-sections` 裁剪 `wifi_core.c` 中未引用的 Wi-Fi 管理/文件/JSON 基础函数仍按需保留）与打包脚本 |

## 构建与验证

```powershell
python tools\build_ui_mod.py src\mods\wifi_shell_lite   # → build/ui_mods/wifi_shell_lite.7CM
python tools\make_prebuilt.py                          # → prebuilt/sd/7CM/MODS/SHELL.7CM
python tools\check_ui_modules.py
python -m unittest tools.test_wsh_lite -q              # 6 项主机单测
```

- 主机单测覆盖：`normal`（渲染/行选择/预算/wifi_mgmt=0 不受限/行背景色/触屏）、`start`（异步 prepare→spawn→ONLINE 确认、停止中→离线确认）、`timeout`（启动/停止确认超时）、`port`（触屏键盘清空/输入/保存/范围校验/离线拒绝、键盘页行背景隐藏与恢复）、`autostart`（在线 IPC、离线保留未知键）、`boot`（清 `daemon_off`/PM 钩子/延迟 15 tick 分步启动 + ONLINE 确认）；
- 部署/共存注意：lite 与开发用 `wifi_shell`（`WIFI.7CM`）共用 `/tmp/wifi_shell` 目录、后端二进制名与 `state/*`，且 page7 标题同为「Wi-Fi」；升级 SD 卡时应移除旧 `WIFI.7CM`，避免两个同名入口互相覆盖后端/marker。后端默认 `bind=0.0.0.0` 且 `shell=1`，即局域网可达的无认证 shell，请按需收紧 `bind` 或 `shell`；
- 静态门禁：`check_ui_modules.py` OK（模块已计入发布态预算）；`test_ui_modules.py` 模块清单已包含 `zvc_mod_wifi_shell_lite`；
- 尚未上机部署；真机需复核独立入口、启动时序、端口保存与开机自启。
