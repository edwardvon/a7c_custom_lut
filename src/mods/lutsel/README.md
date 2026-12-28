# lutsel 模块文档（`LUTSEL.7CM`）

> 状态：2026-12-18 已按 Host ABI v7 落地并通过 L4 冷启动实机验收；2026-12-19 切包 HOT catalog
> 热更新/状态原子性修复（主机回归通过，见
> [49-LUT选择与LUT管理功能审查与修复](../../../docs/40-UI与菜单/49-LUT选择与LUT管理功能审查与修复.md)）。上级说明见
> [47-LUT选择与LUT管理说明](../../../docs/40-UI与菜单/47-LUT选择与LUT管理说明.md) 与
> [46-LUT架构划分与基座边界方案](../../../docs/40-UI与菜单/46-LUT架构划分与基座边界方案.md)。

## 基本信息

| 项目 | 值 |
|---|---|
| 模块 id / 符号 | `lutsel` / `zvc_mod_lutsel` |
| SD 文件 | `B:/7CM/MODS/LUTSEL.7CM`（统一成品 `prebuilt/sd/7CM/MODS/LUTSEL.7CM`，中间产物 `build/ui_mods/lutsel.7CM`） |
| 加载策略 | **boot**（`A7C_UI_MOD_POLICY=1`，容器 `flags=1`；导出 `a7c_mod_init`） |
| page7 入口 | 「LUT选择」`VIEW`，`route=1`，order=10（VIEW-only，不进入 hub） |
| Host ABI | 7（`required_abi=7`）；服务依赖 FS v2 / SD v1 / KMOD v1 / MEM v1 |
| 资源 | `ram_budget=4096`，span 49152，重定位 31；当前容器 37764 B，md5 `1b1a20f3b576e3a20611303cbc9e7b27` |
| 私有状态 | `lutsel_state.h`：LUT 选择状态 1444 B（不再位于基座/VIEW 壳） |

## 文件职责

| 文件 | 职责 |
|---|---|
| `ui_lutsel.c` | 模块描述符、`a7c_mod_init`、page7 入口、VIEW 生命周期胶水 |
| `lut_select.c` | 原生 `ViewCreativeStyle` 面板接管：五站点 `VIEW_*` 钩子、槽选择/微调与提交/取消交互 |
| `lutsel_backend.c` | `look.conf` 读取与回退、`ZVLOOK01` 包校验、FL4 加载、catalog 灌入、FD 应用与 `a7c.cfg` |
| `lutsel_exif.c` | 直出 JPG 元数据：`libmpr.so` XMP 模板 P4 指针改写（不挂代码钩子） |
| `lutsel_plan.h` | 构建期由 `tools/gen_lutsel_plan.py` 从 `lut_view_v2_manifest.json` + `viewUnified2.so` 生成：五站点偏移、原厂字节与补丁 |
| `lutsel_state.h` | LUT 选择/微调/选中记忆等模块私有状态（1444 B） |
| `look_bundle.h` / `lutsel_internal.h` | 包格式/字段定义与模块内部声明 |
| `mod_mem.c` | 模块内小工具（不依赖 libc） |

## 功能与流程

1. **初始化（`a7c_mod_init`）**
   - 在 `viewUnified2.so` 的 5 个面板站点逐站校验原厂字节，经 MEM 服务 `mprotect` 为可写并写入 8 B Thumb 跳转桩，
     逐站回读校验；任一失败按逆序恢复已写站点并进入未就绪态，不加载 FL4/不灌 catalog。
   - 读取 `/setting/a7c/look.conf`：缺失/非法/损坏时回退 SD `B:/7CM/LUTSEL/a7c_looks.bin`；
     存在但为空文件表示**显式原厂关闭**（不加载 FL4）；包内容按 `ZVLOOK01` v1/v2 校验。
   - 经 KMOD 服务加载唯一来源 `B:/7CM/LUTSEL/zvc_fl4.ko`（已加载则跳过；不再回退 `/setting/zvc/`）。
   - 灌 catalog：`CATALOG MATCH`（摘要 = 头 12 B + 各条目尾 CRC）未命中时
     `CATALOG cnt → 逐条 LOAD → COMMIT`，失败 `ABORT`；v1/非动态色度写 `MASK=0x0f`，
     v2 默认写 `0x2f`（存在 `/setting/a7c/a7c.notri` 时仍只开四路）。
   - 读取 `/setting/a7c/a7c.cfg` 恢复按 `look_id` 索引的微调/选中记忆。
2. **进入选择器**
   - 每次从 page7「LUT选择」进入都重新读取 `look.conf`（管理模块切换包后在此生效），再原子注册
     `VIEW_ACTION/CURSOR/RENDER/SETVIS/EXIT` 五个钩子（任一失败回滚返回 0）；退出 `leave` 时释放这五个钩子。
   - 原生面板显示「关闭 + 最多 18 款」；行名来自包内 UTF-8 名称，标题显示 `槽名 [短码]`；
     微调含对比度/高光/阴影/褪色/饱和度/锐度/强度，其中锐度复用原厂控件（±5）。
   - 确定提交：应用 FL4 `APPLY` 与锐度并原子写 `a7c.cfg`；成功后立即走原生 `ViewBase::closeView`
     关窗，直接停在取景画面（`leave` 返回 `ZVC_UI_LEAVE_CLOSE_TO_VIEW`，核心不再合成 MENU）；
     `MENU`/半按/取消回滚到已保存值并重新应用。
   - `MENU`/半按/取消退出经核心统一路由回第 7 页签（`armed=3` 标记）。
   - **直出 JPG 元数据（XMP）**（`lutsel_exif.c`）：经 MEM v2 `module_base("libmpr.so")` 定位后做原指针/原字节门禁，
     仅在本进程内改 `libmpr + 0x453694` 的 P4 开标签模板指针到模块常驻缓冲（不写 flash、不挂代码钩子），
     输出 `a7clut:Applied/Slot/LookId/Look/Pack/Adjust/Sharpness` 命名空间，保留 `xmp:Rating`；
     模板自动 padding，XMP 段长不变。状态在 `apply_slot`（预览/确认/回滚）、锐度微调、HOT 切包发布及关闭态
     同步更新；门禁不符或服务缺失时静默跳过，不影响 LUT 主链。EXIF UserComment 暂不实现（二期）。
3. **失败隔离**：`look.conf`/包/FL4/PATCH/APPLY 任一失败只置错误状态，不阻塞开机、基座菜单与其他模块。

## 构建与部署

```powershell
python tools\build_all.py --prebuilt        # 生成 lutsel_plan.h 并统一打包 prebuilt/sd/7CM/
python tools\build_ui_mod.py src\mods\lutsel # → build/ui_mods/lutsel.7CM（中间产物）
python tools\make_prebuilt.py                # → prebuilt/sd/7CM/MODS/LUTSEL.7CM
```

- 把 `prebuilt/sd/7CM/` 整体复制到 SD 卡（其中 `MODS/LUTSEL.7CM` 即 SD `B:/7CM/MODS/LUTSEL.7CM`）；
  设备上需同时存在 `B:/7CM/LUTSEL/zvc_fl4.ko` 与可选回退包 `a7c_looks.bin`。
- 不含 FL4 加载/面板注入逻辑的旧 `LUT.7CM` 已退役；`LUTSEL` 与 `LUTMGR` 不互相调用、不共享内存，
  只通过 `/setting/a7c/look.conf` 协作。

## 已知限制

- 冷开机不进设置菜单时，因 deferred preload 与 page7 入口查询时机，`LUTSEL`/FL4 不会初始化；
  首次打开菜单才完成加载（已知行为）。
- FL4 不随模块热卸载，随冷重启回收。
- 选择器运行文件缺失（SD 无 `zvc_fl4.ko`/回退包）时保持原厂关闭态，基座与原厂 UI 正常。
- 完整包契约与存储布局见 [47](../../../docs/40-UI与菜单/47-LUT选择与LUT管理说明.md) §2。
