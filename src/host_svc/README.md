# host_svc 模块文档（通用 Host 服务）

> 状态：2026-12-25（Host ABI v7，分支 `port-upstream-v0.4.1`；已注册 PROC/TOUCH/WIDGET/NET/PM v1）。本目录实现基座向 SD `.7CM`
> 动态模块提供的**通用服务注册表**：服务按数字 ID/版本注册，新增服务或升版本不修改 `A7cUiHost`
> 结构、不提升 ABI，也不要求已有模块重编。
>
> 设计约定与用例见 [40-自绘菜单核心与模块接口设计](../../docs/40-UI与菜单/40-自绘菜单核心与模块接口设计.md) 与
> [41-自绘菜单模块接口说明](../../docs/40-UI与菜单/41-自绘菜单模块接口说明.md) §11；
> ABI 兼容策略见 [42](../../docs/40-UI与菜单/42-自绘模块动态加载与解耦方案.md) §17。
> 面向模块开发者的服务能力与调用方式见 [通用服务能力与调用方式.md](通用服务能力与调用方式.md)，一页速查见 [通用服务速查.md](通用服务速查.md)。

## 文件职责

| 文件 | 职责 |
|---|---|
| `a7c_ui_svc.h` | `a7c_ui_service_get(id, min_version)` 入口；主机单测注入点（非 ARM 有效） |
| `a7c_ui_svc.c` | 服务注册表与各服务实现：FS/TIME/IPC/LOG/SD/KMOD/MEM/HOOK/PROC/TOUCH/WIDGET/NET/PM（设备侧裸 syscall / libObj 封装 / 固定映射固件钩子，无 libc） |
| `../zvc_boot/wlan_pm_hook.S` | PM v1 的 WLAN 挂起/恢复入口跳板（Thumb：sus 先调 C 预钩子再重放序言回原入口 +8；res 以 post 跳板接管 lr，原函数返回时清握手文件后回调用者） |
| `a7c_ui_wifi.h/.c` | 仅保留给 **v6 只读兼容视图**的 `wifi_shell` 快照/异步命令遗留适配器；新模块改用通用 FS+IPC 服务 |

## 服务清单

| ID | 名称 | 版本 | 能力 |
|---|---:|---|---|
| `0x0001` | `A7C_UI_SVC_FS` | v2（兼容 v1） | 沙箱文件：只读前缀 `/tmp/wifi_shell`、`/setting/a7c`、`/setting/zvc`；可写 `/tmp/wifi_shell`、`/setting/a7c`；`stat/list/read/write/remove/replace/mkdir/sync_dir`，原子替换由服务封装 |
| `0x0002` | `A7C_UI_SVC_TIME` | v1 | `uptime_ms` / `wall_epoch_s` |
| `0x0003` | `A7C_UI_SVC_IPC` | v1 | 非阻塞外部 daemon 通道（`send/poll/status`；如 Wi-Fi 管理 `WIFI` 通道）；设备侧首次发送前用 `SIOCSIFFLAGS` 自动拉起 `lo`（A7C 开机 `lo` 默认 down，否则连 127.0.0.1 报 `ENETUNREACH`） |
| `0x0004` | `A7C_UI_SVC_LOG` | v1 | 诊断日志输出（不阻塞、不睡眠、不起线程） |
| `0x0005` | `A7C_UI_SVC_SD` | v1 | SD 卡 `B:` 盘 Fsys 原语：`mounted/list/stat/read/write/remove`（不依赖 Linux 挂载） |
| `0x0006` | `A7C_UI_SVC_KMOD` | v1 | 内核模块 `load_file`（`B:/`，或 `/tmp/wifi_shell`、`/setting/a7c`、`/setting/zvc` 绝对路径）、`loaded`、`ctrl(fd,a,b)` 通用控制通道（LUTSEL 用它加载/控制 `zvc_fl4.ko`） |
| `0x0007` | `A7C_UI_SVC_MEM` | v2（兼容 v1） | 匿名工作区分配/释放、进程内存读写（`read` 先查 `/proc/self/maps` 可读区间，未映射返回错误不崩进程；`write` 含 mprotect/cacheflush 与回读校验）、`protect`（LUTSEL 面板五站点注入与回滚）；v2 追加 `module_base(name,base)` 按 soname 解析运行期基址（r-xp、文件偏移 0） |
| `0x0008` | `A7C_UI_SVC_HOOK` | v1 | 声明式原生钩子的运行期控制：按 index 取回放桩、启用/停用与状态查询（配合 `a7c_mod_hooks`） |
| `0x0009` | `A7C_UI_SVC_PROC` | v1 | 通用进程原语：`spawn(path,argv,envp,&pid)`（限绝对路径 `/tmp/wifi_shell`、`/setting/a7c`；raw syscall 双 `AF_UNIX SOCK_STREAM` socketpair：pid 通道 + exec 状态通道，父进程读到流式 EOF 才确认 `execve` 成功；不能用 `SOCK_DGRAM`，其对端关闭会返回 `ECONNRESET`/`POLLERR`）、`alive(pid)`、`kill(pid,sig)`（拒绝 `pid<=1`）、`chmod(path,mode)`（同路径白名单；vfat/posix_attr 落盘文件补可执行位）；模块不得阻塞等待 |
| `0x000A` | `A7C_UI_SVC_TOUCH` | v1 | 触摸屏原始状态 `poll(A7cUiTouchRaw*)`：640×480 逻辑坐标/接触态（固件 `state==5`）；设备侧经 libObj `getMousePosInFramebuffer/getMouseState` 读取，无阻塞；由核心帧泵归一化后经 `A7C_HOOK_TOUCH` 分发（docs/40-UI与菜单/51） |
| `0x000B` | `A7C_UI_SVC_WIDGET` | v1 | 控件几何热更新 `label_rect_i(p,x,y,w,h)`：转发 ui_core `zvc_ui_label_rect_i`（与 `panel_rect_i` 对称，改已有 Label 的位置/尺寸，不改对齐/字体/文本）；用于密码键盘按设计图重排输入框/动作键（docs/40-UI与菜单/50 §2.1） |
| `0x000C` | `A7C_UI_SVC_NET` | v1 | 通用非阻塞 TCP socket 原语 `listen_tcp/accept/recv/send/close_fd/local_ip/status`（裸 syscall：socket/bind/listen/accept/recv MSG_DONTWAIT/send MSG_NOSIGNAL/fcntl O_NONBLOCK/poll/ioctl SIOCGIFADDR；无 HTTP/LUT 语义，无内部线程）；用于 PHONELINK 7790「手机直连」网页管理服务（LUTMGR 已不使用） |
| `0x000D` | `A7C_UI_SVC_PM` | v1 | 电源原语：`suspend_guard_install`（0=已安装）在 A7C 2.02 `libWlanResource.so` 的 `wlanResource_sus/res` 入口安装保护跳板（固定映射 0x099c1000+0x31ac/0x33f8）：挂起前写 `state/pm_suspend` 通知外部 daemon 停自建 supplicant 并等 `state/pm_suspend_ack`（最多 2.5s，daemon 不在则跳过），恢复出口清握手文件（当前唤醒自动重连未生效：休眠时系统会清理非必要进程，daemon 不存活，后续由宿主钩子直接拉起 daemon/重连，见 docs/50 §7）；`auto_poweroff_inhibit/release` 转调 `libNetService.so`（0x0c900000+0x63301/0x632d1）禁用/恢复相机自动关机（对齐原生电脑遥控，供模块关闭“允许休眠”时用）；均先查 `/proc/self/maps` 防误调，缺失时模块判空降级 |

> 说明：早期 Host v2–v4 的 `lv_*`/`pack_*` 业务字段与 v6 的 4 个 wifi 字段已从当前主表迁出；v6 字段只在
> 200 B 只读兼容视图中供旧 `.7CM` 调用，新模块不得依赖。

## 模块使用方式

1. 在模块私有头/源文件声明依赖（构建期 `check_ui_modules.py` 会核对）：
   ```c
   #define A7C_UI_MOD_SERVICES {{A7C_UI_SVC_FS, 2u}, {A7C_UI_SVC_SD, 1u}}
   ```
2. 运行期先取服务、判空降级，再做即时调用；模块不保存服务内部指针，不直接做网络 I/O 或阻塞等待：
   ```c
   const A7cUiFsVt *fs = (const A7cUiFsVt *)a7c_ui_service_get(A7C_UI_SVC_FS, 2u);
   if (!fs) { /* 降级/置错误状态，不阻塞基座 */ }
   ```
3. 当前模块依赖关系（以各模块 `A7C_UI_MOD_SERVICES` 为准）：`LUTSEL`（FS v2 / SD v1 / KMOD v1 / MEM v1）、
   `LUTMGR`（FS v2 / TIME v1 / SD v1 / MEM v1 / NET v1）、
   `WIFI`（FS v2 / IPC v1 / MEM v1 / PROC v1 / PM v1 / WIDGET v1，用于内嵌后端解压落盘与拉起 daemon、密码键盘 Label 几何重排）、
   `LCDCAL`（SD v1，用于 SD `B:/7CM/LCDCAL.CFG` 持久化）、`DLNA_RAW`（MEM v2 + HOOK v1，经 im.elf 模块打开钩子事件动态解析 libInfraDlnaControl 基址并补丁，受信任逃生口）。

## 设计约束

- 服务表为只读定长 POD + 函数表；服务侧不起线程；`PROC.spawn` 采用双 `AF_UNIX SOCK_STREAM` 通道 + poll 超时（PID 1s / exec 2s，仅读到流式 EOF 判定 exec 成功），`PM` 挂起前置钩子有界轮询（最多 2.5s，挂起路径例外），其余调用不阻塞、不睡眠；设备侧只用 ARM EABI 裸 syscall。
- 服务只提供通用平台能力（文件/SD/时间/日志/IPC/内存/内核模块/钩子控制/进程拉起），不包含 LUT、包格式、LCD 校准等业务语义；FS v1 根 `/tmp/wifi_shell`、IPC 通道与 `PM` 的 WLAN 站点属于 Wi-Fi 平台兼容层（M7 待收敛）。SD/KMOD/PROC 服务已加路径白名单：SD 仅 `B:/`，KMOD 限 `B:/` + `/tmp/wifi_shell` + `/setting/a7c` + `/setting/zvc`，PROC 限绝对路径 `/tmp/wifi_shell` + `/setting/a7c` 且禁止操作 PID ≤ 1。
- 新增服务/升版本：在 `a7c_ui_svc.c` 注册新 ID/版本与 vtable，并在 `a7c_ui_mod.h`/文档 41 §11 补充接口；
  不改 Host 表布局、不升 ABI；缺失或版本不足由模块判空降级。
- 主机离线单测通过 `a7c_ui_svc_test_*` 注入 FS/SD/KMOD/IPC/MEM/PROC 等 I/O 回调，无需真实设备。

## 构建与测试

服务随 `libzvc_preload.so` 一起编译：

```powershell
python tools\build_all.py --prebuilt
python tools\check_ui_modules.py
python -m unittest discover -s tools -p "test_*.py"
```
