# AGENTS.md — 二次开发指南（面向 AI 代理）

本文件给出的信息**只覆盖本仓库**。人类阅读版见 [README.md](README.md)。

## 0. 一句话

把外部 LUT/富士风格配方注入 Sony A7C（ILCE-7C，固件 **2.02**）的机内成像链路：`ld.so.preload` → 预加载器 → freestanding 启动器 → 内核模块 + 菜单/面板载荷。所有设备地址、原始字节、ABI 都按该固件版本固定，换固件必须重新定位。

## 1. 硬约束（先读，违反会砖机或破坏仓库）

1. **固件锁定 2.02**。`src/` 中的站点地址、SO 偏移、hook 签名只对该版本成立。任何"顺手升级/适配"都必须从对应的 `av-cam.bin` / `viewUnified2.so` 重新推导并逐字节校验，不得手抄或估算。
2. **仓库不含固件**。构建输入（`av-cam.bin`、`viewUnified2.so`、`string_simplifiedchinese.uxc`）由开发者自备，放在项目根目录 `source/` 下（`.gitignore` 已忽略）。构建失败先确认这三个文件，而不是改代码绕过校验。
3. **设备写入分级**：只读侦察 < 临时文件（`/tmp`） < 运行期内存补丁 < flash 写入（L4）。L4 之前必须备份 + 校验 + 唯一性核对 + 可执行回退；不可逆操作需人工明确批准。
4. **重启用 `busybox reboot -f`**：普通 `busybox reboot` 会等待 `im.elf` 退出并导致卡死；`-f` 强制重启，不会等待进程退出。
5. **文件传输完成判定**：文件名出现 → 短间隔后同名仍在 → 文件结构/尾标校验（如 JPEG `FFD9`）→ 能解码。**不要**用文件大小或 mtime 判断完成。
6. **测试残留**：`/tmp` 是持久 vfat，写过的测试文件必须显式删除并用只读复读确认；"每个 boot 唯一"的标记只能放 tmpfs。
7. **不要把蓝本（ZV-E10）数值当 A7C 结论**：算法可以复用，标定必须在本机重做；不同固件/机型间只共享格式，不共享常量。
8. 不要把本地产物、取证数据、内部笔记提交进仓库（见 `.gitignore`）。

## 2. 目录地图

| 路径 | 作用 | 关键点 |
|---|---|---|
| `src/zvc_boot/libzvc_preload.c` | `ld.so.preload` 拉起的 .so（链接 `zvc_runtime.c` + `lut_view.c` 薄转发 + `zvc_lang.h` + `ui_core/*` + 通用服务） | 在 `im.elf` 早期入口 `SIGSTOP` 主线程，执行 `/setting/zvc/zvc_boot.elf`，超时放行；`/setting/zvc/a7c.disable` 存在时直接放行；仅保留通用路由状态 `zvc_ui_route_state`（36 B，`armed`/`diag`）与 `lv_on_*` 五站点薄转发桩、通用服务（FS v2/SD/KMOD/MEM/TIME/LOG/IPC/HOOK/PROC/TOUCH/WIDGET/NET/PM）；LUT 面板状态（`LvState` 1444 B）在 `src/mods/lutsel/lutsel_state.h` 模块私有，LUT 业务、pack 引擎、FL4 装载与面板站点已迁入 SD 模块，preload 不再含 `a7c_ui_biz.c`/`pack_store.c`/`pack_import*.c` |
| `src/zvc_boot/pack_store.c` / `.h` | （历史/离线测试）多包存储与状态记忆 | 旧统一 LUT 的包库逻辑；方案 46 后新模块不再链接它，管理端实现迁入 `src/mods/lutmgr/lutmgr_store.c`（`/setting/a7c/look.conf` 契约）；离线 `test_pack_offline.py` 仍用其作为回归夹具 |
| `src/zvc_boot/pack_import.c` / `.h` | （历史/离线测试）离线包导入引擎 | 旧 `/setting/a7c/import/` 导入实现；新管理端在 `src/mods/lutmgr/` 内经通用 FS/SD/MEM 服务重写（SD+收件箱合并列表、缓存原子写与回滚） |
| `src/zvc_boot/pack_import_sd.c` / `.h` | （历史/离线测试）SD 扫描源 | Fsys 表已移到 `src/sd_import/zvc_fsys.{h,c}` 的 `zvc_a7c_fsys_api()`，由 `host_svc/a7c_ui_svc.c` 的 SD 服务使用；新管理端/选择器经 SD 服务访问 `B:/7CM/LUTS` 与模块/KO |
| `src/zvc_boot/look_bundle.h` | 包编解码 ABI | `ZVLOOK01` 头/条目布局、v1/v2 条目尺寸、CRC 与字段偏移；新模块各带一份模块私有副本（`src/mods/lutsel/`、`src/mods/lutmgr/`） |
| `src/zvc_lang.h` | 简中单语文案表 | 仅编译简中静态串（`ZVC_UI_STRINGS` 仍保留 CN/TW/EN 三列，`zvc_runtime.c` 固定取 CN，运行时语言切换已移除）；文案含标题、当前包、包已满、旧版需转换、包损坏等 |
| `src/zvc_platform.h` | A7C 平台常量与 `ZvcUiBinding` ABI | 32 B 绑定结构（abi/view/libobj/route_state/两个保留/stage_route/保留）、view/libObj 固定基址、cave 与能力位；`src/zvc_crc32.h` 为通用 CRC32 |
| `src/zvc_boot/zvc_runtime.c` | 预加载器运行期骨架 | 定义 `zvc_ui_binding`、简中单语表（`X_CN`） |
| `src/zvc_boot/zvc_boot.c` | freestanding ARM 启动器/注入器 | 守卫记录（28 B，`pending_cnt>=2` 熔断）、逐产物长度+CRC（仅 page7/view/preload；KO 已移出基座载荷）、`gate_sites()`（av-cam 4 窗口）、`gate_ui()`（viewUnified2 仅 3 个 page7 窗口，面板五站点由 LUTSEL 注入）、`SIGSTOP`+全 tid 轮询、journal 回滚、原子写；运行期写 `ZvcUiBinding`、5 个薄壳函数 cell 与 cave 暂存 binding/通用路由状态（不再播种 LUT 状态）；不再 insmod/读包/灌 catalog |
| `src/zvc_boot/build_boot.py` | 生成 `boot_cfg.h` + `zvc_boot.elf` | 从 `src/sites/av-cam-sites.tsv`、固件与各组件 `build/*_manifest.json`（含 preload 符号偏移）读取站点与 CRC；PAYLOADS 为 P7/VIEW/PRELOAD；`tools/gen_lutsel_plan.py` 从 view 清单生成 LUTSEL 面板计划头 |
| `src/zvc_boot/build_preload.py` | 构建 `libzvc_preload.so` | 多源构建（preload/runtime + Thumb PIC `lut_view.c` 薄转发 + `ui_core/*` + `host_svc/a7c_ui_svc.c`/`a7c_ui_wifi.c` + `sd_import/zvc_fsys.c`（Thumb）；功能模块不编入 preload，`LUTSEL`/`LUTMGR`/`lcd_cal`/`phonelink`/`wifi_shell`/`wifi_shell_lite` 为 SD 动态 `.7CM`（`dlna_raw` 已合并移除）；`a7c_ui_modules` 仅剩 `zvc_mod_hub`），生成 `preload_manifest.json`；交付件 `--strip-all` 瘦身，另链同参符号版仅用于 verify，并断言两者 PT_LOAD 布局/加载字节一致（当前约 55 KB，预算 80 KB）；工具链解析顺序：`ZVC_ARM_TOOLCHAIN` → `ZVC_ZIG` → PATH |
| `src/fl4_kmod/module_fl4.c` | 内核模块主体 | 5 活动站点打补丁（四管道 + COORD_ENTRY；EC_GAMMA/EC_RETURN 仅保留门禁未安装）、双缓冲、v2 三组色度/网格、fd 通道 |
| `src/fl4_kmod/stub_fl4.c` | 站点旁路桩 | 站点原始字节的二次断言，漂移即编译失败 |
| `src/fl4_kmod/build_fl4.py` | 生成 `fl4_sites.h` + `zvc_fl4.ko` | 站点表与 `av-cam.bin` 逐字节比对；唯一性检查 |
| `src/fl4_kmod/build/fl4_sites.h` | 生成的站点常量 | 不要手改，由构建重写 |
| `src/fl4_kmod/dyn_look.h` | 运行期 ABI | fd 码、`ZvcLookSlotPacket`、`ZvcLookAdjust`、`ZvcLiveSnapshot` |
| `src/fl4_kmod/fl4_ctl.c` | 设备侧控制 CLI | `sel N` / `stat` / `mask` / `adj` / `tone` / `load` / `apply` / `catalog` |
| `src/fl4_kmod/load_looks.c` | 设备侧滤镜包加载器 | 解码 `ZVLOOK01` 并与 `catalog` 控制码交互 |
| `src/page7_menu/` | 设置菜单第 7 页签载荷 | 五个固定零洞的分片（`shim/`，`page7.bin` 4858 B）；页签标题为「扩展模块」，图标使用 `image_cmn_43` 的四宫格资源 `0x0205CB1B`（105×66），第 7 页签底图分隔线改用原厂 6 页签帧；根与伪节点共用单张 vtable（统一 slot 10 分发），诊断日志由 `PAGE7_DIAG` 控制（默认 0，仅保留 fatal 一行日志）；`set_root` 经 `P7Cfg.fn_page7_entries` 查询核心动态入口表，按模块定义渲染 1~3 行动态入口（当前模块提供 `LUT选择`/`LUT管理`/`手机直连`/`LCD校准`/`Wi-Fi` 五条，>3 条时显示前 2 条 + 末行「更多功能」经 hub 进入其余项）；无任何模块时仍保留第 7 页签，仅显示一行不可操作提示（`ZVC_TXT_NO_MODULES`，按 OK 被消费）；原厂六页签不变。≤3 条直列，>3 条末行「更多功能」走 hub 兜底（`armed=2`）。`PAGE7_ROWS=3` 为当前行数上限（`rd` 899/1298，余 399 B；扩行前需重新核对节点/属性表预算） |
| `src/lut_view_v2/` | 通用 VIEW 转发壳（preload 引导壳） | `lut_view_v2.bin` 是 `shell-v2` 薄壳（无 LUT2 头），安装时改名为 `lut_view.bin`；`lut_view.c` 只保留通用路由状态 `zvc_ui_route_state`（`src/ui_core/zvc_ui_route.h`，36 B）与五站点薄转发桩（交 `ui_core` 按 token/hub 路由），不再含 `lv_patch_rows`/`lv_reload_bundle`；原生 `ViewCreativeStyle` 选择/微调接管在 `src/mods/lutsel/lut_select.c`（`LUTSEL.7CM`，boot，`route=1` 五个 VIEW_* 钩子，私有状态 `lutsel_state.h`） |
| `src/ui_core/` | 纯自绘菜单框架与模块 SDK/装载器 | S0 控件原语（`zvc_ui_widget.{h,c}`：libObj 常量唯一出处、图层/控件池/Panel/Label、颜色 token、触摸原始读取封装）；S1 分发核心（`zvc_ui.h`、`ui_core.c`、`ui_internal.h`：路由/lifecycle、page7 动态入口 token 分发（`0x10+`）、`VIEW`/`PAGE` 直接入口与核心统一回第 7 页签、hub 首页 `armed=2` 仅作 >3 条溢出兜底且仅列 PAGE 模块、`a7c_ui_module_hub_visible`、触摸帧泵归一化 `ZvcUiTouchEvent`；preload DT_INIT 经 `zvc_ui_boot_early` 在 `im.elf` 早期安装帧泵跳板，开机首帧 `zvc_ui_pump_hook` 自动 `ensure_boot()` 装载 boot 模块，SD 未就绪每 30 帧重试）、注册表（`ui_registry.c`）；阶段 B 动态模块 SDK/装载器（`a7c_ui_mod.h`、`a7c_ui_mod_shim.c`、`a7c_mod_parse.c`、`a7c_mod_loader.c`、`a7c_ui_arena.c`、`a7c_ui_services.c`：Host 表 **ABI v7（188 B = v1-v4 184 B + `service_get`；v2–v4 业务字段置 NULL 废弃、wifi 字段已迁出，v5=184/v6=200 兼容视图）**，容器 flags bit0=boot / on_demand 两阶段加载，`a7c_mod_init` 可选导出，`A7cPage7Entry {title, route, kind, order}` 16 B / Def 68 B，`a7c_mod_page7` 可选导出，VIEW_* / `A7C_HOOK_TOUCH(8)` 钩子；模块预算上限 48 Panel + 96 Label，核心命令页预留 5+14，全局硬顶 53/110（约 136.5 KiB），钩子表 16 槽；`a7c_ui_title_register(txt)` 单参（旧三参调用仅取首参兼容）；`zvc_ui_label_rect_i()` 支持 Label 几何热更新）；不承载模块业务语义；模块只 include 核心头，不互相 include |
| `src/host_svc/` | 宿主通用服务层（从 ui_core 拆出） | `a7c_ui_svc.c`：v7 通用服务注册表，FS v2（读 `/tmp/wifi_shell`、`/setting/a7c`、`/setting/zvc`；写 `/tmp/wifi_shell`、`/setting/a7c`；write/remove/replace/mkdir/sync_dir）、TIME、LOG、IPC、SD（B: Fsys 原语）、KMOD（.ko 装载/控制通道）、MEM（工作区/进程内存读写保护）、HOOK（声明式原生钩子控制）、PROC（通用进程原语）、TOUCH（触摸原始状态，v1 `0x000A`）、WIDGET（Label 几何热更新 `label_rect_i`，v1 `0x000B`）、NET（通用非阻塞 TCP socket 原语，v1 `0x000C`，供 PHONELINK 7790 网页管理服务），经 `service_get` 按 ID/版本提供；`a7c_ui_wifi.c` 仅旧 v6 兼容视图（200 B）遗留适配器；`a7c_ui_biz.c` 已删除，Host v2–v4 业务字段置 NULL 废弃；LUT 选择/微调在 `src/mods/lutsel/`，管理/包库在 `src/mods/lutmgr/` |
| `src/mods/` | 自绘菜单模块目录（S2 起） | `lcd_cal/`（`LCDCAL.7CM`，`A7C_UI_MOD_POLICY 1u` boot；`ui_lcd_cal.c`、`lcd_hud.c/.h` 与引擎 `lcd_cal.c/.h`+`lcd_a7c.c/.h`；`a7c_mod_init` 冷启动首帧从 SD `B:/7CM/LCDCAL.CFG` 读配置、拍原厂快照并在 enabled 时应用校准，HUD 仅进入时构建；导出 `a7c_mod_page7` 声明 `LCD校准` PAGE route=0 order=30）；`lutsel/`（`LUTSEL.7CM`，`A7C_UI_MOD_POLICY 1u` boot，导出 `a7c_mod_init` + `a7c_mod_page7` 声明 `LUT选择` VIEW route=1 order=10；读 `look.conf`、经 KMOD/MEM 加载 FL4/catalog 并注入 viewUnified2 五站点、选择/微调接管与 `a7c.cfg`，1 Panel/1 Label、`ram_budget=4096`；`lutsel_plan.h` 由 `tools/gen_lutsel_plan.py` 生成；面板选择/微调状态 `LvState` 1444 B 为模块私有 `lutsel_state.h`）；`lutmgr/`（`LUTMGR.7CM`，on_demand，15 Panel/20 Label、`ram_budget=12288`，导出 `a7c_mod_page7` 声明 `LUT管理` PAGE route=0 order=20；SD/缓存/收件箱包库、导入/切换/删除回滚、三页签管理页、原子写 `/setting/a7c/look.conf`；`web/` 仅保留共享静态页源码，网页/7790 服务已由 PHONELINK 提供）；`wifi_shell/`（`ui_wifi.c` + `wifi_snap.{h,c}` + `wifi_embed.{h,c}`：PAGE、route=0、16 Panel + 49 Label（含密码键盘 30 键与端口数字软键盘）、`ram_budget=12288`，boot 策略（`flags=1`，导出 `a7c_mod_init`），首页 + 网络/已保存网络/后台服务/设置四子页；内嵌 `wifi_shell` 后端 LZ4，冷开机按 `autostart` 配置或后台服务页手动触发，经 FS v2/MEM v1 解压落盘并用 PROC `spawn`（双 AF_UNIX SOCK_STREAM 通道，exec 成功 EOF 才返回 OK）拉起；经 FS 分块读 `/tmp/wifi_shell/state/*` 与 `profiles.conf`、经 IPC 通道 WIFI 投递 `scan/connect/disconnect/restart/config`，支持 `A7C_HOOK_TOUCH` 触屏，导出 `a7c_mod_page7` 声明 `Wi-Fi` PAGE route=0 order=40）；`wifi_shell_lite/`（`SHELL.7CM`，boot，精简 Wi-Fi Shell：仅启停/端口/开机自启）；`phonelink/`（`PHONELINK.7CM`，boot（`flags=1`，导出 `a7c_mod_init`，常驻 `FRAME_PUMP`），PAGE「手机直连」route=0 order=25，`ram_budget=12288`，8 Panel + 16 Label；入口二选一：page7 手动按 OK，或手机 BLE 写入 `CC02` 经 LowEnergy 钩子置 pending 自动启动；`openView(0xB0,0)` 打开原厂 Send to Smartphone + 内置 `a7c_mod_hooks` 自动 arm 原 DLNARAW 的 `libInfraDlnaControl.so` 两处 L3 补丁 + 7790 管理服务（静态页 `src/mods/lutmgr/web/`，支持 UTF-8 包名上传）+ CC06/CC07 热点凭据补全；原独立 `dlna_raw/` 已合并移除）。模块经 `python tools/build_ui_mod.py src/mods/<id>` 编译为 `.7CM` 中间产物（`build/ui_mods/<id>.7CM`，**Host ABI v7**），`build_all.py --prebuilt` 由 `tools/make_prebuilt.py` 统一打包到 `prebuilt/sd/7CM/MODS/<8.3 大写名>.7CM`（`LUTSEL.7CM`/`LUTMGR.7CM`/`LCDCAL.7CM`/`PHONELINK.7CM`/`SHELL.7CM`；`DLNARAW.7CM` 已合并移除，SD 升级时需删除旧文件）再复制到 SD `B:/7CM/MODS/`、由 `a7c_mod_loader` 按 boot/on_demand 装载；说明见 `docs/40-UI与菜单/46-LUT架构划分与基座边界方案.md`、`47-LUT选择与LUT管理说明.md`、`42`/`43`/`55` |
| `src/sd_import/` | SD Fsys 数据层 | `zvc_fsys.{h,c}` 编入 preload 并导出 `zvc_a7c_fsys_api()` 固定地址表（A7C 2.02），供 `host_svc/a7c_ui_svc.c` 的 SD 服务与离线测试使用；模块本身不直接引用 Fsys |
| `src/sites/av-cam-sites.tsv` | 站点表（VA/长度/原始字节/门禁签名） | 构建期唯一真源，boot 与模块共享 |
| `src/zvc_cfg.h` | 微调持久化 ABI | magic `ZVCA`、268 B、19 槽、CRC32 |
| `tools/look/look_schema.py` | `.zvelook`/`ZVLOOK01` 编解码与校验 | 所有配方字段的合法区间都在这里 |
| `tools/camera_install.py` | 设备布局、三种传输、原子安装/清理 | `FILES`、`DEVICE_DIR`（`/setting/zvc` 插件载荷）、`LUT_DATA_DIR`（`/setting/a7c` LUT 数据）、`device_path()` 的定义处 |
| `tools/persist.py` | 持久化流程：install / uninstall / verify / status | 修改 `/setting/zvc`、`/setting/a7c` 与 preload；用 `install.json`（`zvc-install/2`）做增量/回滚；`migrate_lut_data` 把旧 `/setting/zvc` LUT 数据复制到 `/setting/a7c`，`seed_default_pack` 首次把 `a7c_looks.bin` 复制为 `/setting/a7c/packs/Default.bin`；`verify` 只读设备 `/version.txt`（可选 `--expect-version` 子串），`--device` 追加运行期检查 |
| `tools/uninstall.py` | 分级卸载 CLI | 默认写 `a7c.disable`；`--remove-preload` 删本项目 preload 行；`--purge`（先用 `--dry-run` 预览）删 `/setting/zvc` 并清 preload 行；任何档位保留其他 preload 行与 `/setting/wifi_agent` |
| `tools/diagnose.py` | 只读诊断 CLI | 调用 `persist.collect_diagnostics`，追加 `packs/`、`import/`、活动包、状态 MD5、Wi-Fi agent 目录；`--json` / `--output`，不写相机 |
| `tools/runtime.py` | 运行期流程：activate / recon / import | 不改持久化安装；默认 Wi-Fi，USB 走 `svc` 服务模式终端（`jiritsu` 仅供本地开发显式指定）；`import` 仅调试当前开机的模块加载，不写多包目录 |
| `tools/setup.py` | 交互式一键向导 | 启动时先选择 USB（默认）/ Wi-Fi 通道，再只读扫描残留（版本/条目/preload/模块/锁），然后执行持久化安装、运行期激活、体检或一键清理；默认载荷 `prebuilt/`，`--yes` 可无人值守 |
| `tools/look/pack_bundle.py` | 1..18 个 `.zvelook` → `ZVLOOK01` | 输出 CRC32/MD5；`--v2`/`--out` 等参数见 `--help` |
| `tools/check_look_bundle.py` | 校验 `ZVLOOK01` 包 | 检查头/条目/CRC 与 look 字段合法性；`--manifest` 额外核对 `prebuilt/manifest.json` |
| `tools/test_look_v2.py` / `test_pack_offline.py` / `test_upstream_import.py` / `test_install.py` | 离线回归测试 | 包格式 38 项、离线包/导入 21 项（含伪 Fsys SD 源）、上游导入兼容 10 项、安装器 `FakeCamera` 11 项（含 4 载荷新装、旧 FL4/looks 清理与 `Default.bin` 迁移、升级保留、失败回滚、旧版回装、卸载不触 Wi-Fi agent）；夹具在 `tools/testdata/` |
| `tools/make_prebuilt.py` | 把 `src/*/build/`、`build/ui_mods/` 与 WEB 源组装成 `prebuilt/` | 统一生成 `manifest.json`（`files` 四项持久载荷 + `sd_files` 九项 SD 文件）与 `prebuilt/sd/7CM/{LUTSEL,MODS,WEB}/`（`.7CM` 按 8.3 大写映射）；用 boot 内嵌的 bytes+CRC 拒绝过期载荷；换包后用 `--refresh` 就地校验并重封 manifest（不重建、不改载荷） |
| `tools/build_all.py` | 清空 `src/*/build/` 与 `build/ui_mods/` 后全链重建并校验门禁 | 发布前唯一推荐入口；依次调用各包原构建脚本（含 4 个 UI 模块的 `build_ui_mod.py`）；`--prebuilt` 顺带刷新 `prebuilt/` |
| `tools/build_release.py` | 离线测试 + 发布打包 | 默认先 `build_all.py --prebuilt` 再跑离线测试（`--skip-build` / `--skip-tests` 可跳过）；按白名单收集公开源码树 + `prebuilt/`，排除 `docs/training/tmp/baseline/reports` 与构建中间物，输出 `tmp/release/a7c-custom-lut-<时间>-<sha>/`、`.zip`、`SHA256SUMS` 与 `release.json`（schema `a7c-release/1`） |

## 3. 构建链

```bash
pip install -r requirements.txt
export ZVC_ZIG=/path/to/zig          # 或 ZVC_ARM_TOOLCHAIN=/path/to/arm-none-eabi
python tools/build_all.py             # 清空 src/*/build，全链重建 + boot 门禁校验
python tools/build_all.py --prebuilt  # 校验通过后组装 prebuilt/ + manifest.json
```

单独构建时的依赖顺序（仅用于调单个模块；发布仍须走 `build_all.py`）：

```bash
python src/page7_menu/shim/build.py    # → regions/*.bin + shim_manifest.json（boot 并成 page7.bin）
python src/lut_view_v2/build.py       # → lut_view_v2.bin + manifest
python src/fl4_kmod/build_fl4.py      # → zvc_fl4.ko + fl4_sites.h（校验 av-cam.bin）
python src/zvc_boot/build_preload.py  # → libzvc_preload.so
python src/zvc_boot/build_boot.py     # → zvc_boot.elf（消费上面所有 manifest + 固件门禁）
python tools/make_prebuilt.py         # → prebuilt/ + manifest.json
```

`make_prebuilt.py` 会用 `boot_manifest.json` 里持久化载荷（`page7.bin` / `lut_view.bin` / `libzvc_preload.so`）的 bytes+CRC 反查当前载荷；不一致说明 boot 是旧的，直接失败。

顺序不能乱：`build_boot.py` 会把页签/VIEW 壳/preload 的字节数与 CRC 烧进 `boot_cfg.h`，并把 preload 符号偏移烘焙进 `ui_plan.h`，任何上游产物变化都必须重跑它。所有构建都会对固件做门禁校验，校验失败即中止。SD `.7CM` 模块由 `build_all.py` 依次调用 `tools/build_ui_mod.py` 构建到 `build/ui_mods/`（仅本地中间产物，已忽略、不进 boot 清单），`--prebuilt` 再由 `make_prebuilt.py` 统一打包到 `prebuilt/sd/7CM/MODS/`。

**载荷门禁**：boot 把 `page7.bin` / `lut_view.bin` / `libzvc_preload.so` 的字节数与 CRC32 烧进 `boot_cfg.h`，启动时逐个比对；任何一项不符就拒绝加载并回滚。`zvc_fl4.ko` 与 `a7c_looks.bin` 已彻底移出 flash 安装清单，改为 SD 目录 `B:/7CM/LUTSEL/` 部署（构建产物 `prebuilt/sd/7CM/LUTSEL/`，LUTSEL 只从该目录加载；缺失时保持原厂关闭态；旧 `/setting/zvc/` 同名文件安装时会被清理）。其余载荷与启动器平铺在 `/setting/zvc/`，没有代际子目录。

## 4. 运行期拓扑

设备文件布局：

```
/etc/ld.so.preload                     # 本项目一行：/setting/zvc/libzvc_preload.so（可能还有其他行，必须原样保留）
/setting/zvc/                          # 插件载荷目录
├─ libzvc_preload.so  zvc_boot.elf
├─ install.json                        # 安装清单 zvc-install/2（安装器管理 4 个载荷；FL4 与 a7c_looks 改 SD 部署）
├─ a7c_boot.guard                      # 28 B 启动守卫记录
├─ a7c.disable                         # 存在即整体旁路
├─ page7.bin  lut_view.bin
/setting/a7c/                          # LUT 数据目录（插件/安装器迁移目标）
├─ packs/                              # 机身包缓存/老包（活动包缓存写入这里）
├─ import/                             # 临时收件箱（导入成功后删除暂存文件）
├─ look.conf                           # 活动 look 包设备路径契约（LUTMGR 原子写，LUTSEL 读）
├─ a7c.cfg                             # 选择器微调/选中记忆（268 B，按 look_id；旧 zvc.cfg 迁移源）
├─ a7c_looks.bin                       # 旧版迁移遗留（仅升级时作 Default 包初始化源；运行时回退走 SD）
├─ a7c.notri                           # 存在则 v2 包只开四路（不启用三组色度）
├─ last-sd-lut / look_adj.bin / pack_sel.bin  # 旧版状态（新模块不再读写，保留不动）
B:/7CM/LUTS/*.bin                      # SD 卡 LUT 包库（最多 18 个 v2 包，Fsys 直接读写）
B:/7CM/LUTSEL/zvc_fl4.ko               # SD 选择器运行目录：FL4（唯一来源，LUTSEL KMOD 加载）
B:/7CM/LUTSEL/a7c_looks.bin            # 单包兼容回退（look.conf 缺失/非法/损坏时 LUTSEL 读取）
B:/7CM/WEB/{INDEX.HTM,APP.JS,STYLE.CSS}  # PHONELINK 7790 网页管理 SD 静态页
B:/7CM/MODS/{LUTSEL,LUTMGR,LCDCAL,PHONELINK,SHELL}.7CM  # SD 动态 UI 模块（Host ABI v7；WIFI.7CM 为开发可选）
```

安装器 `persist.install` 只替换 4 个持久化载荷并清理 `backup-*`/`stage-*`/`.install-*`/`preload-*` 等临时物（旧的 `/setting/zvc/zvc_fl4.ko` 与 `/setting/zvc/a7c_looks.bin` 会因不在清单内被清理）；`prune_after_install` / `installed_matches` 必须保留 `/setting/a7c/` 数据与 `/setting/zvc/a7c_boot.guard` 等状态，否则升级会丢用户的包与微调。旧 `/setting/zvc` 下的 LUT 状态由 `persist.migrate_lut_data` 复制到 `/setting/a7c/`（不覆盖、不删旧文件；在 prune 前执行），`persist.migrate_look_conf` 负责把旧活动包迁为 `look.conf`。SD 选择器运行文件经 `prebuilt/sd/7CM/LUTSEL/`（`zvc_fl4.ko` + `a7c_looks.bin`）整体复制到 SD `7CM/LUTSEL/` 部署。

启动序列：`ld.so` 读 preload → `libzvc_preload.so` 在 `im.elf` 早期入口停住主进程 → 执行 `zvc_boot.elf` → 校验守卫/长度/CRC/站点 → 读取 `/setting/zvc/` 下的 page7/view/preload → 绑定 `ZvcUiBinding` 与 5 个薄壳 cell，注入菜单与通用 UI 壳 → 恢复进程；首次 page7 查询时装载器装 boot 模块（LUTSEL `a7c_mod_init` 读 `look.conf`、经 KMOD 加载 FL4/灌 catalog、经 MEM 注入 viewUnified2 五站点并负责失败回滚）。任一步失败：反向回滚已写项，保持冻结，不继续启动。成功一轮后清除守卫。

**fd 控制通道**（`dyn_look.h`）：`0x7E57 SEL`、`0x7E58 MASK`、`0x7E59 STAT`、`0x7E5A ADJ`、`0x7E5B TONE`、`0x7E5C LOAD`、`0x7E5D APPLY`、`0x7E5E CATALOG`；catalog 控制码 `0x100 COMMIT` / `0x101 ABORT` / `0x102 MATCH`。

**站点表与活动补丁**（`src/sites/av-cam-sites.tsv`，由 `build_fl4.py` 生成 `fl4_sites.h` 并逐字节门禁）：TSV 有 7 条 gate 记录（`PHOTO_GAMMA` `0x63C43778` 14 B、`COORD` `0x63DFD206` 12 B、`GRID` `0x63E00E84` 12 B、`EC_GAMMA` `0x63BF490A` 12 B、`EC_RETURN` `0x63BF4D20` 8 B、`PGAMMA` `0x63E2F24C` 14 B、`COORD_ENTRY` `0x63DFD1D8` 12 B），其中 `zvc_boot` 预检全部 7 条；内核模块 `module_fl4.c::zvc_sites[]` 只安装 5 个活动站点（四管道 + `COORD_ENTRY`），`EC_GAMMA`/`EC_RETURN` 不在活动补丁列表（ZV-E10 路线，A7C 走 preview/photo gamma）。成功日志为 `zvc_fl4: patched 5/5 sites, fd 0x7e57-0x7e5e, grid bank/perm ok`。UI 侧另有 8 个窗口在 `viewUnified2.so`（运行期基址 `0x16529000`，无 ASLR），由 `gate_ui()` 校验。

## 5. 数据格式（ABI）

**配方 `.zvelook`（`zve10-look/1`）**：`matrix` 9 个 int16 ∈[-4096,4096]；`coef` 8 项，前 4 项 ∈[-256,255]，后 4 项 ∈[0,255]；`gamma96` 96 点 0..1023 且单调不减（**10-bit**）；`grid_1620` 405 个打包 7-bit 三元组（保留位必须为 0）；`defaults` 里 contrast/saturation/highlights/shadows ∈[-9,9]、fade ∈[0,9]、strength10 ∈[1,10]。`payload_sha256` 是规范化后的载荷指纹。

**包条目**（v1 2156 B；v2 2204 B）：

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 32 | look id（ASCII，可为空） |
| 32 | 64 | name（UTF-8，可为空；面板另显示短码标题） |
| 96 | 4+4 | revision / 载荷长度（u32） |
| 104 | 6 | adjust：contrast, saturation, highlights, shadows（int8）、fade、strength10（uint8） |
| 110 | 2 | 对齐填充 |
| 112 | 20 | matrix：`<9h2x` |
| 132 | 16 | coef：`<8h` |
| 148 | 384 | gamma96：`<96I`（值域 0..1023） |
| 532 | 1620 | grid：`<405I`，每项 3×7-bit 打包 |
| 2152 | 48 | **v2 新增** `coef24`：`<24h`（base / Δ1 白炽灯 / Δ2 阴影三组） |
| 2152（v1）/ 2200（v2） | 4 | 条目 CRC32 |

**包容器 `ZVLOOK01`**：`<8sIII` = magic + version（v2 = 2）+ count + entry_size（v1 2156 / v2 2204），随后 count 个条目，最后 4 B 整体 CRC32。多包目录 `packs/` 只收 v2；旧单包 `a7c_looks.bin` 的 v1 仍可启动（缺少动态色度组）。

**槽包（2096 B，模块 fd `LOAD/APPLY` 用）**：`slot_idx u32 | grid_enabled u32 | matrix[9] i16 | coef[8] i16 | pad u16 | gamma96[96] u32 | grid1620[405] u32 | coef24[24] i16`（最后 48 B 由 v2 包提供，v1 回退时为零）。

**adjust 打包**：`contrast+9 | (saturation+9)<<5 | (highlights+9)<<10 | (shadows+9)<<15 | fade<<20 | strength10<<24`，每项 5/5/5/5/4/4 bit。

**`a7c.cfg`（268 B，旧名 `zvc.cfg`）**：`magic "ZVCA" | version 1 | selected_id u32 | count u32 | looks[19]（id u32 + adjust 6 B + pad 2 B）| sharpness[19] i8 | sel_slot u8 | crc32`；magic/version 不符即丢弃，原子替换写入。

**网格索引**：405 节点顺序为 `y*81 + u*9 + v`（y/u/v 各 9 级）。这是蓝本继承的物理置换约定，已对本机固件复核过，不要在未验证的情况下改序。

## 6. 常见修改路线

- **新增一个配方字段**：`look_schema.py`（校验 + 规范化 + 指纹）→ 条目布局（偏移表、v1 2156 / v2 2204 尺寸与 `look_bundle.h`）→ `dyn_look.h`（槽包/快照）→ `module_fl4.c`（下发给管道）→ 面板、`pack_store.c` 与迁移逻辑 → `tools/test_look_v2.py` / `test_pack_offline.py` → 重建全链（含 boot，因 CRC 变）。
- **改 LUT 选择/微调**：`src/mods/lutsel/`（`LUTSEL.7CM`，boot）：`lut_select.c` 原生 ViewCreativeStyle 接管、`lutsel_backend.c` 读 `look.conf`/加载 FL4 灌 catalog/五站点注入/`a7c.cfg`；改完 `python tools/build_ui_mod.py src/mods/lutsel` 后 `python tools/make_prebuilt.py`（或直接 `python tools/build_all.py --prebuilt`）更新 `prebuilt/sd/7CM/MODS/LUTSEL.7CM` 并复制到 SD `B:/7CM/MODS/`；若改动 `lut_view_v2` 站点或 preload 布局，先跑 `python tools/gen_lutsel_plan.py`（`build_all.py` 会自动生成）。详见 `docs/40-UI与菜单/47-LUT选择与LUT管理说明.md`。
- **改 LUT 管理页/包库**：`src/mods/lutmgr/`（`LUTMGR.7CM`，on_demand）：`lut_manage.c` 三页签管理 UI、`lutmgr_store.c` 经 FS v2/SD/MEM 服务实现包库/导入/切换/删除，只原子写 `/setting/a7c/look.conf`（不加载 FL4）；改完 `python tools/build_ui_mod.py src/mods/lutmgr` 后 `python tools/make_prebuilt.py`（或 `build_all.py --prebuilt`）更新 `prebuilt/sd/7CM/MODS/LUTMGR.7CM` 并复制到 SD `B:/7CM/MODS/`。
- **改 LCD HUD / Wi-Fi 页**：`src/mods/lcd_cal/`、`src/mods/wifi_shell/`（快照解析/命令在 `wifi_snap.c`，内嵌后端在 `wifi_embed.c` 与 `backend/`，通用 FS/IPC/PROC 服务在 `src/host_svc/a7c_ui_svc.{h,c}`），分别重建 `LCDCAL.7CM`/`WIFI.7CM`。
- **改 Wi-Fi 网页管理 / 手机直连**：`src/mods/phonelink/`（`phonelink_web.c` 7790 HTTP/JSON 服务、`ui_phonelink.c` 页面 UI/会话、`phonelink_bt.c` BLE 触发、`phonelink_view.c` 热点与凭据、`phonelink_dlna.c` RAW 补丁）+ `src/mods/lutmgr/web/`（`make_prebuilt.py` 构建时同步到 `prebuilt/sd/7CM/WEB/{INDEX.HTM,APP.JS,STYLE.CSS}`）；模块红线仍禁直接 socket，网络走 Host NET v1；接口规范见 [src/mods/phonelink/API.md](src/mods/phonelink/API.md)。
- **模块基座与通用服务**：模块经 Host 服务表/通用服务访问平台能力（**ABI v7**：`A7cUiHost` 188 B = v1-v4 + `service_get`；服务含 FS v2/TIME/LOG/IPC/SD/KMOD/MEM/HOOK/PROC/TOUCH/WIDGET/NET；v2–v4 业务字段置 NULL 废弃，v5/v6 旧 `.7CM` 经兼容视图运行；`A7cPage7Entry {title, route, kind, order}`；模块可选导出 `a7c_mod_page7` 与 `a7c_mod_init`；加载策略 `A7C_UI_MOD_POLICY` boot/on_demand（boot 模块由开机首帧帧泵自动 `ensure_boot()`，on_demand 首次菜单 `ensure_loaded()`；preload 只含装载策略与帧泵触发，不含具体模块业务）；page7 直列表 ≤3 条、>3 条「更多功能」走 hub 兜底且 hub 仅列 PAGE 模块；模块运行期 token 由核心分配；触屏交互按 [docs/40-UI与菜单/51](docs/40-UI与菜单/51-触屏事件接入与自绘触摸交互方案.md) 经 `A7C_HOOK_TOUCH(8)` 注册、由核心帧泵分发，不直连 libObj 触摸偏移）；`tools/persist.py install` 会逐文件比对并替换 `/setting/zvc/` 下变化的载荷，模块文件需手动同步 SD（旧 ABI v3 `.7CM` 会被头部拒绝）。
- **开放更多槽位/包数**：当前可见 18 槽、动态 24、每包上限 18（`ZVC_PACK_LIMIT`）。改这些常量时同步检查面板布局、包存储与测试上限。
- **提升配方精度**：离线拟合管线在本地开发工作区的训练目录（不随公开快照同步）；改机内参数时不要假设 `405` 顺序、9/32 轴采样、`/256` 缩放、limited601 半格偏移等常量一定成立，必须用实拍复核。
- **新增传输方式**：在 `camera_install.py` 的 `camera_for()` 与传输类里实现最小接口（`shell`/`digest`/`put`/`get`/`ls`），并让 `persist.py` 各子命令的 `--transport` 接受新值（`runtime.py import` 的传输另在 `hot_import.build_shell()`）。

## 7. 测试

```bash
python -m unittest discover -s tools -p "test_*.py"   # 全量离线测试（含 FakeCamera 安装/卸载/回滚）
python tools/test_look_v2.py                           # 包格式/CRC/字段对齐（38 项）
python tools/test_pack_offline.py                      # 离线包与导入流程（16 项）
python tools/test_install.py                           # 安装器静态 + 回滚/降级/卸载（11 项）
python tools/test_upstream_import.py                   # 上游导入兼容
```

夹具在 `tools/testdata/`（v1 基包与旧 v2 校验包，避免仓库缺失历史二进制时测试失败）。`tools/build_release.py` 默认在打包前跑 `test_look_v2.py`、`test_pack_offline.py`、`test_upstream_import.py`、`test_install.py`。改 ABI 时优先跑 `test_look_v2.py`；改安装器时跑 `test_install.py`；改站点时重建即会触发字节校验。

## 8. 已知陷阱

- **Gamma 是 10-bit（0..1023），不是 16-bit**。按 16-bit 写会 64 倍超量程，表现为整幅彩虹伪色；即使强度降到 1 仍会崩。基线取 `STOCK_GAMMA`，混合后再单调收口。
- **coef 前 4 项有符号**。统一截到 0..255 会抹平默认包 9/18 款的负系数。
- **矩阵是 Q10**（单位阵 1024），饱和度重混合用 `gain = 1024 + sat*64`、权重 `{306,601,117}`。
- **分段验证用 `mask`**：`1` 矩阵、`3` 矩阵+coef、`5` 矩阵+Gamma、`8` 网格、`0xB` 矩阵+coef+网格。`mask=f` 才是全开。
- **A/B 对比用 `fl4_ctl sel N` + 正常快门**；不要用 `shot_bg`（静默无效），也不要以"设备掉线"作为成功证据。
- **物理地址 ≠ 内核虚拟地址**：`/dev/mem` 只能按 `VA-0x60000000` 访问 av-cam 所在的物理空间；对内核 VA 直接读会触发异常重启。
- **槽名是动态的**：面板 blob 的 names 区（`+0x2F4`）初始为空，boot 的 `feed_names()` 在 `feed_catalog()` 校验包后写入；换包后重启即更新标题，不需要重烘面板。
- **v1 包不能进 `packs/`**：导入引擎只接受 v2 容器（会返回「旧版包需转换」）；旧 v1 包只保留单包回退路径 `a7c_looks.bin`。
- **卸载/安装不得碰其他持久化**：`/etc/ld.so.preload` 可能有 Wi-Fi agent 等其他行，`/setting/wifi_agent` 也必须保留；回滚 preload 时只能动本项目那一行。
- **安装器会修剪 `/setting/zvc`**：任何新增的持久状态文件都要同时加入 `camera_install.py` 的 `STATE`/`STATE_TMP` 或 `installed_matches` 允许集合，否则升级会误删或永远判定不一致。
- 站点表与固件门禁是最后一道保险，**不要为了"先跑起来"注释掉校验**。

## 9. 已知缺口

- 拟合精度：内置 18 条离线 ΔE00 0.57–1.94（真实 ARW 物理域均值 16.78 → 5.06）；FL2/FL3/IN/SH 等原厂强交叉曲线款仍偏高，高饱和段修正待补。
- 机内 PP（Picture Profile）互斥尚未处理。
- 离线前向模型对机内结果仍有系统性偏差，尚未定位。
- SD 包库（`B:/7CM/LUTS/*.bin` + 机身缓存 `/setting/a7c/packs/` 合并，临时收件箱 `/setting/a7c/import/`）已接线并通过离线单测；方案 A 与路径改名后的真机验收待做。
- 面板 UI 的两项视觉延后项（雾化与残影样式）尚未排期。

## 10. 术语

| 词 | 含义 |
|---|---|
| 蓝本 | 上游 ZV-E10-Custom-LUT 工程；只复用算法与容器格式 |
| 站点 | 需要在运行期改写的最小指令窗口（VA/长度/原始字节/签名） |
| 门禁（gate） | 构建期/启动期对固件与产物字节的校验 |
| 槽（slot） | 一个滤镜配方的运行期编号，0 = 关闭，1..18 可见 |
| anchor 网格 | 相机原生 405 节点色彩映射，标定时作为未知量估计 |
