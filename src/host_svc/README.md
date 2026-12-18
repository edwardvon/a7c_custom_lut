# host_svc 模块文档（通用 Host 服务）

> 状态：2026-12-18（Host ABI v7，分支 `port-upstream-v0.4.1`）。本目录实现基座向 SD `.7CM`
> 动态模块提供的**通用服务注册表**：服务按数字 ID/版本注册，新增服务或升版本不修改 `A7cUiHost`
> 结构、不提升 ABI，也不要求已有模块重编。
>
> 设计约定与用例见 [40-自绘菜单核心与模块接口设计](../../docs/40-UI与菜单/40-自绘菜单核心与模块接口设计.md) 与
> [41-自绘菜单模块接口说明](../../docs/40-UI与菜单/41-自绘菜单模块接口说明.md) §11；
> ABI 兼容策略见 [42](../../docs/40-UI与菜单/42-自绘模块动态加载与解耦方案.md) §17。

## 文件职责

| 文件 | 职责 |
|---|---|
| `a7c_ui_svc.h` | `a7c_ui_service_get(id, min_version)` 入口；主机单测注入点（非 ARM 有效） |
| `a7c_ui_svc.c` | 服务注册表与各服务实现：FS/TIME/IPC/LOG/SD/KMOD/MEM/HOOK（设备侧裸 syscall，无 libc） |
| `a7c_ui_wifi.h/.c` | 仅保留给 **v6 只读兼容视图**的 `wifi_shell` 快照/异步命令遗留适配器；新模块改用通用 FS+IPC 服务 |

## 服务清单

| ID | 名称 | 版本 | 能力 |
|---|---:|---|---|
| `0x0001` | `A7C_UI_SVC_FS` | v2（兼容 v1） | 沙箱文件：只读前缀 `/tmp/wifi_shell`、`/setting/a7c`、`/setting/zvc`；可写 `/tmp/wifi_shell`、`/setting/a7c`；`stat/list/read/write/remove/replace/mkdir/sync_dir`，原子替换由服务封装 |
| `0x0002` | `A7C_UI_SVC_TIME` | v1 | `uptime_ms` / `wall_s` |
| `0x0003` | `A7C_UI_SVC_IPC` | v1 | 非阻塞外部 daemon 通道（`send/poll/status`；如 Wi-Fi 管理 `WIFI` 通道） |
| `0x0004` | `A7C_UI_SVC_LOG` | v1 | 诊断日志输出（不阻塞、不睡眠、不起线程） |
| `0x0005` | `A7C_UI_SVC_SD` | v1 | SD 卡 `B:` 盘 Fsys 原语：`mounted/list/stat/read/write/remove`（不依赖 Linux 挂载） |
| `0x0006` | `A7C_UI_SVC_KMOD` | v1 | 内核模块 `load_file`（VFS 或 `B:/`）、`loaded`、`ctrl(fd,a,b)` 通用控制通道（LUTSEL 用它加载/控制 `zvc_fl4.ko`） |
| `0x0007` | `A7C_UI_SVC_MEM` | v1 | 匿名工作区分配/释放、进程内存读写（含 mprotect/cacheflush 与回读校验）、`protect`（LUTSEL 面板五站点注入与回滚） |
| `0x0008` | `A7C_UI_SVC_HOOK` | v1 | 声明式原生钩子的运行期控制：按 index 取回放桩、启用/停用与状态查询（配合 `a7c_mod_hooks`） |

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
3. 当前模块依赖关系：`LUTSEL`（FS v2 / SD v1 / KMOD v1 / MEM v1）、`LUTMGR`（FS v2 / SD v1 / MEM v1）、
   `WIFI`（FS v1 / IPC v1）、`LCDCAL`（SD v1，用于 SD `B:/7CM/LCDCAL.CFG` 持久化）。

## 设计约束

- 服务表为只读定长 POD + 函数表；所有调用不阻塞、不睡眠、不起线程；设备侧只用 ARM EABI 裸 syscall。
- 服务只提供通用平台能力（文件/SD/时间/日志/IPC/内存/内核模块/钩子控制），不包含 LUT、包格式、LCD 校准等业务语义。
- 新增服务/升版本：在 `a7c_ui_svc.c` 注册新 ID/版本与 vtable，并在 `a7c_ui_mod.h`/文档 41 §11 补充接口；
  不改 Host 表布局、不升 ABI；缺失或版本不足由模块判空降级。
- 主机离线单测通过 `a7c_ui_svc_test_*` 注入 FS/SD/KMOD/IPC/MEM 等 I/O 回调，无需真实设备。

## 构建与测试

服务随 `libzvc_preload.so` 一起编译：

```powershell
python tools\build_all.py --prebuilt
python tools\check_ui_modules.py
python -m unittest discover -s tools -p "test_*.py"
```
