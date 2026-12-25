# SD 动态模块索引（`B:/7CM/MODS/*.7CM`）

> 状态：2026-12-18（Host ABI v7，分支 `port-upstream-v0.4.1`）。本目录源码由
> `tools/build_ui_mod.py` 独立编译为无 libc、仅 `R_ARM_RELATIVE` 重定位的 `.7CM` 容器，
> 放到 SD 卡 `B:/7CM/MODS/` 后由 `ui_core` 动态装载；与基座、page7、FL4 无需一起重编。

## 当前模块

| 模块 id | SD 文件 | 源码 | 策略 | 形态 / page7 入口 | 资源预算 | 当前容器 / md5 | 说明文档 |
|---|---|---|---|---|---:|---|---|
| `lutsel` | `LUTSEL.7CM` | `src/mods/lutsel/` | **boot**（`flags=1`，导出 `a7c_mod_init`） | `VIEW`「LUT选择」route=1 order=10 | 4096 | 32608 B / `f621a1484c80aa631349190970334d47` | [lutsel/README.md](lutsel/README.md) |
| `lutmgr` | `LUTMGR.7CM` | `src/mods/lutmgr/` | on_demand | `PAGE`「LUT管理」route=0 order=20 | 12288 | 60920 B / `1be370b2e0861738113f4c4a7cd8d305` | [lutmgr/README.md](lutmgr/README.md) |
| `lcd_cal` | `LCDCAL.7CM` | `src/mods/lcd_cal/` | **boot**（`flags=1`，导出 `a7c_mod_init`；开机首帧恢复校准，HUD 仅进入时构建） | `HUD` / page7「LCD校准」PAGE order=30 | 0 | 23120 B / `15d2a4eaa53bac0ddd303a85f7eb9c0a` | [lcd_cal/README.md](lcd_cal/README.md) |
| `wifi_shell` | `WIFI.7CM` | `src/mods/wifi_shell/` | **boot**（`flags=1`，导出 `a7c_mod_init`；首次进菜单加载时按 `autostart` 延迟分步拉起后台，面板仅进入时构建） | `PAGE` / page7「Wi-Fi」route=0 order=40 | 12288 | 94744 B / `18d43f0de564194e13646363a2aeb213` | [wifi_shell/README.md](wifi_shell/README.md) |
| `dlna_raw` | `DLNARAW.7CM` | `src/mods/dlna_raw/` | on_demand | `CMD` / page7「DLNA RAW」route=0 order=50 | 0 | 10940 B / `58fdfcddbd536a6800672b509bc159cc` | [dlna_raw/README.md](dlna_raw/README.md) |

> 入口 ≤3 条时直列；5 条入口时 page7 显示 `LUT选择`、`LUT管理` +「更多功能」，hub 列出
> `LUT管理`/`LCD校准`/`Wi-Fi`/`DLNA RAW`（VIEW-only 的 `LUT选择` 不进入 hub）。无模块时第 7 页签仍保留并显示
> 一行不可操作提示。模块说明与接口契约见
> [40](../../docs/40-UI与菜单/40-自绘菜单核心与模块接口设计.md)、
> [41](../../docs/40-UI与菜单/41-自绘菜单模块接口说明.md)、
> [42 §8](../../docs/40-UI与菜单/42-自绘模块动态加载与解耦方案.md)、
> [43](../../docs/40-UI与菜单/43-动态菜单与page7直列入口方案.md)。

## 接入与部署约定

1. **接入形态**：先按 [42 §8](../../docs/40-UI与菜单/42-自绘模块动态加载与解耦方案.md) 选型
   （A 自带后端 PAGE / B 共享服务 / C 取景 HUD / D 原生 VIEW 接管 / E 命令型 CMD）；描述符为 44 B
   `A7cUiModule`，可选导出 `a7c_mod_page7`、`a7c_mod_init`、`a7c_mod_hooks`、`a7c_mod_cmds`。
   触屏交互可选：在 `enter` 注册 `a7c_ui_hook_add(A7C_HOOK_TOUCH, fn, arg)`、`leave` 摘除，核心帧泵轮询
   `TOUCH(0x000A,v1)` 后只向当前活跃模块分发 `ZvcUiTouchEvent`；`PAGE`/`CMD` 自绘整页默认可安全使用，
   `HUD`/`VIEW` 须先做区域白名单/原生触摸仲裁，详见 [51](../../docs/40-UI与菜单/51-触屏事件接入与自绘触摸交互方案.md)。
2. **依赖声明**：用 v7 通用服务时在模块内声明 `#define A7C_UI_MOD_SERVICES {{服务ID, 最低版本}, ...}`；
   运行期通过 `a7c_ui_service_get()` 判空调用，不直接做文件/网络 I/O。
3. **红线**：只 include `ui_core` 公共头（`zvc_ui.h`/`zvc_ui_widget.h`/`zvc_ui_theme.h`/`a7c_ui_mod.h`）及
   checker 白名单内的共享头（`src/zvc_lang.h` 等，见 [docs/41 §1](../../docs/40-UI与菜单/41-自绘菜单模块接口说明.md)），
   不互相 include/调用；不用 libc/浮点/线程/阻塞 I/O/VLA；动态内存仅 `a7c_ui_mem_alloc` 且不超 `ram_budget`；
   文案简中单语（`ZVC_TXT_*` 或 `title_register`）；控件数不超描述符预算。
4. **构建**：
   ```powershell
   python tools\build_all.py --prebuilt            # 全链重建并统一打包 prebuilt/sd/7CM/
   python tools\build_ui_mod.py src\mods\lutsel    # 单模块中间产物 build/ui_mods/lutsel.7CM + json
   python tools\make_prebuilt.py                   # 把中间产物打包成 prebuilt/sd/7CM/{MODS,WEB,...}
   python tools\check_ui_modules.py                # 静态门禁（头/服务/预算/段约束）
   python -m unittest discover -s tools -p "test_*.py"
   ```
5. **部署**：把 `prebuilt/sd/7CM/` 整体复制到 SD 卡（`prebuilt/sd/7CM/MODS/` 已按 SD 8.3 大写名打好
   `LUTSEL.7CM`、`LUTMGR.7CM`、`LCDCAL.7CM`、`WIFI.7CM`、`DLNARAW.7CM`，无需手动改名），冷重启/重开菜单生效；
   旧的单一 `LUT.7CM` 已退役，需删除。
6. **独立边界**：模块间不共享内存；LUT 两模块只通过 `/setting/a7c/look.conf` 协作；FL4 由 LUTSEL 按需
   从 `B:/7CM/LUTSEL/zvc_fl4.ko` 经 KMOD 服务加载，LUTMGR/LCDCAL/WIFI 不加载 FL4、不碰 viewUnified2 面板。
