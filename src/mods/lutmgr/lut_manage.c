/* LUT 管理页（page7 PAGE 入口 / route=0）。
 *
 * 交互重设计（2026-12-18）：
 *   - 顶部三页签：包列表 / 导入 / 删除，左右键切页签（边界停止），页签带数量；
 *   - 上下键 6 行列表移动，OK 执行当前页主动作，MENU 退出（无假软键按钮）；
 *   - 包列表：OK 切换当前包，进入时默认选中当前包；
 *   - 导入：OK 导入并激活，导入项/包列表实时刷新；
 *   - 删除：首次 OK 红底确认（提示里带包名），再次 OK 执行；任何移动即取消；
 *   - 底部固定键位提示 + 选中位置 n/total，滚动条表示长列表窗口。
 *
 * 控件预算不变：16 Panel + 21 Label（LUT_PANELS/LUT_LABELS）。所有控件写入
 * 只在 enter/action（mg_draw）上下文发生，render 不做控件属性修改。
 */
#include "lutmgr_internal.h"
#include "../../zvc_lang.h"

typedef int32_t i32;
typedef uint32_t u32;
typedef uint8_t u8;

#define MG_PAGE_PACKS   0u
#define MG_PAGE_IMPORT  1u
#define MG_PAGE_DELETE  2u
#define MG_PAGE_WEB     3u
#define MG_PAGE_COUNT   4u

#define MG_N_NONE       0u
#define MG_OK_SWITCH    1u
#define MG_OK_IMPORT    2u
#define MG_OK_DELETE    3u
#define MG_N_SAME       4u
#define MG_N_FULL       5u
#define MG_N_IO         6u
#define MG_N_OLD        7u
#define MG_N_DEAD       8u
#define MG_N_BAD        9u
#define MG_N_FAIL       10u
#define MG_N_EMPTY      11u
#define MG_N_MANY       12u
#define MG_N_NOFALL     13u
#define MG_N_WEBFAIL    14u
#define MG_N_WEBPORT    15u

/* 与 pack_import.h 错误码一致（模块不 include 内部头）。 */
#define MG_IMPORT_FULL (-122)
#define MG_IMPORT_IO   (-117)

#define MG_UI_ROWS     6u
#define MG_UI_PANELS   MGR_PANELS
#define MG_UI_LABELS   MGR_LABELS

/* 新布局几何（640x480）。 */
#define MG_X            20u
#define MG_W            600u
#define MG_TOP_Y        56u
#define MG_TAB_Y        68u
#define MG_TAB_H        42u
#define MG_TAB_W        145u
#define MG_TAB_GAP      6u
#define MG_LIST_Y       122u
#define MG_ROW_H        38u
#define MG_ROW_GAP      4u
#define MG_ROW_PITCH    42u
#define MG_LIST_H       248u   /* 6*42 - 4：列表区域高度 */
#define MG_NOTICE_Y     378u
#define MG_NOTICE_H     28u
#define MG_FOOT_DIV_Y   412u
#define MG_FOOT_Y       420u

/* 控件索引：16 Panel（3 固定 + 4 页签 + 6 行 + 标记/滚动条/提示/底线）。 */
enum {
    MG_P_BG = 0,
    MG_P_ACCENT,
    MG_P_TAB0,
    MG_P_ROW0 = MG_P_TAB0 + MG_PAGE_COUNT,
    MG_P_MARK = MG_P_ROW0 + MG_UI_ROWS,
    MG_P_THUMB,
    MG_P_NOTICE,
    MG_P_FDIV
};

/* 控件索引：21 Label（标题/活动包 + 4 页签 + 6 行名称/状态 + 提示/键位/位置）。 */
enum {
    MG_L_TITLE = 0,
    MG_L_META,
    MG_L_TAB0,
    MG_L_NAME0 = MG_L_TAB0 + MG_PAGE_COUNT,
    MG_L_STATUS0 = MG_L_NAME0 + MG_UI_ROWS,
    MG_L_NOTICE = MG_L_STATUS0 + MG_UI_ROWS,
    MG_L_FOOT,
    MG_L_POS
};

typedef struct {
    A7cPackInfo packs[A7C_PACK_LIMIT];
    A7cPackInfo imports[A7C_PACK_LIMIT];
    char active[A7C_PACK_NAME_BYTES];
    uint32_t npacks;
    uint32_t nimports;
    uint32_t page;
    uint32_t pending;
    uint32_t notice;
    uint32_t sel[MG_PAGE_COUNT];
    uint32_t web_on;
    uint32_t web_state;
    char web_ip[16];
} MgState;
typedef char mg_size_check[(sizeof(MgState) <= 12288u) ? 1 : -1];

static MgState *g_mg;
static ZvcUiLayer g_mg_layer;
static u32 g_mg_layer_state; /* 0=未建 1=已建 2=失败 */
static u8 g_mg_active;

static u8 *mg_panel(u32 i)
{
    return mgr_panel_ptr(i);
}

static u8 *mg_label(u32 i)
{
    return mgr_label_ptr(i);
}

static void mg_zero(void *dst, u32 n)
{
    u8 *d = (u8 *)dst;
    for (u32 i = 0; i < n; i++)
        d[i] = 0;
}

static char *mg_put(char *p, const char *s)
{
    while (*s)
        *p++ = *s++;
    return p;
}

static char *mg_putu(char *p, u32 v)
{
    char t[12];
    u32 n = 0;
    if (!v)
        t[n++] = '0';
    while (v) {
        t[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n)
        *p++ = t[--n];
    return p;
}

static char *mg_put2(char *p, u32 v)
{
    if (v < 10u)
        *p++ = '0';
    return mg_putu(p, v);
}

/* 无符号除法用减法实现：模块禁止 __aeabi_uidiv 软除 helper。 */
static u32 mg_udiv(u32 a, u32 b)
{
    u32 q = 0;
    if (!b)
        return 0;
    while (a >= b) {
        a -= b;
        q++;
    }
    return q;
}

/* 按显示宽度估算截断 UTF-8 名称（ASCII=1，多字节=2），避免行内溢出。
 * 宽度不足时截到完整字符边界并追加 ".."。 */
static char *mg_put_fit(char *d, const char *s, u32 cells)
{
    const unsigned char *p = (const unsigned char *)s;
    u32 used = 0;

    while (*p) {
        u32 n;
        u32 w;
        if (*p < 0x80u) {
            n = 1u;
            w = 1u;
        } else if ((*p & 0xE0u) == 0xC0u) {
            n = 2u;
            w = 2u;
        } else if ((*p & 0xF0u) == 0xE0u) {
            n = 3u;
            w = 2u;
        } else if ((*p & 0xF8u) == 0xF0u) {
            n = 4u;
            w = 2u;
        } else {
            p++;
            continue;
        }
        if (used + w > cells)
            break;
        for (u32 k = 0; k < n; k++) {
            if (!p[k])
                goto done;
            *d++ = (char)p[k];
        }
        p += n;
        used += w;
    }
done:
    if (*p) {
        *d++ = '.';
        *d++ = '.';
    }
    *d = 0;
    return d;
}

static void mg_ui_pcol(u32 i, ZvcUiColor c)
{
    zvc_ui_panel_color(mg_panel(i), c);
}

static void mg_ui_prect(u32 i, u32 x, u32 y, u32 w, u32 h)
{
    zvc_ui_panel_rect_i(mg_panel(i), x, y, w, h);
}

static void mg_ui_panel_new(u32 i, u32 x, u32 y, u32 w, u32 h, ZvcUiColor c)
{
    zvc_ui_panel_init_i(&g_mg_layer, mg_panel(i), x, y, w, h, c);
}

static int mg_ui_label_new(u32 i, u32 x, u32 y, u32 w, u32 h,
                           u32 ha, const char *s)
{
    return zvc_ui_label_init_i(&g_mg_layer, mg_label(i), x, y, w, h,
                               ha, s, zvc_ui_label_attr);
}

static void mg_ui_text(u32 i, const char *s)
{
    zvc_ui_label_text(mg_label(i), s);
}

static int mg_ui_ensure(ZvcUi *ui)
{
    if (g_mg_layer_state == 2u)
        return 0;
    if (g_mg_layer_state == 0u) {
        if (!zvc_ui_layer_new(&g_mg_layer, "ZVC_MG_UI", 1)) {
            g_mg_layer_state = 2u;
            return 0;
        }
    }
    if (g_mgr_pool_tag == 1u) {
        g_mg_layer_state = 1u;
        return 1;
    }
    u32 mem = mgr_pool_get(ui);
    if (!mem) {
        g_mg_layer_state = 2u;
        return 0;
    }
    g_mgr_pool_mem = mem;

    /* 纯黑底 + 橙标题条 + 细灰分隔线；不再使用左侧三色块。 */
    mg_ui_panel_new(MG_P_BG, 0u, 0u, ZVC_UI_SCREEN_W, ZVC_UI_SCREEN_H,
                    ZVC_UI_COLOR_BG);
    mg_ui_panel_new(MG_P_ACCENT, MG_X, 14u, 6u, 28u, ZVC_UI_COLOR_ACCENT);
    for (u32 i = 0; i < MG_PAGE_COUNT; i++)
        mg_ui_panel_new(MG_P_TAB0 + i, MG_X + i * (MG_TAB_W + MG_TAB_GAP),
                        MG_TAB_Y, MG_TAB_W, MG_TAB_H, ZVC_UI_COLOR_ROW_BG);
    for (u32 i = 0; i < MG_UI_ROWS; i++)
        mg_ui_panel_new(MG_P_ROW0 + i, MG_X,
                        MG_LIST_Y + i * MG_ROW_PITCH, MG_W, MG_ROW_H,
                        ZVC_UI_COLOR_ROW_BG);
    mg_ui_panel_new(MG_P_MARK, MG_X, MG_LIST_Y, 4u, MG_ROW_H,
                    ZVC_UI_COLOR_TRANSPARENT);
    mg_ui_panel_new(MG_P_THUMB, 624u, MG_LIST_Y, 4u, 24u,
                    ZVC_UI_COLOR_TRANSPARENT);
    mg_ui_panel_new(MG_P_NOTICE, MG_X, MG_NOTICE_Y, MG_W, MG_NOTICE_H,
                    ZVC_UI_COLOR_ROW_BG);
    mg_ui_panel_new(MG_P_FDIV, MG_X, MG_FOOT_DIV_Y, MG_W, 1u,
                    ZVC_UI_COLOR_DIVIDER);

    int ok = 1;
    ok &= mg_ui_label_new(MG_L_TITLE, 36u, 8u, 240u, 38u,
                          ZVC_UI_HA_LEFT, "");
    ok &= mg_ui_label_new(MG_L_META, 280u, 10u, 340u, 34u,
                          ZVC_UI_HA_RIGHT, "");
    for (u32 i = 0; i < MG_PAGE_COUNT; i++)
        ok &= mg_ui_label_new(MG_L_TAB0 + i,
                              MG_X + i * (MG_TAB_W + MG_TAB_GAP),
                              MG_TAB_Y + 1u, MG_TAB_W, MG_TAB_H - 4u,
                              ZVC_UI_HA_CENTER, "");
    for (u32 i = 0; i < MG_UI_ROWS; i++) {
        u32 y = MG_LIST_Y + i * MG_ROW_PITCH;
        ok &= mg_ui_label_new(MG_L_NAME0 + i, 36u, y + 4u, 330u, 30u,
                              ZVC_UI_HA_LEFT, "");
        ok &= mg_ui_label_new(MG_L_STATUS0 + i, 370u, y + 4u, 236u, 30u,
                              ZVC_UI_HA_RIGHT, "");
    }
    ok &= mg_ui_label_new(MG_L_NOTICE, MG_X + 12u, MG_NOTICE_Y + 1u,
                          MG_W - 24u, MG_NOTICE_H - 2u,
                          ZVC_UI_HA_LEFT, "");
    ok &= mg_ui_label_new(MG_L_FOOT, MG_X, MG_FOOT_Y, 350u, 34u,
                          ZVC_UI_HA_LEFT, "");
    ok &= mg_ui_label_new(MG_L_POS, 360u, MG_FOOT_Y, 260u, 34u,
                          ZVC_UI_HA_RIGHT, "");
    if (!ok) {
        g_mg_layer_state = 2u;
        return 0;
    }
    g_mgr_pool_tag = 1u;
    g_mg_layer_state = 1u;
    return 1;
}

static void mg_ui_show(void)
{
    if (g_mg_layer_state == 1u)
        zvc_ui_layer_show(g_mg_layer.layer);
}

static void mg_ui_hide(void)
{
    if (g_mg_layer_state == 1u)
        zvc_ui_layer_hide(g_mg_layer.layer);
}

/* ---------------- Wi-Fi 网页管理（lut_web.c） ---------------- */
static void mg_strcpy(char *dst, u32 cap, const char *src)
{
    u32 i = 0u;
    if (!dst || !cap)
        return;
    if (src) {
        while (src[i] && i + 1u < cap) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = 0;
}

static int mg_streq(const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static int32_t mg_pump(uint32_t a, uint32_t b, uint32_t c, uint32_t arg);
static void mg_draw(u32 view);
static void mg_scan_packs(MgState *m);
static void mg_scan_imports(MgState *m);

static void mg_web_stop_state(MgState *m)
{
    if (m->web_on) {
        (void)a7c_ui_hook_del(A7C_HOOK_FRAME_PUMP, (void *)mg_pump);
        m->web_on = 0u;
    }
    lut_web_stop();
    m->web_state = 0u;
    m->web_ip[0] = 0;
}

static void mg_web_toggle(MgState *m)
{
    if (m->web_on) {
        mg_web_stop_state(m);
        m->notice = 0u;
        return;
    }
    char ip[16];
    char tok[10];
    int rc = (int)lut_web_start(ip, (u32)sizeof(ip), tok, (u32)sizeof(tok));
    if (rc != 0) {
        m->notice = (rc == LUT_WEB_ERR_INUSE) ? MG_N_WEBPORT : MG_N_WEBFAIL;
        return;
    }
    if (a7c_ui_hook_add(A7C_HOOK_FRAME_PUMP, (void *)mg_pump, 0u) != 0) {
        lut_web_stop();
        m->notice = MG_N_WEBFAIL;
        return;
    }
    m->web_on = 1u;
    m->web_state = lut_web_state();
    mg_strcpy(m->web_ip, (u32)sizeof(m->web_ip), lut_web_ip());
    m->notice = 0u;
}

static int32_t mg_pump(uint32_t a, uint32_t b, uint32_t c, uint32_t arg)
{
    (void)a;
    (void)b;
    (void)c;
    (void)arg;
    lut_web_pump();
    MgState *m = g_mg;
    if (!m)
        return 0;
    u32 dirty = lut_web_take_dirty();
    if (dirty) {
        mg_scan_packs(m);
        mg_scan_imports(m);
    }
    if (m->page == MG_PAGE_WEB || dirty) {
        u32 st = lut_web_state();
        const char *ip = lut_web_ip();
        if (dirty || st != m->web_state || !mg_streq(m->web_ip, ip)) {
            m->web_state = st;
            mg_strcpy(m->web_ip, (u32)sizeof(m->web_ip), ip);
            mg_draw(0u);
        }
    }
    return 0;
}

static void mg_scan_packs(MgState *m)
{
    m->npacks = 0u;
    m->active[0] = 0;
    int32_t n = mgr_list_packs(m->packs, A7C_PACK_LIMIT, m->active,
                               A7C_PACK_NAME_BYTES);
    if (n > 0)
        m->npacks = (u32)n <= A7C_PACK_LIMIT ? (u32)n : A7C_PACK_LIMIT;
}

static void mg_scan_imports(MgState *m)
{
    m->nimports = 0u;
    uint32_t cnt = 0u;
    int32_t rc = mgr_list_imports(m->imports, A7C_PACK_LIMIT, &cnt);
    m->nimports = cnt <= A7C_PACK_LIMIT ? cnt : A7C_PACK_LIMIT;
    if (rc == -28)
        m->notice = MG_N_MANY;
}

static u32 mg_cur_count(const MgState *m)
{
    if (m->page == MG_PAGE_IMPORT)
        return m->nimports;
    return m->npacks;
}

static u32 *mg_cur_sel(MgState *m)
{
    if (m->page >= MG_PAGE_COUNT)
        m->page = 0u;
    return &m->sel[m->page];
}

static u32 mg_find_active(const MgState *m)
{
    for (u32 i = 0; i < m->npacks; i++) {
        if (m->packs[i].flags & 1u)
            return i;
    }
    return 0u;
}

static int mg_notice_is_error(u32 n)
{
    switch (n) {
    case MG_N_FULL:
    case MG_N_IO:
    case MG_N_OLD:
    case MG_N_DEAD:
    case MG_N_BAD:
    case MG_N_EMPTY:
    case MG_N_MANY:
    case MG_N_NOFALL:
    case MG_N_FAIL:
    case MG_N_WEBFAIL:
    case MG_N_WEBPORT:
        return 1;
    default:
        return 0;
    }
}

static int mg_notice_is_ok(u32 n)
{
    return n == MG_OK_SWITCH || n == MG_OK_IMPORT || n == MG_OK_DELETE;
}

static void mg_set_notice(MgState *m, int rc, u32 ok)
{
    if (rc == 0) {
        m->notice = ok;
        return;
    }
    if (rc == MG_IMPORT_FULL)
        m->notice = MG_N_FULL;
    else if (rc == MG_IMPORT_IO || rc == -6)
        m->notice = MG_N_IO;
    else if (rc == -93)
        m->notice = MG_N_OLD;
    else if (rc == -5)
        m->notice = MG_N_DEAD;
    else if (rc == -1 || rc == -2)
        m->notice = MG_N_BAD;
    else
        m->notice = MG_N_FAIL;
}

static const char *mg_notice_text(u32 n)
{
    switch (n) {
    case MG_OK_SWITCH: return zvc_sd_lang_text(ZVC_TXT_SWITCHED);
    case MG_OK_IMPORT: return zvc_sd_lang_text(ZVC_TXT_IMPORTED);
    case MG_OK_DELETE: return zvc_sd_lang_text(ZVC_TXT_DELETED);
    case MG_N_SAME:    return zvc_sd_lang_text(ZVC_TXT_SAME);
    case MG_N_FULL:    return zvc_sd_lang_text(ZVC_TXT_FULL);
    case MG_N_IO:      return zvc_sd_lang_text(ZVC_TXT_IO);
    case MG_N_OLD:     return zvc_sd_lang_text(ZVC_TXT_OLD);
    case MG_N_DEAD:    return zvc_sd_lang_text(ZVC_TXT_DEAD);
    case MG_N_BAD:     return zvc_sd_lang_text(ZVC_TXT_BAD);
    case MG_N_EMPTY:   return zvc_sd_lang_text(ZVC_TXT_EMPTY);
    case MG_N_MANY:    return zvc_sd_lang_text(ZVC_TXT_MANY);
    case MG_N_NOFALL:  return zvc_sd_lang_text(ZVC_TXT_NOFALL);
    case MG_N_FAIL:    return zvc_sd_lang_text(ZVC_TXT_FAIL);
    case MG_N_WEBFAIL: return zvc_sd_lang_text(ZVC_TXT_WEB_START_FAIL);
    case MG_N_WEBPORT: return zvc_sd_lang_text(ZVC_TXT_WEB_PORT_ERR);
    default:           return 0;
    }
}

static const char *mg_page_hint(u32 page)
{
    if (page == MG_PAGE_PACKS)
        return zvc_sd_lang_text(ZVC_TXT_HINT_PACKS);
    if (page == MG_PAGE_IMPORT)
        return zvc_sd_lang_text(ZVC_TXT_HINT_IMPORT);
    if (page == MG_PAGE_WEB)
        return zvc_sd_lang_text(ZVC_TXT_WEB_KEEP);
    return zvc_sd_lang_text(ZVC_TXT_HINT_DELETE);
}

static const char *mg_page_foot(u32 page)
{
    if (page == MG_PAGE_WEB)
        return zvc_sd_lang_text(ZVC_TXT_WEB_HINT);
    return zvc_sd_lang_text(ZVC_TXT_HUB_HINT);
}

static void mg_draw(u32 view)
{
    (void)view;
    MgState *m = g_mg;
    if (!m || g_mg_layer_state != 1u)
        return;
    u32 cnt = (m->page == MG_PAGE_WEB) ? 0u : mg_cur_count(m);
    u32 *selp = mg_cur_sel(m);
    u32 sel = *selp;
    if (sel >= cnt)
        sel = cnt ? cnt - 1u : 0u;
    *selp = sel;
    if (m->pending && (m->page != MG_PAGE_DELETE || !cnt || sel >= cnt))
        m->pending = 0u;

    u32 start;
    if (cnt > MG_UI_ROWS) {
        start = sel > 2u ? sel - 2u : 0u;
        if (start > cnt - MG_UI_ROWS)
            start = cnt - MG_UI_ROWS;
    } else {
        start = 0u;
    }

    char buf[192];
    char *p;

    mg_ui_text(MG_L_TITLE, zvc_sd_lang_text(ZVC_TXT_LUT_MANAGE));

    /* 标题右侧显示当前活动包，比单独的颜色块更直接。 */
    p = buf;
    p = mg_put(p, zvc_sd_lang_text(ZVC_TXT_CURRENT));
    p = mg_put(p, ": ");
    if (m->active[0])
        mg_put_fit(p, m->active, 24u);
    else {
        *p++ = '-';
        *p = 0;
    }
    mg_ui_text(MG_L_META, buf);

    /* 顶部四页签：当前页橙底，其余深灰底；数量直接写在页签上（网页页不显示数量）。 */
    for (u32 i = 0; i < MG_PAGE_COUNT; i++) {
        u32 c = (i == MG_PAGE_IMPORT) ? m->nimports : m->npacks;
        mg_ui_pcol(MG_P_TAB0 + i, m->page == i ? ZVC_UI_COLOR_ACCENT
                                               : ZVC_UI_COLOR_ROW_BG);
        p = buf;
        if (i == MG_PAGE_PACKS)
            p = mg_put(p, zvc_sd_lang_text(ZVC_TXT_PACKS));
        else if (i == MG_PAGE_IMPORT)
            p = mg_put(p, zvc_sd_lang_text(ZVC_TXT_IMPORT));
        else if (i == MG_PAGE_DELETE)
            p = mg_put(p, zvc_sd_lang_text(ZVC_TXT_DELETE));
        else
            p = mg_put(p, zvc_sd_lang_text(ZVC_TXT_WEB_TAB));
        if (i != MG_PAGE_WEB) {
            *p++ = ' ';
            p = mg_putu(p, c);
        }
        *p = 0;
        mg_ui_text(MG_L_TAB0 + i, buf);
    }

    u32 has_sel = cnt ? 1u : 0u;
    if (m->page == MG_PAGE_WEB) {
        /* 网页页：row0 开关，row1 地址，row2 口令，row3 状态；其余隐藏。 */
        for (u32 i = 0; i < MG_UI_ROWS; i++) {
            u32 ni = MG_L_NAME0 + i;
            u32 si = MG_L_STATUS0 + i;
            const char *lft = "";
            const char *rgt = "";
            if (i == 0u) {
                lft = zvc_sd_lang_text(ZVC_TXT_WEB_TITLE);
                rgt = zvc_sd_lang_text(m->web_on ? ZVC_TXT_WEB_ON
                                                 : ZVC_TXT_WEB_OFF);
            } else if (m->web_on && i == 1u) {
                lft = zvc_sd_lang_text(ZVC_TXT_WEB_URL);
                if (m->web_ip[0]) {
                    p = buf;
                    p = mg_put(p, "http://");
                    p = mg_put(p, m->web_ip);
                    *p++ = ':';
                    p = mg_putu(p, LUT_WEB_PORT);
                    *p++ = '/';
                    *p = 0;
                    mg_ui_text(si, buf);
                } else {
                    mg_ui_text(si, zvc_sd_lang_text(ZVC_TXT_WEB_NOIP));
                }
                mg_ui_text(ni, lft);
                continue;
            } else if (m->web_on && i == 2u) {
                lft = zvc_sd_lang_text(ZVC_TXT_WEB_TOKEN);
                rgt = lut_web_token();
            } else if (m->web_on && i == 3u) {
                lft = "";
                rgt = zvc_sd_lang_text(m->web_state == 2u ? ZVC_TXT_WEB_BUSY
                                                          : ZVC_TXT_WEB_WAIT);
            }
            mg_ui_text(ni, lft);
            mg_ui_text(si, rgt);
            mg_ui_pcol(MG_P_ROW0 + i,
                       i == 0u ? ZVC_UI_COLOR_ACCENT
                               : (i < 4u ? ZVC_UI_COLOR_ROW_BG
                                         : ZVC_UI_COLOR_TRANSPARENT));
        }
        /* 选中位置：固定 row0 左侧白标 */
        mg_ui_prect(MG_P_MARK, MG_X, MG_LIST_Y, 4u, MG_ROW_H);
        mg_ui_pcol(MG_P_MARK, ZVC_UI_COLOR_TEXT);
        mg_ui_pcol(MG_P_THUMB, ZVC_UI_COLOR_TRANSPARENT);
        mg_ui_text(MG_L_POS, "");
        ZvcUiColor wnc = ZVC_UI_COLOR_ROW_BG;
        const char *wnt = mg_notice_text(m->notice);
        if (!wnt) {
            wnt = mg_page_hint(MG_PAGE_WEB);
        } else if (mg_notice_is_error(m->notice)) {
            wnc = ZVC_UI_COLOR_DANGER_BG;
        }
        mg_ui_pcol(MG_P_NOTICE, wnc);
        mg_ui_text(MG_L_NOTICE, wnt ? wnt : "");
        mg_ui_text(MG_L_FOOT, mg_page_foot(MG_PAGE_WEB));
        return;
    }
    for (u32 i = 0; i < MG_UI_ROWS; i++) {
        u32 idx = start + i;
        u32 pi = MG_P_ROW0 + i;
        u32 ni = MG_L_NAME0 + i;
        u32 si = MG_L_STATUS0 + i;
        if (idx >= cnt) {
            mg_ui_pcol(pi, ZVC_UI_COLOR_TRANSPARENT);
            mg_ui_text(ni, "");
            mg_ui_text(si, "");
            continue;
        }
        const char *nm;
        int active = 0;
        u32 looks = 0u;
        if (m->page == MG_PAGE_IMPORT) {
            nm = m->imports[idx].name;
        } else {
            nm = m->packs[idx].name;
            looks = m->packs[idx].looks;
            active = (m->packs[idx].flags & 1u) ? 1 : 0;
        }

        p = buf;
        p = mg_put2(p, idx + 1u);
        p = mg_put(p, "  ");
        mg_put_fit(p, nm, 28u);
        mg_ui_text(ni, buf);

        p = buf;
        if (m->page == MG_PAGE_PACKS) {
            if (active) {
                p = mg_put(p, zvc_sd_lang_text(ZVC_TXT_CURRENT));
                p = mg_put(p, " · ");
            }
            p = mg_putu(p, looks);
            p = mg_put(p, zvc_sd_lang_text(ZVC_TXT_ITEMS));
        } else if (m->page == MG_PAGE_IMPORT) {
            p = mg_put(p, zvc_sd_lang_text(ZVC_TXT_STAGED));
        } else {
            p = mg_put(p, zvc_sd_lang_text(active ? ZVC_TXT_CURRENT
                                                  : ZVC_TXT_DELETABLE));
        }
        *p = 0;
        mg_ui_text(si, buf);

        if (has_sel && idx == sel) {
            if (m->page == MG_PAGE_DELETE && m->pending)
                mg_ui_pcol(pi, ZVC_UI_COLOR_DANGER);
            else
                mg_ui_pcol(pi, ZVC_UI_COLOR_ACCENT);
        } else {
            mg_ui_pcol(pi, ZVC_UI_COLOR_ROW_BG);
        }
    }

    /* 选中行左侧 4px 白标；空列表隐藏。 */
    if (has_sel) {
        mg_ui_prect(MG_P_MARK, MG_X, MG_LIST_Y + (sel - start) * MG_ROW_PITCH,
                    4u, MG_ROW_H);
        mg_ui_pcol(MG_P_MARK, ZVC_UI_COLOR_TEXT);
    } else {
        mg_ui_pcol(MG_P_MARK, ZVC_UI_COLOR_TRANSPARENT);
    }

    /* 长列表滚动条：6 行窗口外的数据由细条体现。 */
    if (cnt > MG_UI_ROWS) {
        u32 th = mg_udiv(MG_LIST_H * MG_UI_ROWS, cnt);
        u32 ty;
        if (th < 24u)
            th = 24u;
        ty = MG_LIST_Y + mg_udiv((MG_LIST_H - th) * start,
                                 cnt - MG_UI_ROWS);
        mg_ui_prect(MG_P_THUMB, 624u, ty, 4u, th);
        mg_ui_pcol(MG_P_THUMB, ZVC_UI_COLOR_TEXT_DIM);
    } else {
        mg_ui_pcol(MG_P_THUMB, ZVC_UI_COLOR_TRANSPARENT);
    }

    /* 提示条：默认页提示；成功橙色；错误/删除确认暗红。 */
    ZvcUiColor nc = ZVC_UI_COLOR_ROW_BG;
    const char *nt = 0;
    if (m->pending) {
        nc = ZVC_UI_COLOR_DANGER_BG;
        p = buf;
        p = mg_put(p, zvc_sd_lang_text(ZVC_TXT_CONFIRM_DEL));
        p = mg_put(p, "  ");
        mg_put_fit(p, m->packs[sel].name, 20u);
        nt = buf;
    } else {
        nt = mg_notice_text(m->notice);
        if (!nt) {
            if (cnt == 0u)
                nt = zvc_sd_lang_text(m->page == MG_PAGE_IMPORT
                                          ? ZVC_TXT_NO_IMPORTS
                                          : ZVC_TXT_NO_PACKS);
            else
                nt = mg_page_hint(m->page);
        } else if (mg_notice_is_ok(m->notice)) {
            nc = ZVC_UI_COLOR_ACCENT;
        } else if (mg_notice_is_error(m->notice)) {
            nc = ZVC_UI_COLOR_DANGER_BG;
        }
    }
    mg_ui_pcol(MG_P_NOTICE, nc);
    mg_ui_text(MG_L_NOTICE, nt ? nt : "");

    mg_ui_text(MG_L_FOOT, zvc_sd_lang_text(ZVC_TXT_HUB_HINT));
    if (cnt) {
        p = buf;
        p = mg_putu(p, sel + 1u);
        *p++ = '/';
        p = mg_putu(p, cnt);
        *p = 0;
        mg_ui_text(MG_L_POS, buf);
    } else {
        mg_ui_text(MG_L_POS, "");
    }
}

int32_t lut_manage_enter(ZvcUi *ui)
{
    if (g_mg_active)
        return 0;
    MgState *m = (MgState *)a7c_ui_mem_alloc((uint32_t)sizeof(MgState), 8u);
    if (!m)
        return 0;
    g_mg = m;
    mg_zero(m, (u32)sizeof(*m));
    if (!mg_ui_ensure(ui)) {
        g_mg = 0;
        return 0;
    }
    m->page = MG_PAGE_PACKS;
    m->pending = 0u;
    m->notice = 0u;
    mg_scan_imports(m);
    mg_scan_packs(m);
    m->sel[MG_PAGE_PACKS] = mg_find_active(m);
    m->sel[MG_PAGE_IMPORT] = 0u;
    m->sel[MG_PAGE_DELETE] = 0u;
    g_mg_active = 1u;
    mg_ui_show();
    mg_draw(0u);
    return 1;
}

int32_t lut_manage_action(ZvcUi *ui, ZvcUiKey key)
{
    (void)ui;
    MgState *m = g_mg;
    if (!m)
        return 0;

    if (m->page == MG_PAGE_WEB) {
        if (key == ZVC_UI_KEY_LEFT || key == ZVC_UI_KEY_RIGHT) {
            if (key == ZVC_UI_KEY_RIGHT) {
                if (m->page + 1u < MG_PAGE_COUNT)
                    m->page++;
            } else {
                if (m->page > 0u)
                    m->page--;
            }
            m->pending = 0u;
            m->notice = 0u;
            mg_draw(0u);
            return 1;
        }
        if (key == ZVC_UI_KEY_UP || key == ZVC_UI_KEY_DOWN ||
            key == ZVC_UI_KEY_DIAL) {
            m->pending = 0u;
            m->notice = 0u;
            mg_draw(0u);
            return 1;
        }
        if (key == ZVC_UI_KEY_REFRESH_PASS) {
            mg_draw(0u);
            return 0;
        }
        if (key == ZVC_UI_KEY_REFRESH) {
            if (m->web_on) {
                lut_web_refresh_token();
                m->notice = 0u;
            }
            mg_draw(0u);
            return 1;
        }
        if (key == ZVC_UI_KEY_OK) {
            m->pending = 0u;
            mg_web_toggle(m);
            mg_draw(0u);
            return 1;
        }
        return 0;
    }
    if (key == ZVC_UI_KEY_LEFT || key == ZVC_UI_KEY_RIGHT) {
        /* 取消待确认；切页签边界停止，避免误跳到另一端。 */
        m->pending = 0u;
        if (key == ZVC_UI_KEY_RIGHT) {
            if (m->page + 1u < MG_PAGE_COUNT)
                m->page++;
        } else {
            if (m->page > 0u)
                m->page--;
        }
        m->notice = 0u;
        mg_draw(0u);
        return 1;
    }
    if (key == ZVC_UI_KEY_UP || key == ZVC_UI_KEY_DOWN) {
        u32 cnt = mg_cur_count(m);
        u32 *selp = mg_cur_sel(m);
        u32 s = *selp;
        if (key == ZVC_UI_KEY_UP) {
            if (s > 0u)
                s--;
        } else {
            if (s + 1u < cnt)
                s++;
        }
        *selp = s;
        m->pending = 0u;
        m->notice = 0u;
        mg_draw(0u);
        return 1;
    }
    if (key == ZVC_UI_KEY_DIAL) {
        m->pending = 0u;
        m->notice = 0u;
        mg_draw(0u);
        return 1;
    }
    if (key == ZVC_UI_KEY_REFRESH_PASS) {
        mg_draw(0u);
        return 0;
    }
    if (key == ZVC_UI_KEY_REFRESH) {
        mg_draw(0u);
        return 1;
    }
    if (key != ZVC_UI_KEY_OK)
        return 0;

    u32 h = *mg_cur_sel(m);
    if (m->page == MG_PAGE_PACKS) {
        if (h >= m->npacks) {
            m->notice = MG_N_EMPTY;
        } else if (m->packs[h].flags & 1u) {
            m->notice = MG_N_SAME;
        } else {
            int rc = (int)mgr_activate(m->packs[h].name);
            mg_set_notice(m, rc, MG_OK_SWITCH);
            mg_scan_packs(m);
        }
        m->pending = 0u;
        mg_draw(0u);
        return 1;
    }
    if (m->page == MG_PAGE_IMPORT) {
        if (h >= m->nimports) {
            m->notice = MG_N_EMPTY;
        } else {
            int rc = (int)mgr_import_one(m->imports[h].name);
            mg_scan_packs(m);
            mg_scan_imports(m);
            mg_set_notice(m, rc, MG_OK_IMPORT);
        }
        m->pending = 0u;
        mg_draw(0u);
        return 1;
    }
    if (h >= m->npacks) {
        m->pending = 0u;
        m->notice = MG_N_EMPTY;
        mg_draw(0u);
        return 1;
    }
    if (!m->pending) {
        m->pending = 1u;
        m->notice = 0u;
        mg_draw(0u);
        return 1;
    }
    int32_t fb = 0;
    int rc = (int)mgr_delete(m->packs[h].name, &fb);
    m->pending = 0u;
    mg_scan_packs(m);
    if (rc) {
        mg_set_notice(m, rc, MG_OK_DELETE);
    } else if (fb < 0) {
        m->notice = MG_N_NOFALL;
    } else {
        m->notice = MG_OK_DELETE;
    }
    mg_draw(0u);
    return 1;
}

void lut_manage_draw(ZvcUi *ui)
{
    (void)ui;
    mg_draw(0u);
}

int32_t lut_manage_leave(ZvcUi *ui)
{
    (void)ui;
    if (g_mg)
        mg_web_stop_state(g_mg);
    mg_ui_hide();
    g_mg = 0;
    g_mg_active = 0u;
    /* 退出统一回第 7 页签（原 CLOSE_TO_HUB 无实际“停在 hub”语义，已收敛）。 */
    return (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7;
}
