# wifi_shell 模块文档（`WIFI.7CM`）

> 状态：已按 Host ABI v7 实现**首页 + 4 子页**（2026-12-20 UI 重构，原 5 页签已移除，详见 `docs/40-UI与菜单/52`）并**内嵌后端**（**后台默认不启动**，2026-12-21）：
> `wifi_shell.7CM` 含压缩的 `wifi_shell` 0.2.0（LZ4 块），首次打开页面时经 Host v7
> FS v2 + MEM v1 解压落盘到 `/tmp/wifi_shell/wifi_shell`（marker 校验避免重复写），
> 再经新增的 Host PROC v1 `spawn` 拉起 daemon；后端缺失服务时静默降级。
> 离线测试通过，新 7CM / preload / boot / prebuilt 尚未上机 L4 部署与真机联调
> （PROC 的 raw fork/exec 行为待设备验证）。
> 2026-12-21 后台省电策略（离线通过、待上机）：
> - **后台默认不启动**：进入 Wi-Fi 页面 / 离线刷新不再解压落盘与拉起 daemon；仅在**后台服务页行 0 OK** 显式启动（解压→chmod→spawn `wifi_shell run`）；
> - **60s 未连接自动关闭**：daemon 启动后若持续 60s 未连接 Wi-Fi（启动即未连接或断线后重新计时），自动停自有 supplicant/pump + worker、清理 `wifi_shell.{pid,port,bind}` 并退出；任务执行中先等其收尾（成功连接则清计时）；休眠/恢复握手期间暂停计时；不写 `state/daemon_off`、不碰外部 supplicant；
> - 内嵌后端 raw 55844 B → LZ4 37468 B（crc `dd804659`）；独立后端重建 86844 B（md5 `c2e3e57fdd728a567503c2ba3cd7063e`）；`WIFI.7CM` 91776 B、md5 `80535f793ab566081748a8afb30b8e52`。
>
> 2026-12-20 前端 UI 重构（方案确认后实施，离线通过、待上机）：
> 取消 5 页签，改为**首页 + 4 子页**：网络（扫描）/ 已保存网络 / 后台服务 / 设置；
> 密码键盘 v3 几何不变；新增**端口全屏数字软键盘**（4 列大键 + 删除/清空/返回/保存，按键与触屏共用）；
> **5 行列表窗口**（网络页=扫描行+4 AP，已保存网络=5 项/页）；左键/点标题区返回首页；
> 断开连接需二次确认；离线仅后台服务页可重新启用后端；REFRESH/DIAL 仅同步重绘（不触发扫描，避免拨轮/宿主高频刷新导致循环重扫）；
> 控件 11 Panel + 49 Label（3 基础 + 5×2 行 + 30 键 + 6 独立 CENTER 动作键）；
> 47 条动态三语文案；扫描完成后焦点自动落到已连接/首个 AP（防止 OK 连按重扫）；
> `WIFI.7CM` 91484 B、md5 `ac85b76c6b6a7e3a06473e0ac4da6d0b`；
> 离线 16 项单测与 `check_ui_modules.py` 通过；**尚未上机部署/真机验证**。
>
> 2026-12-19 密码键盘二次修订 + 返回键（方案与实测见 `docs/40-UI与菜单/50`）：
> 键盘态隐藏页签；输入框顶置 y64（空密码占位「输入 8-64 位密码」、明文尾部 16 字符 + 光标块、
> 右侧 `→ SSID`，按实测字体 em=28px：ASCII 14px/CJK 28px 计算像素宽度）；
> **30 个按键各自独立 CENTER Label**（每键 60×42 居中于 10 列×60px 网格，不再用空格排版）
> 铺在 3 行 y=122/202/282（行高 72）；动作行 y=362（高 72）**6 个等宽键**
> `[返回][Aa/标点/数字][123/abc][空格][删除][连接]`（返回键取消本次输入回网络列表，不退出模块），
> **底部提示条完全贴底 y=446..480**；焦点键帽 54×62 / 94×62；
> 符号页 30 键 + 12 键（10 数字 + 32 ASCII 标点全覆盖）；41 条动态三语文案。
> 依赖 `A7C_UI_SVC_WIDGET` v1（Label 热更新）与新全局 Label 上限 96（模块预算 16 Panel + 49 Label，合计 48+96）。
> 离线单测 13 项与 `check_ui_modules.py` 通过；
> 2026-12-19 另按 docs/40-UI与菜单/51 接入触屏（`A7C_HOOK_TOUCH`）：键盘点按键位/动作键、
> 页签点击切页、列表行点击选中并触发 OK（`test_touch` 覆盖）。
>
> 2026-12-19 实机验证：相机端 `wifi_shell` 后端运行于 `192.168.1.88:7777`；
> TCP `PING`→`PONG`，`WIFI status` 返回 `connected=true`、`ssid=USER_791117_5G`、
> `ip=192.168.1.88/24`、`gw=192.168.1.1`；`WIFI config list` 返回
> `port=7777 bind=0.0.0.0 wifi_mgmt=1 shell=1 save_psk=1 auto_reconnect=0 allow_sleep=1`、`restart_required=false`；
> 密码键盘（独立按键/6 键动作行/返回键）已上机确认。
> 独立后端构建仍保留在 `e:\coding\sony\a7c_wifi_agent`（`build_wifi_shell.py` /
> `start.sh` / `stop.sh` / `deploy_wifi_shell.py`），用于 CLI/USB 部署与社区分发。

## 基本信息

| 项目 | 值 |
|---|---|
| 模块 id / 符号 | `wifi_shell` / `zvc_mod_wifi` |
| SD 文件 | `B:/7CM/MODS/WIFI.7CM`（统一成品 `prebuilt/sd/7CM/MODS/WIFI.7CM`，中间产物 `build/ui_mods/wifi_shell.7CM`） |
| 形态 | 自带前端 `PAGE`（四代菜单风格 640×480 自绘） |
| 加载策略 | **on_demand**（`flags=0`）；首次打开菜单 `ensure_loaded()` 时装载 |
| page7 入口 | 「Wi-Fi」`PAGE`，`route=0`，模块 order=30 / page7 order=40；进入 hub 兜底列表 |
| Host ABI | 7（`required_abi=7`）；服务依赖 FS v2、IPC v1（WIFI 通道）、MEM v1、PROC v1、WIDGET v1、PM v1 |
| 资源 | `ram_budget=12288`，span 94208，重定位 251，stack_max 312 B；当前容器 91776 B，md5 `80535f793ab566081748a8afb30b8e52`（内嵌后端改 `-Oz` 编译以留余量） |
| 密码输入 | 网络页未保存加密 AP 进入内置设计图键盘（v3 几何不变）：输入框 y64（空密码占位「输入 8-64 位密码」，非空显示明文尾部 16 字符 + 橙色光标块，右侧 `→ SSID`）；3 行键位 y=122/202/282（行高 72、10 列×60px，**每键独立 CENTER Label**：qwertyuiop / asdfghjkl（col9 空）/ zxcvbnm,./）；动作行 y=362 **六等宽键** `[返回][Aa↔标点↔数字][123↔abc][空格][删除][连接]`（返回键取消本次输入并回网络列表）；符号页 1 为 10 数字 + 20 符号（30 键），页 2 为剩余 12 ASCII 标点；焦点键帽 54×62、动作键 94×62；底部提示条贴底 y=446..480；动态三语文案 47 条（`A7C_TITLE_MAX=48`） |
| 端口编辑 | 后台服务页行 1 进入**全屏数字软键盘**：输入框 y64（空占位「输入 1-65535」，非空 0-5 位数字 + 光标块，右侧 `当前 <port>`）；4 列×150px 大键 3 行 `1234 / 5678 / 90 删除 清空` + 动作行 `返回 / 保存`（300px 宽）；方向键选键 + OK 或触屏点按；保存校验 1–65535（空/越界底栏暗红「端口需为 1-65535」）后写 `config set port` 并返回后台服务页；返回取消不保存 |
| 上机修正 | FS v2 在 `/tmp` vfat(posix_attr) 写出为 0600 → spawn 前经 PROC `chmod 0755`；在线判断对 status 的 `daemon.pid` 做 PROC `alive` 校验，避免重启后旧快照误显示运行中 |
| 触屏 | 经 `a7c_ui_hook_add(A7C_HOOK_TOUCH, ...)` 注册（`enter`）/摘除（`leave`）；列表行点按选中并触发 OK、子页标题区（x20..300,y0..56）点按返回、密码/端口软键盘点按按键（DOWN 选中 / UP 无位移触发）；不声明 `SVC_TOUCH` 依赖 |
| 控件预算 | 16 Panel + 49 Label（实际 11 Panel + 49 Label：3 基础 + 5×2 行 + 30 个独立按键 Label + 6 个独立 CENTER 动作 Label）；47 条动态三语文案（`a7c_ui_title_register`）；全局 Label 上限由 65 提到 96（模块合计 48 Panel + 96 Label，池上限 24 KB + 96 KB = 120 KB） |
| 后端 | 7CM 内嵌 `wifi_shell` 0.2.0（`-Oz` 编译 55844 B → LZ4 37468 B，含 60s 未连接自动关闭 watchdog）；独立构建保留在 `a7c_wifi_agent/`（同步重建 86844 B，md5 `c2e3e57fdd728a567503c2ba3cd7063e`） |
| 基座 | 需含 `A7C_UI_SVC_PROC`、`A7C_UI_SVC_WIDGET`、`A7C_UI_SVC_PM` 且 `ZVC_UI_MAX_LABELS=96` 的新 `libzvc_preload.so`/`zvc_boot.elf`（prebuilt 已本地重建：preload `0a71a0dd4b71f903b07af86bf8b6a95e`、boot `3dff570eaaf40d48ee614a218303dd87`） |
| 休眠安全 | 进入菜单时经 PM v1 在 `libWlanResource` 挂起/恢复回调装保护钩子：相机休眠前宿主写 `state/pm_suspend`，daemon 停自有 supplicant/pump 并回 `pm_suspend_ack`（保留 `last_ssid`），WLAN 收尾不再被占口卡死；唤醒后宿主在恢复出口清标记。**已实机验证：允许休眠=开时自动休眠/按键唤醒正常，不再黑屏死机**。**已知瑕疵（列入 docs/50 §7 后续）**：休眠期间系统会清理非必要进程，daemon 不存活，因此唤醒后不会自动重连，需手动重连/重开菜单。**设置页「允许休眠」开关**（配置 `allow_sleep`，默认 1）：开启=上述正常休眠；关闭=连接/连接任务期间经 PM v1 调固件 `NsMiscMssDisableAutoPowerOff` 禁止自动关机（断开/恢复允许后释放） |
| 后台服务开关 | **后台服务页行 0「后台服务」**：运行中按 OK → 写 `state/daemon_off` 持久禁用自启并 spawn `wifi_shell shutdown`（先停自有 supplicant/pump 再停 daemon/worker）；已停止按 OK → 删标记并 `wifi_embed_ensure` 显式拉起。后台默认不启动（进入页面/刷新不再自动 ensure）；daemon 启动后若持续 60s 未连接 Wi-Fi 会自行关闭（停自有 supplicant/pump+worker 并退出，不写 `daemon_off`），之后仍由行 0 OK 重新启动 |

## 文件职责

| 文件 | 职责 |
|---|---|
| `ui_wifi.c` | 模块描述符、page7 入口、首页 + 4 子页（网络/已保存网络/后台服务/设置）、密码与端口全屏键盘、返回/确认/触屏状态机与动态三语文案；**默认不调用 `wifi_embed_ensure`**（仅后台服务页行 0 OK 启动后端） |
| `wifi_snap.h/.c` | 服务解析（FS v1/v2、IPC、MEM、PROC）与状态快照解析，供 `draw` 无阻塞绘制 |
| `wifi_embed.h/.c` | 内嵌后端 LZ4 解码 + CRC 校验 + MEM 工作区解压 + FS v2 原子落盘/版本 marker + PROC spawn 拉起 daemon；后台服务开关（`state/daemon_off`）与 `shutdown` 请求；`ensure` 仅由显式开启触发 |
| `embed.py` | 构建期脚本：用 zig cc 以 `-Oz` 编译 `backend/wifi_shell.c`+`wifi_core.c`，LZ4 压缩后生成 `embedded_backend.{c,h}` 编入 7CM |
| `backend/` | 后端源码副本（`wifi_shell.c`、`wifi_core.c`、`wifi_shell.h`、`start.sh`、`stop.sh`）；与 `a7c_wifi_agent` 保持一致，不编入模块 ELF |

## 功能与数据访问

- 通过 Host ABI v7 **通用 FS / IPC 服务**访问机内 `wifi_shell` 守护进程（工作目录 `/tmp/wifi_shell`）：
  - **FS 只读**：`state/{status,scan,job}`、`profiles.conf`、`wifi_shell.conf`、
    `wifi_shell.port`、`wifi_shell.bind`；
  - **IPC 通道 `WIFI`（非阻塞）**：`scan` / `connect` / `disconnect` / `restart` /
    `config set <key> <value>`（Host 自动附加 `--async`）。
- 模块自身不直接做文件/网络 I/O、不起线程、不阻塞 UI 线程；`draw` 只绘制缓存状态，
  IPC 任务完成后再刷新快照。
- **首页 + 4 子页**（均为模块内页面，单 PAGE 入口；左键或点标题区返回首页）：
  - **首页**：当前网络/信号、IP 地址、已保存网络数量、后台服务运行态与端口、设置入口；
  - **网络（扫描页）**：行 0 固定扫描入口（5 行窗口：扫描行 + 4 个 AP，滚动条）；首次进入在线空闲且无缓存时自动扫描一次；扫描任务完成（快照 `job_seq` 变化且非 busy）后焦点自动落到已连接/首个 AP，此时按 OK/DOWN 不会再触发重扫；已连接 AP 需二次确认断开；加密未保存进入密码键盘；扫描仅由行 0 OK 或首次进入自动触发，`REFRESH/DIAL` 仅同步重绘；
  - **已保存网络**：列表展示 `profiles.conf`（5 项/页），OK 直接 `connect <ssid>` 复用已存密码；已连接同一 SSID 时提示已连接；
  - **后台服务**：后台服务开/关（持久标记 + shutdown）、Shell 端口（进入端口软键盘）、监听范围（全部网络/仅本机）、重启后台（待应用提示）；
  - **设置**：允许休眠、自动重连、保存密码、Wi-Fi 管理、Shell 命令 5 个开关。
- 离线（后台停止）时仅后台服务页可重新启用后端，其它页动作本地提示「已停止」不下发；任务进行中所有变更动作本地拦截提示「任务进行中」。
- 文案为模块内部动态注册的三语（简中/繁中/English），不修改核心静态文案表。

## 构建与部署

```powershell
python tools\build_ui_mod.py src\mods\wifi_shell   # → build/ui_mods/wifi_shell.7CM（中间产物）
python tools\make_prebuilt.py                      # → prebuilt/sd/7CM/MODS/WIFI.7CM
```

- 把 `prebuilt/sd/7CM/` 整体复制到 SD 卡（其中 `MODS/WIFI.7CM` 即 SD `B:/7CM/MODS/WIFI.7CM`）；
- 7CM 内嵌后端默认不启动：进入 Wi-Fi 页/刷新只读快照、不解压不拉起；
  仅在后台服务页行 0 OK 时解压写入 `/tmp/wifi_shell/wifi_shell`（版本/大小/CRC marker 命中则跳过）、经 PROC `spawn` 拉起 `wifi_shell run`；
  启动后若持续 60s 未连接 Wi-Fi，daemon 自行停自有 supplicant/pump + worker 并退出（休眠握手期间暂停计时，任务执行中先等收尾）；
- 其它页 OK 在后端停止时仅提示「已停止」，不自动拉起；
- 需要新基座（含 `A7C_UI_SVC_PROC`、`A7C_UI_SVC_WIDGET` 且 Label 总上限 ≥95 的 preload/boot）；旧基座缺 PROC 时模块静默降级为
  “仍需手动部署/启动后端”的原行为（离线测试 `embed`/`nosvc`/`partial` 覆盖）；缺 WIDGET 时 Label 热更新为空操作，键盘布局不生效；旧基座 Label 上限 65 会拒绝加载本模块（预算 48 与其他模块合计 95）；
- 独立后端构建：`e:\coding\sony\a7c_wifi_agent\build_wifi_shell.py`（或 `embed.py` 同参数），
  `wifi_shell`/`start.sh`/`stop.sh`/`deploy_wifi_shell.py` 仍可用于 USB 命令行部署与社区分发；
- 本模块与 `LUTMGR.7CM` 为 on_demand，冷开机不进菜单时不会加载（首次菜单查询时 `ensure_loaded()`）；`LUTSEL.7CM`/`LCDCAL.7CM` 为 boot，会由核心帧泵在开机首帧自动装载。

## 依赖与边界

- 仅依赖 `zvc_ui.h`、`zvc_ui_widget.h`、`a7c_ui_mod.h`、`zvc_lang.h` 与通用 FS/IPC 服务；
  不调用任何 LUT/包业务接口，不直接访问 viewUnified2 或内核模块。
- 不提供 TCP Shell 服务本身，只提供 `wifi_shell` 的管理 UI；网络/端口配置由守护进程持久化。

## 实机验证记录

- 2026-12-21（后台默认不启动 + 60s 未连接自动关闭，待上机）：`WIFI.7CM` 91776 B、md5 `80535f793ab566081748a8afb30b8e52`；
  `embed` 生成后端 raw 55844 B → LZ4 37468 B（crc `dd804659`）；独立后端 86844 B；离线 16 项主机单测与 `check_ui_modules.py` 通过
  （`embed` 用例覆盖：进入/刷新不自动 ensure、后台服务页行 0 OK 才解压/chmod/spawn、缺 PROC 降级）；60s watchdog 尚未上机实测。
- 2026-12-20（UI 重构，待部署）：`WIFI.7CM` 91484 B、md5 `ac85b76c6b6a7e3a06473e0ac4da6d0b`；
- 2026-12-20（preload `0a71a0dd…` / boot `3dff570e…` / `WIFI.7CM` md5 `00eea242…`，SD 由用户覆盖）：
  - 操作页显示 `后台服务`、`允许休眠` 两个开关；
  - 「允许休眠」默认开：连接后退出取景，相机正常自动休眠，按快门/电源键可亮屏唤醒，**不再黑屏死机**（休眠保护钩子生效）；
  - 已知瑕疵：唤醒后不会自动重连（休眠时系统关闭非必要进程导致 daemon 退出，重连计划丢失），后续处理见 `docs/40-UI与菜单/50-wifi_shell密码键盘UI方案.md` §7。
