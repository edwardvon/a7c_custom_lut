# lcd_cal 模块文档

> 状态：动态化已完成（2026-12-17）；**2026-12-18 已按 Host ABI v7 重编并导出 page7「LCD校准」直列入口（4 条入口时经「更多功能」hub 进入；离线门禁与 L4 冷启动实机验收通过）**；**2026-12-22 改为 boot 策略（开机首帧 `a7c_mod_init` 自动从 SD 恢复并应用校准，HUD 进入时构建），离线构建/门禁通过，待 L4 上机验收**。
> 上级方案：`docs/40-UI与菜单/42-自绘模块动态加载与解耦方案.md`、`docs/40-UI与菜单/41-自绘菜单模块接口说明.md`、`docs/40-UI与菜单/43-动态菜单与page7直列入口方案.md`。

## 1. 基本信息

| 项目 | 值 |
|---|---|
| 模块 id / 符号 | `lcd_cal` / `zvc_mod_lcd_cal` |
| 标题 | `ZVC_TXT_LCD`（LCD 校准） |
| 形态 | A（自带后端，引擎随模块打包进 `.7CM`） |
| kind | `ZVC_UI_KIND_HUD`（跨视图叠加层，自带 layer 与按键入口） |
| route / order | 描述符 `0` / `20`；page7 入口 `{title=ZVC_TXT_LCD, route=0, kind=PAGE, order=30}`（`a7c_mod_page7`） |
| 预算 | `panel_budget=10`、`label_budget=16`（与 `HUD_BYTES` 一致） |
| 动态内存 | `A7C_UI_MOD_RAM_BUDGET=0`，不使用 `host->mem_alloc`；控件池经 `zvc_ui_pool(ui, HUD_BYTES)` 按 owner 分槽领取 |
| Host ABI | `A7C_UI_HOST_ABI=7`（`A7cUiHost` 188 B = v1-v4 184 B + `service_get`；默认按 v7 编译，旧 ABI v5/v6 `.7CM` 由 v7 宿主只读兼容视图零重编运行；更早/越界版本被头部拒绝） |
| 加载来源 | SD：`B:/7CM/MODS/LCDCAL.7CM`（8.3 大写文件名；无内置回退） |
| 加载策略 | **boot**（`A7C_UI_MOD_POLICY=1`，容器 `flags=1`）：preload 在 im.elf 早期安装帧泵跳板，冷开机首帧自动 `ensure_boot()` 装载并执行 `a7c_mod_init`（校准生效 hook）；HUD 调节界面仍只在进入 page7 入口时 `enter` 构建 |

## 2. 文件职责

| 文件 | 职责 |
|---|---|
| `ui_lcd_cal.c` | 模块描述符 `zvc_mod_lcd_cal`；`enter/action/draw/leave` 壳；把 `ZvcUiKey` 映射到 HUD 既有动作码 20/21/6/5/1 |
| `lcd_hud.c/.h` | 独立 LCD 校准 HUD：图层/面板/标签构建与重绘、按键状态机、Host hook 注册、帧泵、隐藏/显示与生命周期 |
| `lcd_cal.c/.h` | 校准引擎：profile/预设/渲染与同源 CRC32，不依赖 `zvc_guard.h` |
| `lcd_a7c.c/.h` | A7C 显示页 RAM 读写后端（`zvc_lcd_a7c_open/apply/restore`）；只改运行期内存，重启恢复 |

已移除的旧文件：`src/zvc_boot/lcd_hud_hook.S`（B1 收敛后无引用；EventManager push / 帧泵站点统一由核心跳板 + Host `hook_add/del` 分发）。

## 3. 生命周期与交互

1. **进入**：page7 直列入口「LCD校准」（或超限时 hub 中的「LCD 校准」）→ 核心 `ui_launch_route(ui, zvc_mod_lcd_cal, 0)` / `zvc_ui_launch(ui, zvc_mod_lcd_cal)` → `lcd_cal_enter()`：
   - `lcd_hud_set_host(1)` 标记宿主管理模式；
   - `lcd_hud_enter(ui)` 构建 HUD 图层（`zvc_ui_pool` 领取控件池）、打开 LCD 后端、通过 `a7c_ui_hook_add` 注册 `FRAME_PUMP` 与 `EVT_PUSH` 节点；
   - 因模块 kind=HUD，核心会投递一次合成 MENU 事件关闭 view 0x20，HUD 在取景画面继续驻留。
2. **按键**：
   - 宿主视图内由 `zvc_ui_on_action` 走 `lcd_cal_action` → `lcd_hud_host_action`；
   - 跨视图/取景/回放由核心 EVT hook 转交 `lcd_hud_evt_hook`（`a7c_ui_hook_add(A7C_HOOK_EVT_PUSH, ...)`），点击/长按按事件 id 低半字节区分，消费的按键记录在 `cons_mask` 配对释放；
   - 上下移动焦点（开关/预设/恢复/8 轴），左右调值并立即应用，OK 确认（恢复原厂需二次确认），回放模式下 OK 切换浏览/调节态。
3. **MENU 退出 HUD**：
   - `host=1`（宿主视图仍打开）时 MENU 放行给固件关闭宿主视图；
   - `host=0`（独立 HUD）时消费 MENU 并调用 `lcd_hud_exit()`：
     - 置 `active=0`、清待决状态、发隐藏请求；
     - 立即摘除 EVT 钩子；帧泵钩子保留到下一帧，由 `lcd_hud_ui_pump()` 先执行 `hud_ui_hide()`，再自行摘除帧泵钩子（防止隐藏请求永远得不到执行、HUD 冻结）；
     - 校准结果保存在 SD 配置中；重启后由 boot 自启的 `a7c_mod_init` 自动载入并应用（`enabled=0` 时保持原厂）。
4. **离开模块视图**：`lcd_cal_leave()` 调用 `lcd_hud_host_exited()`（清 host、重铺 HUD 图层），返回 `ZVC_UI_LEAVE_CLOSE_TO_VIEW`。

依赖边界：模块只使用核心公共头 `zvc_ui.h`、`zvc_ui_widget.h`、`a7c_ui_mod.h`、`zvc_lang.h`；不依赖 `pack_*`/`lv_*` 业务服务（C-1 Host 业务组当前未被本模块调用）。

## 4. 构建与门禁

```powershell
python tools/build_ui_mod.py src/mods/lcd_cal
python tools/check_ui_modules.py
python -m unittest discover -s tools -p "test_*.py"
```

当前离线产物（2026-12-18 Host ABI v7 重编，page7 直列入口）：

- `prebuilt/sd/7CM/MODS/LCDCAL.7CM`（中间产物 `build/ui_mods/lcd_cal.7CM`）：23120 B、span 24576、重定位 7、`ram_budget` 0、`flags=1`（boot），含 68 B `a7c_mod_page7`
- 文件 md5：`15d2a4eaa53bac0ddd303a85f7eb9c0a`
- 需与含 boot 自启帧泵的 preload/prebuilt 配套（prebuilt `libzvc_preload.so` 55240 B、`zvc_boot.elf` 18128 B、`page7.bin` 4858 B、`lut_view.bin` 1908 B；旧 v5/v6 `.7CM` 经只读兼容视图运行，更早/越界版本按头部拒绝）
- `check_ui_modules.py`（preload text 43252 B / bss 统计 31684 B）、`test_ui_modules.py`（26 项）、`test_prebuilt.py`（3 项）、`test_ui_mod_loader.py`（25 项）与 boot gates 通过

部署方式：执行 `python tools/build_all.py --prebuilt`；因 boot 自启机制位于 preload，需同时按 L4 备份并更新 `/setting/zvc/` 的 `prebuilt/libzvc_preload.so`、`prebuilt/zvc_boot.elf`（`persist.py install`，配套 `page7.bin`/`lut_view.bin` 未变），并把 `prebuilt/sd/7CM/MODS/LCDCAL.7CM` 覆盖 SD 卡 `B:/7CM/MODS/LCDCAL.7CM` 后重启；回退用旧载荷或卸载。

## 5. 验证记录

### 已完成（2026-12-17）

- 离线：模块自包含构建、ABI v4 校验、`check_ui_modules.py`、105 项单测通过。
- 真机：冷重启后首次直接进入 hub（不先开 LUT 选择）可正常列出「LUT 管理」/「LCD 校准」；进入 LCD 校准 HUD、按键调节、退出流程可运行；`/tmp/page7.log` 无 `F` 崩溃记录、`/tmp/lcd_hud.log` 有完整按键序列。
- preload 延迟装载缓存一致性修复已上线验证（`lv_deferred.c` 在镜像拷贝/重定位后调用 `__ARM_NR_cacheflush(0x0f0002)`，解决首次进 hub 偶发 I-cache 取到零缓存行导致 `zvc_fsys_list_dir` 崩溃）。

### 待补测（MENU 退出修复，当前构建已包含）

问题现象：进入 LCD 校准 HUD 后按 MENU 不退出，且 HUD 不再响应任何按键。

修复内容：`lcd_hud_exit()` 不再在隐藏请求执行前摘除帧泵钩子；`lcd_hud_ui_pump()` 在 `active=0` 时先落隐藏请求，再自行摘除泵钩子（详见 §3 第 3 步）。

待补单测项（2026-12-18 历史构建 md5 `01941861…`；2026-12-22 boot 策略构建为 `79a384db…`）：

1. 冷重启，进入 hub →「LCD 校准」，确认 HUD 显示，方向键/OK 均能正常移动焦点、调值；
2. 按 **MENU**：HUD 应立即消失、不再冻结，且屏幕恢复正常按键响应；
3. 再次进入「LCD 校准」→ 再按 MENU 退出，重复 ≥2 次结果一致；
4. 只读核对：`/proc/<im.elf>/maps` 仍为 `30000000-3003d000 rwxp`，`/tmp/page7.log` 无 `F` 行，进程存活；
5. 验证通过后回填本项状态。

## 6. 注意事项

- 修改 `lcd_hud_exit()` / `lcd_hud_ui_pump()` 时必须保持“先落隐藏、后摘泵钩子”的顺序，否则会复现 HUD 冻结。
- HUD 的 Host hook 节点 owner 由 `a7c_ui_enter_begin/end` 设置为模块描述符；`a7c_ui_hook_del` 必须在模块 owner 上下文内调用（帧泵回调内由核心自动 `owner_push/pop`）。
- 校准写显示页 RAM，不落 flash；同时经 v7 SD 服务持久化到 SD `B:/7CM/LCDCAL.CFG`（60 B 标准 wire 格式 + 1 B 预设序号）。开关/预设/调值/恢复原厂后由 UI 帧泵合并落盘（停手约 0.6 s 或松键后写一次）；模块加载（`a7c_mod_init`）及首次进入 HUD 时自动读取解码，`enabled` 时先由 `zvc_lcd_a7c_open()` 拍原厂快照再应用；SD 缺失/文件损坏/CRC 错时忽略文件并保持未校准。恢复原厂仍走 HUD 二次确认，并会把「关闭 + 全零」写回 SD。
- `.7CM` 文件名需为 8.3 大写 `LCDCAL.7CM`；模块描述符内部 id 仍为小写 `lcd_cal`。
