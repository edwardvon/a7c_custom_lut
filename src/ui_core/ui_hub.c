/* 核心首页 hub（E00）：按 docs/40-UI与菜单/38 §4 四代新菜单风格列出全部注册模块。
 *
 * 纯黑全屏底、左对齐列表、橙色选中行、底部分隔线 + 提示。
 * 布局固定 ZVC_MOD_HUB_PANELS Panel + ZVC_MOD_HUB_LABELS Label 预算
 * （实际使用 5 Panel + 9 Label）。
 * 仅 enter/action 上下文写控件；render 不触碰控件。
 */
#include "ui_internal.h"
#include "a7c_mod_loader.h"
#include "zvc_ui_widget.h"
#include "../zvc_lang.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t i32;

#define HUB_ROWS 6u

enum {
    HP_BG = 0,
    HP_TOP,
    HP_BOT,
    HP_LIST,
    HP_SEL,
    HP_RESERVED0,
    HP_RESERVED1,
    HP_RESERVED2
};

enum {
    HL_TITLE = 0,
    HL_COUNT,
    HL_HINT,
    HL_ROW0,
    HL_ROW1,
    HL_ROW2,
    HL_ROW3,
    HL_ROW4,
    HL_ROW5,
    HL_RESERVED
};

#define HUB_LIST_X   24u
#define HUB_LIST_Y   64u
#define HUB_LIST_W   592u
#define HUB_LIST_H   340u
#define HUB_ROW_H    48u
#define HUB_ROW_STEP 52u

static struct {
    ZvcUiLayer ly;
    ZvcUi *ui;
    void *pool;
    u8 built;
    u32 sel;
    u32 count;
    int32_t touch_row;
    const A7cUiModule *list[A7C_UI_MAX_MODULES];
} g_hub;

static u8 *hub_panel(u32 i)
{
    return (u8 *)(uintptr_t)g_hub.pool + i * ZVC_UI_PANEL_SLOT;
}

static u8 *hub_label(u32 i)
{
    return (u8 *)(uintptr_t)g_hub.pool +
           (u32)ZVC_MOD_HUB_PANELS * ZVC_UI_PANEL_SLOT +
           i * ZVC_UI_LABEL_SLOT;
}

static int hub_id_less(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a < (unsigned char)*b;
}

static void hub_collect(void)
{
    u32 n = 0;
    u32 total = zvc_ui_module_count();
    for (u32 i = 0; i < total; i++) {
        const A7cUiModule *m = zvc_ui_module_at(i);
        if (!m || m == &zvc_mod_hub)
            continue;
        if (!a7c_ui_module_hub_visible(m))
            continue; /* 仅 VIEW 入口（如 LUT选择）只在 page7 直列入口使用 */
        u32 j = n;
        while (j > 0u &&
               (g_hub.list[j - 1u]->order > m->order ||
                (g_hub.list[j - 1u]->order == m->order &&
                 hub_id_less(m->id, g_hub.list[j - 1u]->id)))) {
            g_hub.list[j] = g_hub.list[j - 1u];
            j--;
        }
        g_hub.list[j] = m;
        n++;
        if (n >= (u32)(sizeof(g_hub.list) / sizeof(g_hub.list[0])))
            break;
    }
    g_hub.count = n;
}

static int hub_build(void)
{
    for (u32 i = 0; i < ZVC_MOD_HUB_PANELS; i++) {
        /* 池已清零；逐个构造 Panel。 */
        if (i == HP_BG)
            zvc_ui_panel_init_i(&g_hub.ly, hub_panel(i), 0u, 0u, 640u, 480u,
                                ZVC_UI_COLOR_BG);
        else if (i == HP_TOP)
            zvc_ui_panel_init_i(&g_hub.ly, hub_panel(i), 24u, 52u, 592u, 1u,
                                ZVC_UI_COLOR_DIVIDER);
        else if (i == HP_BOT)
            zvc_ui_panel_init_i(&g_hub.ly, hub_panel(i), 24u, 420u, 592u, 1u,
                                ZVC_UI_COLOR_DIVIDER);
        else if (i == HP_LIST)
            zvc_ui_panel_init_i(&g_hub.ly, hub_panel(i),
                                HUB_LIST_X, HUB_LIST_Y, HUB_LIST_W, HUB_LIST_H,
                                ZVC_UI_COLOR_ROW_BG);
        else if (i == HP_SEL)
            zvc_ui_panel_init_i(&g_hub.ly, hub_panel(i),
                                HUB_LIST_X, HUB_LIST_Y, HUB_LIST_W, HUB_ROW_H,
                                ZVC_UI_COLOR_ACCENT);
        else
            zvc_ui_panel_init_i(&g_hub.ly, hub_panel(i), 0u, 0u, 0u, 0u,
                                ZVC_UI_COLOR_TRANSPARENT);
    }

    if (!zvc_ui_label_init_i(&g_hub.ly, hub_label(HL_TITLE),
                             24u, 12u, 360u, 32u, ZVC_UI_HA_LEFT,
                             a7c_ui_text(ZVC_TXT_HUB_TITLE), 0))
        return 0;
    if (!zvc_ui_label_init_i(&g_hub.ly, hub_label(HL_COUNT),
                             460u, 12u, 156u, 32u, ZVC_UI_HA_RIGHT, "", 0))
        return 0;
    if (!zvc_ui_label_init_i(&g_hub.ly, hub_label(HL_HINT),
                             24u, 430u, 592u, 32u, ZVC_UI_HA_LEFT,
                             a7c_ui_text(ZVC_TXT_HUB_HINT), 0))
        return 0;
    for (u32 i = 0; i < HUB_ROWS; i++) {
        if (!zvc_ui_label_init_i(&g_hub.ly, hub_label(HL_ROW0 + i),
                                 40u, HUB_LIST_Y + i * HUB_ROW_STEP + 8u,
                                 560u, 40u, ZVC_UI_HA_LEFT, "", 0))
            return 0;
    }
    return 1;
}

static char *hub_putu(char *p, u32 v)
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

static u32 hub_top_for(u32 n, u32 sel)
{
    u32 top = 0u;
    if (n > HUB_ROWS) {
        if (sel >= HUB_ROWS)
            top = sel - (HUB_ROWS - 1u);
        if (top > n - HUB_ROWS)
            top = n - HUB_ROWS;
    }
    return top;
}

static void hub_draw(ZvcUi *ui)
{
    (void)ui;
    if (!g_hub.built)
        return;
    hub_collect();
    u32 n = g_hub.count;
    if (g_hub.sel >= n)
        g_hub.sel = n ? n - 1u : 0u;

    u32 top = hub_top_for(n, g_hub.sel);

    if (n) {
        u32 sy = HUB_LIST_Y + (g_hub.sel - top) * HUB_ROW_STEP;
        zvc_ui_panel_rect_i(hub_panel(HP_SEL), HUB_LIST_X, sy,
                            HUB_LIST_W, HUB_ROW_H);
    } else {
        zvc_ui_panel_rect_i(hub_panel(HP_SEL), 0u, 0u, 0u, 0u);
    }

    for (u32 i = 0; i < HUB_ROWS; i++) {
        const char *txt = "";
        if (top + i < n)
            txt = a7c_ui_text(g_hub.list[top + i]->title);
        zvc_ui_label_text(hub_label(HL_ROW0 + i), txt);
    }

    char buf[16];
    char *p = buf;
    if (n) {
        p = hub_putu(p, g_hub.sel + 1u);
        *p++ = '/';
        p = hub_putu(p, n);
    } else {
        p = hub_putu(p, 0u);
        *p++ = '/';
        p = hub_putu(p, 0u);
    }
    *p = 0;
    zvc_ui_label_text(hub_label(HL_COUNT), buf);
}

static int32_t hub_touch(const ZvcUiTouchEvent *ev, uint32_t arg);

static int32_t hub_activate(ZvcUi *ui)
{
    hub_collect();
    if (g_hub.sel >= g_hub.count)
        return 0;
    const A7cUiModule *m = g_hub.list[g_hub.sel];
    if (!m || m == &zvc_mod_hub)
        return 0;
    (void)a7c_ui_hook_del(A7C_HOOK_TOUCH, (void *)hub_touch);
    zvc_ui_layer_hide(g_hub.ly.layer);
    if (!zvc_ui_launch(ui, m)) {
        zvc_ui_layer_show(g_hub.ly.layer);
        (void)a7c_ui_hook_add(A7C_HOOK_TOUCH, (void *)hub_touch, 0u);
        return 0;
    }
    return 1;
}

static int32_t hub_touch(const ZvcUiTouchEvent *ev, uint32_t arg)
{
    (void)arg;
    if (!ev || !g_hub.built || !g_hub.ui)
        return 0;
    hub_collect();
    u32 n = g_hub.count;
    if (!n)
        return 0;
    if (g_hub.sel >= n)
        g_hub.sel = n - 1u;
    u32 top = hub_top_for(n, g_hub.sel);

    if (ev->phase == ZVC_UI_TOUCH_DOWN) {
        if (ev->x >= (int16_t)HUB_LIST_X &&
            ev->x < (int16_t)(HUB_LIST_X + HUB_LIST_W) &&
            ev->y >= (int16_t)HUB_LIST_Y &&
            ev->y < (int16_t)(HUB_LIST_Y + HUB_ROWS * HUB_ROW_STEP)) {
            u32 row = (u32)(ev->y - (int16_t)HUB_LIST_Y) / HUB_ROW_STEP;
            if (row < HUB_ROWS && top + row < n) {
                g_hub.sel = top + row;
                g_hub.touch_row = (int32_t)g_hub.sel;
                hub_draw(g_hub.ui);
                return 1;
            }
        }
        g_hub.touch_row = -1;
        return 0;
    }
    if (ev->phase == ZVC_UI_TOUCH_MOVE)
        return g_hub.touch_row >= 0 ? 1 : 0;
    if (ev->phase == ZVC_UI_TOUCH_CANCEL) {
        g_hub.touch_row = -1;
        return 0;
    }
    if (ev->phase != ZVC_UI_TOUCH_UP)
        return 0;

    int32_t dx = (int32_t)ev->x - (int32_t)ev->sx;
    int32_t dy = (int32_t)ev->y - (int32_t)ev->sy;
    int32_t adx = dx < 0 ? -dx : dx;
    int32_t ady = dy < 0 ? -dy : dy;
    if (ev->flags & ZVC_UI_TOUCH_FLAG_MOVED) {
        g_hub.touch_row = -1;
        if (ady >= 36 && ady > adx) {
            if (dy < 0) {
                if (g_hub.sel + 1u < n)
                    g_hub.sel++;
            } else {
                if (g_hub.sel > 0u)
                    g_hub.sel--;
            }
            hub_draw(g_hub.ui);
        }
        return 1;
    }
    int32_t tr = g_hub.touch_row;
    g_hub.touch_row = -1;
    if (tr >= 0 && (u32)tr == g_hub.sel) {
        (void)hub_activate(g_hub.ui);
        return 1;
    }
    return 0;
}

static int32_t hub_enter(ZvcUi *ui, uint32_t route)
{
    (void)route;
    (void)a7c_ui_modules_ensure_loaded();
    if (!g_hub.built) {
        void *pool = zvc_ui_pool(ui, ZVC_UI_BYTES(ZVC_MOD_HUB_PANELS,
                                                  ZVC_MOD_HUB_LABELS));
        if (!pool)
            return 0;
        g_hub.pool = pool;
        if (!zvc_ui_layer_new(&g_hub.ly, "zvc_hub", 1))
            return 0;
        if (!hub_build())
            return 0;
        g_hub.built = 1u;
    }
    g_hub.sel = 0u;
    g_hub.ui = ui;
    g_hub.touch_row = -1;
    zvc_ui_layer_show(g_hub.ly.layer);
    (void)a7c_ui_hook_add(A7C_HOOK_TOUCH, (void *)hub_touch, 0u);
    return 1;
}

static int32_t hub_action(ZvcUi *ui, ZvcUiKey key)
{
    switch (key) {
    case ZVC_UI_KEY_UP:
        if (g_hub.sel > 0u) {
            g_hub.sel--;
            hub_draw(ui);
        }
        return 1;
    case ZVC_UI_KEY_DOWN:
        hub_collect();
        if (g_hub.sel + 1u < g_hub.count) {
            g_hub.sel++;
            hub_draw(ui);
        }
        return 1;
    case ZVC_UI_KEY_OK:
        (void)hub_activate(ui);
        return 1;
    case ZVC_UI_KEY_LEFT:
    case ZVC_UI_KEY_RIGHT:
    case ZVC_UI_KEY_DIAL:
        return 1;
    case ZVC_UI_KEY_REFRESH:
        hub_draw(ui);
        return 1;
    default:
        return 0;
    }
}

static int32_t hub_leave(ZvcUi *ui)
{
    (void)ui;
    (void)a7c_ui_hook_del(A7C_HOOK_TOUCH, (void *)hub_touch);
    g_hub.touch_row = -1;
    if (g_hub.built)
        zvc_ui_layer_hide(g_hub.ly.layer);
    return (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7;
}

const A7cUiModule zvc_mod_hub = {
    .struct_size = (uint32_t)sizeof(A7cUiModule),
    .id = "hub",
    .title = ZVC_TXT_HUB_TITLE,
    .route = ZVC_MOD_HUB_ROUTE,
    .kind = (uint32_t)ZVC_UI_KIND_PAGE,
    .panel_budget = (uint16_t)ZVC_MOD_HUB_PANELS,
    .label_budget = (uint16_t)ZVC_MOD_HUB_LABELS,
    .order = 0,
    .enter = hub_enter,
    .action = hub_action,
    .draw = hub_draw,
    .leave = hub_leave,
};
A7C_UI_MODULE_REGISTER(zvc_mod_hub);
