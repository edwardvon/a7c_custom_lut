/* LUT 选择/微调（原 ViewCreativeStyle 原生接管）迁入统一 lut 模块。
 *
 * B 方案：入口由核心按模块 a7c_mod_page7 注入 page7；按下时置运行期 token
 * 并打开 view 0x20，核心按入口 route 进入本模块并注册五站点 VIEW_* 回调。
 * 原生界面与交互保持原实现（19 行改名、6 控件、选槽/提交/回滚/回第 7 页签）；
 * OK 提交成功后主动 closeView 直接回取景画面，其余退出回第 7 页签由核心在
 * VIEW_EXIT 后按 leave 返回值统一处理。
 * 共享状态经 Host lv_state_base / pack_* 访问。
 */
#include <stddef.h>
#include "lutsel_internal.h"
#include "../../zvc_cfg.h"
#include "../../zvc_lang.h"

typedef int32_t i32;
typedef uint32_t u32;
typedef uint8_t u8;

static inline LvState *lv_s(void)
{
    return &g_sel;
}
#define lvst lv_s()

#define VU2             (a7c_ui_view_base())
#define MENU_TABLE      (VU2 + 0xD0076Cu)
#define VIEW_UTIL       0x15Cu
#define VIEW_BELT       0x160u
#define VIEW_WRAPPER    0x154u

#define FN_STYLE_GET    (VU2 + 0x4881D8u | 1u)
#define FN_STYLE_SUBMIT (VU2 + 0x48824Cu | 1u)
#define SHARPNESS_NATIVE 127
#define SHARPNESS_MIN   (-5)
#define SHARPNESS_MAX   5

#define FN_GET_MENU_ID  (VU2 + 0x188DB8u)
#define FN_BELT_SYNC    (VU2 + 0x188DC4u)
#define FN_SET_CURSOR   (VU2 + 0x187FF8u)
#define FN_BELT_LIST_SETSEL (VU2 + 0x850DE4u | 1u)
#define FN_GRID_SETSEL  (VU2 + 0x187544u)
#define BELT_GRIDLIST   0x808u
#define ROW_WORDS       10u
#define GROUP_FIRST     13u
#define MAX_CHILD       13u
#define NAME_OFF        0x0204E970u
#define NAME_CUSTOM     0x0204E0DEu

static int ensure_rw(void)
{
    return 0;
}

static int lv_ptr_ok(u32 p)
{
    return p >= 0x00100000u && p < 0x80000000u && (p & 3u) == 0u;
}

static int row_vis_active(void)
{
    return lvst->num_slots >= 1u && lvst->num_slots < NUM_SLOTS;
}

#define SLOT_NONE 0xFFFFFFFFu
static u32 slot_of_menu_id(i32 mid)
{
    if (mid < 0)
        return SLOT_NONE;
    u32 id = (u32)mid;
    if (id >= lvst->num_slots || id >= NUM_SLOTS)
        return SLOT_NONE;
    return id;
}

static u32 slot_of_row(u32 row)
{
    if (row >= lvst->num_slots || row >= NUM_SLOTS)
        return SLOT_NONE;
    return row;
}

static int32_t sel_on_setvis(u32 view, u32 row, u32 on, u32 arg)
{
    (void)view;
    (void)arg;
    if (!lvst->active)
        return (int32_t)on;
    if (on && row_vis_active() && row >= lvst->num_slots)
        return 0;
    return (int32_t)on;
}

static u32 g_child_orig[6][MAX_CHILD];
static unsigned char g_child_n[6];

static u32 g_align;
static u32 g_align_base;
/* 冷启动首次打开原生视图时布局渲染帧数可能明显多于热路径，对齐窗口放宽到 30 帧；
 * 一旦出现用户操作（OK/方向/拨轮）立即结束自动对齐，避免拖慢正常导航。 */
#define ALIGN_MAX_TICKS 30u
static u32 g_pushing;
static u32 g_close_to_view;

/* 供 ui_lutsel 的 leave 查询并消费：OK 提交成功后要求核心停在取景画面。 */
u32 lutsel_take_close_to_view(void)
{
    u32 v = g_close_to_view;
    g_close_to_view = 0u;
    return v;
}
static u32 g_title_idx = 0xFFFFFFFFu;
static char g_title_buf[48];
static i32 g_native_sharpness = SHARPNESS_NATIVE;

static void patch_names(void)
{
    if (lvst->rows_patched)
        return;
    volatile u32 *rows = (volatile u32 *)(*(volatile u32 *)(u32)MENU_TABLE);
    if (!rows)
        return;
    for (u32 i = 0; i < NUM_SLOTS; i++) {
        volatile u32 *row = rows + i * ROW_WORDS;
        lvst->orig_rows[i][0] = row[3];
        row[3] = (i == 0u) ? NAME_OFF : NAME_CUSTOM;
        lvst->orig_rows[i][1] = 0u;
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
    lvst->rows_patched = 1u;
}

static void restore_names(void)
{
    if (!lvst->rows_patched)
        return;
    if (ensure_rw() != 0)
        return;
    volatile u32 *rows = (volatile u32 *)(*(volatile u32 *)(u32)MENU_TABLE);
    if (rows) {
        for (u32 i = 0; i < NUM_SLOTS; i++) {
            volatile u32 *row = rows + i * ROW_WORDS;
            row[3] = lvst->orig_rows[i][0];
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
    lvst->rows_patched = 0u;
}

/* ViewBase::closeView(int)：libObj 导出，库存 action1 关窗同链。 */
#define FN_CLOSE_VIEW  (zvc_ui_libobj_addr(0x139339u))
#define FN_GETW        (VU2 + 0x181DDCu)
#define FN_CAST_BTN    (VU2 + 0x812A28u | 1u)
#define FN_SET_VAL     (VU2 + 0x812CA0u | 1u)
#define FN_SET_MODE    (VU2 + 0x189110u)
#define FN_SET_DISP    (VU2 + 0x81280Cu | 1u)
#define FN_SET_HI      (VU2 + 0x8129A4u | 1u)
#define FN_VAR_CTOR    (VU2 + 0x183CA4u)
#define FN_VAR_ADD     (VU2 + 0x189030u)
#define FN_VAR_SETV    (VU2 + 0x182D90u)
#define FN_VAR_DTOR    (VU2 + 0x1817D8u)
#define FN_SET_SHOW    (zvc_ui_libobj_addr(0x1621BDu))
#define FN_SET_POS     (zvc_ui_libobj_addr(0x613751u))
#define FN_SET_SCALE   (zvc_ui_libobj_addr(0x6137A5u))
#define FN_SET_ALPHA   (zvc_ui_libobj_addr(0x61376Du))
#define WID_ADJ_LBL    0xF317DD02u
#define FN_CAST_LBL    (VU2 + 0x188A3Cu)
#define FN_SET_TEXT    (zvc_ui_libobj_addr(0x11556Fu))

#define WID_CONTRAST   0x6C1AE279u
#define WID_SATURATION 0xBF331BAAu
#define WID_SHARPNESS  0xC25939DAu
#define WID_HIGHLIGHT  0xA52216B1u
#define WID_SHADOW     0xCE1DDAAFu
#define WID_FADE       0x278A4743u
#define WID_BOX_ICON   0x33540D88u
#define WID_BG_FRAME1  0x3E08B7C1u
#define WID_BG_FRAME2  0x654CB9E6u

#define ROW_CONTRAST   1u
#define ROW_HIGHLIGHT  2u
#define ROW_SHADOW     3u
#define ROW_FADE       4u
#define ROW_SATURATION 5u
#define ROW_SHARPNESS  6u
#define ROW_STRENGTH   7u
#define ROW_COUNT      6u
#define WID_VALUE_TEXT 0x878u
#define WID_ARROW_R    0xC10u
#define WID_ARROW_L    0xE30u

static const u32 k_row_scale[2] = { 0x3F570A3Du, 0x3F570A3Du };
static const u32 k_row_x[6] = {
    0x42D3C28Fu, 0x43423333u, 0x4383999Au,
    0x43A6199Au, 0x43BEF0A4u, 0x43E170A4u
};
static const u32 k_val_x_slider = 0x422C0000u;
static const u32 k_val_x_box    = 0x41A00000u;
static const u32 k_val_y        = 0x41800000u;
static const u32 k_row_y        = 0x43AE0000u;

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

static void widget_arrows(u32 w, i32 at_min, i32 at_max)
{
    ((void (*)(u32, i32))FN_SET_MODE)(w + WID_ARROW_R, at_max ? 3 : 2);
    ((void (*)(u32, i32))FN_SET_MODE)(w + WID_ARROW_L, at_min ? 3 : 2);
}

static void label_set_text(u32 lb, const char *s)
{
    ((void (*)(u32, const char *))FN_SET_TEXT)(lb, s);
}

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

static i32 effective_sharpness(u32 sel)
{
    i32 v = (sel < NUM_SLOTS) ? lvst->sharpness[sel] : SHARPNESS_NATIVE;
    if (v == SHARPNESS_NATIVE) {
        if (g_native_sharpness != SHARPNESS_NATIVE)
            v = g_native_sharpness;
        else if (lvst->sharpness[0] != (int8_t)SHARPNESS_NATIVE)
            v = lvst->sharpness[0];
        else
            v = 0;
    }
    return clamp_val(v, SHARPNESS_MIN, SHARPNESS_MAX);
}

static int push_sharpness(u32 view, i32 want)
{
    u32 wrapper = *(volatile u32 *)(view + VIEW_WRAPPER);
    i32 style = 0, box = 0, c = 0, s = 0, stock = SHARPNESS_NATIVE;
    if (!lv_ptr_ok(wrapper))
        return -19;
    int rc = ((int (*)(u32, u32, i32 *, i32 *, i32 *, i32 *, i32 *, i32, i32))
              FN_STYLE_GET)(wrapper, view, &style, &box, &c, &s, &stock, 0, 0);
    if (rc != 0)
        return (rc < 0) ? rc : -22;
    if (box > 0)
        return 0;
    if (g_native_sharpness == SHARPNESS_NATIVE) {
        if (lvst->sharpness[0] != (int8_t)SHARPNESS_NATIVE)
            g_native_sharpness = lvst->sharpness[0];
        else if (stock != SHARPNESS_NATIVE)
            g_native_sharpness = clamp_val(stock, SHARPNESS_MIN, SHARPNESS_MAX);
        else
            g_native_sharpness = 0;
        lvst->sharpness[0] = (int8_t)g_native_sharpness;
    }
    if (want == SHARPNESS_NATIVE)
        want = g_native_sharpness;
    want = clamp_val(want, SHARPNESS_MIN, SHARPNESS_MAX);
    rc = ((int (*)(u32, u32, i32, i32, i32, i32, i32))FN_STYLE_SUBMIT)(
        wrapper, view, style, box, c, s, want);
    return (rc != 0) ? -22 : 0;
}

static i32 row_value(u32 sel, u32 row)
{
    const ZvcLookAdjust *a = &lvst->adjust[sel];
    switch (row) {
    case ROW_CONTRAST:   return a->contrast;
    case ROW_HIGHLIGHT:  return a->highlights;
    case ROW_SHADOW:     return a->shadows;
    case ROW_FADE:       return (int8_t)a->fade;
    case ROW_SATURATION: return a->saturation;
    default:             return effective_sharpness(sel);
    }
}

static void label_set_strength(u32 lbl, u32 v)
{
    static const char k_pre[] = "\xE5\xBC\xBA\xE5\xBA\xA6 ";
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
            "\xE5\xAF\xB9\xE6\xAF\x94\xE5\xBA\xA6"); break;
    case ROW_HIGHLIGHT:  label_set_text(lbl + 0x1D8u,
            "\xE9\xAB\x98\xE5\x85\x89"); break;
    case ROW_SHADOW:     label_set_text(lbl + 0x1D8u,
            "\xE9\x98\xB4\xE5\xBD\xB1"); break;
    case ROW_FADE:       label_set_text(lbl + 0x1D8u,
            "\xE9\x80\x80\xE8\x89\xB2"); break;
    case ROW_SATURATION: label_set_text(lbl + 0x1D8u,
            "\xE9\xA5\xB1\xE5\x92\x8C\xE5\xBA\xA6"); break;
    default:             label_set_text(lbl + 0x1D8u,
            "\xE9\x94\x90\xE5\xBA\xA6"); break;
    }
}

static void ensure_defaults(void)
{
    static u32 done;
    if (done)
        return;
    done = 1u;
    for (u32 i = 0; i < NUM_SLOTS; i++) {
        if (lvst->adjust[i].strength10 == 0u)
            lvst->adjust[i].strength10 = 10u;
        if (lvst->saved_adjust[i].strength10 == 0u)
            lvst->saved_adjust[i].strength10 = 10u;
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
        rc = lutsel_kmod_ctrl(ZVC_FD_APPLY, packed, sel);
        if (rc != -16)
            break;
    }
    if (rc == 0)
        lutsel_exif_sync(sel, sel ? &t : 0, effective_sharpness(sel));
    return rc;
}

static void cfg_load_apply(void)
{
    (void)lutsel_cfg_load();
}

static int commit_preview(u32 view)
{
    u32 sel = lvst->preview_sel;
    int apply_rc = 0;
    if (sel < NUM_SLOTS)
        apply_rc = apply_slot(sel, &lvst->adjust[sel]);
    if (sel < NUM_SLOTS) {
        int rc = push_sharpness(view, lvst->sharpness[sel]);
        if (rc < 0 && apply_rc >= 0)
            apply_rc = rc;
    }
    if (apply_rc < 0) {
        /* FL4 APPLY / 锐度失败：不保存记忆、不确认，保留现场供重试或取消。 */
        lvst->last_error = (u32)(-apply_rc);
        return apply_rc;
    }
    if (sel < NUM_SLOTS) {
        int cfg_rc = lutsel_cfg_save(sel);
        if (cfg_rc < 0) {
            lvst->last_error = (u32)(-cfg_rc);
            return cfg_rc;
        }
    }
    for (u32 i = 0; i < NUM_SLOTS; i++) {
        copy_adjust(&lvst->saved_adjust[i], &lvst->adjust[i]);
        lvst->saved_sharpness[i] = lvst->sharpness[i];
    }
    if (sel < NUM_SLOTS)
        lvst->saved_sel = sel;
    lvst->last_error = 0u;
    lvst->confirmed = 1u;
    return 0;
}

static void rollback_preview(u32 view)
{
    for (u32 i = 0; i < NUM_SLOTS; i++) {
        copy_adjust(&lvst->adjust[i], &lvst->saved_adjust[i]);
        lvst->sharpness[i] = lvst->saved_sharpness[i];
    }
    if (lvst->saved_sel < NUM_SLOTS)
        lvst->preview_sel = lvst->saved_sel;
    apply_slot(lvst->saved_sel, &lvst->saved_adjust[lvst->saved_sel]);
    if (lvst->saved_sel < NUM_SLOTS)
        push_sharpness(view, lvst->saved_sharpness[lvst->saved_sel]);
    lvst->last_name_row = 0xFFFFFFFFu;
    g_title_idx = 0xFFFFFFFFu;
}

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

    u32 sel = lvst->preview_sel;
    if (sel >= NUM_SLOTS)
        sel = 0u;
    u32 f = lvst->focus_row;
    u32 key = f | (sel << 8);
    u32 rename = (lvst->last_name_row != key) ? 1u : 0u;
    if (rename)
        lvst->last_name_row = key;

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
        u32 focus = (row == lvst->focus_row) ? 1u : 0u;
        u32 is_box = (row == ROW_HIGHLIGHT || row == ROW_SHADOW || row == ROW_FADE);
        u32 xy[2] = { k_row_x[row - 1u], k_row_y };
        u32 vxy[2] = { is_box ? k_val_x_box : k_val_x_slider, k_val_y };
        widget_show(w, 1);
        widget_scale(w, k_row_scale);
        widget_alpha(w, focus ? 255u : 100u);
        widget_pos(w, xy);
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
            widget_show(lbl, 0);
        } else {
            widget_show(lbl, 1);
            widget_alpha(lbl, 255u);
            if (rename) {
                if (f == ROW_STRENGTH) {
                    u32 sv = (sel < NUM_SLOTS) ? lvst->adjust[sel].strength10 : 10u;
                    label_set_strength(lbl, sv);
                } else if (f >= ROW_CONTRAST && f <= ROW_COUNT)
                    label_set_row_name(lbl, f);
            }
        }
    }
}

static void bump_value(u32 view, i32 delta)
{
    u32 f = lvst->focus_row;
    u32 sel = lvst->preview_sel;
    if (f == 0u || f > ROW_STRENGTH || sel >= NUM_SLOTS)
        return;
    if (f == ROW_STRENGTH) {
        ZvcLookAdjust *a = &lvst->adjust[sel];
        a->strength10 = (uint8_t)clamp_val((i32)a->strength10 + delta, 1, 10);
        apply_slot(sel, a);
    } else if (f >= ROW_CONTRAST && f <= ROW_SATURATION) {
        i32 lo = (f == ROW_FADE) ? 0 : -9;
        i32 v = clamp_val(row_value(sel, f) + delta, lo, 9);
        switch (f) {
        case ROW_CONTRAST:   lvst->adjust[sel].contrast = (int8_t)v; break;
        case ROW_HIGHLIGHT:  lvst->adjust[sel].highlights = (int8_t)v; break;
        case ROW_SHADOW:     lvst->adjust[sel].shadows = (int8_t)v; break;
        case ROW_FADE:       lvst->adjust[sel].fade = (uint8_t)v; break;
        default:             lvst->adjust[sel].saturation = (int8_t)v; break;
        }
        apply_slot(sel, &lvst->adjust[sel]);
    } else if (f == ROW_SHARPNESS) {
        i32 v = clamp_val(effective_sharpness(sel) + delta, SHARPNESS_MIN,
                          SHARPNESS_MAX);
        int rc = push_sharpness(view, v);
        if (rc < 0) {
            lvst->last_error = (u32)(-rc);
            render_adjustments(view);
            return;
        }
        lvst->sharpness[sel] = (int8_t)v;
        lutsel_exif_sync(sel, &lvst->adjust[sel], effective_sharpness(sel));
    } else {
        return;
    }
    lvst->last_name_row = 0xFFFFFFFFu;
    render_adjustments(view);
}

#define BELT_LIST_SCROLL 0x1498u
#define BELT_LIST_SEL   0x1440u
static u32 g_title_follow;
#define WID_NAME_LBL_A 0x01AB1A80u
#define WID_NAME_LBL_B 0xB93B403Bu

static const char *slot_title_name(u32 idx)
{
    if (idx == 0u)
        return "\xE5\x85\xB3\xE9\x97\xAD";
    if (idx < NUM_SLOTS && lvst->names[idx][0] != '\0')
        return (const char *)lvst->names[idx];
    return "\xE8\x87\xAA\xE5\xAE\x9A\xE4\xB9\x89";
}

static const char *slot_title_text(u32 idx)
{
    const char *name = slot_title_name(idx);
    char code[5];
    if (idx == 0u || idx >= NUM_SLOTS)
        return name;
    code[0] = 0;
    {
        u32 j = 0;
        while (j < 4u && g_sel_code[idx][j]) {
            code[j] = g_sel_code[idx][j];
            j++;
        }
        code[j] = 0;
    }
    if (code[0] == '\0')
        return name;
    u32 n = 0;
    while (name[n] && n < LV_NAME_SZ - 1u)
        n++;
    g_title_buf[0] = 0;
    if (n > 0u) {
        u32 m = 0;
        while (m < n && m < sizeof(g_title_buf) - 8u) {
            g_title_buf[m] = name[m];
            m++;
        }
        n = m;
        g_title_buf[n++] = ' ';
    }
    g_title_buf[n++] = '[';
    for (u32 j = 0; j < 4u && code[j]; j++)
        g_title_buf[n++] = code[j];
    g_title_buf[n++] = ']';
    g_title_buf[n] = 0;
    return g_title_buf;
}

static void set_title_to(u32 view, u32 idx)
{
    if (idx >= lvst->num_slots || idx == g_title_idx)
        return;
    const char *name = slot_title_text(idx);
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
        return;
    g_title_idx = idx;
    lvst->vis_dirty = 1u;
}

static u32 current_highlight(u32 view)
{
    u32 belt = *(volatile u32 *)(view + VIEW_BELT);
    u32 util = *(volatile u32 *)(view + VIEW_UTIL);
    if (!lv_ptr_ok(belt))
        belt = 0;
    if (!lv_ptr_ok(util))
        util = 0;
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

/* 将可见高亮槽同步为实际预览/下发槽：标题、preview_sel、FL4/锐度必须始终
 * 指向同一槽，避免“标题显示 NC、实际生效 CC”这类错位。 */
static void apply_selection(u32 view, u32 slot)
{
    {
        int rc = apply_slot(slot, &lvst->adjust[slot]);
        lvst->last_error = (rc < 0) ? (u32)(-rc) : 0u;
    }
    lvst->preview_sel = slot;
    {
        int rc = push_sharpness(view, lvst->sharpness[slot]);
        if (rc < 0 && lvst->last_error == 0u)
            lvst->last_error = (u32)(-rc);
    }
    lvst->last_name_row = 0xFFFFFFFFu;
    g_title_idx = 0xFFFFFFFFu;
    set_title_to(view, slot);
    g_title_follow = 0u;
    render_adjustments(view);
}

static void follow_belt_title(u32 view)
{
    if (lvst->focus_row != 0u || g_title_follow == 0u || (g_align & 1u))
        return;
    if (lvst->num_slots == 0u || lvst->num_slots > NUM_SLOTS)
        return;
    u32 idx = current_highlight(view);
    if (idx == 0xFFFFFFFFu || idx == g_title_idx)
        return;
    if (idx != lvst->preview_sel) {
        /* 高亮已变化但此前 action16 未被采纳（如对齐窗口内被拦截/被原生事件
         * 抢先）：标题跟随必须同时下发并更新 preview_sel，不能只改标题。 */
        apply_selection(view, idx);
        return;
    }
    set_title_to(view, idx);
    g_title_follow = 0u;
}

static int32_t sel_on_action(u32 view, u32 action, u32 param, u32 arg)
{
    (void)param;
    (void)arg;
    if (!lvst->active)
        return 0;
    if (lvst->num_slots == 0u || lvst->num_slots > NUM_SLOTS)
        return 0;
    if (ensure_rw() != 0)
        return 0;
    ensure_defaults();
    const u32 was_aligning = (g_align & 1u) != 0u;
    if (action == 1u || action == 5u || action == 6u || action == 10u ||
        action == 20u || action == 21u)
        g_align = 0u;
    if (action != 0u && lvst->focus_row == 0u && g_title_follow != 0u)
        follow_belt_title(view);

    switch (action) {
    case 0u:
        if (!lv_ptr_ok(*(volatile u32 *)(view + VIEW_UTIL)))
            return 0;
        for (u32 i = 0; i < NUM_SLOTS; i++) {
            lvst->sharpness[i] = (int8_t)SHARPNESS_NATIVE;
            lvst->saved_sharpness[i] = (int8_t)SHARPNESS_NATIVE;
        }
        patch_names();
        cfg_load_apply();
        lvst->focus_row = 0u;
        if (lvst->saved_sel < lvst->num_slots)
            lvst->preview_sel = lvst->saved_sel;
        lvst->vis_dirty = 0u;
        g_align = 1u;
        g_align_base = lvst->diag[0];
        g_pushing = 0u;
        g_close_to_view = 0u;
        g_title_idx = 0xFFFFFFFFu;
        g_title_follow = 0u;
        lvst->last_name_row = 0xFFFFFFFFu;
        return 0;

    case 5u: {
        if (lvst->preview_sel == 0u)
            return 1;
        u32 f = lvst->focus_row;
        f = (f >= ROW_STRENGTH) ? 0u : f + 1u;
        lvst->focus_row = f;
        render_adjustments(view);
        return 1;
    }
    case 6u: {
        u32 f = lvst->focus_row;
        f = (f == 0u) ? ROW_STRENGTH : f - 1u;
        lvst->focus_row = f;
        render_adjustments(view);
        return 1;
    }

    case 10u:
        if (lvst->focus_row == 0u) {
            g_title_follow = 1u;
            g_align = 0u;
        }
        return 0;

    case 20u:
    case 21u:
        if (lvst->focus_row == 0u) {
            lvst->vis_dirty = 1u;
            g_title_follow = 1u;
            return 0;
        }
        bump_value(view, action == 20u ? 1 : -1);
        return 1;

    case 16u: {
        if (g_pushing)
            return 1;
        u32 util = *(volatile u32 *)(view + VIEW_UTIL);
        u32 belt = *(volatile u32 *)(view + VIEW_BELT);
        if (!lv_ptr_ok(util) || !lv_ptr_ok(belt))
            return 1;
        u32 vis = current_highlight(view);
        ((void (*)(u32, u32, u32, u32))FN_BELT_SYNC)(util, belt, 1u, 0u);
        i32 mid = (i32)(int8_t)((u32 (*)(u32))FN_GET_MENU_ID)(util);
        if (lvst->focus_row != 0u)
            return 1;
        if (!lvst->vis_dirty && mid == 0)
            return 1;
        u32 slot = (vis != SLOT_NONE) ? vis : slot_of_menu_id(mid);
        if (slot == SLOT_NONE) {
            ((void (*)(u32, i32))FN_SET_CURSOR)(util, (i32)lvst->preview_sel);
            ((void (*)(u32, u32, u32, u32))FN_BELT_SYNC)(util, belt, 1u, 0u);
            return 1;
        }
        /* 自动对齐完成前不要采用原生视图初始化的默认槽位，否则会把
         * 已保存的 preview_sel 覆盖成错误槽（冷启动首次进入时可见）。 */
        if ((g_align & 1u) != 0u && slot != lvst->preview_sel)
            return 1;
        apply_selection(view, slot);
        return 1;
    }

    case 1u:
        if (lvst->focus_row == 0u && !was_aligning) {
            if (lvst->vis_dirty == 0u) {
                u32 util = *(volatile u32 *)(view + VIEW_UTIL);
                u32 belt = *(volatile u32 *)(view + VIEW_BELT);
                if (lv_ptr_ok(util) && lv_ptr_ok(belt)) {
                    ((void (*)(u32, u32, u32, u32))FN_BELT_SYNC)(util, belt, 1u, 0u);
                    i32 mid = (i32)(int8_t)((u32 (*)(u32))FN_GET_MENU_ID)(util);
                    u32 slot = slot_of_menu_id(mid);
                    if (slot != SLOT_NONE) {
                        lvst->preview_sel = slot;
                        lvst->last_name_row = 0xFFFFFFFFu;
                    }
                }
            } else {
                /* 已发生滚动/标题跟随：提交前以可见高亮为准，防止拦截窗口内
                 * 漏采的 action16 导致按 OK 仍下发旧槽（前一位错位）。 */
                u32 vis = current_highlight(view);
                if (vis != SLOT_NONE) {
                    lvst->preview_sel = vis;
                    lvst->last_name_row = 0xFFFFFFFFu;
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
        /* 提交成功：走库存同链 ViewBase::closeView 关窗，并由 leave 告知核心
         * 停在取景画面（不再合成 MENU 重开第 7 页签）。 */
        g_close_to_view = 1u;
        if (FN_CLOSE_VIEW)
            ((void (*)(u32, u32))FN_CLOSE_VIEW)(view, 0x20u);
        return 1;

    case 15u:
    case 17u:
        if (lvst->focus_row == 0u) {
            g_title_follow = 1u;
            follow_belt_title(view);
        }
        return 0;

    default:
        return 0;
    }
}

static void sel_on_exit(u32 view, u32 a, u32 b, u32 arg)
{
    (void)a;
    (void)b;
    (void)arg;
    if (!lvst->active)
        return;
    if (ensure_rw() != 0)
        return;
    if (!lvst->confirmed)
        rollback_preview(view);
    restore_names();
    lvst->confirmed = 0u;
    lvst->focus_row = 0u;
    g_align = 0u;
    g_title_idx = 0xFFFFFFFFu;
    lvst->last_name_row = 0xFFFFFFFFu;
    /* 退出落点由核心在 VIEW_EXIT 后按模块 leave 返回值统一处理（CLOSE_TO_VIEW
     * 停在取景，其余回第 7 页签）。 */
}

static int32_t sel_on_cursor(u32 view, u32 value, u32 item, u32 arg)
{
    (void)value;
    (void)arg;
    if (!lvst->active)
        return -1;
    if (item == 0u && lvst->focus_row == 0u && g_title_follow != 0u &&
        (g_align & 1u) == 0u)
        follow_belt_title(view);
    if ((g_align & 1u) == 0u || item != 0u)
        return -1;
    if (lvst->diag[0] - g_align_base > ALIGN_MAX_TICKS) {
        g_align = 0u;
        return -1;
    }
    if (lvst->num_slots == 0u || lvst->num_slots > NUM_SLOTS)
        return -1;
    if (lvst->preview_sel >= lvst->num_slots)
        return -1;
    u32 util = *(volatile u32 *)(view + VIEW_UTIL);
    if (!lv_ptr_ok(util))
        return -1;
    ((void (*)(u32, i32))FN_SET_CURSOR)(util, 0x61);
    if ((g_align & 2u) == 0u) {
        u32 belt = *(volatile u32 *)(view + VIEW_BELT);
        g_align |= 2u;
        if (lv_ptr_ok(belt) && !g_pushing) {
            g_pushing = 1u;
            ((void (*)(u32, i32))FN_BELT_LIST_SETSEL)(
                belt + 0x410u, (i32)lvst->preview_sel);
            ((void (*)(u32, i32, i32))FN_GRID_SETSEL)(
                belt + BELT_GRIDLIST, (i32)lvst->preview_sel, 1);
            g_pushing = 0u;
        }
    }
    return (i32)lvst->preview_sel;
}

static int32_t sel_on_render(u32 view, u32 a, u32 b, u32 arg)
{
    (void)a;
    (void)b;
    (void)arg;
    if (!lvst->active)
        return 0;
    if (ensure_rw() != 0)
        return 0;
    render_adjustments(view);
    follow_belt_title(view);
    lvst->diag[0]++;
    if (g_align & 1u) {
        if (lvst->diag[0] - g_align_base >= ALIGN_MAX_TICKS)
            g_align = 0u;
    }
    return 1;
}

void lut_select_hooks_del(void)
{
    (void)a7c_ui_hook_del(A7C_HOOK_VIEW_ACTION, (void *)sel_on_action);
    (void)a7c_ui_hook_del(A7C_HOOK_VIEW_CURSOR, (void *)sel_on_cursor);
    (void)a7c_ui_hook_del(A7C_HOOK_VIEW_RENDER, (void *)sel_on_render);
    (void)a7c_ui_hook_del(A7C_HOOK_VIEW_SETVIS, (void *)sel_on_setvis);
    (void)a7c_ui_hook_del(A7C_HOOK_VIEW_EXIT, (void *)sel_on_exit);
}

int32_t lut_select_enter(ZvcUi *ui)
{
    (void)ui;
    /* 原子注册：任一条失败回滚已注册项（核心 enter 失败不会调用 leave）。 */
    if (a7c_ui_hook_add(A7C_HOOK_VIEW_ACTION, (void *)sel_on_action, 0u) != 0)
        goto fail;
    if (a7c_ui_hook_add(A7C_HOOK_VIEW_CURSOR, (void *)sel_on_cursor, 0u) != 0)
        goto fail;
    if (a7c_ui_hook_add(A7C_HOOK_VIEW_RENDER, (void *)sel_on_render, 0u) != 0)
        goto fail;
    if (a7c_ui_hook_add(A7C_HOOK_VIEW_SETVIS, (void *)sel_on_setvis, 0u) != 0)
        goto fail;
    if (a7c_ui_hook_add(A7C_HOOK_VIEW_EXIT, (void *)sel_on_exit, 0u) != 0)
        goto fail;
    return 1;
fail:
    lut_select_hooks_del();
    return 0;
}
