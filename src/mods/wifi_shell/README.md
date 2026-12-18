# wifi_shell 模块文档（`WIFI.7CM`）

> 状态：2026-12-18 已按 Host ABI v7 编译，page7「Wi-Fi」入口与四入口 hub 兜底已随 L4 冷启动验收；
> 完整网络/配置操作以实机 `wifi_shell` 守护进程联调结果为准。

## 基本信息

| 项目 | 值 |
|---|---|
| 模块 id / 符号 | `wifi_shell` / `zvc_mod_wifi` |
| SD 文件 | `B:/7CM/MODS/WIFI.7CM`（构建产物 `build/ui_mods/wifi_shell.7CM`，8.3 大写改名） |
| 形态 | 自带前端 `PAGE`（四代菜单风格 640×480 自绘） |
| 加载策略 | **on_demand**（`flags=0`）；首次打开菜单 `ensure_loaded()` 时装载 |
| page7 入口 | 「Wi-Fi」`PAGE`，`route=0`，模块 order=30 / page7 order=40；进入 hub 兜底列表 |
| Host ABI | 7（`required_abi=7`）；服务依赖 FS v1（`/tmp/wifi_shell` 等）与 IPC v1（WIFI 通道） |
| 资源 | `ram_budget=12288`，span 36864，重定位 109；当前容器 33340 B，md5 `3765e9d9aba37cae59ebff94139af33f` |
| 控件预算 | 16 Panel + 18 Label |

## 文件职责

| 文件 | 职责 |
|---|---|
| `ui_wifi.c` | 模块描述符、page7 入口、五页签 UI（状态/网络/操作/端口/功能）、键位状态机与动态三语文案 |
| `wifi_snap.h/.c` | 状态快照缓存：读取并解析守护进程状态/扫描/任务文件，供 `draw` 无阻塞绘制 |

## 功能与数据访问

- 通过 Host ABI v7 **通用 FS / IPC 服务**访问机内 `wifi_shell` 守护进程（工作目录 `/tmp/wifi_shell`）：
  - **FS 只读**：`state/{status,scan,job}`、`profiles.conf`、`wifi_shell.conf`、
    `wifi_shell.port`、`wifi_shell.bind`；
  - **IPC 通道 `WIFI`（非阻塞）**：`scan` / `connect` / `disconnect` / `restart` /
    `config set <key> <value>`（Host 自动附加 `--async`）。
- 模块自身不直接做文件/网络 I/O、不起线程、不阻塞 UI 线程；`draw` 只绘制缓存状态，
  IPC 任务完成后再刷新快照。
- 五个页签：
  - **状态**：守护进程运行态、当前网络/扫描结果摘要；
  - **网络**：扫描附近网络并选择连接/断开（受 `wifi_shell` 配置控制）；
  - **操作**：重启后台服务、应用配置等；
  - **端口**：Shell 端口（1–65535）、监听范围（全部网络/仅本机）编辑；
  - **功能**：Wi-Fi 管理、Shell 命令、保存密码、自动重连等开关。
- 文案为模块内部动态注册的三语（简中/繁中/English），不修改核心静态文案表。

## 构建与部署

```powershell
python tools\build_ui_mod.py src\mods\wifi_shell   # → build/ui_mods/wifi_shell.7CM
```

- 把 `build/ui_mods/wifi_shell.7CM` 复制为 SD `B:/7CM/MODS/WIFI.7CM`；
- 运行时需机内 `wifi_shell` 守护进程已启动（提供 `/tmp/wifi_shell` 状态目录与 IPC 通道），
  否则页面显示守护进程未运行/离线信息；
- 与 `LUTSEL.7CM`/`LUTMGR.7CM`/`LCDCAL.7CM` 相同，冷开机不进菜单时不会加载（deferred preload 现有行为）。

## 依赖与边界

- 仅依赖 `zvc_ui.h`、`zvc_ui_widget.h`、`a7c_ui_mod.h`、`zvc_lang.h` 与通用 FS/IPC 服务；
  不调用任何 LUT/包业务接口，不直接访问 viewUnified2 或内核模块。
- 不提供 TCP Shell 服务本身，只提供 `wifi_shell` 的管理 UI；网络/端口配置由守护进程持久化。
