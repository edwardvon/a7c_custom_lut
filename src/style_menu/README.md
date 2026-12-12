# style_menu：风格菜单两行注入

本组件在被注入进程的菜单视图里增加两行入口：「LUT选择」进入 LUT 面板，「LUT刷新」同步执行
热导入并把结果写回本行标题。三行版本中的首行「LUT包」（只照搬原厂开/关子项、无实际功能）
已在 payload 中注释停用，节点与 ctx 偏移保留以便恢复。实现方式是向菜单页 14（tab 1，index 13）
注一个 payload 对象，并在菜单函数入口挂跳板。

本文件是 `docs/` 内部笔记的组件级归档；逐字节取证仍在 `docs/`。

## 产物

| 产物 | 大小 | MD5 / CRC32 | 说明 |
|---|---:|---|---|
| `build/style_menu.bin` | 1584 B | md5 `7ff5957097531905aa4d4c147411f1b2` | 注入镜像（LUT包行停用后） |
| `build/menu_manifest.json` | — | — | 钩子、资源、重定位、断言 |

镜像的链接地址为 `0x0`，所有绝对地址都在注入时按 cave 基址重定位。

## 注入点

| 项 | 地址 | 说明 |
|---|---|---|
| 门指纹 | `0x800BBE` | 12 B，全局唯一：`98B5044600AF51B100F5C233` |
| 主钩子 | `0x800BC0` | 16 B，原窗口为 `mov/add/cbz/add.w/add.w/str`，payload 重放后跳回 |
| 恢复点 | `0x800BD0` / `0x800BDC` | 重放分支的两个落点 |
| 进入钩子 | `0x8015BC` | 8 B：`add.w/add.w`，后接 `push.w {r4-r8,sb,lr}` |
| 进入恢复点 | `0x8015C4` | — |
| 方法记录 | `0x12DA0.off = 0xCBFF` | `PAS_MenuListTab::openLevel2Popup(CmnViewSettingNode*)`，frame `0xCC` |
| 孪生站点 | `0x7FF65A` | 构建时检查允许列表 |

绝对地址加数：主钩子 `+0x18400` / `+0x2AC`，进入钩子 `+0x18400` / `+0x2B0`。这些加数来自
M7 的静态反汇编，构建时用 `replay +0x1000` 再验证一次：只有列出的字变化，且目标仍在镜像内。

## 实现路径

### 1. payload 结构

- 一个 `ctx` 单对象放在 `.ctx`，绝对符号 `payload_ctx=0x254`。
- 菜单节点 40 B/个；vtable 不写死，入口 ctor 从 `0x1E1AC0` 的槽 5/6/7 复制 12 B 到 ctx。
- 文本资源全部从 `string_simplifiedchinese.uxc` 反查确认：
  自定义 `0x0204E0DE`(slot 222)、创意风格 `0x0204E0E7`(231)、微调量 `0x0204E095`(149)、
  调整 `0x0204E082`(130)、取消 `0x0204E0AA`(170)、开 `0x0204E4BB`(1211)、关 `0x0204E0C1`(193)。
- 3 个原生 tab 图标 id（`0x020CC109`/`0x020CC115`/`0x020CC12B`）必须在 `viewUnified2.so`
  中存在；payload 不写未验证的 `0x0204Exxxx` resid。

### 2. 稀疏整形

- 目标页 kids 原始为 3，整形为 5。
- 行 13/14 是本层两行；其余行用 `0x1C`/null 占位。
- 绘制槽只有 6 个，不能把 19 个 look 全部画出来；超出的靠分页/滚动。

### 3. 一步串联

`menu_before_set_root` 与 `menu_before_enter` 共用同一套状态：

1. 确认 `armed`、面板 magic `LUT2`、`armed_off < 0x4000`；
2. 确认 `fn_patch_rows` 落在 `[lv+0x100, lv+0x2EE0)`；
3. `arm_panel()` 置 `armed=1`，再用 `fn_open_view(0x20, 0)` 打开面板；
4. 面板消费一次后清除 `armed`。

面板 view id 是 `0x20`，不是 `0x21`；用错会打开错误视图并把菜单撑坏。

### 4. 安装顺序

安装行（`install_rows`）：

1. 先保存 `stock_page_kids` 与 `kid_count`；
2. 等 2 秒让页面稳定；
3. 页面 14 存在时，kids 3→5，行 0/1 保持 `0x1C`/null，行 2/3 装菜单与 payload；
4. 重建 4 行以后，全部填 `0x1C`/null；
5. 最后把 `kind_count` 更新为活容器计数。

撤销必须逆序：**先恢复页面，再清 cave**。反过来会留下指向已清空对象的行，菜单会崩。

## 关键参数与来源

| 参数 | 值 | 来源 |
|---|---|---|
| 目标页 | 14（tab 1，index 13） | `docs/30-.../02`，菜单结构取证 |
| 标题指纹 | `0x021BB552` | 同上 |
| 门指纹 | `0x800BBE` 12 B | M7 静态扫描，全局唯一 |
| 主钩子窗口 | `0x800BC0` 16 B | M7 反汇编重放 |
| 进入钩子 | `0x8015BC` 8 B | M7/M8 |
| 方法 | `PAS_MenuListTab::openLevel2Popup` | `.dynstr+0xCBFF`，M7 |
| cave A | base `0x9E217C`，usable `0x530` | M7，blob 1216 B 可整块放入 |
| cave B | base `0x9AEDB0`，usable `0x528` | 备用 |
| 重定位 | 23×`R_ARM_ABS32` + 5×`R_ARM_THM_PC12` | `menu_manifest.json` |
| 空槽填充 | `0x1C`/null | M7 页面布局 |
| 绘制槽上限 | 6 | `docs/30-.../02` |

## 构建

```bash
python src/style_menu/build.py
```

构建依赖项目根目录 `source/` 下自备的 `viewUnified2.so` 与
`string_simplifiedchinese.uxc`；缺失时资源反查会失败。

`build.py` 依次：

1. 用 zig 交叉编译 `payload.c`/`hooks.S`，只允许 `ABS32` 与 `THM_PC12`；
2. 生成 cave A/B 两种分支，要求 blob 能放入 cave；
3. 对 `replay +0x1000` 做差异检查；
4. 用 `string_simplifiedchinese.uxc` 校验每个文本 resid；
5. 校验图标 id、重定位 4 字节对齐且目标在 blob 内；
6. 重建并 objcopy，要求字节一致。

任何一项失败都拒绝产出 `style_menu.bin`。

## 部署与撤销

部署脚本是内部 `tmp/menu_install.py`（`public` 分支不包含 `tmp/`）：

```bash
python tmp/menu_install.py install
python tmp/menu_install.py undo
```

部署前确认进程已停住、门指纹唯一、cave 为零；撤销时按“恢复页面 → 清 cave”的顺序执行。
`zvc_boot` 在生产链里通过 `inject_ui()` 完成同样的事，并以 journal 保证失败回滚。

## 雷区

- 不要在 cave 清空后仍保留页面行指针。
- 不要增加绘制槽数量来“塞下所有 look”；超过 6 个槽会覆盖相邻控件。
- 不要用 `0x21` 作为面板 view id。
- 资源 resid 必须逐个在 `.uxc` 中反查到文本，不能凭印象填。
- 本层与“创意风格”原生页共页，任何 kids 计数改动都要同步 `kind_count`。

## 关联文档

- [常驻链与 UI 注入](../../docs/archive/30-M3M5M7M8-常驻链与注入/00-常驻链与UI注入移植.md)
- [M8 重做方案与任务](../../docs/archive/30-M3M5M7M8-常驻链与注入/02-M8重做-lut_view_v2方案与任务.md)
- [代码版本表](../../docs/archive/90-全局/03-代码版本表.md)
