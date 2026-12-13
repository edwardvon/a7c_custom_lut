# 第 7 页签（menu tab 7）

本目录用于研究「设置菜单出现第 7 个页签、并把当前自定义菜单放进去」的实现路径。
它是方案、证据与源码落点；**可运行基线在 `shim/`**，经 `src/zvc_boot` 注入（原始 `tmp/page7_rebuild` 保留作对照）。

## 目标与非目标

| 项 | 内容 |
|---|---|
| 目标 | 菜单页签栏出现第 7 个页签；进入后是当前「自定义」页那两行（`LUT选择` / `LUT刷新`），行为不变 |
| 终态 | 这些行从 tab1 第 14 页（`TGT_PAGE 13`）迁到 tab7，`src/style_menu` 的嫁接逻辑退役 |
| 非目标 | 社区的 mod 动态加载（`.mod` 扫描、重定位、热插拔、SD 策略、v1 导入、多语言） |
| 非目标 | 不改面板（`src/lut_view_v2`）逻辑；不改编码表、不写 flash（全程 L3 内存补丁） |

## 目录

| 路径 | 内容 |
|---|---|
| `shim/` | 原型源码（`shim.c` / `shim_hook.S`）、构建 `build.py`（生成链接脚本 `build/shim.ld`，产出 `regions/*.bin` + `shim_manifest.json`）、安装 `deploy_page7.py`（`--emit` 渲染 `page7_apply.sh` 副本，运行期暂存写到 `build/staging/`）；`build/`、`regions/`、`shim_manifest.json` 是产物，已在 `.gitignore` 排除 |
| `notes/` | 01 事实与地址表、02 社区对照与裁剪、03 原型现状与差距、04 落点核查 |
| `evidence/` | 验收日志 `run_20261210a.log`、`run_20261210e.log`（`*.log` 不入库） |

## 两条基线

**退役线**：`src/style_menu` 把 `row2`/`row3` 嫁接到 `root->kids[0]->kids[13]`，
只注入 `0x800BC0`（set_root）+ `0x8015BC`（enter）两个站点，cave A 1584 B。
源码保留作对照与调用手册，但已不在构建链里（`page7.bin` 取代 `style_menu.bin`）。

**当前线**：源码在 `src/page7_menu/shim/`，五个分片并成 `page7.bin` 由 `zvc_boot` 注入。
zig freestanding，入口 `page7_hook_set_root`，已实机跑通「第 7 页签出现 + 左右切换正常 +
一页一行可交互」；两行真实菜单（`LUT选择` / `LUT刷新`）与行为接线已上机验证
（2026-12-12：`LUT选择` 进面板；`LUT刷新` 热加载写行值，12-13 起按 OK 直接消费、不弹层）。
注入 **2 个矩形槽 + 5 个站点**；载荷按 **P1 五分片**落进 `viewUnified2` 段 1 的五个固定零洞：
`ra` 891/1331、`rb` 1054/1314、`rc` 1046/1314、`rbig` 2606/3368（`0x9E6260` 起，接面板 blob 尾部）、
`rd` 1102/1298（写入/洞长），合计 6699 / 8625 B。`rd` 整片同 4 KiB 页，是唯一 mprotect 目标，
内含 `g_cfg`（boot 或 `deploy_page7.py` 在运行期填五个指针；只写 `+4` 起 20 B，`+0` 的 magic `LUT7` 必须保留）。
构建与安装链路：`build.py` → `build/regions/*.bin` + `shim_manifest.json`
→ `deploy_page7.py --dry-run/--emit/--apply/--undo`（Wi-Fi，`a7c_wifi_agent/cam.py`）或 service mode
`page7_apply.sh`（逐片按「整洞 MD5」判定 stock / 本版本 / boot 填过 `g_cfg` 三种状态）。
验收日志在 `evidence/`。

## 硬结论

1. **页签条只有 7 槽**：两张矩形表各 6 个非零项，第 7 槽是 8 个零字节，第 8 槽位置已被其它数据占用。
2. **只写矩形 + `child_count=7` 会崩**：页签控件数组（图标 `view+0xB9C`、标签 `view+0x1A7C`，
   stride `0x220`）只构造到页签数，第 7 槽是空指针，刷新器 `0x16D2A250` 不判空即解引用。
   必须先克隆第 6 槽控件对象再用 layout `0x16D28AC6` 排版。
3. **没有第二块 cave**：全库 ≥0x800 的连续零区只有 `0x9E40A8 + 0x2EE0`，已被面板与 `rbig` 恰好占满
   （8632 + 3368 = 12000）。原型其余四片只能塞进段 1 的四个几百字节小洞，见 [notes/04](notes/04-落点核查.md)。
   固件 119 个 `.so` 里可执行段内 ≥0x1000 的零区只有本条和 `libObj` 的一处（已被数据表占用）。
4. **段 2 尾部 `.bss` 不是空闲 RAM**：648 KB 内有 7407 个对象起址被引用（`.data` 4961 / `.got` 3673），
   装载清零只是语义；实机 4 KB 逐页抽样也只在密区内部找到 16 个零页（大缓冲未填充），**整段与稀疏子区都不可用**。
5. **tab7 与 style_menu 不能并存**：两者抢同一个 `0x800BC0` / `0x8015BC`；tab7 是替代关系，
   且额外需要 row_draw `0x16D29F5C`、setText `0x064F03A4`、CautionConfig `0x17D909B8` 三个站点。
6. **文本在 row_draw 钩子里写**（不是 refresh）：钩子先执行原厂 `setValue`，从 `0x16D29F68` 续跑，
   再写 `view+0x5470` / `row+0x7C8` / `row+0xB60`；门控是 `root->children[6]==&g_tab && selected_idx>=7`。
   这里的 `selected_idx` 只用于保证文案不污染原厂六页，**不能**用来判定「用户从哪一页按的 OK」。
7. **图标只能克隆**：A7C 没有 ModsTabLook hook，第 7 页签沿用第 6 个图标（克隆控件对象自带）。

细节与证据等级见 [notes/01-事实与地址表.md](notes/01-事实与地址表.md)，
社区实现对照与裁剪见 [notes/02-社区实现对照与裁剪.md](notes/02-社区实现对照与裁剪.md)，
原型逐项现状、五条被纠正的认识与差距见 [notes/03-原型现状与差距.md](notes/03-原型现状与差距.md)。

## 本轮结论（2026-12-12 ~ 12-13）

**当前基线（已上机注入，`INJECT_OK` + `RESULT_OK`）**

- 两行仍是自建值行（`k_row0_items` / `k_row1_items`，`{0,0,私有 resid},{6,0,blank},{0x0B,1,2},{0x0C,1,0}`）。
- `LUT选择` 按 OK 走 hook5（`page7_on_enter`）→ `p7_open_panel()`：先 `mprotect` 面板页、
  写 `LvState.armed=1`，再调原厂 `openView(0x20,0)`（libObj `+0x140DDC`，签名
  `void(*)(int,int)`），并消费这次确认。
- `LUT刷新` 同走 hook5：先调 `fn_reload`、把返回码写进行值，再返回 1 消费；
  消费后原厂不重建该行，故钩子里对行值标签补一次 `setTextDirect`，结果当帧显示；
  12-13 实机确认不再弹原厂「关闭/取消」二级弹层。
- 面板侧 `lv_takeover()` 只读 `g_lv.armed`，`lv_on_exit()` 清 `armed`。原厂「创意风格」
  入口打开同一视图时 `armed==0`，五站点全透传，不会被误接管。

**行属性决定原厂按 OK 打开哪一页（实测）**

| 行 props 来源 | 按 OK 的行为 |
|---|---|
| tab6 第一行 | 打开「间隔拍摄」页 |
| tab0 page13 | 打开「防闪烁拍摄」页（旧笔记记成「创意风格」，已更正） |
| tab0 **page10 / row3**（resid `0x0204E0E7`，真正的「创意风格」行） | 原厂自己压栈并打开 view `0x20`；MENU 天然回到第 7 页签 |

克隆真正的「创意风格」行看似能顺带解决 MENU 返回问题，但该路径**不过 hook5**
（日志无 `N`），`p7_open_panel()` 不会被调用；若此前 `armed` 有残留，原厂「创意风格」
入口反被面板接管。实测现象：「LUT选择无法打开，原厂创意风格变成 LUT 面板」。
因此本基线不采用该克隆。

**两条被实测证伪的判定（不要再试）**

1. **按屏武装**：在 `row_draw` 画到伪页签时置 `armed`、画原厂页时清 —— 面板的显示/隐藏
   与「用户是否要进入面板」不是同一件事，已被用户否决。
2. **`selected_idx` 判来源页**：菜单根 `+0x18` 只是「最后停留的页签」残留，打开某一行
   不必然更新它，无法区分「从 tab7 按的 OK」和「从原厂页按的 OK」。

**已知遗留缺陷**

面板内按 MENU 直接回拍摄画面，而不是回第 7 页签：面板由 `openView` 直接打开，
没有把菜单页压入原厂视图返回栈。下一轮从原厂 `openView` / 菜单返回栈机制入手，
不得再用「屏上状态」或 `selected_idx` 猜测。

## 进度与剩余

| 项 | 状态 |
|---|---|
| 第 7 页签出现、切换、不污染原 6 页签 | 原型已达成 |
| 一页一行 + OFF/ON 二级弹层 | 原型已达成 |
| 两行真实菜单（`LUT选择` / `LUT刷新`） | 已完成（G1，2026-12-12 实机） |
| 行行为接 `fn_open_view` / `fn_reload` | 已完成（G2；12-13 实机：`LUT选择` 进面板，`LUT刷新` 按 OK 直接显示结果、不弹层） |
| 点击时武装 + 原厂 `openView` 打开面板 | 已完成（2026-12-12）；面板内 MENU 返回层级未解决 |
| 退役 tab1 第 14 页嫁接 | 已完成（G3）：构建链移除 `style_menu.bin` |
| 落点：shim 与面板共存 | 已完成（G4）：P1 五分片；`rbig` 接面板尾部，共区 12000 B 恰好占满 |
| 接进 `zvc_boot` 的 ui_plan（8 门禁窗口 + 5 站点 + `g_cfg`） | 已完成（G5），构建门禁通过 |

G4 核查结论见 [notes/04-落点核查.md](notes/04-落点核查.md)：
**A′** menu 退役后与面板共区（`0x9E6260` 起）为主线，已实机确认该区除菜单 blob 外全零；
**C′** `.bss` 稀疏子区经实机抽样否决（三个候选起点所在 4 KB 页均非零）；
**B** 搬迁已发布面板、**E** 换库都已否决。其余四片放在另外四个独立零洞（`ra`/`rb`/`rc`/`rd`），
因此不再需要把 shim 压到 3200 B。

实机现状（2026-12-12，`192.168.1.88` 只读）：设备是持久化 `style_menu` + 面板，**新 `page7.bin` 尚未安装**
（矩形槽全零、row_draw/CautionConfig 为原厂）；设备上的菜单 blob 与仓库旧 `style_menu` 构建 md5 不同
（同尺寸、不同版本）。因此上机前要先卸载持久化 `style_menu`（`rbig` 洞须整片为 0），
否则 `deploy_page7.py --apply` 会在 `rbig` 或 set_root 窗口处中止。

## 未决问题

- ~~shim 瘦身预算~~：已由 P1 五分片解决，原型功能全量保留（6699 B 分布在五个零洞）。
- ~~`.bss` 稀疏子区是否真的整段无人写~~：已用实机只读抽样否决（04 §七）。
- 伪页只有 2 行，其余 4 个绘制槽的残留文本清空策略尚未实机验证。
- 面板内按 MENU 回到拍摄画面而非第 7 页签（`openView` 直开、未压菜单返回栈），
  下一轮从原厂返回栈机制入手。
- ~~`LUT刷新` 的结果回写~~：已改为 shim 自己持有 `g_row1_value`，`fn_reload` 返回码映射成行值。
- `docs/13` 列的 CautionConfig 判据已由原型用调用者 LR 落地，是否还需要 `select_path` 侧兜底。
- 发布分支：`src/` 会同步到 `public`，本目录含内部地址，要么发布时排除，要么把研究笔记移到 `docs/`。
