# 运行时 UI 基址表（2.02 / 2.03 通用）

> 纯对照表。所有偏移来自社区 FW2.02 菜单 mod（`fw202_src/mods/menu_a7c2/menu_a7c2.c`），
> 已逐条与本机 2.02 / 2.03 固件库的 `.dynsym` 对齐（脚本 `tmp/verify_offsets.py`）。
> 两个版本基本一致，除第 7 节列出的两个全局槽位外，下表偏移可直接通用。

## 0. 用法前提

1. 表里是**偏移**，不是地址。运行地址 = 该模块 `r-xp` 段起始 + 偏移。
   `.so` 第一段 `p_offset == p_vaddr`，所以偏移同时也是文件内偏移、静态分析地址。
2. 社区「参考基址」（ref base）与实际映射基址（实机 2.03，`/proc/self/maps` 实测）：

   | 模块 | 社区 ref base | 实机 r-xp 起点 | 差值 |
   |---|---|---|---|
   | libObj.so | 0x05d00000 | 0x063da000 | +0x6da000 |
   | viewUnified2.so | 0x155e6000 | 0x16529000 | +0xf43000 |
   | CautionConfig.so | 0x17000000 | 0x172c9000 | +0x2c9000 |

   ref base 只是社区作者的锚点：`绝对地址 = ref_base + 表内偏移`。三个差值互不相同，
   说明**不能用统一平移**，必须逐模块取 maps 起点现算。下文每节标题都标了该模块的 ref base。
3. 「来源」列：`导出` = 该偏移落在同名导出符号内；`本地` = 落在导出符号之后紧邻的未导出函数
   （名字是按调用点归纳的）；`vptr` = 对象首字（vptr）比较值，可当类型标签用。
4. `u32` 参数里的「`ID`」是 4 字节值（`ID::genID` 的返回值），按指针传入。

---

## 1. libObj.so（ref base 0x05d00000）— 控件 / 图层框架

### 1.1 事件（输入注入）

| 偏移 | 符号 | 说明 | 来源 |
|---|---|---|---|
| 0x008a02e9 | `Event::Event(u32 id, u8, u8)` | 就地构造，对象 16 B，后两参固定 `4, 1` | 导出 |
| 0x008a1895 | `EventManager::push(Event*, bool)` | 第二参固定 `true` | 导出 |
| 0x00108c41 | `operator new(u32)` | ARM PLT 跳板，取单例/分配用 | 跳板 |
| 0x0148d218 | `g_pEvtMgr` | `EventManager*` 全局槽（4 B），读一次缓存 | 导出 |
| 0x0148d354 | `pViewManager` | `ViewManager*` 全局槽（4 B） | 导出 |

### 1.2 WidgetSystem / 图层

| 偏移 | 符号 | 说明 | 来源 |
|---|---|---|---|
| 0x00617025 | `WidgetSystem::sys_getInstance()` | 单例 | 导出 |
| 0x0063cbfd | `ux::core::ID::genID(char const*)` | 返回 `u32` | 导出 |
| 0x0061723d | `WidgetSystem::createLayer(ID const&)` | 返回 Layer* | 导出 |
| 0x00618d49 | `WidgetSystem::getLayer(ID const&) const` | 取已有图层 | 导出 |
| 0x00618d67 | `destroyLayer(ID const&)` | 紧跟 getLayer 的对称实现 | 本地 |
| 0x00615423 | `Layer::setActive(bool)` | 显隐 | 导出 |
| 0x0061544d | `Layer::setClear(bool)` | 是否清背景 | 导出 |
| 0x00627629 | `LayerBase::moveLast()` | Z 序置顶 | 导出 |
| 0x0061730d | `WidgetSystem::getMousePosInFramebuffer(u8, short*, short*)` | 触控坐标 | 导出 |
| 0x00617339 | `WidgetSystem::getMouseState(u8, u8)` | 触控状态 | 导出 |

### 1.3 控件基类 Widget

| 偏移 | 符号 | 说明 | 来源 |
|---|---|---|---|
| 0x006138a1 | `Widget::Widget()` | 就地构造到调用者缓冲区 | 导出 |
| 0x0061385d | `Widget::~Widget()` | 析构 | 导出 |
| 0x00613801 | `Widget::setLayerID(ID const&)` | 挂到图层 | 导出 |
| 0x00613751 | `Widget::setLocalPos(float x, float y)` | 位置 | 导出 |
| 0x006137a5 | `Widget::setLocalScale(float x, float y)` | 缩放 | 导出 |
| 0x00613789 | `Widget::setFilterColor(CColor const&)` | RGBA8 | 导出 |
| 0x0062cc49 | `WidgetBase::setAnimate(bool)` | 开/关动画回调 | 导出 |
| 0x0062c8eb | `WidgetBase::onAnimate()` | 每帧驱动（刷新自己的 UI） | 导出 |
| 0x0062cb0d | `WidgetBase::getInheritMode()` | getID 之后 10 B 的本地函数 | 本地 |
| 0x001621bd | `LayoutableWidgetBase::setDispState(bool)` | 显示状态 | 导出 |

### 1.4 面板 GEN_Panel

| 偏移 | 符号 | 说明 | 来源 |
|---|---|---|---|
| 0x00164271 | `GEN_Panel::GEN_Panel()` | 缓冲区 ≥ 0x200 B，先清零 | 导出 |
| 0x001641e1 | `GEN_Panel::~GEN_Panel()` | | 导出 |
| 0x001646b3 | `GEN_Panel::setSize(float w, float h)` | | 导出 |
| 0x001641a9 | `GEN_Panel::setColorDirect(CColor const&)` | 填充色 | 导出 |
| 0x00164697 | `GEN_Panel::setEdgeSize(float w, float h)` | 边框宽 | 导出 |
| 0x00164173 | `GEN_Panel::setEdgeColorDirect(CColor const&)` | 边框色 | 导出 |

### 1.5 文本 GEN_Label

| 偏移 | 符号 | 说明 | 来源 |
|---|---|---|---|
| 0x001159e1 | `GEN_Label::GEN_Label()` | 缓冲区 ≥ 0x400 B，先清零 | 导出 |
| 0x00116411 | `GEN_Label::~GEN_Label()` | | 导出 |
| 0x00116021 | `GEN_Label::setSize(float w, float h)` | | 导出 |
| 0x0011556f | `GEN_Label::setTextDirect(char const*)` | 直接给字面量 | 导出 |
| 0x001163a5 | `GEN_Label::setText(u32 resid)` | 走资源 ID | 导出 |
| 0x00115553 | `GEN_Label::getText()` | 读回资源 ID | 导出 |
| 0x0011564f | `GEN_Label::setFont(u32 fontId)` | 见第 4 节字体 | 导出 |
| 0x001155dd | `GEN_Label::setHorizontalAlign(u32)` | 见第 4 节对齐 | 导出 |
| 0x0011572b | `GEN_Label::setVerticalAlign(u32)` | 见第 4 节对齐 | 导出 |

### 1.6 布局查找（拿现场控件）

| 偏移 | 符号 | 说明 | 来源 |
|---|---|---|---|
| 0x005f05ef | `ux::wgtlay::WidgetLayouter::getWidget(u32, u32, u32, ErrorCode&)` | 按三元组找 live 控件，返回指针 | 导出 |

---

## 2. viewUnified2.so（ref base 0x155e6000）— 菜单 / 弹窗

| 偏移 | 名称 | 说明 | 来源 |
|---|---|---|---|
| 0x00b72540 | `MT_VT_MENU_TAB` | `PAS_MenuListTab` 的 vptr 值（RTTI `15PAS_MenuListTab`） | vptr |
| 0x00b15570 | `MT_VT_VIEW_SETTING` | `ViewSettingMenu` 的 vptr 值（RTTI `15ViewSettingMenu`） | vptr |
| 0x007ff9d5 | `MT_MENU_MAIN_STATE(menu)` | 是否处于主列表状态 | 本地 |
| 0x0080090d | `MT_MENU_BINDING(menu)` | 绑定/重建行 | 本地 |
| 0x00800ff9 | `MT_MENU_REFRESH(menu)` | 刷新当前行 | 本地 |
| 0x00801251 | `MT_MENU_REFRESH_TAB(menu)` | 刷新整页 | 本地 |
| 0x007e8fc1 | `MT_POPUP_OPEN(menu)` | 弹窗是否打开 | 本地 |
| 0x00800db9 | `MT_POPUP_CANCEL(menu)` | 取消 | 本地 |
| 0x00800827 | `PAS_MenuListTab::setPopupPrev()` | 上移 | 导出 |
| 0x00800851 | `PAS_MenuListTab::setPopupNext()` | 下移 | 导出 |
| 0x007ea371 | `MT_POPUP_SET_ROW(menu, row)` | 直接设定高亮行 | 本地 |
| 0x007e97eb | `MT_POPUP_CONFIRM(menu)` | 确认当前项 | 本地 |
| 0x007e9845 | `MT_POPUP_GET_COUNT(menu)` | 条目数 | 本地 |
| 0x004a487d | `CmnForUseMultipleViewStatus::getFnMenuExistenceStatus()` | Fn 菜单是否占用 | 导出 |

`MT_VT_*` 的用法：`*(u32*)obj == MT_VT_*`，比字符串匹配可靠。

## 3. CautionConfig.so（ref base 0x17000000）— 设置树节点

| 偏移 | 符号 | 说明 | 来源 |
|---|---|---|---|
| 0x00ea8fd0 | `_ZTV18CmnViewSettingNode` | vtable 符号起点；对象首字 = 本偏移 + 8 = `0x18171FD8` | 导出 |
| 0x00ac753d | `getSRNumSelectedItem(int&)` | 读当前选中序号 | 导出 |
| 0x00ac74d9 | `getSubItemBySRNum(int, Node**)` | 取第 n 个子节点 | 导出 |
| 0x00ac7a0f | `setItemSelectedBySRNum(int)` | 直接改选中项 | 导出 |

层级：`root → tab → page → row`，每层都用这三个函数，不需要模拟按键。

---

## 4. 常量（与基址无关，可直接抄）

按键事件 ID（`Event::Event(id, 4, 1)`）：

| 键 | 按下 | 释放 |
|---|---|---|
| OK / ENTER | 0x15010042 | 0x15010041 |
| UP | 0x15010052 | 0x15010051 |
| DOWN | 0x15010062 | 0x15010061 |
| RIGHT | 0x15010072 | 0x15010071 |
| LEFT | 0x15010082 | 0x15010081 |
| MENU | 0x150100f2 | 0x150100f1 |
| 滚轮 顺 / 逆 | 0x15010092 / 0x150100a2 | — |

字体与对齐（`GEN_Label` setter 入参）：

| 名称 | 值 |
|---|---|
| FONT CJK | 0x02076000 |
| FONT ENG | 0x02066005 |
| HALIGN LEFT / CENTER / RIGHT | 0x02066025 / 0x02066026 / 0x02066027 |
| VALIGN（社区取值） | 0x02066029 |

颜色：`stella::CColor` = 4×u8（R,G,B,A），按指针传入。
注意不是 sRGB 直通：社区用 (240,94,18,255) 才接近屏幕上的原生橙。

---

## 5. 结构体偏移（经验值，⚠ 需运行时校验）

前三条可用 vptr 先验，其余只能试读。

| 对象 | 偏移 | 含义 |
|---|---|---|
| `PAS_MenuListTab*` | +0x0 | vptr（== `MT_VT_MENU_TAB`） |
| | +0x1c | 自指针（自检） |
| | +0x21 | u8 状态，`==2` 视为弹窗态 |
| | +0x14c | view id，与 ViewManager 条目 +8 比对 |
| | +0xfb20 | 内嵌 `PAS_MenuListPopup` |
| | +0x186ac | 设置树根 `CmnViewSettingNode*` |
| `PAS_MenuListPopup*` | +0x648c / +0x648d | u8 顶部索引 / 当前行 |
| `CmnViewSettingNode*` | +0x0 / +0x8 | vptr / 子项数 |
| `ViewManager*` | +0x0 | 条目数 |
| | +0x20 | 条目数组，步长 16（+4 = view 包装，+8 = view id） |
| view 包装 | +0x0 / +0x18 | vptr（== `MT_VT_VIEW_SETTING` 即设置画面）/ 内层 view |
| `GEN_Label` 缓冲 | +0x1f4 | 字体指针（空则回落 ENG） |
| | +0x2b4 | 6×u32 属性块 `{font, 0x0207a00f, 0x0207a000, halign, 0x02076002, 0xffffffff}` |

---

## 6. 最小可用流程

**A. 叠一层自绘 UI（不碰 flash）**

```c
sys   = ws_get_instance();
lid   = id_gen("MY_UI");
layer = ws_create_layer(sys, &lid);
layer_set_clear(layer, 0);
layer_set_active(layer, 1);
layer_move_last(layer);              /* 置顶 */

widget_ctor(buf);                    /* buf 清零，≥0x40 */
widget_set_layer(buf, &lid);
widget_set_pos(buf, x, y);

label_ctor(lbl);
label_set_layer(lbl, &lid);
label_set_font(lbl, 0x02076000);
label_set_size(lbl, w, h);
label_set_text(lbl, "HELLO");
```

**B. 注入一次按键（比模拟按键干净）**

```c
u8 ev[16] = {0};
ev_ctor(ev, 0x15010062 /* DOWN 按下 */, 4, 1);
evmgr_push(*(u32*)g_pEvtMgr, ev, 1);
```

**C. 直接改原生菜单项（不按键）**

```c
menu = widget_lookup(id0, id1, id2, &err);
if (*(u32*)menu == MT_VT_MENU_TAB && !popup_open(menu)) {
    root = *(u32*)(menu + 0x186ac);
    tab = node_child(root, *(int*)(root + 8 + ... ));  /* 按层级下钻 */
    node_set_sel(tab, n);
}
```

---

## 7. 版本适用范围（2.02 / 2.03）

**两版基本一致：除下表最后两行外，本文全部偏移在 2.02 与 2.03 上通用。**

| 项 | 2.02 | 2.03 | 结论 |
|---|---|---|---|
| viewUnified2.so | 13,605,332 B | 同文件（sha256 相同） | 全表通用 |
| CautionConfig.so | 16,532,928 B | 同文件（sha256 相同） | 全表通用 |
| libObj.so 函数/数据偏移 | 21,285,400 B | 21,285,392 B | 45 条逐条核对一致 |
| `g_pEvtMgr` 槽 | 0x0148d218 | 0x0148d210 | ⚠ 按版本取 |
| `pViewManager` 槽 | 0x0148d354 | 0x0148d34c | ⚠ 按版本取 |

- 换到 2.02/2.03 之外的固件，必须重新按 `.dynsym` 复核。
- 第 5 节结构体偏移是社区实测，版本变动最敏感（`+0xfb20`、`+0x186ac`、`+0x648c`）；
  读之前先过 vptr 校验，不通过就整体放弃该路径。
- 运行时改内存在重启后复原，不落 flash；不要用这套路径做持久化改动。

---

## 8. 来源

`https://github.com/tinthien7918/sony-a7c-lut-and-menu/blob/main/fw202_src/mods/menu_a7c2/menu_a7c2.c`
（本地副本 `tmp/menu_a7c2.c`）
