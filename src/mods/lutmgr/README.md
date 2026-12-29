# lutmgr 模块文档（`LUTMGR.7CM`）

> 状态：2026-12-18 已按 Host ABI v7 落地并通过 L4 冷启动实机验收（包列表/待导入/删除三页签与切换生效）；
> 2026-12-19 SD 大小写/长包名活动识别/导入优先级与回滚修复（主机回归通过，见
> [49-LUT选择与LUT管理功能审查与修复](../../../docs/40-UI与菜单/49-LUT选择与LUT管理功能审查与修复.md)）。
> 上级说明见 [47-LUT选择与LUT管理说明](../../../docs/40-UI与菜单/47-LUT选择与LUT管理说明.md)。

## 基本信息

| 项目 | 值 |
|---|---|
| 模块 id / 符号 | `lutmgr` / `zvc_mod_lutmgr` |
| SD 文件 | `B:/7CM/MODS/LUTMGR.7CM`（统一成品 `prebuilt/sd/7CM/MODS/LUTMGR.7CM`，中间产物 `build/ui_mods/lutmgr.7CM`） |
| 加载策略 | **on_demand**（`flags=0`，无常驻 `a7c_mod_init`）；首次打开菜单 `ensure_loaded()` 时装载 |
| page7 入口 | 「LUT管理」`PAGE`，`route=0`，order=20（同时进入 hub 的 PAGE 模块列表） |
| Host ABI | 7（`required_abi=7`）；服务依赖 FS v2 / SD v1 / MEM v1 |
| 资源 | `ram_budget=12288`，span 57344，重定位 11；C3 瘦身后当前容器 28396 B（原含网页页/7790 为 60920 B） |
| 控件预算 | 15 Panel + 20 Label（三页签；原 16+21） |
| 通信职责 | C3 起网页页/7790 HTTP/token 已迁入 `PHONELINK.7CM`；本模块仅保留包库 UI/存储，不依赖 TIME/NET；`web/` 为共享静态页源码（由 `make_prebuilt.py` 打包到 SD `B:/7CM/WEB/`，由 PHONELINK 7790 提供） |

## 文件职责

| 文件 | 职责 |
|---|---|
| `ui_lutmgr.c` | 模块描述符、page7 入口与生命周期胶水 |
| `lut_manage.c` | 三页签管理页 UI 与键位/状态机（列表 / 待导入 / 删除） |
| `lutmgr_store.c` | 包库枚举、导入/切换/删除、`look.conf` 原子写与失败回滚、上限与错误码 |
| `lutmgr_internal.h` / `mod_mem.c` | 内部声明与小工具 |
| `look_bundle.h` | `ZVLOOK01` v1/v2 包头/条目校验（与 LUTSEL 同规格） |
| `web/` | 7790 网页管理静态资源源码（`INDEX.HTM`/`APP.JS`/`STYLE.CSS`，运行时由 PHONELINK 提供） |

## 功能与语义

管理页使用四代风格自绘（纯黑底、左侧三色页签块、6 行滚动列表、页码、底部双软键），左右键循环三页：

1. **包列表**：合并 SD `B:/7CM/LUTS/*.bin` 与机身缓存 `/setting/a7c/packs/*.bin` 中的有效 `.bin`
   （v1/v2 均可识别，同名以 SD 为准），自然序排序；`*` 标记 `/setting/a7c/look.conf` 指向的活动包；
   按 OK 校验后切换。
2. **待导入**：合并列出 SD 包库与内部收件箱 `/setting/a7c/import/*.bin`（去重、同名 SD 优先）；
   按 OK 校验后导入。
3. **删除**：按 OK 二次确认后删除同名 SD 与缓存文件；若删除的是活动包，自动切换到剩余首包并更新
   `look.conf`；无剩余包则写空 `look.conf`（选择器进入显式原厂关闭态）。

切换 / 导入 / 删除语义：

- **切换**：校验目标包 `ZVLOOK01` 后，把设备路径原子写入 `look.conf`
  （SD 来源 `B:/7CM/LUTS/<name>.bin`，缓存来源 `/setting/a7c/packs/<name>.bin`）。
- **导入 SD 来源**：校验并复制到 `/setting/a7c/packs/<name>.bin`，`look.conf` 指向 SD 路径。
- **导入收件箱来源**：校验后原子写缓存，`look.conf` 指向缓存路径，成功后删除收件箱文件。
- 写缓存失败不动旧缓存；`look.conf` 失败时回滚缓存到导入前状态（原本没有则删除）。
- 18 包上限按 SD+缓存去重后的已有包数统计；仅新名字且已满时拒绝（错误码：满 `-122`、IO `-117`、
  包损坏/非法 `-1`）。
- 退出/返回由核心统一路由回第 7 页签（`armed=3`）。
- **边界**：本模块不加载 FL4、不灌 catalog、不修改 viewUnified2 面板五站点，也不触碰选择器私有状态；
  只通过 `look.conf` 与 `LUTSEL` 协作。

## 构建与部署

```powershell
python tools\build_ui_mod.py src\mods\lutmgr   # → build/ui_mods/lutmgr.7CM（中间产物）
python tools\make_prebuilt.py                  # → prebuilt/sd/7CM/MODS/LUTMGR.7CM
python tools\check_ui_modules.py               # 模块静态门禁
```

- 把 `prebuilt/sd/7CM/` 整体复制到 SD 卡（其中 `MODS/LUTMGR.7CM` 即 SD `B:/7CM/MODS/LUTMGR.7CM`）；旧 `LUT.7CM` 需从 SD 移除。
- 与 `LUTSEL.7CM`、`LCDCAL.7CM`、`WIFI.7CM` 同处 `B:/7CM/MODS/`；无模块时第 7 页签仍保留并显示一行提示。
- `look.conf` 契约、包格式与验收记录详见 [47](../../../docs/40-UI与菜单/47-LUT选择与LUT管理说明.md)。
