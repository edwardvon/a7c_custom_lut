# wifi_shell 模块文档（`WIFI.7CM`）

> 状态：**Host ABI v7 / boot 策略 / 首页 + 4 子页 + 内嵌后端**。
> 2026-12-25 架构优化与修复（离线测试通过，**尚未上机部署**，详见 `docs/40-UI与菜单/54-wifi_shell架构优化方案.md`）：
> - **文案直出**：49 条模块私有简中文案直接引用 `g_txt`（不再调用 `a7c_ui_title_register`），不占用全局共享的 `A7C_TITLE_MAX=48` 动态标题池；核心通用文案仍走 `a7c_ui_text(ZVC_TXT_*)`；
> - **控件预算瘦身**：实际 11 Panel + 49 Label（`WIFI_PANELS` 由 16 更正为 11，释放 5 Panel 配额；模块合计 43/48 Panel、96/96 Label）；
> - **快照同步精简**：按当前页面/模态读取所需文件（首页 status+profiles+conf、网络页 +scan、已保存 +profiles、后台服务/设置 +conf）；scan/profiles/conf 经 FS `stat(size/mtime)` 缓存跳过未变文件；新后端 `status.job.jseq` 免读 `state/job`（旧后端无 jseq 时回退读）；去掉 `handle_ok` 前后重复同步与 `leave` 无用同步；
> - **启动异步分步**：`service_start` 只显示「启动中」并预约 `FRAME_PUMP`，下一帧 `wifi_embed_prepare`（解压/校验/落盘），再下一帧 `wifi_embed_spawn`（`chmod 0755` + `PROC.spawn` 并校验 `out_pid>0`），完成后刷新为「运行中」或失败提示；`a7c_mod_init` 只读配置 + 装 PM 保护钩子 + 延迟 15 tick 预约启动，不再阻塞首帧；
> - **页内定时刷新**：`enter` 注册 / `leave` 摘除 `A7C_HOOK_FRAME_PUMP`（无待启动任务时摘除），每 15 tick 仅在网络页扫描等待、任务进行中或后台服务页时轻量轮询，状态变化才重绘；
> - **开机自启语义**：保持“首次进入菜单加载 boot 模块后自启”（A7C deferred preload 下不是上电瞬间，不打开菜单不会启动，已写入文档）；`autostart=1` 时后端豁免 60s 未连接自动关闭；`autostart=0` 时 daemon 仍按 5s tick 计数满 12 tick（60s）未连接自动关闭省电；
> - **离线配置保留**：离线切换 `autostart` 只替换/追加 `wifi_shell.conf` 的 `autostart=` 行，保留未知键与注释；文件缺失时才生成默认配置；
> - **菜单逻辑重构（2026-12-25 后续）**：页面描述表 `g_pages[]`（title/draw/ok）驱动首页与 4 子页，统一列表窗口模型 `WifiListModel`（固定行/滚动窗口/选中归一化/滚动条/触控行映射），模态键盘表 `g_modals[]` 与共享 `kp_*` 焦点/导航（密码/端口复用移动与命中框架），替换 `handle_ok/left/right/ud`、`wifi_draw`、触屏与绘制中的重复 `switch/if`；交互优化：**后台服务行 0 启动中显示「启动中」且启动中再次 OK 只保持提示不重复调度**、**数据数量变化后选中统一归一化夹紧**（列表触屏滑动未做，按审批省略）；
> - **产物**：`WIFI.7CM` **94744 B**、md5 `18d43f0de564194e13646363a2aeb213`（payload 94696 B，span 94208，relocs 194，stack_max 632 B，`flags=1` boot，`ram_budget=12288`）；内嵌后端 raw 56424 B → LZ4 37833 B（crc `62caff45`）；独立后端 87644 B（md5 `ce9f824e38210b1787c2d7786dd4d097`，`e:\coding\sony\a7c_wifi_agent` 已同步重建）；
> - **验证**：`python -m unittest tools.test_ui_mod_loader tools.test_ui_modules tools.test_wifi_ui tools.test_dlna_raw -q` 89 项通过（wifi 主机单测 22 项，新增 `sync`/`pump`/后端契约与 `embed`/`boot`/`restart_offline` 异步状态机用例）；`python tools/check_ui_modules.py` OK；尚未上机部署/真机联调。
>
> 历史记录：
> - 2026-12-24 恢复「开机自启」：模块改 boot 策略（`flags=1`、导出 `a7c_mod_init`），后台服务页行 4「开机自启」（`autostart`，默认 0）；进入页面/刷新不因该选项拉起。
> - 2026-12-21 后台默认不启动 + 60s 未连接自动关闭；仅后台服务页行 0 OK 显式启动；`REFRESH/DIAL` 仅同步重绘，不触发扫描。
> - 2026-12-20 前端 UI 重构为首页 + 4 子页（网络/已保存网络/后台服务/设置）+ 端口数字软键盘；5 行列表窗口；断开二次确认；控件 11 Panel + 49 Label。
> - 2026-12-19 密码键盘 v3（30 独立按键 Label + 6 动作键、符号页 3 页、ASCII 标点全覆盖）并接入 `A7C_HOOK_TOUCH`；同日实机确认后端 `wifi_shell` 运行于 `192.168.1.88:7777`、`WIFI status` 返回已连接且 `WIFI config list` 字段正常。
> - 已知瑕疵：休眠期间系统会清理非必要进程，daemon 不存活，唤醒后不会自动重连（见 `docs/40-UI与菜单/50` §7）。

## 基本信息

| 项目 | 值 |
|---|---|
| 模块 id / 符号 | `wifi_shell` / `zvc_mod_wifi` |
| SD 文件 | `B:/7CM/MODS/WIFI.7CM`（统一成品 `prebuilt/sd/7CM/MODS/WIFI.7CM`，中间产物 `build/ui_mods/wifi_shell.7CM`） |
| 形态 | 自带前端 `PAGE`（四代菜单风格 640×480 自绘） |
| 加载策略 | **boot**（`A7C_UI_MOD_POLICY=1`，`flags=1`，导出 `a7c_mod_init`）：首次进入菜单/首次 UI 钩子装载并执行 init（按 `autostart` 延迟分步拉起后端）；UI 面板仍在进入 page7 入口时构建 |
| page7 入口 | 「Wi-Fi」`PAGE`，`route=0`，模块 order=40 / page7 order=40；进入 hub 兜底列表 |
| Host ABI / 服务 | ABI 7；依赖 FS v2、IPC v1（WIFI 通道）、MEM v1、PROC v1、WIDGET v1、PM v1（缺失时对应能力静默降级） |
| 资源 | `ram_budget=12288`，span 94208，重定位 194，stack_max 632 B；当前容器 94744 B，md5 `18d43f0de564194e13646363a2aeb213` |
| 密码输入 | 网络页未保存加密 AP 进入内置键盘 v3：输入框 y64（空密码占位「输入 8-64 位密码」，非空显示明文尾部 16 字符 + 橙色光标，右侧 `→ SSID`）；3 行键位 y=122/202/282（10 列×60px，每键独立 CENTER Label：qwertyuiop / asdfghjkl（col9 空）/ zxcvbnm,./）；动作行 y=362 六等宽键 `[返回][Aa↔标点↔数字][123↔abc][空格][删除][连接]`；符号页 1 为 10 数字 + 20 符号，页 2 为剩余 12 ASCII 标点；焦点键帽 54×62 / 动作键 94×62；底部提示条贴底 y=446..480 |
| 端口编辑 | 后台服务页行 1 进入全屏数字软键盘：`1234 / 5678 / 90 删除 清空` + `返回 / 保存`；保存校验 1–65535 后写 `config set port`，配置未重启前显示「待应用」 |
| 上机修正 | FS v2 在 `/tmp` vfat 写出为 0600 → spawn 前经 PROC `chmod 0755`；在线判断对 `daemon.pid` 做 PROC `alive` 校验，避免旧快照误显示运行中 |
| 触屏 / 帧泵 | `enter` 注册、`leave` 摘除 `A7C_HOOK_TOUCH`（注册失败按 enter 失败回滚）；同生命周期注册 `A7C_HOOK_FRAME_PUMP` 用于分步启动与页内节流刷新（无活跃页且无待启动任务时摘除） |
| 控件预算 | 11 Panel + 49 Label（3 基础 + 5×2 行 + 30 键 + 6 动作键；模态页经 WIDGET 热更新 Label 几何）；模块合计 43/48 Panel、96/96 Label；全局含命令页预留 5/14 上限 53/110 |
| 文案 | 49 条模块私有简中直出（`g_txt[]`，不注册动态标题，占 0 个 `A7C_TITLE_MAX=48` 槽）；核心通用文案走 `ZVC_TXT_*` |
| 后端 | 7CM 内嵌 `wifi_shell` 0.2.0（raw 56424 B → LZ4 37833 B，crc `62caff45`）；含 `autostart` 配置键、`status.job.jseq`、tick 计数 60s 看门狗且 `autostart=1` 豁免；独立构建在 `e:\coding\sony\a7c_wifi_agent`（87644 B，md5 `ce9f824e38210b1787c2d7786dd4d097`） |
| 基座 | `libzvc_preload.so` 55240 B（Host ABI v7 + 通用服务 FS/IPC/MEM/PROC/WIDGET/PM + `protect_image` + 钩子表 16 槽）与配套 `zvc_boot.elf`；工程 `prebuilt/` 已随构建更新 |
| 休眠安全 | 经 PM v1 在 `libWlanResource` 挂起/恢复回调装保护钩子：休眠前写 `state/pm_suspend`，daemon 停自有 supplicant/pump 并回 `pm_suspend_ack`（保留 `last_ssid`）；唤醒后清标记。设置页「允许休眠」（`allow_sleep`，默认 1）；关闭时连接/连接任务期间经 PM 禁止自动关机。**已实机验证：允许休眠=开时休眠/唤醒正常**；已知唤醒后不自动重连 |
| 后台服务开关 | 行 0「后台服务」：运行中 OK → 写 `state/daemon_off` 并 spawn `wifi_shell shutdown`；已停止 OK → 清标记并预约分步启动；行 3「重启后台」在离线时等价启动；行 4「开机自启」（`autostart`，默认 0）：在线走 IPC `config set autostart`，离线经 FS v2 原位改写 conf；`autostart=1` 时首次进菜单加载 boot 模块后自动启动且豁免 60s 自动关闭，`autostart=0` 时 daemon 持续 60s 未连接自行退出 |

## 开机自启语义与状态转移

| 事件 | `autostart` | `state/daemon_off` | 行为 |
|---|---|---|---|
| 首次进菜单加载 boot 模块 | 0 | 任意 | 不启动；UI 进入页面也不自动 ensure |
| 首次进菜单加载 boot 模块 | 1 | 存在 | `a7c_mod_init` 清 `daemon_off`，装 PM 保护钩子，延迟 15 tick 后分步 ensure；**不打开菜单不会触发** |
| 首次进菜单加载 boot 模块 | 1 | 不存在 | 同上 |
| 后台服务行 0 OK（离线） | 任意 | 存在 | 清 `daemon_off`，分步启动（先显示「启动中」） |
| 后台服务行 0 OK（在线） | 任意 | 不存在 | 写 `daemon_off` 并请求 shutdown |
| 后台服务行 4 OK | 0→1 | 任意 | 写配置 `autostart=1` 并清 `daemon_off`（本轮不立即启动） |
| 后台服务行 4 OK | 1→0 | 任意 | 写配置 `autostart=0`（不写 `daemon_off`） |
| daemon 连续 60s 未连接 | 1 | — | **豁免**，不自动关闭（常驻） |
| daemon 连续 60s 未连接 | 0 | — | 任务空闲且非 PM 握手时自动停自有 supplicant/pump 并退出（不写 `daemon_off`） |
| 唤醒/休眠 | 任意 | — | 挂起握手期间暂停计时并清零 |

## 文件职责

| 文件 | 职责 |
|---|---|
| `ui_wifi.c` | 模块描述符、boot `a7c_mod_init`（延迟预约）、page7 入口、首页 + 4 子页、密码/端口键盘、返回/确认/触屏状态机、简中直出文案、FRAME_PUMP 分步启动与节流刷新、按页同步与 stat 缓存 |
| `wifi_snap.h/.c` | 服务解析（FS v1/v2、IPC、MEM、PROC、PM）；状态/扫描/已保存/配置解析（`status.job.jseq` 优先、旧后端回退 `state/job`）；离线配置原位改写保留未知键 |
| `wifi_embed.h/.c` | 内嵌后端 LZ4 解码 + CRC + MEM 工作区 + FS v2 原子落盘/版本 marker + PROC spawn；拆分 `wifi_embed_prepare` / `wifi_embed_spawn` 供帧泵分步调用（`spawn` 校验 `out_pid>0`）；`daemon_off` 开关与 `shutdown` |
| `embed.py` | 构建期用 zig cc `-Oz` 编译 `backend/wifi_shell.c`+`wifi_core.c`，LZ4 压缩生成 `embedded_backend.{c,h}` |
| `backend/` | 后端源码副本（与 `a7c_wifi_agent` 一致，不编入模块 ELF） |

## 功能与数据访问

- 经 Host ABI v7 通用服务访问 daemon（`/tmp/wifi_shell`）：
  - FS 只读：`state/{status,scan}`（`status.job.jseq`；旧后端回退 `state/job`）、`profiles.conf`、`wifi_shell.conf`、`wifi_shell.port`、`wifi_shell.bind`；
  - IPC 通道 `WIFI`（非阻塞）：`scan` / `connect` / `disconnect` / `restart` / `config set <key> <value>`（Host 附加 `--async`）。
- 模块不直接做文件/网络 I/O、不起线程、不阻塞 UI 线程；`draw` 只用缓存状态；按键/刷新按当前页面读取所需文件，`scan/profiles/conf` 通过 FS stat size/mtime 跳过未变文件（命令成功/配置写入后失效重读）。
- 首页 + 4 子页（单 PAGE 入口；左键或点标题区返回首页）：
  - 首页：当前网络/信号、IP、已保存数量、后台服务运行态与端口、设置入口；
  - 网络（扫描页）：行 0 扫描入口 + 4 AP（5 行窗口，滚动条）；首次进入在线空闲且无缓存自动扫描一次；扫描完成（`job_seq` 变化且非 busy）自动落焦点到已连接/首个 AP；已连接 AP 二次确认断开；加密未保存进密码键盘；REFRESH/DIAL 不触发扫描；
  - 已保存网络：5 项/页，OK 发送 `connect <ssid>`；已连接同 SSID 提示已连接；
  - 后台服务：行 0 开/关、行 1 Shell 端口、行 2 监听范围、行 3 重启后台、行 4 开机自启；
  - 设置：允许休眠、自动重连、保存密码、Wi-Fi 管理、Shell 命令 5 个开关。
- 离线时仅后台服务页可启动后端；任务进行中所有变更动作本地拦截提示「任务进行中」。
- 页面活跃且有扫描等待/任务/后台服务页时，FRAME_PUMP 每 15 tick 轻量刷新，状态变化才重绘；扫描完成自动落焦点无需下次按键。

## 构建与部署

```powershell
python tools\build_ui_mod.py src\mods\wifi_shell   # → build/ui_mods/wifi_shell.7CM（含内嵌后端）
python tools\make_prebuilt.py                      # → prebuilt/sd/7CM/MODS/WIFI.7CM 与 manifest
python tools\check_ui_modules.py
python -m unittest tools.test_ui_mod_loader tools.test_ui_modules tools.test_wifi_ui tools.test_dlna_raw -q
```

- 把 `prebuilt/sd/7CM/` 整体复制到 SD 卡（其中 `MODS/WIFI.7CM` 即 SD `B:/7CM/MODS/WIFI.7CM`）；
- 后台默认不启动：进入 Wi-Fi 页/刷新只读快照、不解压不拉起；后台服务页行 0 OK 时经 FRAME_PUMP 分步启动（版本/大小/CRC marker 命中则跳过落盘），完成后刷新状态；
- 若 `autostart=1`，首次进入菜单加载 boot 模块时 `a7c_mod_init` 清 `daemon_off`、装 PM 钩子并在 15 tick 后预约同一分步 ensure；进入页面/刷新不会因该选项拉起；`autostart=1` 时 daemon 不执行 60s 自动关闭；
- 独立后端构建：`e:\coding\sony\a7c_wifi_agent\build_wifi_shell.py`；`wifi_shell`/`start.sh`/`stop.sh`/`deploy_wifi_shell.py` 用于 USB 命令行部署与社区分发；
- 本模块、`LUTSEL.7CM`、`LCDCAL.7CM` 为 boot；`LUTMGR.7CM` 仍为 on_demand。boot 模块仅在首次进入菜单/首次 UI 钩子时装载，不是上电即加载。

## 依赖与边界

- 仅依赖 `zvc_ui.h`、`zvc_ui_widget.h`、`a7c_ui_mod.h`、`zvc_lang.h` 与通用 FS/IPC/MEM/PROC/WIDGET/PM 服务；不调用 LUT/包业务接口，不直接访问 viewUnified2 或内核模块。
- 不提供 TCP Shell 服务本身，只提供 `wifi_shell` 管理 UI；网络/端口/配置由守护进程持久化。
- 体积与内存优化（8 KB 读缓冲、逐位 CRC、后端压缩体积）按 docs/54 O10 暂缓，待实测瓶颈后再评估。

## 实机验证记录

- 2026-12-25（架构优化 O1–O9 实施，离线通过、待上机）：`WIFI.7CM` 94744 B、md5 `18d43f0de564194e13646363a2aeb213`；内嵌 raw 56424 B → LZ4 37833 B（crc `62caff45`）；独立后端 87644 B（md5 `ce9f...`）；离线全套 89 项通过、`check_ui_modules.py` OK。
- 2026-12-25（此前修复开机自启残留标记/重启无响应/看门狗 tick，离线通过、待上机）：19 项 wifi 单测通过。
- 2026-12-19（密码键盘 v3 与触屏上机确认）：相机端 `wifi_shell` 运行于 `192.168.1.88:7777`，TCP `PING`→`PONG`，`WIFI status`/`WIFI config list` 正常；密码键盘（独立按键/6 键动作行/返回键）已上机确认。
- 2026-12-20（休眠安全上机确认）：允许休眠=开时自动休眠/按键唤醒正常，不再黑屏死机；唤醒后不自动重连为已知瑕疵。
