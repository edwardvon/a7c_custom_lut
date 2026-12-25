# ui_core 模块文档（UI 核心与动态模块底座）

> 状态：2026-12-19 现行实现（Host ABI v7，含 2026-12-18 声明式原生钩子与命令型模块扩展；分支 `port-upstream-v0.4.1`）。本目录是 UI 底座核心，编入
> `libzvc_preload.so` 并随 `lut_view.bin` 在进程内运行；LUT/LCD/Wi-Fi 等业务全部位于 SD `.7CM` 模块，
> 核心不感知具体业务 id。
>
> 设计总览见 [40-自绘菜单核心与模块接口设计](../../docs/40-UI与菜单/40-自绘菜单核心与模块接口设计.md)，
> 接口契约见 [41-自绘菜单模块接口说明](../../docs/40-UI与菜单/41-自绘菜单模块接口说明.md)，
> 动态加载与接入规范见 [42-自绘模块动态加载与解耦方案](../../docs/40-UI与菜单/42-自绘模块动态加载与解耦方案.md)。

## ui_core 是什么，有什么用

一句话：**ui_core 是相机自绘菜单的「底座 + 调度台」**。它把原厂第 7 页签的入口接到自己的界面体系，统一管理页面跳转、按键/触屏、画面绘制、模块加载与安全约束，让 LUT、LCD 校准、Wi-Fi 等功能模块只写自己的业务逻辑。

- **菜单总管**：决定当前显示哪个页面、按键/点击后去哪里、退出时如何统一回到第 7 页签，以及超过 3 个入口时如何用「更多功能」hub 兜底。
- **模块宿主**：从 SD 卡按需加载 `B:/7CM/MODS/*.7CM`，为每个模块分配标题、入口顺序、内存与控件预算；插入或删除模块后重开菜单即可生效。
- **安全闸门**：替模块统一做固件原字节校验、原生钩子安装与失败回滚、控件/内存限额、简中文案和触摸分发，避免各模块各自乱改原厂内存。

### 主要好处

- **功能与基座解耦**：新增一个功能只需做一个独立 `.7CM` 放到 SD 卡，不必改 `preload`/`boot` 或重刷固件；不用时删掉模块文件即可。
- **能力复用，风格统一**：控件、列表、滚动、触摸、路由、通用命令页、原生钩子等公共能力由核心实现一次，所有模块共用，交互和视觉效果保持一致。
- **更安全可控**：模块不能直接写 `libObj` 地址或私自打补丁，所有原生改动都要经核心校验与回滚；控件、Label、内存有硬上限，异常模块会被拒绝加载而不是拖垮整个菜单。
- **不破坏原厂体验**：原厂六页签、取景与回放触摸保持原样；只有注册了触摸交互的页面才会读取触摸，没有任何模块时第 7 页签也只显示一行提示。
- **兼容与加载成本低**：Host ABI v7 保持稳定，新增能力走通用服务，旧 `.7CM` 可零重编运行；boot 模块在开机首个 UI 帧加载，on_demand 模块在首次打开第 7 页签时统一加载，冷开机不进菜单仍会加载 boot 模块。
- **便于开发和验证**：模块可按 boot / on_demand 两种策略加载，支持热插拔；核心与模块都能在电脑上跑离线单测，减少每次上机验证的成本。

## 分层位置

```text
page7 shim（原厂菜单适配，src/page7_menu/shim）
        │ zvc_ui_route_state.armed = 0x10+token / 2 hub / 3 回页签
        ▼
lut_view.c 通用 VIEW 转发壳（preload 平台壳，五站点转调 zvc_ui_on_*）
        ▼
ui_core（本目录：路由/生命周期/控件池/钩子/入口表/装载器）
        ├──► host_svc（通用服务注册表：FS/TIME/LOG/IPC/SD/KMOD/MEM/HOOK/PROC/TOUCH/WIDGET）
        ▼
SD `.7CM` 模块（LUTSEL / LUTMGR / LCDCAL / WIFI ...，经 A7cUiHost v7 访问宿主）
```

## 公共头与 ABI

| 头文件 | 内容 |
|---|---|
| `zvc_ui.h` | 模块可见核心接口：`ZvcUiKey`、`ZvcUiKind`（`PAGE=1` / `HUD=2` / `CMD=3`）、`ZvcUiLeave`（`CLOSE_TO_HUB=3` 为遗留值，等价 `CLOSE_TO_TAB7`）、44 B `A7cUiModule` 描述符、预算上限（模块合计 48 Panel / 96 Label，核心命令页另预留 5 Panel / 14 Label，合计硬上限 53 / 110、最多 16 模块）、链接段自注册 `A7C_UI_MODULE_REGISTER`、`zvc_ui_on_*` 五站点入口 |
| `zvc_ui_widget.h` / `zvc_ui_theme.h` | 控件原语（Panel/Label/列表/文本，含几何热更新 `zvc_ui_label_rect_i`）与 libObj 地址、图层、控件池、颜色 token 的唯一出处；模块不得直接写 `LIBOBJ + 0x...` |
| `a7c_ui_mod.h` | 动态模块 ABI：Host ABI v7（188 B = v1-v4 184 B + `service_get`；保留 v5=184 B / v6=200 B 只读兼容视图）、服务 ID 宏与 `A7cUiHost` 函数表、`A7C_UI_MOD_POLICY`（boot/on_demand）、`A7C_UI_MOD_SERVICES` 服务依赖声明、`a7c_mod_page7`（68 B，最多 4 入口）、`title_register`、`a7c_ui_hook_add/del`、内存配额接口；以及可选的声明式原生钩子（`a7c_mod_hooks`，332 B，最多 8 条）与命令型模块（`a7c_mod_cmds`，260 B，最多 8 项）契约 |
| `zvc_ui_route.h` | 基座通用路由状态 `ZvcUiRouteState`（36 B：`armed` 在偏移 0 + `diag[8]`）；只承载通用路由/直达回页签标记，不含 LUT 业务状态 |

路由约定（`zvc_ui_route_state.armed`）：

- `0`：原厂透传；`1`：历史旧值（已停用，核心不产生不消费）；
- `2`：溢出兜底 hub（「更多功能」）；
- `3`：退出后回第 7 页签请求（page7 shim 在 `set_root` 消费并复位）；
- `0x10+`：page7 动态入口 token（核心统一分配，映射到「模块 + route + kind」）。

## 文件地图

| 文件 | 职责 |
|---|---|
| `ui_core.c` | 核心状态机：page7 token 分派、生命周期（enter/action/draw/leave）、原生 VIEW 五站点钩子分发、退出/回第 7 页签、HUD 宿主切换 |
| `ui_internal.h` | 核心内部类型、全局状态与函数声明（不向模块暴露） |
| `ui_registry.c` | 运行时模块注册表：遍历 `a7c_ui_modules` 段、校验/去重、动态模块注册/移除、全局控件预算统计 |
| `ui_hub.c` | 核心内置 hub（`kind=PAGE`、`route=2`，5 Panel + 9 Label）：入口 >3 条时列出有 PAGE 入口的模块；VIEW-only 入口不显示；支持触屏点击进入与上下滑动切换 |
| `a7c_ui_services.c` | 设备侧 Host 函数表接线、兼容视图、动态标题表（`A7C_TITLE_MAX=48`）、按 owner 分槽的 UI 控件池（含核心命令页伪 owner）、钩子节点表（`A7C_HOOK_MAX=16`，含 `A7C_HOOK_TOUCH`）与加锁快照分发、设备版装载器/配额内存/镜像页权限 ops |
| `a7c_mod_loader.c/.h` | SD `B:/7CM/MODS/*.7CM` 扫描与目录指纹热插拔、`boot`/`on_demand` 两阶段装载、校验/映射/重定位/注册/`a7c_mod_init` 调用/卸载回收 |
| `a7c_mod_parse.c/.h` | `.7CM` 容器解析（48 B 头、ABI 版本/策略 flags/服务依赖、段与重定位校验） |
| `a7c_ui_arena.c/.h` | 模块工作区/控件池配额内存分配与 Arena 管理 |
| `a7c_ui_mod_shim.c` | 动态模块侧的 `zvc_ui_*`/`a7c_ui_*` 转发实现（`-DA7C_UI_DYNAMIC` 时把调用转给入口保存的 `g_host`） |
| `a7c_native_hooks.c/.h` | 声明式原生代码钩子管理器：模块注册后统一安装/回滚；原字节门禁、区间冲突检查、回放桩生成、`HOOK` 服务运行期控制 |
| `ui_cmd_page.c` | `ZVC_UI_KIND_CMD` 通用命令页：渲染/按键/触屏点击与滑动/返回第 7 页签由核心统一实现，模块只提供 `a7c_mod_cmds` 条目与 get/set 回调 |
| `zvc_ui_widget.c` | 控件原语实现（Panel/Label/列表/滚动/绘制；`zvc_ui_label_rect_i` 几何热更新供 WIDGET 服务转发） |

## 模块装载与运行规则

- **策略**：模块在私有源码定义 `#define A7C_UI_MOD_POLICY 1u` 表示 `boot`（容器 `flags bit0=1`，如 `LUTSEL.7CM`、`LCDCAL.7CM`）；缺省为 `on_demand`（如 `LUTMGR`/`WIFI`）。preload 在 `im.elf` 早期安装帧泵跳板（`zvc_ui_boot_early`），开机首个 UI 帧由 `zvc_ui_pump_hook` 自动 `ensure_boot()` 装载 boot 模块（SD 未就绪时每 30 帧重试）；`a7c_ui_page7_entries()` 查询时同样先 `ensure_boot()` 再 `ensure_loaded()`，首次打开菜单即返回完整入口表。
- **可选导出**：`a7c_mod_init`（装载注册后调用，如 LUTSEL 初始化）、`a7c_mod_page7`（page7 入口表）、`a7c_mod_hooks`（声明式原生钩子）、`a7c_mod_cmds`（命令型模块条目）。

### 声明式原生钩子与命令型模块

- **`a7c_mod_hooks`（`A7cNativeHookDef`，332 B，最多 8 条）**：模块声明目标站点与期望原字节，核心在 `mod_add` 之后、`a7c_mod_init` 之前整表安装，任一条失败即整表回滚并弃载模块（`A7C_MOD_FAIL_HOOK=14`）。站点支持 `ABS`（绝对 VA）、`LIBOBJ`（`libObj` 基址+偏移）、`VIEW`（`viewUnified2` 基址+偏移）；`AVCAM` 预留，当前安装会拒绝。模式支持 `REPLACE`（写 Thumb 跳转并生成可调用回放桩）与 `WORD_PATCH`（4 字节对齐首个字替换）；`orig_len` 只接受 8/12/16。安装前逐条校验原字节与核心/其它模块区间冲突，写入走 RWX→逆序写→cacheflush→R-X→读回复核；卸载前仅当补丁字节未被外部改写时才还原 `orig`。运行期通过 `A7C_UI_SVC_HOOK`（`0x0008`, v1）的 `replay(index)` / `enable(index,on)` / `state(index)` 控制。
- **`a7c_mod_cmds`（`A7cCmdDef`，260 B，最多 8 项、每项 CYCLE 最多 16 选项）**：`kind=ZVC_UI_KIND_CMD` 模块只提供命令条目与 get/set 回调，`enter/action/draw/leave` 与 `panel_budget/label_budget` 可省略/为 0；核心通用命令页（`ui_cmd_page.c`）用核心自有控件池绘制标题与值两列、最多 6 行，不占模块 UI 池预算。条目类型支持 `TOGGLE` / `ACTION` / `CYCLE`；`a7c_mod_init` 之后注册，失败计 `A7C_MOD_FAIL_CMD=15` 并回滚弃载。未显式导出 `a7c_mod_page7` 时核心按模块 `title/order` 自动合成 page7 入口（显式表覆盖合成项）；无命令项的纯钩子 CMD 模块不进入 page7/hub。
- **热插拔**：`set_root` 每次重查 SD 目录指纹；插入新 `.7CM` 后重开菜单即可出现入口；已装载模块驻留至重启。
- **page7 入口策略**：入口 ≤3 条全部直列；>3 条显示前 2 条 +「更多功能」hub；当前 5 个模块（`LUT选择`10 / `LUT管理`20 / `LCD校准`30 / `Wi-Fi`40 / `DLNA RAW`50）走 2+hub；无模块仍保留第 7 页签并输出一行 `armed=0` 提示。
- **生命周期**：自绘模块 `enter → action/draw → leave`；`VIEW` 入口在 `raw==0` 时进入原生 view 并只向当前活跃模块分发五个 `VIEW_*` 钩子，退出依次派发 `VIEW_EXIT`、调用模块 `leave`、清 token 并统一 `armed=3` 回第 7 页签。page7 入口 token 与动态文案 ID 均按固定槽位管理，模块卸载只清空自身槽位、不重排其它模块。
- **deferred preload**：`libzvc_preload.so` 与 UI 核心在 `im.elf` 首次五站点调用时才映射；冷开机不进菜单时不装载 `.7CM`/FL4（已知行为）。
- **ABI 兼容**：容器头 `0x0C` 声明模块编译所用 Host 视图 ABI（5/6/7）；v7 宿主提供 v5/v6 只读兼容视图，旧模块无需重编。新增通用能力走 `service_get` 注册表（见 [src/host_svc/README.md](../host_svc/README.md)），不改 Host 表、不升 ABI；v2–v4 业务字段（`lv_*`/`pack_*`）已置 NULL 废弃。

## 模块开发红线

1. 模块只 include `zvc_ui.h`、`zvc_ui_widget.h`、`zvc_ui_theme.h`、`a7c_ui_mod.h`、`check_ui_modules.py` 白名单共享头（`zvc_lang.h`/`zvc_look_adjust.h`/`zvc_cfg.h`；LUT/FL4 模块按需 `fl4_kmod/dyn_look.h`）与本模块头文件，不互相调用/共享内部状态；跨模块只经通用服务或磁盘契约（如 `/setting/a7c/look.conf`）。
2. 模块不出现 `LIBOBJ + 0x...` UI 地址、原生 view action 号或直接写原生内存；需要改原生代码时优先导出 `a7c_mod_hooks`，由核心统一门禁、安装与回滚；命令型界面导出 `a7c_mod_cmds`，由核心通用命令页渲染。**例外（受信任逃生口，2026-12-25 决策）**：`MEM` 服务的 `write` 仍允许既有受审模块做运行时补丁（当前仅 `LUTSEL` 的原生面板注入与 `DLNA_RAW` 的 libInfraDlnaControl 补丁，后者带原字节门禁、状态回读与失败回滚）；新模块不得自行用 MEM 改原生代码，确需补丁须走 `a7c_mod_hooks` 或单独评审。
3. 不使用 libc/浮点/`__aeabi_*`/线程/阻塞 I/O/VLA/大静态数组；动态内存仅在 `enter` 作用域通过 `a7c_ui_mem_alloc` 申请且不超过 `ram_budget`；控件数不超过描述符预算。
4. 文案为简中单语：核心通用文案用静态 `ZVC_TXT_*`，模块私有文案可直接引用模块 `.rodata` 简中常量（不必调用 `title_register`，避免占用全局 48 槽共享动态标题池）；仅需把模块私有文案作为 `a7c_ui_text(id)`/入口标题 ID 时才用 `title_register(txt)`。不要在 `/tmp` 热路径写同步日志。
5. 只允许 `R_ARM_RELATIVE` 重定位、ET_REL/EM_ARM/EABI5；`draw` 仅在 `enter`/`action` 上下文调用。
6. 触摸交互经 `a7c_ui_hook_add(A7C_HOOK_TOUCH, fn, arg)` 注册（回调运行于 UI 线程，可重绘）；禁止模块直连 libObj 触摸偏移或在未做区域仲裁的 HUD/VIEW 中抢占原厂触摸（docs/40-UI与菜单/51）。

## 构建与校验

```powershell
python tools\build_all.py --prebuilt          # preload + VIEW 壳 + boot/prebuilt
python tools\build_ui_mod.py src\mods\lutsel  # 构建单个 SD .7CM 模块
python tools\check_ui_modules.py              # 模块头/服务依赖/预算/段约束静态门禁
python -m unittest discover -s tools -p "test_*.py"
```

相关模块文档见 [src/mods/README.md](../mods/README.md)；通用服务能力与调用方式见
[src/host_svc/通用服务能力与调用方式.md](../host_svc/通用服务能力与调用方式.md)，实现在 [src/host_svc/README.md](../host_svc/README.md)。
