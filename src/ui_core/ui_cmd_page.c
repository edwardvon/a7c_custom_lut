/* 核心通用命令页（ZVC_UI_KIND_CMD，2026-12-18）：模块只声明 a7c_mod_cmds，
 * 渲染/按键/返回第 7 页签全部由核心此处统一实现，不占用模块控件池预算。 */
#include "ui_internal.h"
#include "zvc_ui_widget.h"
#include "../zvc_lang.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t i32;

#define CMD_PANEL_N ZVC_CMD_PANELS
#define CMD_LABEL_N ZVC_CMD_LABELS
#define CMD_ROWS    6u

enum {
    CP_BG = 0,
    CP_TOP,
    CP_BOT,
    CP_LIST,
    CP_SEL
};

enum {
    CL_TITLE = 0,
    CL_HINT,
    CL_ROW0_T = 2,
    CL_ROW0_V = 8,
    CL_END = 14
};

#define CMD_LIST_X   24u
#define CMD_LIST_Y   64u
#define CMD_LIST_W   592u
#define CMD_LIST_H   340u
#define CMD_ROW_H    48u
#define CMD_ROW_STEP 52u

/* 槽位只保存模块声明表指针 + 排序下标（模块装载期间镜像常驻），
 * 不再深拷贝 A7cCmdDef/A7cCmdItem，省去 16×744 B 常驻 BSS。 */
typedef struct {
    const A7cUiModule *owner;
    const A7cCmdDef *def;
    u32 count;
    u8 order[A7C_CMD_MAX_ITEMS]; /* 按 def->items[i].order 稳定升序 */
} CmdSlot;

static CmdSlot g_cmd_slots[A7C_UI_MAX_MODULES];
static const A7cUiModule *g_cmd_target;

static struct {
    ZvcUiLayer ly;
    ZvcUi *ui;
    void *pool;
    u8 built;
    u32 sel;
    int32_t touch_row;
} g_cmd;

static int32_t cmd_action(ZvcUi *ui, ZvcUiKey key);
static int32_t cmd_touch(const ZvcUiTouchEvent *ev, uint32_t arg);

static int cmd_in_image(u32 p, u32 len, u32 base, u32 span)
{
    if (!p || p < base)
        return 0;
    u32 d = p - base;
    return d < span && len <= span - d;
}

static const A7cCmdItem *cmd_slot_item(const CmdSlot *s, u32 pos)
{
    if (!s || !s->def || pos >= s->count)
        return 0;
    return &s->def->items[s->order[pos]];
}

static CmdSlot *cmd_slot_of(const A7cUiModule *m)
{
    if (!m)
        return 0;
    for (u32 i = 0; i < A7C_UI_MAX_MODULES; i++) {
        if (g_cmd_slots[i].owner == m && g_cmd_slots[i].count > 0u)
            return &g_cmd_slots[i];
    }
    return 0;
}

int32_t a7c_ui_cmd_register(const A7cUiModule *m, const A7cCmdDef *def,
                            uint32_t base, uint32_t span)
{
    if (!m || !def || !base || !span)
        return (int32_t)A7C_MOD_FAIL_CMD;
    if (m->kind != (uint32_t)ZVC_UI_KIND_CMD)
        return (int32_t)A7C_MOD_FAIL_CMD;
    u32 daddr = (u32)(uintptr_t)def;
    if (!cmd_in_image(daddr, (u32)sizeof(A7cCmdDef), base, span))
        return (int32_t)A7C_MOD_FAIL_CMD;
    u32 count = def->count;
    if (count == 0u || count > A7C_CMD_MAX_ITEMS)
        return (int32_t)A7C_MOD_FAIL_CMD;
    a7c_ui_cmd_remove(m);
    CmdSlot *slot = 0;
    for (u32 i = 0; i < A7C_UI_MAX_MODULES; i++) {
        if (!g_cmd_slots[i].owner) {
            slot = &g_cmd_slots[i];
            break;
        }
    }
    if (!slot)
        return (int32_t)A7C_MOD_FAIL_NOMEM;
    slot->owner = m;
    slot->def = def;
    slot->count = count;
    for (u32 i = 0; i < count; i++) {
        const A7cCmdItem *it = &def->items[i];
        if (it->type > A7C_CMD_CYCLE) {
            slot->owner = 0;
            slot->def = 0;
            slot->count = 0;
            return (int32_t)A7C_MOD_FAIL_CMD;
        }
        u32 gp = (u32)(uintptr_t)it->get;
        u32 sp = (u32)(uintptr_t)it->set;
        if (gp && !cmd_in_image(gp & ~1u, 2u, base, span)) {
            slot->owner = 0;
            slot->def = 0;
            slot->count = 0;
            return (int32_t)A7C_MOD_FAIL_CMD;
        }
        if (sp && !cmd_in_image(sp & ~1u, 2u, base, span)) {
            slot->owner = 0;
            slot->def = 0;
            slot->count = 0;
            return (int32_t)A7C_MOD_FAIL_CMD;
        }
        if (it->type == A7C_CMD_TOGGLE && (!gp || !sp)) {
            slot->owner = 0;
            slot->def = 0;
            slot->count = 0;
            return (int32_t)A7C_MOD_FAIL_CMD;
        }
        if (it->type == A7C_CMD_ACTION && !sp) {
            slot->owner = 0;
            slot->def = 0;
            slot->count = 0;
            return (int32_t)A7C_MOD_FAIL_CMD;
        }
        if (it->type == A7C_CMD_CYCLE) {
            if (!gp || !sp || it->option_count == 0u ||
                it->option_count > A7C_CMD_MAX_OPTIONS ||
                !it->option_titles) {
                slot->owner = 0;
                slot->def = 0;
                slot->count = 0;
                return (int32_t)A7C_MOD_FAIL_CMD;
            }
            u32 op = (u32)(uintptr_t)it->option_titles;
            if ((op & 3u) != 0u ||
                !cmd_in_image(op, it->option_count * 4u, base, span)) {
                slot->owner = 0;
                slot->def = 0;
                slot->count = 0;
                return (int32_t)A7C_MOD_FAIL_CMD;
            }
        }
    }
    /* 只排下标：按 order 稳定升序（同序保持声明顺序）。 */
    for (u32 i = 0; i < count; i++)
        slot->order[i] = (u8)i;
    for (u32 i = 1u; i < count; i++) {
        u8 key = slot->order[i];
        i32 key_order = def->items[key].order;
        u32 j = i;
        while (j > 0u && def->items[slot->order[j - 1u]].order > key_order) {
            slot->order[j] = slot->order[j - 1u];
            j--;
        }
        slot->order[j] = key;
    }
    return 0;
}

void a7c_ui_cmd_remove(const A7cUiModule *m)
{
    if (!m)
        return;
    for (u32 i = 0; i < A7C_UI_MAX_MODULES; i++) {
        if (g_cmd_slots[i].owner == m) {
            g_cmd_slots[i].owner = 0;
            g_cmd_slots[i].def = 0;
            g_cmd_slots[i].count = 0u;
            return;
        }
    }
}

uint32_t a7c_ui_cmd_count(const A7cUiModule *m)
{
    CmdSlot *s = cmd_slot_of(m);
    return s ? s->count : 0u;
}

int32_t a7c_ui_cmd_activate(const A7cUiModule *m)
{
    if (!m) {
        g_cmd_target = 0; /* NULL = 清空当前目标（enter 失败回滚） */
        return 0;
    }
    if (!cmd_slot_of(m))
        return -1;
    g_cmd_target = m;
    return 0;
}

static u8 *cmd_panel(u32 i)
{
    return (u8 *)(uintptr_t)g_cmd.pool + i * ZVC_UI_PANEL_SLOT;
}

static u8 *cmd_label(u32 i)
{
    return (u8 *)(uintptr_t)g_cmd.pool +
           CMD_PANEL_N * ZVC_UI_PANEL_SLOT + i * ZVC_UI_LABEL_SLOT;
}

static int cmd_build(void)
{
    for (u32 i = 0; i < CMD_PANEL_N; i++) {
        if (i == CP_BG)
            zvc_ui_panel_init_i(&g_cmd.ly, cmd_panel(i), 0u, 0u, 640u, 480u,
                                ZVC_UI_COLOR_BG);
        else if (i == CP_TOP)
            zvc_ui_panel_init_i(&g_cmd.ly, cmd_panel(i), 24u, 52u, 592u, 1u,
                                ZVC_UI_COLOR_DIVIDER);
        else if (i == CP_BOT)
            zvc_ui_panel_init_i(&g_cmd.ly, cmd_panel(i), 24u, 420u, 592u, 1u,
                                ZVC_UI_COLOR_DIVIDER);
        else if (i == CP_LIST)
            zvc_ui_panel_init_i(&g_cmd.ly, cmd_panel(i), CMD_LIST_X,
                                CMD_LIST_Y, CMD_LIST_W, CMD_LIST_H,
                                ZVC_UI_COLOR_ROW_BG);
        else
            zvc_ui_panel_init_i(&g_cmd.ly, cmd_panel(i), CMD_LIST_X,
                                CMD_LIST_Y, CMD_LIST_W, CMD_ROW_H,
                                ZVC_UI_COLOR_ACCENT);
    }
    if (!zvc_ui_label_init_i(&g_cmd.ly, cmd_label(CL_TITLE), 24u, 12u, 360u,
                             32u, ZVC_UI_HA_LEFT, "", 0))
        return 0;
    if (!zvc_ui_label_init_i(&g_cmd.ly, cmd_label(CL_HINT), 24u, 430u, 592u,
                             32u, ZVC_UI_HA_LEFT,
                             a7c_ui_text(ZVC_TXT_HUB_HINT), 0))
        return 0;
    for (u32 i = 0; i < CMD_ROWS; i++) {
        u32 y = CMD_LIST_Y + i * CMD_ROW_STEP + 8u;
        if (!zvc_ui_label_init_i(&g_cmd.ly, cmd_label(CL_ROW0_T + i), 40u, y,
                                 380u, 40u, ZVC_UI_HA_LEFT, "", 0))
            return 0;
        if (!zvc_ui_label_init_i(&g_cmd.ly, cmd_label(CL_ROW0_V + i), 420u, y,
                                 180u, 40u, ZVC_UI_HA_RIGHT, "", 0))
            return 0;
    }
    return 1;
}

static void cmd_value_text(const A7cCmdItem *it, const char **out)
{
    *out = "";
    if (!it)
        return;
    if (it->type == A7C_CMD_TOGGLE) {
        u32 v = it->get ? it->get(it->id) : 0u;
        *out = a7c_ui_text(v ? ZVC_TXT_LCD_ON : ZVC_TXT_LCD_OFF);
    } else if (it->type == A7C_CMD_CYCLE) {
        u32 cur = it->get ? it->get(it->id) : 0u;
        if (cur < it->option_count) {
            u32 tid = it->option_titles[cur];
            if (a7c_ui_title_valid(tid))
                *out = a7c_ui_text(tid);
        }
    }
}

static u32 cmd_top_for(u32 n, u32 sel)
{
    u32 top = 0u;
    if (n > CMD_ROWS) {
        if (sel >= CMD_ROWS)
            top = sel - (CMD_ROWS - 1u);
        if (top > n - CMD_ROWS)
            top = n - CMD_ROWS;
    }
    return top;
}

static void cmd_draw(ZvcUi *ui)
{
    (void)ui;
    if (!g_cmd.built)
        return;
    CmdSlot *slot = cmd_slot_of(g_cmd_target);
    if (!slot)
        return;
    u32 n = slot->count;
    if (g_cmd.sel >= n)
        g_cmd.sel = n - 1u;
    u32 top = cmd_top_for(n, g_cmd.sel);
    if (n) {
        u32 sy = CMD_LIST_Y + (g_cmd.sel - top) * CMD_ROW_STEP;
        zvc_ui_panel_rect_i(cmd_panel(CP_SEL), CMD_LIST_X, sy, CMD_LIST_W,
                            CMD_ROW_H);
    } else {
        zvc_ui_panel_rect_i(cmd_panel(CP_SEL), 0u, 0u, 0u, 0u);
    }
    const A7cUiModule *tgt = g_cmd_target;
    if (tgt)
        a7c_ui_owner_enter(tgt);
    if (tgt && a7c_ui_title_valid(tgt->title))
        zvc_ui_label_text(cmd_label(CL_TITLE),
                          a7c_ui_text(tgt->title));
    for (u32 i = 0; i < CMD_ROWS; i++) {
        const char *tt = "";
        const char *vt = "";
        if (top + i < n) {
            const A7cCmdItem *it = cmd_slot_item(slot, top + i);
            if (it && a7c_ui_title_valid(it->title))
                tt = a7c_ui_text(it->title);
            cmd_value_text(it, &vt);
        }
        zvc_ui_label_text(cmd_label(CL_ROW0_T + i), tt);
        zvc_ui_label_text(cmd_label(CL_ROW0_V + i), vt);
    }
    if (tgt)
        a7c_ui_owner_leave();
}

static int32_t cmd_enter(ZvcUi *ui, uint32_t route)
{
    (void)route;
    if (!cmd_slot_of(g_cmd_target))
        return 0;
    if (!g_cmd.built) {
        /* 走核心统一 owner 控件池记账（owner=命令页伪模块，预算 5+14 已计入
         * ZVC_UI_MAX_* 预留，不再绕过 g_pool_total 直接分配）。 */
        void *pool = zvc_ui_pool(ui, ZVC_UI_BYTES(CMD_PANEL_N, CMD_LABEL_N));
        if (!pool)
            return 0;
        g_cmd.pool = pool;
        if (!zvc_ui_layer_new(&g_cmd.ly, "zvc_cmd", 1))
            return 0;
        if (!cmd_build())
            return 0;
        g_cmd.built = 1u;
    }
    g_cmd.sel = 0u;
    g_cmd.ui = ui;
    g_cmd.touch_row = -1;
    zvc_ui_layer_show(g_cmd.ly.layer);
    (void)a7c_ui_hook_add(A7C_HOOK_TOUCH, (void *)cmd_touch, 0u);
    return 1;
}

static int32_t cmd_action(ZvcUi *ui, ZvcUiKey key)
{
    CmdSlot *slot = cmd_slot_of(g_cmd_target);
    if (!slot)
        return 0;
    switch (key) {
    case ZVC_UI_KEY_UP:
        if (g_cmd.sel > 0u) {
            g_cmd.sel--;
            cmd_draw(ui);
        }
        return 1;
    case ZVC_UI_KEY_DOWN:
        if (g_cmd.sel + 1u < slot->count) {
            g_cmd.sel++;
            cmd_draw(ui);
        }
        return 1;
    case ZVC_UI_KEY_LEFT:
    case ZVC_UI_KEY_RIGHT:
    case ZVC_UI_KEY_OK: {
        if (g_cmd.sel >= slot->count)
            return 1;
        const A7cCmdItem *it = cmd_slot_item(slot, g_cmd.sel);
        if (!it)
            return 1;
        a7c_ui_owner_enter(g_cmd_target);
        if (it->type == A7C_CMD_TOGGLE) {
            u32 cur = it->get ? it->get(it->id) : 0u;
            if (it->set)
                (void)it->set(it->id, cur ? 0u : 1u);
        } else if (it->type == A7C_CMD_CYCLE) {
            if (it->get && it->set && it->option_count) {
                u32 n = it->option_count;
                u32 cur = it->get(it->id);
                if (cur >= n)
                    cur = 0u;
                if (key == ZVC_UI_KEY_OK) {
                    (void)it->set(it->id, cur);
                } else {
                    u32 next;
                    if (key == ZVC_UI_KEY_RIGHT) {
                        next = cur + 1u;
                        if (next >= n)
                            next = 0u;
                    } else {
                        next = cur ? (cur - 1u) : (n - 1u);
                    }
                    (void)it->set(it->id, next);
                }
            }
        } else if (it->type == A7C_CMD_ACTION) {
            if (key == ZVC_UI_KEY_OK && it->set)
                (void)it->set(it->id, 1u);
        }
        a7c_ui_owner_leave();
        cmd_draw(ui);
        return 1;
    }
    case ZVC_UI_KEY_REFRESH:
        cmd_draw(ui);
        return 1;
    default:
        return 0;
    }
}

static int32_t cmd_touch(const ZvcUiTouchEvent *ev, uint32_t arg)
{
    (void)arg;
    if (!ev || !g_cmd.built || !g_cmd.ui)
        return 0;
    CmdSlot *slot = cmd_slot_of(g_cmd_target);
    if (!slot)
        return 0;
    u32 n = slot->count;
    if (!n)
        return 0;
    if (g_cmd.sel >= n)
        g_cmd.sel = n - 1u;
    u32 top = cmd_top_for(n, g_cmd.sel);

    if (ev->phase == ZVC_UI_TOUCH_DOWN) {
        if (ev->x >= (int16_t)CMD_LIST_X &&
            ev->x < (int16_t)(CMD_LIST_X + CMD_LIST_W) &&
            ev->y >= (int16_t)CMD_LIST_Y &&
            ev->y < (int16_t)(CMD_LIST_Y + CMD_ROWS * CMD_ROW_STEP)) {
            u32 row = (u32)(ev->y - (int16_t)CMD_LIST_Y) / CMD_ROW_STEP;
            if (row < CMD_ROWS && top + row < n) {
                g_cmd.sel = top + row;
                g_cmd.touch_row = (int32_t)g_cmd.sel;
                cmd_draw(g_cmd.ui);
                return 1;
            }
        }
        g_cmd.touch_row = -1;
        return 0;
    }
    if (ev->phase == ZVC_UI_TOUCH_MOVE)
        return g_cmd.touch_row >= 0 ? 1 : 0;
    if (ev->phase == ZVC_UI_TOUCH_CANCEL) {
        g_cmd.touch_row = -1;
        return 0;
    }
    if (ev->phase != ZVC_UI_TOUCH_UP)
        return 0;

    int32_t dx = (int32_t)ev->x - (int32_t)ev->sx;
    int32_t dy = (int32_t)ev->y - (int32_t)ev->sy;
    int32_t adx = dx < 0 ? -dx : dx;
    int32_t ady = dy < 0 ? -dy : dy;
    if (ev->flags & ZVC_UI_TOUCH_FLAG_MOVED) {
        g_cmd.touch_row = -1;
        if (ady >= 36 && ady > adx) {
            if (dy < 0) {
                if (g_cmd.sel + 1u < n)
                    g_cmd.sel++;
            } else {
                if (g_cmd.sel > 0u)
                    g_cmd.sel--;
            }
            cmd_draw(g_cmd.ui);
        }
        return 1;
    }
    int32_t tr = g_cmd.touch_row;
    g_cmd.touch_row = -1;
    if (tr >= 0 && (u32)tr == g_cmd.sel) {
        (void)cmd_action(g_cmd.ui, ZVC_UI_KEY_OK);
        return 1;
    }
    return 0;
}

static int32_t cmd_leave(ZvcUi *ui)
{
    (void)ui;
    (void)a7c_ui_hook_del(A7C_HOOK_TOUCH, (void *)cmd_touch);
    g_cmd.touch_row = -1;
    if (g_cmd.built)
        zvc_ui_layer_hide(g_cmd.ly.layer);
    g_cmd_target = 0;
    return (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7;
}

/* 非 const 定义：避免离线门禁把它当作需要注册的模块描述符；仅作核心内部
 * 命令页的 A7cUiModule 适配壳（不进入链接段/注册表）。 */
static A7cUiModule g_cmd_page_mod = {
    .struct_size = (uint32_t)sizeof(A7cUiModule),
    .id = "cmd_page",
    .title = 0u,
    .route = 0u,
    .kind = (uint32_t)ZVC_UI_KIND_PAGE,
    .panel_budget = (uint16_t)ZVC_CMD_PANELS,
    .label_budget = (uint16_t)ZVC_CMD_LABELS,
    .order = 0,
    .enter = cmd_enter,
    .action = cmd_action,
    .draw = cmd_draw,
    .leave = cmd_leave,
};

const A7cUiModule *a7c_ui_cmd_page_module(void)
{
    return &g_cmd_page_mod;
}

const A7cUiModule *a7c_ui_cmd_page_target(void)
{
    return g_cmd_target;
}
