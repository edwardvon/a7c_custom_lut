/* M8 v2：ViewCreativeStyle 接管模块（阶段 3 = 左列 19 行改名 + 退出还原）。
 *
 * 运行期证据（03 §8.5R）：md+0x04 就是静态组 VU2+0xD0076C，行数组 = 组+0 =
 * VU2+0xD00474（19×0x28），该页在进程内是 rw-p，直接可写；行文本每帧读
 * record+0x0C ⇒ 只改名称 resid 即可改显示，且必须保留原厂逐行图标（统一图标会
 * 整列塌到 row0，v1 实测）。行首图标另见 2026-11-30 结论：record+0x18 置 0
 * 会解析成「快门优先」图标，不是空白，暂不处理。
 *
 * 本阶段不做：6 控件渲染（阶段 4）、action 16 选槽与 LUT 下发（阶段 5）。
 * blob 自身在 r-xp 页，写 g_lv 前必须先 ensure_rw()（mprotect 125，同 v1）。
 */
#include "lv_state.h"
#include "../zvc_cfg.h"

typedef int32_t i32;
typedef uint32_t u32;
typedef uint8_t u8;

#define VU2             0x16529000u
#define MENU_TABLE      (VU2 + 0xD0076Cu)          /* 组：+0 = 行数组 */
#define VIEW_UTIL       0x15Cu                     /* CmnMenuTableUtil* */
#define VIEW_BELT       0x160u                     /* PAS_MenuDataSelectBelt* */
#define VIEW_WRAPPER    0x154u                     /* 原生 get/submit 的 wrapper */

/* 原生锐度链路（静态实证见 docs 30-.../01 §10.1 与 §十四.2）：
 *   get(wrapper, view, &style, &box, &contrast, &saturation, &sharpness, 0, 0)
 *   submit(wrapper, view, style, box, contrast, saturation, sharpness)
 * 两个都返回 0 = 成功；style_idx/cat 传 0 表示「读相机当前风格」。值域 -5..+5。
 * box>0 时该页第 5 槽是「褪色」而不是锐度，绝不能在 box>0 下写。 */
#define FN_STYLE_GET    (VU2 + 0x4881D8u | 1u)
#define FN_STYLE_SUBMIT (VU2 + 0x48824Cu | 1u)
#define SHARPNESS_NATIVE 127                       /* 槽值哨兵：跟随原厂基线 */
#define SHARPNESS_MIN   (-5)
#define SHARPNESS_MAX   5

/* 阶段 5 交互：belt 同步 / 取 menuId / 光标回正（与原生 0x86CDF0 同一组 PLT）。 */
#define FN_GET_MENU_ID  (VU2 + 0x188DB8u)          /* ARM PLT：getMenuId() */
#define FN_BELT_SYNC    (VU2 + 0x188DC4u)          /* ARM PLT：_updateCursorForBeltWidget */
#define FN_SET_CURSOR   (VU2 + 0x187FF8u)          /* ARM PLT：setCursor(int) */
/* 第六轮：belt 自身 list 的「绝对选中」写入器（局部函数，Thumb，需 |1）。
 * 反汇编实证：0x850DE4(list, idx) 校验 model count 后写 [list+0x1044]（item）
 * 与 [list+0x1030]（index）并刷新/滚动；list = belt + 0x410
 * （见 0x7FE69C: add r0,#0x410; b 0x850D0E）。它直接移动 belt，不像
 * setCursor/_updateCursorForBeltWidget 那样只改 md 选中项。 */
#define FN_BELT_LIST_SETSEL (VU2 + 0x850DE4u | 1u)
/* 第七轮：belt 的「可见高亮」不在上面那个 list 的 md 字段里，而在内嵌
 * GEN_GridList（list+0x3F8 = belt+0x808）的 single select pos（+0x340）。
 * 原生滚动 0x851492 正是用 add r0,#0x3f8 后调 getSingleSelectPos/reqScrollTo
 * 驱动它。setItemSelect(int,bool) 是它唯一的正规写入器（libObj 0x1376D0：
 * 单选模式下取消旧选→0x136344(new,1)→[this+0x340]=new→0x13769E 保可见）。
 * viewUnified2 的 PLT veneer：0x187544（ARM，slot 0xB860F8）。 */
#define FN_GRID_SETSEL  (VU2 + 0x187544u)          /* ARM PLT：GEN_GridList::setItemSelect */
/* 标题跟随（参考，不再调用 0x86CD4C）：0x86CD4C 是原厂「标题/项名」专用更新，
 * 它按 [view+0x168] 在 labelA=0x01AB1A80 / labelB=0xB93B403B 间二选一显示，
 * 两者文本同为 util->getStringResId()（= 光标项记录 +0x0C）；0x403EF08D 是 icon。
 * 我们改为直接直写两个 label 的文本子控件（见下方 set_title_to），
 * 因为滚动 belt 不触发 render，且实测在滚动/伴随事件上下文调用 0x86CD4C 不可行。 */
#define BELT_GRIDLIST   0x808u                     /* = list(0x410) + 0x3F8 */
#define ROW_WORDS       10u                        /* 每行 40 B */
#define GROUP_FIRST     13u                        /* 13..18 = 6 个分类行 */
#define MAX_CHILD       13u                        /* 每组子项上限（实测 13） */
#define NAME_OFF        0x0204E970u                /* 机内串「关闭」 */
#define NAME_CUSTOM     0x0204E0DEu                /* 机内串「自定义」 */

/* LvState 必须位于 blob 偏移 0（link.ld 把 .lv_data 排最前）。 */
__attribute__((section(".lv_data"), used))
LvState g_lv = {
    .magic = LUT_MAGIC,
    .version = LUT_VERSION,
    .active = 0u, /* 由安装器激活；active=0 时全透传 */
    .num_slots = NUM_SLOTS,
};

/* 契约要求导出；区间 [g_lv+0x100, g_lv+0x2EE0) 由 build.py 断言。 */
void lv_patch_rows(void)
{
}

static long lv_sc3(u32 n, u32 a, u32 b, u32 c)
{
    register u32 r0 __asm__("r0") = a;
    register u32 r1 __asm__("r1") = b;
    register u32 r2 __asm__("r2") = c;
    register u32 r7 __asm__("r7") = n;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return (long)r0;
}

/* blob（代码+state）在 r-xp 页：把起始页起 4 页改为 RWX（幂等）。 */
__attribute__((noinline))
static int ensure_rw(void)
{
    register u32 r0 __asm__("r0") = ((u32)&g_lv) & ~0xFFFu;
    register u32 r1 __asm__("r1") = 0x4000u;
    register u32 r2 __asm__("r2") = 7u;
    register u32 r7 __asm__("r7") = 125u;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return (int)r0;
}

/* 是否需要按 num_slots 收窄行列表（num_slots 由安装器按已加载 look 数写入）。 */
static int row_vis_active(void)
{
    return g_lv.num_slots >= 1u && g_lv.num_slots < NUM_SLOTS;
}

/* 接管判定 = armed 会话锁存。armed 由菜单 payload（page7 shim）在用户按下
 * 「LUT选择」那一刻置 1，随即由原厂 openView 打开本视图；面板在 lv_on_exit 里
 * 清零，所以每次进入都要重新按下那一行。原厂「创意风格」入口（同一个视图）
 * 打开时 armed 为 0，五站点全透传，永远不会被误接管。 */
static int lv_takeover(void)
{
    return g_lv.armed != 0u;
}

/* M8.7 slot_map：菜单 id / 行号 → 槽号。
 * 行 0..18 与槽 0..18 一一对应：行 0 = 关闭，行 1..12 = 13 个叶 look，
 * 行 13..18 = 原厂 6 个分类行，方案 A 直接当槽 13..18（复用其分组行，
 * 不接管子项页导航）。getMenuId 对分类行返回的是行号 13..18，故这里
 * 必须显式映射而不是只做「< num_slots」；6 组子项 id 19..96 不是槽，
 * 一律返回 SLOT_NONE，由调用方回正到当前槽。 */
#define SLOT_NONE 0xFFFFFFFFu
static u32 slot_of_menu_id(i32 mid)
{
    if (mid < 0)
        return SLOT_NONE;
    u32 id = (u32)mid;
    if (id >= g_lv.num_slots || id >= NUM_SLOTS)
        return SLOT_NONE;
    return id;
}

static u32 slot_of_row(u32 row)
{
    if (row >= g_lv.num_slots || row >= NUM_SLOTS)
        return SLOT_NONE;
    return row;
}

/* 行可见性过滤：原生 set_vis 的唯一调用点在 action 0 体内——它先隐藏全部 19 行，
 * 再按 mode 逐行显示。这里把「行号 >= num_slots」的显示请求降级为隐藏，隐藏因此
 * 发生在原生同一上下文（不在 render 里改布局，3b 首版在 render 调 set_vis 会死机）。
 * M8.6：仅接管窗口内过滤；原厂「创意风格」入口必须 19 行全显示。 */
u32 lv_on_setvis(u32 view, i32 row, u32 on)
{
    (void)view;
    if (on && g_lv.active && lv_takeover() && row_vis_active() &&
        (u32)row >= g_lv.num_slots)
        return 0u;
    return on;
}

/* 分类行快照：6 组 × 13 子项的名称 resid。LvState 尺寸被契约锁死（748 B），
 * 故单独放 .lv_data（与 g_lv 同页，ensure_rw 后同可写）。 */
__attribute__((section(".lv_data"), used))
static u32 g_child_orig[6][MAX_CHILD];
__attribute__((section(".lv_data"), used))
static unsigned char g_child_n[6];

/* 第八轮：入口高亮的真正驱动是原生 action 0 尾部 0x86DF74 循环里的
 * setCursor(光标 id)。该循环固定调用 cursor(view, 预览值, 0)，光标函数
 * （站点 0x86C9E8）先 setCursor(util,0x61) 建立风格 item 上下文，再把相机
 * 原生风格值 v 映射成行 id（表 0xA30C9F = v-1；v=0/越界返回 -1 → 落 row0）。
 * 我们的面板不写相机原生风格（始终是「关闭」），所以原生每帧都算出 row0。
 * g_align：入口接管窗口。bit0 = 已布防，bit1 = 本窗口已同步过 belt。
 * 窗口时长不用帧内先后判断（action/cursor/render 的相对顺序未实证），改为
 * 「入口时的 render 计数 + 2」：g_align_base 记 action 0 时刻的 g_lv.diag[0]，
 * 计数差 > 1 自动撤防，保证至少覆盖完整一帧的光标调用。 */
__attribute__((section(".lv_data"), used))
static u32 g_align;
__attribute__((section(".lv_data"), used))
static u32 g_align_base;
__attribute__((section(".lv_data"), used))
static u32 g_pushing;
/* 已同步给左上标题的 belt 高亮项；0xFFFFFFFF = 尚未同步。 */
__attribute__((section(".lv_data"), used))
static u32 g_title_idx = 0xFFFFFFFFu;

/* 相机原厂锐度基线（-5..+5；127 = 尚未取得）。只在第一次 get 成功后锁定：
 * 相机自己会保留上一次 submit 的锐度，之后再从相机读到的就不是「原厂」。
 * 取到的基线同时写进槽 0 的 sharpness，由 zvc.cfg 持久化，使跨会话「关闭」
 * 仍能恢复原厂值。 */
__attribute__((section(".lv_data"), used))
static i32 g_native_sharpness = SHARPNESS_NATIVE;

/* 只改名称 resid：叶子行 = row[+0x0C]；分类行显示的是「该组当前选中子项」的名字
 * （2026-11-29 实测：g16 显示 child[7]，g13-15 显示 child[0]），故把 6 组全部
 * 13 个子项都改成「自定义」，选中项怎么变都稳定。
 * 快照：行名存 orig_rows[i][0]，子项名存 g_child_orig。
 * 绝不动 +0x04 以外的结构字段与图标：A7C 上 pre-open 改写会在视图构造期重启。 */
static void patch_names(void)
{
    if (g_lv.rows_patched)
        return;
    volatile u32 *rows = (volatile u32 *)(*(volatile u32 *)(u32)MENU_TABLE);
    if (!rows)
        return;
    for (u32 i = 0; i < NUM_SLOTS; i++) {
        volatile u32 *row = rows + i * ROW_WORDS;
        g_lv.orig_rows[i][0] = row[3];
        row[3] = (i == 0u) ? NAME_OFF : NAME_CUSTOM;
        g_lv.orig_rows[i][1] = 0u;
        if (i < GROUP_FIRST)
            continue;
        u32 child = row[0];
        u32 cnt = row[1] & 0xFFu;
        if (!child || cnt == 0u || cnt > MAX_CHILD)
            continue;
        u32 gi = i - GROUP_FIRST;
        g_child_n[gi] = (unsigned char)cnt;
        volatile u32 *c = (volatile u32 *)child;
        for (u32 k = 0; k < cnt; k++) {
            volatile u32 *rec = c + k * ROW_WORDS;
            g_child_orig[gi][k] = rec[3];
            rec[3] = NAME_CUSTOM;
        }
    }
    g_lv.rows_patched = 1u;
}

static void restore_names(void)
{
    if (!g_lv.rows_patched)
        return;
    if (ensure_rw() != 0)
        return;
    volatile u32 *rows = (volatile u32 *)(*(volatile u32 *)(u32)MENU_TABLE);
    if (rows) {
        for (u32 i = 0; i < NUM_SLOTS; i++) {
            volatile u32 *row = rows + i * ROW_WORDS;
            row[3] = g_lv.orig_rows[i][0];
            if (i < GROUP_FIRST)
                continue;
            u32 child = row[0];
            u32 gi = i - GROUP_FIRST;
            if (!child || g_child_n[gi] == 0u)
                continue;
            volatile u32 *c = (volatile u32 *)child;
            for (u32 k = 0; k < g_child_n[gi]; k++)
                (c + k * ROW_WORDS)[3] = g_child_orig[gi][k];
        }
    }
    g_lv.rows_patched = 0u;
}

/* ================= 阶段 4：6 控件渲染 =================
 * 地址/布局与 v1 上机验收版一致（01 §十），sel=0（关闭槽）时 6 格隐藏。
 * active=1 时整函数接管 render 站点 0x86CAD8，原生底行 3 格不再绘制。
 */
#define LIBOBJ         0x063DA000u
#define FN_GETW        (VU2 + 0x181DDCu)          /* ARM PLT：getWidget(view,hash) */
#define FN_CAST_BTN    (VU2 + 0x812A28u | 1u)     /* Thumb：PAS_BtnCombo 转型 */
#define FN_SET_VAL     (VU2 + 0x812CA0u | 1u)     /* Thumb：-5..5 设值 */
#define FN_SET_MODE    (VU2 + 0x189110u)          /* ARM PLT：箭头态（2=显示，3=端点隐藏） */
#define FN_SET_DISP    (VU2 + 0x81280Cu | 1u)     /* Thumb：值显示使能 */
#define FN_SET_HI      (VU2 + 0x8129A4u | 1u)     /* Thumb：焦点/高亮 setter */
#define FN_VAR_CTOR    (VU2 + 0x183CA4u)
#define FN_VAR_ADD     (VU2 + 0x189030u)
#define FN_VAR_SETV    (VU2 + 0x182D90u)
#define FN_VAR_DTOR    (VU2 + 0x1817D8u)
#define FN_SET_SHOW    (LIBOBJ + 0x1621BDu)       /* setDispState */
#define FN_SET_POS     (LIBOBJ + 0x613751u)
#define FN_SET_SCALE   (LIBOBJ + 0x6137A5u)
#define FN_SET_ALPHA   (LIBOBJ + 0x61376Du)
#define WID_ADJ_LBL    0xF317DD02u                /* 底部行名 label */
#define FN_CAST_LBL    (VU2 + 0x188A3Cu)
#define FN_SET_TEXT    (LIBOBJ + 0x11556Fu)       /* GEN_Label::setTextDirect */

#define WID_CONTRAST   0x6C1AE279u
#define WID_SATURATION 0xBF331BAAu
#define WID_SHARPNESS  0xC25939DAu
#define WID_HIGHLIGHT  0xA52216B1u
#define WID_SHADOW     0xCE1DDAAFu
#define WID_FADE       0x278A4743u
#define WID_BOX_ICON   0x33540D88u                /* 风格盒图标：隐藏 */
#define WID_BG_FRAME1  0x3E08B7C1u                /* 底部边框：隐藏 */
#define WID_BG_FRAME2  0x654CB9E6u

#define ROW_CONTRAST   1u
#define ROW_HIGHLIGHT  2u
#define ROW_SHADOW     3u
#define ROW_FADE       4u
#define ROW_SATURATION 5u
#define ROW_SHARPNESS  6u
#define ROW_STRENGTH   7u                          /* 第 7 焦点位：只用行名 label 显示 */
#define ROW_COUNT      6u
#define WID_VALUE_TEXT 0x878u                      /* 值文本子控件 */
#define WID_ARROW_R    0xC10u                      /* 右箭头对象基址（见 0x812B8C） */
#define WID_ARROW_L    0xE30u                      /* 左箭头对象基址 */

/* 布局照 v1：0.84 缩放，6 格一横排；值 label 拉到 (43,16)/(20,16)。 */
static const u32 k_row_scale[2] = { 0x3F570A3Du, 0x3F570A3Du };
static const u32 k_row_x[6] = {
    0x42D3C28Fu, 0x43423333u, 0x4383999Au,
    0x43A6199Au, 0x43BEF0A4u, 0x43E170A4u
};
static const u32 k_val_x_slider = 0x422C0000u; /* 43.0f */
static const u32 k_val_x_box    = 0x41A00000u; /* 20.0f */
static const u32 k_val_y        = 0x41800000u; /* 16.0f */
static const u32 k_row_y        = 0x43AE0000u; /* 348.0f：原厂底行 */

static u32 widget_getw(u32 view, u32 hash)
{
    return ((u32 (*)(u32, u32))FN_GETW)(view, hash);
}

static u32 widget_cast_btn(u32 w)
{
    return w ? ((u32 (*)(u32))FN_CAST_BTN)(w) : 0u;
}

static u32 widget_cast_lbl(u32 w)
{
    return w ? ((u32 (*)(u32))FN_CAST_LBL)(w) : 0u;
}

static void widget_show(u32 w, i32 on)
{
    ((void (*)(u32, i32))FN_SET_SHOW)(w, on);
}

static void widget_pos(u32 w, const u32 *xy)
{
    ((void (*)(u32, const u32 *))FN_SET_POS)(w, xy);
}

static void widget_scale(u32 w, const u32 *xy)
{
    ((void (*)(u32, const u32 *))FN_SET_SCALE)(w, xy);
}

static void widget_alpha(u32 w, u32 a)
{
    ((void (*)(u32, u32))FN_SET_ALPHA)(w, a);
}

static void widget_set_val(u32 w, i32 v)
{
    ((void (*)(u32, i32))FN_SET_VAL)(w, v);
}

static void widget_set_disp(u32 w, i32 on)
{
    ((void (*)(u32, i32))FN_SET_DISP)(w, on);
}

static void widget_set_hi(u32 w, i32 on)
{
    ((void (*)(u32, i32))FN_SET_HI)(w, on);
}

/* 箭头显隐：原生 set_val 只在 raw=0/10（值 ±5）收箭头，我们的真实值域是 ±9，
 * 所以 set_val 之后按真实端点重设箭头态（2=显示，3=端点隐藏）。 */
static void widget_arrows(u32 w, i32 at_min, i32 at_max)
{
    ((void (*)(u32, i32))FN_SET_MODE)(w + WID_ARROW_R, at_max ? 3 : 2);
    ((void (*)(u32, i32))FN_SET_MODE)(w + WID_ARROW_L, at_min ? 3 : 2);
}

/* 直写内嵌 GEN_Label（参数是 lbl + 0x1D8）。 */
static void label_set_text(u32 lb, const char *s)
{
    ((void (*)(u32, const char *))FN_SET_TEXT)(lb, s);
}

/* ±6..±9：原生 set_val 只收 ±5，这里沿用 v1 的变体替换把数字改成真实值。 */
static void widget_set_wide(u32 w, i32 v)
{
    static const char k_key[] = "v1";
    u32 arr[4];
    u32 lbl = w + WID_VALUE_TEXT;
    ((u32 (*)(u32))FN_VAR_CTOR)((u32)arr);
    ((void (*)(u32, const char *, i32))FN_VAR_ADD)((u32)arr, k_key,
                                                   v < 0 ? -v : v);
    ((void (*)(u32, u32))FN_VAR_SETV)(lbl, (u32)arr);
    ((void (*)(u32))FN_VAR_DTOR)((u32)arr);
}

static i32 clamp_val(i32 v, i32 lo, i32 hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/* 槽值 → 有效锐度（面板显示与下发的同一口径）。
 * 127 = 跟随原厂：优先运行期基线，其次 cfg 里槽 0 存过的基线，最后 0（A7C
 * 原厂默认值）。 */
static i32 effective_sharpness(u32 sel)
{
    i32 v = (sel < NUM_SLOTS) ? g_lv.sharpness[sel] : SHARPNESS_NATIVE;
    if (v == SHARPNESS_NATIVE) {
        if (g_native_sharpness != SHARPNESS_NATIVE)
            v = g_native_sharpness;
        else if (g_lv.sharpness[0] != (int8_t)SHARPNESS_NATIVE)
            v = g_lv.sharpness[0];
        else
            v = 0;
    }
    return clamp_val(v, SHARPNESS_MIN, SHARPNESS_MAX);
}

/* 把 want 写到相机原生锐度（want == SHARPNESS_NATIVE 表示「恢复原厂基线」）。
 * 返回 0 = 成功或按原厂语义跳过；负值 = 失败（调用方不改面板值）。
 * 只在 box<=0 时下发：box>0 的页面上第 5 槽是「褪色」，写它会把褪色改坏。 */
static int push_sharpness(u32 view, i32 want)
{
    u32 wrapper = *(volatile u32 *)(view + VIEW_WRAPPER);
    i32 style = 0, box = 0, c = 0, s = 0, stock = SHARPNESS_NATIVE;
    if (!wrapper)
        return -19;
    int rc = ((int (*)(u32, u32, i32 *, i32 *, i32 *, i32 *, i32 *, i32, i32))
              FN_STYLE_GET)(wrapper, view, &style, &box, &c, &s, &stock, 0, 0);
    if (rc != 0)
        return (rc < 0) ? rc : -22;
    if (box > 0)
        return 0;
    /* 原厂基线只在第一次 get 时锁定，并写进槽 0 交给 cfg 持久化。 */
    if (g_native_sharpness == SHARPNESS_NATIVE) {
        if (g_lv.sharpness[0] != (int8_t)SHARPNESS_NATIVE)
            g_native_sharpness = g_lv.sharpness[0];
        else if (stock != SHARPNESS_NATIVE)
            g_native_sharpness = clamp_val(stock, SHARPNESS_MIN, SHARPNESS_MAX);
        else
            g_native_sharpness = 0;
        g_lv.sharpness[0] = (int8_t)g_native_sharpness;
    }
    if (want == SHARPNESS_NATIVE)
        want = g_native_sharpness;
    want = clamp_val(want, SHARPNESS_MIN, SHARPNESS_MAX);
    rc = ((int (*)(u32, u32, i32, i32, i32, i32, i32))FN_STYLE_SUBMIT)(
        wrapper, view, style, box, c, s, want);
    return (rc == 0) ? 0 : ((rc < 0) ? rc : -22);
}

/* 原生值域：褪色 0..9，其余 -9..9；锐度走相机原生 -5..+5，127 解析成基线。 */
static i32 row_value(u32 sel, u32 row)
{
    const ZvcLookAdjust *a = &g_lv.adjust[sel];
    switch (row) {
    case ROW_CONTRAST:   return a->contrast;
    case ROW_HIGHLIGHT:  return a->highlights;
    case ROW_SHADOW:     return a->shadows;
    case ROW_FADE:       return (int8_t)a->fade;
    case ROW_SATURATION: return a->saturation;
    default:             return effective_sharpness(sel);
    }
}

/* 强度：1..10 显示为 10%..100%（V2-43）。 */
static void label_set_strength(u32 lbl, u32 v)
{
    static const char k_pre[] = "\xE5\xBC\xBA\xE5\xBA\xA6 "; /* 强度 */
    char buf[24];
    char num[8];
    u32 n = 0;
    for (u32 i = 0; k_pre[i]; i++)
        buf[n++] = k_pre[i];
    if (v == 0u)
        v = 10u;
    if (v > 10u)
        v = 10u;
    u32 pct = v * 10u;
    u32 m = 0;
    while (pct) {
        num[m++] = (char)('0' + (pct % 10u));
        pct /= 10u;
    }
    while (m)
        buf[n++] = num[--m];
    buf[n++] = '%';
    buf[n] = 0;
    label_set_text(lbl + 0x1D8u, buf);
}

static void label_set_row_name(u32 lbl, u32 row)
{
    switch (row) {
    case ROW_CONTRAST:   label_set_text(lbl + 0x1D8u,
            "\xE5\xAF\xB9\xE6\xAF\x94\xE5\xBA\xA6"); break;   /* 对比度 */
    case ROW_HIGHLIGHT:  label_set_text(lbl + 0x1D8u,
            "\xE9\xAB\x98\xE5\x85\x89"); break;               /* 高光 */
    case ROW_SHADOW:     label_set_text(lbl + 0x1D8u,
            "\xE9\x98\xB4\xE5\xBD\xB1"); break;               /* 阴影 */
    case ROW_FADE:       label_set_text(lbl + 0x1D8u,
            "\xE9\x80\x80\xE8\x89\xB2"); break;               /* 褪色 */
    case ROW_SATURATION: label_set_text(lbl + 0x1D8u,
            "\xE9\xA5\xB1\xE5\x92\x8C\xE5\xBA\xA6"); break;   /* 饱和度 */
    default:             label_set_text(lbl + 0x1D8u,
            "\xE9\x94\x90\xE5\xBA\xA6"); break;               /* 锐度 */
    }
}

/* ================= 阶段 5：交互与提交 =================
 * FD_APPLY 走 write(0x7E5D, packed, sel)：成功 0，越界/非法 -EINVAL，
 * 写锁忙 -EBUSY。V2-55：-EBUSY 让出 CPU 后重试 3 次（蓝本同款）。
 */
static void ensure_defaults(void)
{
    static u32 done;
    if (done)
        return;
    done = 1u;
    for (u32 i = 0; i < NUM_SLOTS; i++) {
        if (g_lv.adjust[i].strength10 == 0u)
            g_lv.adjust[i].strength10 = 10u;
        if (g_lv.saved_adjust[i].strength10 == 0u)
            g_lv.saved_adjust[i].strength10 = 10u;
    }
}

static void copy_adjust(ZvcLookAdjust *d, const ZvcLookAdjust *s)
{
    d->contrast = s->contrast;
    d->saturation = s->saturation;
    d->highlights = s->highlights;
    d->shadows = s->shadows;
    d->fade = s->fade;
    d->strength10 = s->strength10;
}

/* 槽 0 = 关闭：必须真的下发 FD_APPLY(sel=0)，模块才能 publish(0, mask)
 * 让四个钩子回落原厂；只改面板状态的话取景器会一直停在上一个槽的效果
 * （2026-11-30 实测「选风格 1 后无法关闭」）。identity 调参保证
 * zvc_adjust_valid 通过（strength10 必须 1..10）。 */
static int apply_slot(u32 sel, const ZvcLookAdjust *a)
{
    if (sel >= NUM_SLOTS)
        return 0;
    ZvcLookAdjust t;
    if (sel == 0u) {
        t = (ZvcLookAdjust){ 0, 0, 0, 0, 0u, 10u };
    } else {
        t = *a;
        if ((int8_t)t.fade < 0)
            t.fade = 0u;
        if (t.strength10 == 0u)
            t.strength10 = 10u;
    }
    u32 packed = zvc_pack_adjust(t);
    int rc = -16;
    for (u32 i = 0; i < 3u; i++) {
        rc = (int)lv_sc3(4u, ZVC_FD_APPLY, packed, sel);
        if (rc != -16)
            return rc;
        lv_sc3(158u, 0u, 0u, 0u); /* sched_yield */
    }
    return rc;
}

/* ================= 热加载：/setting/zvc/a7c_looks.bin → 模块 =================
 * 菜单第三行确认时调用（boot 把本符号地址写进菜单 ctx）。流程与
 * tools/load_looks.c 一致：整包 CRC → 逐条 CRC → STAGE/LOAD/COMMIT。
 * 大对象全部放栈：blob 只映射 .lv_data，静态 .bss 跨次注入不清零。 */
#define LV_RELOAD_PATH "/setting/zvc/a7c_looks.bin"
#define LV_NOTRI_PATH  "/setting/zvc/a7c.notri"

static __attribute__((noinline)) u32 lv_crc32(u32 c, const void *p, u32 n)
{
    const u8 *b = (const u8 *)p;
    for (u32 i = 0; i < n; i++) {
        c ^= b[i];
        for (u32 k = 0; k < 8u; k++)
            c = (c >> 1) ^ ((c & 1u) ? 0xEDB88320u : 0u);
    }
    return c;
}

static u32 lv_rd32(const u8 *p)
{
    return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

/* 0 = 读满；-2 = 提前 EOF（包被截断）；-6 = IO 错。 */
static __attribute__((noinline)) int lv_read_exact(long fd, void *buf, u32 n)
{
    u32 done = 0;
    while (done < n) {
        long r = lv_sc3(3u, (u32)fd, (u32)buf + done, n - done);
        if (r == -4) /* -EINTR */
            continue;
        if (r < 0)
            return -6;
        if (r == 0)
            return -2;
        done += (u32)r;
    }
    return 0;
}

/* 条目 name[64] → 槽名槽（31 B 上限，不切断 UTF-8 序列）。 */
static void lv_copy_name(char *dst, const u8 *src)
{
    u32 n = 0;
    while (n < 64u && src[n])
        n++;
    if (n > LV_NAME_SZ - 1u) {
        n = LV_NAME_SZ - 1u;
        while (n > 0u && (src[n] & 0xC0u) == 0x80u)
            n--;
    }
    for (u32 i = 0; i < n; i++)
        dst[i] = (char)src[i];
    dst[n] = 0;
}

/* 返回码见 docs/archive/60-M8M10-热加载与刷新/26-LUT热加载-菜单刷新与结果弹层-方案与验收.md
 * §6.4：0 成功 / 1 已是最新 / -1..-6 失败。 */
u32 lv_reload_bundle(void)
{
    u8 hdr[96];
    u8 mid[16];
    u8 gap[2];
    u8 tail[4];
    char names[ZVC_VISIBLE_LOOKS][LV_NAME_SZ];
    u32 ids[ZVC_VISIBLE_LOOKS];
    ZvcLookSlotPacket24 pkt;
    long fd;
    u32 ver, cnt, esz, is_v2, bcrc, dcrc, digest;
    int rc;

    if (ensure_rw() < 0)
        return (u32)-5;
    fd = lv_sc3(5u, (u32)LV_RELOAD_PATH, 0u, 0u);
    if (fd < 0)
        return (u32)-1;

    rc = lv_read_exact(fd, hdr, 20u);
    if (rc)
        goto out;
    for (u32 i = 0; i < 8u; i++)
        if (hdr[i] != (u8)"ZVLOOK01"[i]) {
            rc = -2;
            goto out;
        }
    ver = lv_rd32(hdr + 8);
    cnt = lv_rd32(hdr + 12);
    esz = lv_rd32(hdr + 16);
    is_v2 = (ver == 2u && esz == 2204u) ? 1u : 0u;
    if (!((ver == 1u && esz == 2156u) || is_v2) ||
        cnt < 1u || cnt > ZVC_VISIBLE_LOOKS) {
        rc = -2;
        goto out;
    }
    bcrc = lv_crc32(0xFFFFFFFFu, hdr, 20u);
    /* Catalog identity: header fields + each entry's stored CRC word. The
     * trailing CRC32 alone is a constant (CRC residue), so it cannot tell two
     * repacked look sets apart. Extra cost: 12 + 4*cnt bytes of CRC. */
    dcrc = lv_crc32(0xFFFFFFFFu, hdr + 8u, 12u);
    if (lv_sc3(4u, ZVC_FD_CATALOG, 0u, cnt) != 0) {
        rc = -5;
        goto out; /* STAGE 未建立，无需 ABORT */
    }

    for (u32 i = 0; i < cnt; i++) {
        u32 ecrc = 0xFFFFFFFFu;

        rc = lv_read_exact(fd, hdr, 96u); /* id32 + name64 */
        if (rc)
            goto abort;
        ecrc = lv_crc32(ecrc, hdr, 96u);
        bcrc = lv_crc32(bcrc, hdr, 96u);
        lv_copy_name(names[i], hdr + 32);
        ids[i] = lv_crc32(0xFFFFFFFFu, hdr, 32u) ^ 0xFFFFFFFFu;

        rc = lv_read_exact(fd, mid, 16u); /* rev + flags + pad8 */
        if (rc)
            goto abort;
        ecrc = lv_crc32(ecrc, mid, 16u);
        bcrc = lv_crc32(bcrc, mid, 16u);
        pkt.fixed.slot_idx = i;
        pkt.fixed.grid_enabled = lv_rd32(mid + 4) & 1u;
        pkt.fixed.pad0 = 0u;

        rc = lv_read_exact(fd, pkt.fixed.matrix, 18u);
        if (rc)
            goto abort;
        ecrc = lv_crc32(ecrc, pkt.fixed.matrix, 18u);
        bcrc = lv_crc32(bcrc, pkt.fixed.matrix, 18u);

        rc = lv_read_exact(fd, gap, 2u); /* 条目里 matrix/coef 之间 2 B 对齐空 */
        if (rc)
            goto abort;
        ecrc = lv_crc32(ecrc, gap, 2u);
        bcrc = lv_crc32(bcrc, gap, 2u);

        rc = lv_read_exact(fd, pkt.fixed.coef, 16u);
        if (rc)
            goto abort;
        ecrc = lv_crc32(ecrc, pkt.fixed.coef, 16u);
        bcrc = lv_crc32(bcrc, pkt.fixed.coef, 16u);

        rc = lv_read_exact(fd, pkt.fixed.gamma96, 384u);
        if (rc)
            goto abort;
        ecrc = lv_crc32(ecrc, pkt.fixed.gamma96, 384u);
        bcrc = lv_crc32(bcrc, pkt.fixed.gamma96, 384u);

        rc = lv_read_exact(fd, pkt.fixed.grid1620, 1620u);
        if (rc)
            goto abort;
        ecrc = lv_crc32(ecrc, pkt.fixed.grid1620, 1620u);
        bcrc = lv_crc32(bcrc, pkt.fixed.grid1620, 1620u);

        if (is_v2) {
            rc = lv_read_exact(fd, pkt.coef24, 48u);
            if (rc)
                goto abort;
            ecrc = lv_crc32(ecrc, pkt.coef24, 48u);
            bcrc = lv_crc32(bcrc, pkt.coef24, 48u);
        } else {
            for (u32 j = 0; j < 24u; j++)
                pkt.coef24[j] = 0;
        }

        rc = lv_read_exact(fd, tail, 4u);
        if (rc)
            goto abort;
        if ((ecrc ^ 0xFFFFFFFFu) != lv_rd32(tail)) {
            rc = -4;
            goto abort;
        }
        bcrc = lv_crc32(bcrc, tail, 4u);
        dcrc = lv_crc32(dcrc, tail, 4u);

        if (lv_sc3(4u, ZVC_FD_LOAD, (u32)&pkt,
                   is_v2 ? (u32)sizeof(ZvcLookSlotPacket24)
                         : (u32)sizeof(ZvcLookSlotPacket)) != 0) {
            rc = -5;
            goto abort;
        }
    }

    rc = lv_read_exact(fd, tail, 4u);
    if (rc)
        goto abort;
    if ((bcrc ^ 0xFFFFFFFFu) != lv_rd32(tail)) {
        rc = -3;
        goto abort;
    }
    digest = dcrc ^ 0xFFFFFFFFu;
    { /* 文件必须恰好在 tot 处结束 */
        long r;
        do {
            r = lv_sc3(3u, (u32)fd, (u32)gap, 1u);
        } while (r == -4);
        if (r != 0) {
            rc = -2;
            goto abort;
        }
    }

    if ((int)lv_sc3(4u, ZVC_FD_CATALOG, digest, ZVC_CATALOG_MATCH) == 0) {
        lv_sc3(4u, ZVC_FD_CATALOG, 0u, ZVC_CATALOG_ABORT);
        rc = 1; /* 内容一致：不重复提交，但仍同步 mask/apply/UI */
    } else if (lv_sc3(4u, ZVC_FD_CATALOG, digest, ZVC_CATALOG_COMMIT) != 0) {
        rc = -5;
        goto abort;
    } else {
        rc = 0;
    }

    u32 mask = 0x0Fu;
    if (is_v2) {
        long nf = lv_sc3(5u, (u32)LV_NOTRI_PATH, 0u, 0u);
        if (nf < 0) {
            mask |= ZVC_MASK_TRIGROUP;
        } else {
            lv_sc3(6u, (u32)nf, 0u, 0u);
        }
    }
    lv_sc3(4u, ZVC_FD_MASK, 0u, mask);

    if (g_lv.saved_sel > cnt)
        g_lv.saved_sel = cnt;
    g_lv.preview_sel = g_lv.saved_sel;
    if (apply_slot(g_lv.saved_sel, &g_lv.adjust[g_lv.saved_sel]) < 0)
        rc = -5;

    g_lv.num_slots = cnt + 1u;
    for (u32 i = 0; i < cnt; i++) {
        for (u32 j = 0; j < LV_NAME_SZ; j++)
            g_lv.names[i + 1u][j] = names[i][j];
        g_lv.look_id[i + 1u] = ids[i];
    }
    g_lv.look_id[0] = 0u;
    for (u32 i = cnt + 1u; i < NUM_SLOTS; i++) {
        g_lv.names[i][0] = 0;
        g_lv.look_id[i] = 0u;
    }
    if (g_lv.focus_row >= g_lv.num_slots)
        g_lv.focus_row = 0u;
    lv_sc3(6u, (u32)fd, 0u, 0u);
    return (u32)rc;

abort:
    lv_sc3(4u, ZVC_FD_CATALOG, 0u, ZVC_CATALOG_ABORT);
out:
    lv_sc3(6u, (u32)fd, 0u, 0u);
    return (u32)rc;
}

/* E01/E02 持久化若在 UI 线程内做 /setting（vfat,sync）文件 I/O 会死机
 * （2026-11-30 实测：进入面板即卡死）。默认开启；对照实验可 -DLV_CFG_IO=0
 * 构建「仅剔除 I/O、其余同构」的 blob 以隔离根因。 */
#ifndef LV_CFG_IO
#define LV_CFG_IO 1
#endif

/* ================= E01/E02：/setting/zvc/zvc.cfg 持久化 =================
 * 写：commit_preview 成功后原子替换（临时文件 + fsync + rename + fsync(dir)）；
 * 读：每次 armed 进入面板（action 0）按 look_id 逐槽恢复（id 缺失时按槽位
 * 回退，见 zvc_cfg.h）。两处都用栈缓冲：
 * blob 只映射 .lv_data，未初始化静态对象（.bss）跨次注入不清零，不可依赖。 */
#define CFG_PATH     "/setting/zvc/zvc.cfg"
#define CFG_TMP_PATH "/setting/zvc/zvc.cfg.new"
#define CFG_DIR      "/setting/zvc"

static int cfg_read_all(const char *path, void *buf, u32 max)
{
    long fd = lv_sc3(5u, (u32)path, 0u, 0u);
    u32 done = 0;
    if (fd < 0)
        return (int)fd;
    for (;;) {
        long n;
        if (done >= max)
            break;
        n = lv_sc3(3u, (u32)fd, (u32)buf + done, max - done);
        if (n == -4) /* -EINTR */
            continue;
        if (n <= 0)
            break;
        done += (u32)n;
    }
    lv_sc3(6u, (u32)fd, 0u, 0u);
    return (int)done;
}

/* 读回 cfg 并恢复到槽表；缺文件/坏包/CRC 不符一律静默回默认。 */
static void cfg_load_apply(void)
{
    ZvcConfigState cfg;
    u32 sel = 0u;
    u32 n = g_lv.num_slots;
    if (cfg_read_all(CFG_PATH, &cfg, (u32)sizeof(cfg)) != (int)sizeof(cfg))
        return;
    if (!zvc_cfg_valid(&cfg))
        return;
    if (n > NUM_SLOTS)
        n = NUM_SLOTS;
    if (n == 0u)
        n = 1u;
    zvc_cfg_apply(&cfg, g_lv.look_id, n, g_lv.adjust, g_lv.sharpness, &sel);
    for (u32 i = 0; i < NUM_SLOTS; i++) {
        copy_adjust(&g_lv.saved_adjust[i], &g_lv.adjust[i]);
        g_lv.saved_sharpness[i] = g_lv.sharpness[i];
    }
    g_lv.saved_sel = sel;
    g_lv.preview_sel = sel;
    g_lv.confirmed = 0u;
}

static int cfg_write_temp(const char *path, const void *buf, u32 size)
{
    long fd = lv_sc3(5u, (u32)path, 0x241u /* O_WRONLY|O_CREAT|O_TRUNC */, 0600u);
    u32 done = 0;
    int failed;
    if (fd < 0)
        return (int)fd;
    for (;;) {
        long n;
        if (done >= size)
            break;
        n = lv_sc3(4u, (u32)fd, (u32)buf + done, size - done);
        if (n == -4)
            continue;
        if (n <= 0)
            break;
        done += (u32)n;
    }
    failed = (done != size) || lv_sc3(118u, (u32)fd, 0u, 0u) != 0;
    failed |= lv_sc3(6u, (u32)fd, 0u, 0u) != 0;
    return failed ? -5 : 0;
}

/* 原子替换：失败时删掉半成品临时文件，原 cfg 保持不变。 */
static int cfg_save_atomic(u32 sel)
{
    ZvcConfigState cfg;
    u32 n = g_lv.num_slots;
    long dir;
    int rc = -5;
    if (n > NUM_SLOTS)
        n = NUM_SLOTS;
    if (n == 0u)
        n = 1u;
    zvc_cfg_encode(&cfg, g_lv.look_id, g_lv.adjust, g_lv.sharpness, n, sel);
    dir = lv_sc3(5u, (u32)CFG_DIR, 0u, 0u);
    if (dir < 0)
        return (int)dir;
    /* 目录 fsync 只做尽力而为：vfat 上可能返回 EINVAL，不能因此判写失败；
     * 真正的原子性来自「文件 fsync + rename」。 */
    lv_sc3(118u, (u32)dir, 0u, 0u);
    if (cfg_write_temp(CFG_TMP_PATH, &cfg, (u32)sizeof(cfg)) == 0 &&
        lv_sc3(38u, (u32)CFG_TMP_PATH, (u32)CFG_PATH, 0u) == 0)
        rc = 0;
    lv_sc3(118u, (u32)dir, 0u, 0u);
    lv_sc3(6u, (u32)dir, 0u, 0u);
    if (rc != 0)
        lv_sc3(10u, (u32)CFG_TMP_PATH, 0u, 0u); /* unlink 半成品 */
    return rc;
}

/* V2-52：提交下发当前预览槽；失败返回负值（面板保持并回显）。 */
static int commit_preview(u32 view)
{
    u32 sel = g_lv.preview_sel;
    int apply_rc = 0;
    if (sel < NUM_SLOTS)
        apply_rc = apply_slot(sel, &g_lv.adjust[sel]);
    /* 锐度：槽 0（关闭）下发 127 ⇒ 恢复原厂基线；其余槽下发各自的值。
     * 放在落盘之前——首次下发会把取到的原厂基线写进槽 0，需要一起持久化。 */
    if (sel < NUM_SLOTS) {
        int rc = push_sharpness(view, g_lv.sharpness[sel]);
        if (rc < 0 && apply_rc >= 0)
            apply_rc = rc;
    }
    /* V2-53：下发失败不阻止持久化。无 kmod 时 fd 0x7E5D 恒 EBADF，
     * 但用户设定仍应落盘、退出时按新值回滚；下发错误只记 last_error
     * 供诊断，不让 UI 误报「保存失败」。
     * E01：先落盘（从新的 adjust 编码），成功后才承认 saved_*；
     * 写盘失败保留旧 saved_*，退出面板时 rollback 会回到旧值。 */
#if LV_CFG_IO
    if (sel < NUM_SLOTS) {
        int rc = cfg_save_atomic(sel);
        if (rc < 0) {
            g_lv.last_error = (u32)(-rc);
            return rc;
        }
    }
#endif
    for (u32 i = 0; i < NUM_SLOTS; i++) {
        copy_adjust(&g_lv.saved_adjust[i], &g_lv.adjust[i]);
        g_lv.saved_sharpness[i] = g_lv.sharpness[i];
    }
    if (sel < NUM_SLOTS)
        g_lv.saved_sel = sel;
    g_lv.last_error = (apply_rc < 0) ? (u32)(-apply_rc) : 0u;
    g_lv.confirmed = 1u;
    return 0;
}

/* C08：取消（非「确定」退出）回滚到上次已保存值；预览槽号也一并回到已保存槽，
 * 避免重进面板时高亮还停在刚被取消的那个槽（2026-11-30 用户实测反馈）。 */
static void rollback_preview(u32 view)
{
    for (u32 i = 0; i < NUM_SLOTS; i++) {
        copy_adjust(&g_lv.adjust[i], &g_lv.saved_adjust[i]);
        g_lv.sharpness[i] = g_lv.saved_sharpness[i];
    }
    if (g_lv.saved_sel < NUM_SLOTS)
        g_lv.preview_sel = g_lv.saved_sel;
    apply_slot(g_lv.saved_sel, &g_lv.saved_adjust[g_lv.saved_sel]);
    /* 锐度同步回已保存槽（已保存槽是「关闭」时即恢复原厂基线）。 */
    if (g_lv.saved_sel < NUM_SLOTS)
        push_sharpness(view, g_lv.saved_sharpness[g_lv.saved_sel]);
    g_lv.last_name_row = 0xFFFFFFFFu;
    g_title_idx = 0xFFFFFFFFu;
}

/* 把 preview 槽的 6 行值写进原生控件并重排到底部一横排。
 * sel=0（关闭）时只隐藏 6 格，屏上不残留控件。 */
static void render_adjustments(u32 view)
{
    static const u32 row_wid[ROW_COUNT + 1] = {
        0u, WID_CONTRAST, WID_HIGHLIGHT, WID_SHADOW, WID_FADE,
        WID_SATURATION, WID_SHARPNESS
    };
    u32 icon = widget_getw(view, WID_BOX_ICON);
    u32 frame1 = widget_getw(view, WID_BG_FRAME1);
    u32 frame2 = widget_getw(view, WID_BG_FRAME2);
    if (icon)
        widget_show(icon, 0);
    if (frame1)
        widget_show(frame1, 0);
    if (frame2)
        widget_show(frame2, 0);

    u32 sel = g_lv.preview_sel;
    if (sel >= NUM_SLOTS)
        sel = 0u;
    /* 行名只在焦点或槽位变化时重写（last_name_row 存「焦点|槽<<8」键）。 */
    u32 f = g_lv.focus_row;
    u32 key = f | (sel << 8);
    u32 rename = (g_lv.last_name_row != key) ? 1u : 0u;
    if (rename)
        g_lv.last_name_row = key;

    for (u32 row = 1; row <= ROW_COUNT; row++) {
        u32 w = widget_cast_btn(widget_getw(view, row_wid[row]));
        if (!w)
            continue;
        if (sel == 0u) {
            widget_show(w, 0);
            continue;
        }
        i32 lo = (row == ROW_FADE) ? 0
                                 : (row == ROW_SHARPNESS ? SHARPNESS_MIN : -9);
        i32 hi = (row == ROW_SHARPNESS) ? SHARPNESS_MAX : 9;
        i32 v = clamp_val(row_value(sel, row), lo, hi);
        u32 focus = (row == g_lv.focus_row) ? 1u : 0u;
        u32 is_box = (row == ROW_HIGHLIGHT || row == ROW_SHADOW || row == ROW_FADE);
        u32 xy[2] = { k_row_x[row - 1u], k_row_y };
        u32 vxy[2] = { is_box ? k_val_x_box : k_val_x_slider, k_val_y };
        widget_show(w, 1);
        widget_scale(w, k_row_scale);
        widget_alpha(w, focus ? 255u : 100u);
        widget_pos(w, xy);
        /* 顺序照原生：set_val → set_disp → set_hi，wide 值最后覆盖数字。 */
        widget_set_val(w, clamp_val(v, -5, 5));
        widget_set_disp(w, 1);
        widget_set_hi(w, (i32)focus);
        if (v > 5 || v < -5)
            widget_set_wide(w, v);
        widget_arrows(w, v <= lo, v >= hi);
        widget_pos(w + WID_VALUE_TEXT, vxy);
    }

    u32 lbl = widget_cast_lbl(widget_getw(view, WID_ADJ_LBL));
    if (lbl) {
        if (f == 0u) {
            /* 风格态：中央 label 是「控件名称槽」，不是槽名显示位。
             * 槽名交给左上角原厂标题（跟随 belt 高亮，见 sync_title_to_belt）。 */
            widget_show(lbl, 0);
        } else {
            widget_show(lbl, 1);
            widget_alpha(lbl, 255u);
            if (rename) {
                if (f == ROW_STRENGTH) {
                    u32 sv = (sel < NUM_SLOTS) ? g_lv.adjust[sel].strength10 : 10u;
                    label_set_strength(lbl, sv);
                } else if (f >= ROW_CONTRAST && f <= ROW_COUNT)
                    label_set_row_name(lbl, f);
            }
        }
    }
}

/* V2-50：控件态上下/转盘改当前行值；锐度走相机原生 get/submit（-5..+5）。 */
static void bump_value(u32 view, i32 delta)
{
    u32 f = g_lv.focus_row;
    u32 sel = g_lv.preview_sel;
    if (f == 0u || f > ROW_STRENGTH || sel >= NUM_SLOTS)
        return;
    if (f == ROW_STRENGTH) {
        ZvcLookAdjust *a = &g_lv.adjust[sel];
        a->strength10 = (uint8_t)clamp_val((i32)a->strength10 + delta, 1, 10);
        apply_slot(sel, a);
    } else if (f >= ROW_CONTRAST && f <= ROW_SATURATION) {
        i32 lo = (f == ROW_FADE) ? 0 : -9;
        i32 v = clamp_val(row_value(sel, f) + delta, lo, 9);
        switch (f) {
        case ROW_CONTRAST:   g_lv.adjust[sel].contrast = (int8_t)v; break;
        case ROW_HIGHLIGHT:  g_lv.adjust[sel].highlights = (int8_t)v; break;
        case ROW_SHADOW:     g_lv.adjust[sel].shadows = (int8_t)v; break;
        case ROW_FADE:       g_lv.adjust[sel].fade = (uint8_t)v; break;
        default:             g_lv.adjust[sel].saturation = (int8_t)v; break;
        }
        apply_slot(sel, &g_lv.adjust[sel]);
    } else if (f == ROW_SHARPNESS) {
        /* 下发失败不落值：保持面板显示与相机一致（与蓝本同款）。 */
        i32 v = clamp_val(effective_sharpness(sel) + delta, SHARPNESS_MIN,
                          SHARPNESS_MAX);
        int rc = push_sharpness(view, v);
        if (rc < 0) {
            g_lv.last_error = (u32)(-rc);
            render_adjustments(view);
            return;
        }
        g_lv.sharpness[sel] = (int8_t)v;
    } else {
        return;
    }
    g_lv.last_name_row = 0xFFFFFFFFu;
    render_adjustments(view);
}

/* 返回 1 = 已消费（跳过原厂 Action），0 = 交回原厂。
 * 2026-11-29 教训：在钩子里自行调用原生 action 0 体（0x86E104）再消费，
 * 首次成功、第二次整机 UI 死锁（209 线程全等待、im.elf 不自动重启）。
 * 因此 action 0 一律只改名称字段、执行权交回原厂。
 *
 * A7C 动作号（v1 实测）：5/6 = 左右，20/21 = 上下/转盘 ±1，16 = belt 选中，
 * 1 = 确定，15/17 = 光标伴随动作（必须交回原厂）。 */
/* 风格态：让原厂左上标题（「创意风格 + 当前项名」）跟随高亮。
 * 静态实证（2026-11-30）：
 *   - 滚轮滚动 → scrollingRequest(0x5571c8) → 0x851492 写 list+0x1088（= belt+0x1498），
 *     并驱动 list 内嵌 grid。
 *   - 上下导航（action 20/21 体 0x86C588/0x86C608）→ 0x180e18 改 md 选中项，
 *     随后 getMenuId 即新项。
 *   - getter 0x850d0e(list) = [list+0x1030]（= belt+0x1440）。
 * 因此高亮以「原厂 menu 光标 getMenuId」为准（滚动/导航都会更新 md），
 * belt+0x1498 作兜底。滚动不重跑 render（diag[0] 不涨），故在 action 入口、
 * 15/17 伴随事件、cursor 钩子里都尝试跟随；变化时才直写标题 label。 */
#define BELT_LIST_SCROLL 0x1498u /* = list(0x410) + 0x1088：滚动写入索引 */
#define BELT_LIST_SEL   0x1440u  /* = list(0x410) + 0x1030：兜底（常为 -1） */
/* 仅在「用户刚滚过 belt」后跟随标题：入口/重绘帧里 belt 字段可能还是旧值，
 * 无条件跟随会把入口对齐好的高亮又 setCursor 回 row0（2026-11-30 回归：
 * 选风格重进后默认显示「关闭」）。g_title_follow 由滚动动作置位、更新后清除。 */
__attribute__((section(".lv_data"), used))
static u32 g_title_follow;

/* 蓝本路线：直接写「当前项名」label 的文本，不再借 setCursor/0x86CD4C。
 * 静态实证（0x86CD4C）：标题项名有两个 label，按 [view+0x168] 二选一显示——
 *   0x01AB1A80 = label1（[view+0x168]!=0 时可见）
 *   0xB93B403B = label2（[view+0x168]==0 时可见）
 * 两者在原生里都被赋「同一串」当前项名，故直接给两者都写，无需判 +0x168。
 * 之前只写 label2，实测切到「关闭」时写成功却看不到变化，
 * 正是因为本次可见的是 label1。文本子控件 = label+0x1D8
 * （与底部行名 label 同一套 GN_Label::setTextDirect 约定）。 */
#define WID_NAME_LBL_A 0x01AB1A80u
#define WID_NAME_LBL_B 0xB93B403Bu

/* 槽名来源：重部署/导入时由安装器写入 g_lv.names[idx]（bundle 的 name 字段或
 * 未来 SD 导入的 LUT 名，UTF-8），运行期只读，不在代码里写死风格名。
 * 槽 0 恒为「关闭」，其余未命名时回退「自定义」。 */
static const char *slot_title_name(u32 idx)
{
    if (idx == 0u)
        return "\xE5\x85\xB3\xE9\x97\xAD";                 /* 关闭 */
    if (idx < NUM_SLOTS && g_lv.names[idx][0] != '\0')
        return (const char *)g_lv.names[idx];              /* 动态槽名 */
    return "\xE8\x87\xAA\xE5\xAE\x9A\xE4\xB9\x89";         /* 自定义 */
}

static void set_title_to(u32 view, u32 idx)
{
    if (idx >= g_lv.num_slots || idx == g_title_idx)
        return;
    const char *name = slot_title_name(idx);
    u32 wrote = 0u;
    u32 a = widget_cast_lbl(widget_getw(view, WID_NAME_LBL_A));
    if (a) {
        label_set_text(a + 0x1D8u, name);
        wrote = 1u;
    }
    u32 b = widget_cast_lbl(widget_getw(view, WID_NAME_LBL_B));
    if (b) {
        label_set_text(b + 0x1D8u, name);
        wrote = 1u;
    }
    if (!wrote)
        return; /* 两个 label 都没取到：保留待跟随标志，下次事件再试 */
    g_title_idx = idx;
    /* 重要（2026-11-30 实测）：这里必须置 vis_dirty。它同时是「确定」分支
     * 的判据，撤掉会让确定走空路径、失败提示又被风格态隐藏（表现为按键无反应）。 */
    g_lv.vis_dirty = 1u;
}

/* 当前高亮项。主判据用 belt 内嵌 grid 的可见高亮（single select pos，
 * belt+0x808+0x340）：滚轮 0x851492 正是驱动它，入口接管（lv_on_cursor）
 * 也把它写成 preview_sel，因此同时覆盖「滚动」与「重进」两种场景，且与用户
 * 看到的高亮一致。M8.7 实测：风格态滚动 belt 时 grid pos 与滚动索引都会更新，
 * 但 md 选中项（getMenuId）仍停在入口行，故 getMenuId 只能排最后兜底。 */
static u32 current_highlight(u32 view)
{
    u32 belt = *(volatile u32 *)(view + VIEW_BELT);
    u32 util = *(volatile u32 *)(view + VIEW_UTIL);
    if (belt) {
        u32 pos = *(volatile u32 *)(belt + BELT_GRIDLIST + 0x340u);
        u32 slot = slot_of_row(pos);
        if (slot != SLOT_NONE)
            return slot;
    }
    if (belt) {
        u32 scr = *(volatile u32 *)(belt + BELT_LIST_SCROLL);
        u32 slot = slot_of_row(scr);
        if (slot != SLOT_NONE)
            return slot;
    }
    if (util) {
        i32 mid = (i32)(int8_t)((u32 (*)(u32))FN_GET_MENU_ID)(util);
        u32 slot = slot_of_menu_id(mid);
        if (slot != SLOT_NONE)
            return slot;
    }
    return 0xFFFFFFFFu;
}

static void follow_belt_title(u32 view)
{
    if (g_lv.focus_row != 0u || g_title_follow == 0u || (g_align & 1u))
        return;
    if (g_lv.num_slots == 0u || g_lv.num_slots > NUM_SLOTS)
        return;
    u32 idx = current_highlight(view);
    if (idx == 0xFFFFFFFFu || idx == g_title_idx)
        return; /* 未变化：保留 g_title_follow，等下次事件再试 */
    set_title_to(view, idx);
    g_title_follow = 0u; /* 本次已跟随 */
}

int lv_on_action(u32 view, u32 action, u32 param)
{
    /* M8.6 入口门控：只有菜单 payload 在按下「LUT选择」时武装过才接管。
     * 原厂「创意风格」入口时 armed=0，五站点全透传，原生行表零改动。 */
    if (!g_lv.active || !lv_takeover())
        return 0;
    if (g_lv.num_slots == 0u || g_lv.num_slots > NUM_SLOTS)
        return 0;
    if (ensure_rw() != 0)
        return 0;
    ensure_defaults();
    /* 上一格滚动若已生效，在任一后续动作入口补一次跟随（覆盖「先滚动后到事件」
     * 的时序）；读的是 getMenuId，无副作用。 */
    if (action != 0u && g_lv.focus_row == 0u && g_title_follow != 0u)
        follow_belt_title(view);

    switch (action) {
    case 0u:
        if (!*(volatile u32 *)(view + VIEW_UTIL))
            return 0;
        /* 锐度默认 = 跟随原厂（127）；cfg 里槽 0 存的基线由 cfg_load_apply 读回。
         * blob 的 .lv_data 跨次注入不清零，必须先重置再套 cfg。 */
        for (u32 i = 0; i < NUM_SLOTS; i++) {
            g_lv.sharpness[i] = (int8_t)SHARPNESS_NATIVE;
            g_lv.saved_sharpness[i] = (int8_t)SHARPNESS_NATIVE;
        }
        patch_names();
#if LV_CFG_IO
        /* E02：冷启动后首次进入面板时恢复上次提交的 19 槽微调（按 look_id，
         * flash 裸 blob 无 id 时按槽位）。 */
        cfg_load_apply();
#endif
        /* 蓝本模型：进入即处于风格态（focus_row=0），上下滚动左侧 belt 选风格；
         * 按右才进入 6 控件次级调整。vis_dirty 复用为「belt 是否被用户滚动过」：
         * 入口原厂 belt 常停在 row0(关闭) 并补发一次 16(mid=0)，未滚动前忽略它，
         * 避免把 preview_sel 打回 0、6 格被隐藏。
         * §12.3：入口不再无条件把 preview_sel 覆盖成 saved_sel（--preview 只写
         * preview_sel，saved_sel 恒 0，覆盖会把面板一进来就打回「关闭」）；
         * 仅在「已确认且槽号合法」时恢复为上次提交槽。 */
        g_lv.focus_row = 0u;
        if (g_lv.confirmed && g_lv.saved_sel < g_lv.num_slots)
            g_lv.preview_sel = g_lv.saved_sel;
        g_lv.vis_dirty = 0u;
        /* 第八轮：打开入口接管窗口。原生随后会用相机原生风格值（恒为「关闭」）
         * 算出 row0 并 setCursor，这里在 cursor 站点把它改判成当前 preview_sel，
         * 同一时机把 belt 可见高亮同步过去（见 lv_on_cursor）。 */
        g_align = 1u;
        g_align_base = g_lv.diag[0];
        g_pushing = 0u;
        g_title_idx = 0xFFFFFFFFu;
        g_title_follow = 0u;
        g_lv.last_name_row = 0xFFFFFFFFu;
        return 0;

    case 5u: { /* 右：风格态 -> 第 1 格，逐格右移；强度之后再按右循环回风格态 */
        if (g_lv.preview_sel == 0u)
            return 1; /* 「关闭」槽没有可调项（蓝本同款） */
        u32 f = g_lv.focus_row;
        f = (f >= ROW_STRENGTH) ? 0u : f + 1u;
        g_lv.focus_row = f;
        /* 焦点移动后必须立即重绘，否则行名/高光要等下一次 20/21 才刷新。 */
        render_adjustments(view);
        return 1;
    }
    case 6u: { /* 左（蓝本 adj_page 模型）：逐格左移；风格态左键循环到末尾项（强度），
               * 不退出面板（2026-11-30 用户实测：这里应当是环回，不是退出） */
        u32 f = g_lv.focus_row;
        f = (f == 0u) ? ROW_STRENGTH : f - 1u;
        g_lv.focus_row = f;
        render_adjustments(view);
        return 1;
    }

    case 10u: /* 转盘：风格态滚 belt 的唯一动作（原厂该 action 体为空函数） */
        if (g_lv.focus_row == 0u) {
            g_title_follow = 1u; /* 标脏：滚动生效后的伴随事件里再读新索引 */
            g_align = 0u; /* 滚动不触发整页重绘，入口窗口必须在此撤防，
                           * 否则 follow 永远被窗口闸挡住（实测 align 恒 3） */
        }
        return 0; /* 滚动仍交回原厂 */

    case 20u: /* +1（上/转盘） */
    case 21u: /* -1（下/转盘） */
        if (g_lv.focus_row == 0u) {
            g_lv.vis_dirty = 1u; /* 用户开始滚 belt：后续 16 才是真实选槽 */
            g_title_follow = 1u;
            return 0;            /* 风格态上下滚 belt 交回原厂 */
        }
        bump_value(view, action == 20u ? 1 : -1);
        return 1;

    case 16u: { /* belt 选中：切槽并下发该槽 LUT */
        if (g_pushing) /* 推光标窗口内的重入 16（setItemSelect 触发）：吞掉 */
            return 1;
        u32 util = *(volatile u32 *)(view + VIEW_UTIL);
        u32 belt = *(volatile u32 *)(view + VIEW_BELT);
        if (!util || !belt)
            return 1;
        /* M8.7 实测：风格态滚动 belt 只更新可见高亮（grid pos / 滚动索引），
         * 原厂 md 选中项（getMenuId）仍停在入口行 0。故必须在 belt_sync 之前
         * 取一次可见高亮作为选槽首选，getMenuId 仅作兜底。 */
        u32 vis = current_highlight(view);
        ((void (*)(u32, u32, u32, u32))FN_BELT_SYNC)(util, belt, 1u, 0u);
        i32 mid = (i32)(int8_t)((u32 (*)(u32))FN_GET_MENU_ID)(util);
        /* 只有风格态（focus_row==0，上下/转盘会滚 belt）里的 16 才是用户选槽。
         * 控件态原厂也会发 16（belt 停在旧项），消费但不切槽。 */
        if (g_lv.focus_row != 0u)
            return 1;
        /* 入口/初开：belt 尚未被用户在风格态滚动过，原厂发来的 16(mid=0，关闭行)
         * 不是用户选择，忽略以保住当前 preview_sel。第八轮起 belt 的可见高亮与
         * md 选中项统一在 cursor 站点同步（lv_on_cursor），此处不再推——第五/六/
         * 七轮在本分支推 belt 无效，都是被随后原生 setCursor/belt_sync 复位。 */
        if (!g_lv.vis_dirty && mid == 0)
            return 1;
        /* M8.7 slot_map：可见高亮优先（行 13..18 → 槽 13..18），
         * 无效时再用 getMenuId 映射；分组子项 id 19..96 与越界一律回正。
         * apply 失败（缺 kmod 时 write(0x7E5D) 返回 EBADF）不回正——保留
         * preview_sel=slot 并重绘，只记 last_error；否则每个真实选择都被弹回
         * 原行，表现为「按键失效」。 */
        u32 slot = (vis != SLOT_NONE) ? vis : slot_of_menu_id(mid);
        if (slot == SLOT_NONE) {
            ((void (*)(u32, i32))FN_SET_CURSOR)(util, (i32)g_lv.preview_sel);
            ((void (*)(u32, u32, u32, u32))FN_BELT_SYNC)(util, belt, 1u, 0u);
            return 1;
        }
        {
            int rc = apply_slot(slot, &g_lv.adjust[slot]);
            g_lv.last_error = (rc < 0) ? (u32)(-rc) : 0u;
        }
        g_lv.preview_sel = slot;
        /* 锐度随槽切换同步下发：槽 0 即「关闭」⇒ 恢复原厂基线。 */
        {
            int rc = push_sharpness(view, g_lv.sharpness[slot]);
            if (rc < 0 && g_lv.last_error == 0u)
                g_lv.last_error = (u32)(-rc);
        }
        g_lv.last_name_row = 0xFFFFFFFFu;
        g_title_idx = 0xFFFFFFFFu; /* 强制写一次标题名（不要被去重挡掉） */
        set_title_to(view, slot);
        g_title_follow = 0u;
        render_adjustments(view);
        return 1;
    }

    case 1u: /* 确定：提交；失败保持面板并回显 */
        /* 重进菜单：原厂 belt 停在 row0（关闭），而 preview_sel 仍是上次提交槽，
         * 直接确认会重放旧槽、取景器不关（2026-11-30 用户实测）。用户本次没滚过
         * belt（vis_dirty==0）时以可见选中项为准，让「关闭 + 确认」真正回落原厂。 */
        if (g_lv.focus_row == 0u && g_lv.vis_dirty == 0u) {
            u32 util = *(volatile u32 *)(view + VIEW_UTIL);
            u32 belt = *(volatile u32 *)(view + VIEW_BELT);
            if (util && belt) {
                ((void (*)(u32, u32, u32, u32))FN_BELT_SYNC)(util, belt, 1u, 0u);
                i32 mid = (i32)(int8_t)((u32 (*)(u32))FN_GET_MENU_ID)(util);
                u32 slot = slot_of_menu_id(mid);
                if (slot != SLOT_NONE) {
                    g_lv.preview_sel = slot;
                    g_lv.last_name_row = 0xFFFFFFFFu;
                }
            }
        }
        if (commit_preview(view) < 0) {
            u32 lbl = widget_cast_lbl(widget_getw(view, WID_ADJ_LBL));
            if (lbl)
                label_set_text(lbl + 0x1D8u,
                               "\xE4\xBF\x9D\xE5\xAD\x98\xE5\xA4\xB1\xE8\xB4\xA5");
            return 1;
        }
        return 0;

    case 15u: /* 光标伴随动作（滚动已应用后才到）：此时高亮才是新值 */
    case 17u:
        if (g_lv.focus_row == 0u) {
            g_title_follow = 1u; /* 即便本次没变也保持「待跟随」 */
            follow_belt_title(view);
        }
        return 0; /* 必须原样交回原厂 */

    default:
        return 0;
    }
}

void lv_on_exit(u32 view)
{
    if (!g_lv.active || !g_lv.armed)
        return;
    if (ensure_rw() != 0)
        return;
    /* C08：只有「确定」(action 1) 才提交；MENU/左键/半按快门等退出均视为取消，
     * 一律回滚到上次已保存值（用户定案：半按快门退出不是提交语义）。 */
    if (!g_lv.confirmed)
        rollback_preview(view);
    restore_names();
    g_lv.confirmed = 0u;
    /* M8.6：退出即撤防。本面板与原厂「创意风格」共用 ViewCreativeStyle，
     * armed=0 后五站点全部透传，原厂入口（19 行/6 格/切换）完全不受影响；
     * 下次由菜单 payload 在按下「LUT选择」时重新置 armed。
     * 焦点归零：下次进入由风格态 case 0 重新设置。 */
    g_lv.armed = 0u;
    g_lv.focus_row = 0u;
    g_align = 0u;
    g_title_idx = 0xFFFFFFFFu;
    g_lv.last_name_row = 0xFFFFFFFFu;
}

/* 光标站点接管（站点 0x86C9E8，原型 cursor(view, value, item)，返回值是「行 id」）。
 * 原厂语义：先 setCursor(util,0x61) 建立风格 item 上下文，再把相机原生风格值
 * 映射成行 id；值为 0/越界时返回 -1（调用方保持 row0）。因此只要我们不写相机
 * 原生风格，重进时高亮就永远是「关闭」。
 * 入口窗口（g_align & 1）内、且 item==0（风格态）时改为：复现 setCursor(util,0x61)
 * 副作用 → 同步 belt 的 md 选中项（0x850DE4）与可见高亮（setItemSelect）→ 返回
 * preview_sel。窗口外/其它 item/槽号越界一律返回 -1 交原生。
 * 返回 -1 时 trampoline 重放原 8 字节，原函数体照常执行。 */
i32 lv_on_cursor(u32 view, i32 value, i32 item)
{
    (void)value;
    /* 先门控再写全局：blob 页在接管窗口外仍是 r-xp，未 ensure_rw 前
     * 任何全局写都会触发段错误（原厂入口必须零写入）。 */
    if (!g_lv.active || !lv_takeover())
        return -1;
    /* 风格态、非入口窗口：光标刷新若晚于滚动到达，这里补一次标题跟随。 */
    if (item == 0 && g_lv.focus_row == 0u && g_title_follow != 0u &&
        (g_align & 1u) == 0u)
        follow_belt_title(view);
    if ((g_align & 1u) == 0u || item != 0)
        return -1;
    if (g_lv.diag[0] - g_align_base > 1u) { /* 窗口过期：自动撤防 */
        g_align = 0u;
        return -1;
    }
    if (g_lv.num_slots == 0u || g_lv.num_slots > NUM_SLOTS)
        return -1;
    if (g_lv.preview_sel >= g_lv.num_slots)
        return -1;
    /* 关闭槽（preview_sel==0）也接管：相机原生风格未必是「关闭」（实测本次
     * 原生光标已是 item 1），交回原生会把高亮落回原生风格而不是关闭。 */
    u32 util = *(volatile u32 *)(view + VIEW_UTIL);
    if (!util)
        return -1;
    ((void (*)(u32, i32))FN_SET_CURSOR)(util, 0x61);
    if ((g_align & 2u) == 0u) {
        u32 belt = *(volatile u32 *)(view + VIEW_BELT);
        g_align |= 2u; /* 本窗口只同步一次 belt；后续 item==0 仍接管返回值 */
        if (belt && !g_pushing) {
            g_pushing = 1u;
            ((void (*)(u32, i32))FN_BELT_LIST_SETSEL)(
                belt + 0x410u, (i32)g_lv.preview_sel);
            ((void (*)(u32, i32, i32))FN_GRID_SETSEL)(
                belt + BELT_GRIDLIST, (i32)g_lv.preview_sel, 1);
            g_pushing = 0u;
        }
    }
    return (i32)g_lv.preview_sel;
}

int lv_on_render(u32 view)
{
    if (!g_lv.active || !lv_takeover())
        return 0;
    if (ensure_rw() != 0)
        return 0;
    render_adjustments(view);
    follow_belt_title(view);
    g_lv.diag[0]++; /* 渲染计数：入口接管窗口的时基（不落 flash） */
    if (g_align & 1u) {
        /* 窗口结束：入口后经历两帧 render 即撤防（不依赖帧内先后顺序）。 */
        if (g_lv.diag[0] - g_align_base >= 2u)
            g_align = 0u;
    }
    return 1;
}
