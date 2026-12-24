/* LCD 校准独立 HUD（原厂 libObj 原生 UI 接口，纯 RAM）。
 *
 * 视觉按 docs/40-UI与菜单/38 四代新菜单语言：纯黑/白/橙、硬边扁平、不铺全屏底；
 * 取景/回放中央区域不遮挡，只画左上状态块与底部 8 格参数条。
 * 交互按 docs/archive/85-UI菜单方案旧稿/39：上下移动焦点（开关/预设/恢复/8 轴），左右直接调值，
 * 取消编辑态与 OK 嵌套；恢复原厂二次确认；MENU 退出 HUD 且校准保持生效。
 *
 * 按键来源：
 *   - 宿主管理模式（view 0x20）内：lv_on_action → lcd_hud_host_action() 兜底；
 *   - 跨视图（取景/回放）：首次进入 HUD 时对 libObj EventManager::push 入口做
 *     可逆 8 B 跳板 hook（原字节保存在安装代码中，收到非 HUD 键原样重放）。
 */
#include "lcd_hud.h"
#include "lcd_cal.h"
#include "lcd_a7c.h"
#include "../../ui_core/a7c_ui_mod.h"
#include "../../ui_core/zvc_ui_widget.h"
#include "../../zvc_lang.h"

/* v7 通用服务依赖：SD 卡 Fsys 原语（校准参数持久化到 B:/7CM/LCDCAL.CFG）。 */
#define A7C_UI_MOD_SERVICES {{A7C_UI_SVC_SD, 1u}}

typedef int32_t i32;
typedef uint32_t u32;
typedef uint8_t u8;
typedef uint16_t u16;

/* ---------------- raw syscalls ---------------- */
static long hud_sys3(long nr, long a, long b, long c)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r7 __asm__("r7") = nr;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return r0;
}

static long hud_sys4(long nr, long a, long b, long c, long d)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r7 __asm__("r7") = nr;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r7) : "memory");
    return r0;
}

static void hud_cacheflush(u32 start, u32 end)
{
    register long r0 __asm__("r0") = (long)start;
    register long r1 __asm__("r1") = (long)end;
    register long r2 __asm__("r2") = 0;
    register long r7 __asm__("r7") = 0x0f0002L; /* __ARM_NR_cacheflush */
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
}

/* libObj 原生 UI 原语见 ../ui_core/zvc_ui_widget.h（地址常量唯一出处）。 */

#define HUD_PANELS 10u
#define HUD_LABELS 16u
#define HUD_BYTES  (HUD_PANELS * ZVC_UI_PANEL_SLOT + HUD_LABELS * ZVC_UI_LABEL_SLOT)

/* 面板索引 */
enum {
    HP_TOPBG = 0,
    HP_LISTBG,
    HP_ROWHL,
    HP_TRACK,
    HP_FILL,
    HP_TICK,
    HP_HINTBG,
    HP_RESERVED,
};
/* 标签索引（左列 11 行：开关/预设/恢复/8 轴） */
enum {
    HL_TITLE = 0,
    HL_STATUS,
    HL_ROW0,
    HL_ROW1,
    HL_ROW2,
    HL_ROW3,
    HL_ROW4,
    HL_ROW5,
    HL_ROW6,
    HL_ROW7,
    HL_ROW8,
    HL_ROW9,
    HL_ROW10,
    HL_HINT,
    HL_VALUE,
    HL_RESERVED,
};

#define HUD_LIST_X     8u
#define HUD_LIST_W     212u
#define HUD_ROW_Y0     60u
#define HUD_ROW_STEP   34u
#define HUD_ROW_H      32u
#define HUD_ROW_COUNT  11u

static u32 g_hud_mem;
static ZvcUiLayer g_hud_layer;
static u32 g_hud_ui_state;

/* ---------------- LCD 校准状态 ---------------- */
static ZvcLcdSettings g_lcd = { .enabled = 0u, .active = 2u };
static u32 g_lcd_ok;
static u8 g_guard_hooked;
static u8 g_guard_miss;
static u8 g_reapply_used;
static volatile u8 g_reapply_window; /* 按键后短暂检测窗口（帧数），稳态为 0 */

enum {
    HUD_NOTE_NONE = 0,
    HUD_NOTE_APPLIED,
    HUD_NOTE_OFF,
    HUD_NOTE_RESTORED,
    HUD_NOTE_UNAVAIL,
    HUD_NOTE_RO,
    HUD_NOTE_FAIL,
};

/* focus：0 开关 / 1 预设 / 2 恢复 / 3..10 八轴 */
#define HUD_FOCUS_MAX 10u
#define HUD_FOCUS_SWITCH 0u
#define HUD_FOCUS_PRESET 1u
#define HUD_FOCUS_RESTORE 2u
#define HUD_FOCUS_AXIS0 3u

typedef struct {
    u8 active;
    u8 host;
    u8 focus;
    u8 pending;
    u8 browse;
    u8 playback;
    u8 hidden;
    u8 preset;
    u8 notice;
    u8 hook_state;
    u8 pump_state;
    u8 trace;
    u8 draw_pending;
    u8 ui_show_pending;
    u8 ui_hide_pending;
    u8 sd_loaded;
    u8 save_dirty;
    u8 save_wait;
    u16 cons_mask;
} HudState;

static HudState g_hud = { .focus = HUD_FOCUS_AXIS0 };

/* 校准参数持久化：SD 卡 B:/7CM/LCDCAL.CFG，60 B 标准 wire 格式 + 1 B 预设序号。 */
#define HUD_SD_PATH      "B:/7CM/LCDCAL.CFG"
#define HUD_SD_SIZE      (ZVC_LCD_FILE_BYTES + 1u)
#define HUD_SAVE_SETTLE  18u /* 连续调值停手约 0.6 s 后落盘（泵每帧一次） */
static const A7cUiSdVt *g_hud_sd;
static u8 g_hud_sd_buf[HUD_SD_SIZE];
static ZvcLcdSettings g_hud_sd_tmp;

static void hud_sd_save(void);
static void hud_mark_dirty(void);

/* 按键索引（consumed mask 位） */
enum { HK_OK = 0, HK_UP, HK_DOWN, HK_RIGHT, HK_LEFT, HK_MENU };

/* 事件 ID（libObj Event::Event(id,4,1)；按下尾 2 / 释放尾 1） */
#define KEY_OK_P    0x15010042u
#define KEY_OK_R    0x15010041u
#define KEY_UP_P    0x15010052u
#define KEY_UP_R    0x15010051u
#define KEY_DOWN_P  0x15010062u
#define KEY_DOWN_R  0x15010061u
#define KEY_RIGHT_P 0x15010072u
#define KEY_RIGHT_R 0x15010071u
#define KEY_LEFT_P  0x15010082u
#define KEY_LEFT_R  0x15010081u
#define KEY_MENU_P  0x150100f2u
#define KEY_MENU_R  0x150100f1u

/* 回放键按下事件 ID（进入/退出回放视图）：真机 trace 确认 0x150100d2
 * （按/放 d2/d1）。两态：回放键按下只观察不消费（由原厂切入/退出回放），
 * 进入回放自动切浏览态（方向键归原厂回放）；回放中按 OK 在两态间切换。 */
#ifndef ZVC_HUD_KEY_PLAYBACK
#define ZVC_HUD_KEY_PLAYBACK 0x150100d2u
#endif

/* ---------------- 小工具 ---------------- */
static char *hud_put(char *p, const char *s)
{
    while (*s)
        *p++ = *s++;
    return p;
}

static char *hud_putu(char *p, u32 v)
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

static char *hud_puts(char *p, i32 v)
{
    if (v < 0) {
        *p++ = '-';
        return hud_putu(p, (u32)(-v));
    }
    if (v > 0)
        *p++ = '+';
    return hud_putu(p, (u32)v);
}

/* ---------------- UI 控件操作（经核心原语） ---------------- */
static u8 *hud_panel(u32 i)
{
    return (u8 *)(uintptr_t)(g_hud_mem + i * ZVC_UI_PANEL_SLOT);
}

static u8 *hud_label(u32 i)
{
    return (u8 *)(uintptr_t)(g_hud_mem + HUD_PANELS * ZVC_UI_PANEL_SLOT +
                             i * ZVC_UI_LABEL_SLOT);
}

static void hud_panel_col(u32 i, ZvcUiColor c)
{
    zvc_ui_panel_color(hud_panel(i), c);
}

static void hud_panel_rect(u32 i, u32 x, u32 y, u32 w, u32 h)
{
    zvc_ui_panel_rect_i(hud_panel(i), x, y, w, h);
}

static void hud_panel_new(u32 i, u32 x, u32 y, u32 w, u32 h, ZvcUiColor c)
{
    zvc_ui_panel_init_i(&g_hud_layer, hud_panel(i), x, y, w, h, c);
}

static int hud_label_new(u32 i, u32 x, u32 y, u32 w, u32 h,
                         u32 ha, const char *s)
{
    return zvc_ui_label_init_i(&g_hud_layer, hud_label(i), x, y, w, h,
                               ha, s, zvc_ui_label_attr);
}

static void hud_label_txt(u32 i, const char *s)
{
    zvc_ui_label_text(hud_label(i), s);
}

static int hud_ui_build(ZvcUi *ui)
{
    if (g_hud_ui_state)
        return g_hud_ui_state == 1u;
    if (!zvc_ui_layer_new(&g_hud_layer, "ZVC_LCD_HUD", 0)) {
        g_hud_ui_state = 2u;
        return 0;
    }
    zvc_ui_layer_active(g_hud_layer.layer, 0);
    void *mem = zvc_ui_pool(ui, (u32)HUD_BYTES);
    if (!mem) {
        g_hud_ui_state = 2u;
        return 0;
    }
    g_hud_mem = (u32)(uintptr_t)mem;

    /* 面板：顶部状态条 / 左列列表底（半透明窄栏 33% 宽）/ 选中行高亮 /
     * 右上数值条轨道+填充+零点（无底框，不挡画面） */
    hud_panel_new(HP_TOPBG, 8u, 8u, HUD_LIST_W, 44u,
                  ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_HUD_BG, 150u));
    hud_panel_new(HP_LISTBG, HUD_LIST_X, 56u, HUD_LIST_W, 380u,
                  ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_HUD_BG, 150u));
    hud_panel_new(HP_ROWHL, 12u, HUD_ROW_Y0 - 1u, 204u, HUD_ROW_H + 2u,
                  ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_ACCENT, 235u));
    hud_panel_new(HP_TRACK, 232u, 104u, 180u, 8u,
                  ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_DIVIDER, 200u));
    hud_panel_new(HP_FILL, 322u, 104u, 1u, 8u,
                  ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_ACCENT, 235u));
    hud_panel_new(HP_TICK, 321u, 98u, 2u, 20u,
                  ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_TEXT, 230u));
    /* 底部提示条黑底，避免与画面原有白字重叠 */
    hud_panel_new(HP_HINTBG, 8u, 440u, 624u, 32u,
                  ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_HUD_BG, 180u));
    hud_panel_new(HP_RESERVED, 0u, 0u, 1u, 1u, ZVC_UI_COLOR_TRANSPARENT);

    int ok = 1;
    ok &= hud_label_new(HL_TITLE, 12u, 8u, 76u, 44u, ZVC_UI_HA_LEFT, "");
    ok &= hud_label_new(HL_STATUS, 90u, 8u, 120u, 44u, ZVC_UI_HA_LEFT, "");
    for (u32 r = 0; r < HUD_ROW_COUNT; r++)
        ok &= hud_label_new(HL_ROW0 + r, 16u, HUD_ROW_Y0 + r * HUD_ROW_STEP,
                            196u, HUD_ROW_H, ZVC_UI_HA_LEFT, "");
    ok &= hud_label_new(HL_HINT, 8u, 440u, 624u, 32u, ZVC_UI_HA_LEFT, "");
    ok &= hud_label_new(HL_VALUE, 228u, 56u, 200u, 36u, ZVC_UI_HA_LEFT, "");
    if (!ok) {
        g_hud_ui_state = 2u;
        return 0;
    }
    g_hud_ui_state = 1u;
    return 1;
}

static void hud_ui_show(ZvcUi *ui)
{
    if (!hud_ui_build(ui))
        return;
    zvc_ui_layer_show(g_hud_layer.layer);
}

static void hud_ui_hide(void)
{
    if (g_hud_ui_state == 1u)
        zvc_ui_layer_hide(g_hud_layer.layer);
}

void lcd_hud_retop(void)
{
    /* 隐藏态仍保留底部提示条，图层同样需要置顶 */
    if (g_hud.active && g_hud_ui_state == 1u)
        zvc_ui_layer_show(g_hud_layer.layer);
}

/* ---------------- 文本映射 ---------------- */
static u32 hud_axis_txt(u32 axis)
{
    if (axis >= ZVC_LCD_CONTROLS)
        axis = 0u;
    return ZVC_TXT_HUD_A0 + axis;
}

static u32 hud_preset_txt(u32 preset)
{
    if (preset >= ZVC_LCD_PRESETS)
        preset = 0u;
    return ZVC_TXT_LCD_P0 + preset;
}

static const char *hud_notice_text(u32 n)
{
    switch (n) {
    case HUD_NOTE_APPLIED:  return zvc_sd_lang_text(ZVC_TXT_LCD_APPLIED);
    case HUD_NOTE_OFF:      return zvc_sd_lang_text(ZVC_TXT_LCD_DISABLED);
    case HUD_NOTE_RESTORED: return zvc_sd_lang_text(ZVC_TXT_LCD_RESTORED);
    case HUD_NOTE_UNAVAIL:  return zvc_sd_lang_text(ZVC_TXT_LCD_UNAVAIL);
    case HUD_NOTE_RO:       return zvc_sd_lang_text(ZVC_TXT_LCD_READONLY);
    case HUD_NOTE_FAIL:     return zvc_sd_lang_text(ZVC_TXT_FAIL);
    default:                return 0;
    }
}

static int hud_profile_dirty(void)
{
    const ZvcLcdProfile *pr = &g_lcd.profile[g_lcd.active];
    for (u32 i = 0; i < ZVC_LCD_CONTROLS; i++)
        if (pr->value[i] != 0)
            return 1;
    return 0;
}

/* ---------------- 绘制（只在按键/action 上下文调用） ---------------- */
/* 取景 OK 隐藏态：其余控件全部透明/清空，只保留底部提示条，
 * 提示用户校准仍在生效、按 OK 恢复完整 HUD。 */
static void hud_draw_chrome_only(void)
{
    hud_panel_col(HP_TOPBG, ZVC_UI_COLOR_TRANSPARENT);
    hud_panel_col(HP_LISTBG, ZVC_UI_COLOR_TRANSPARENT);
    hud_panel_col(HP_ROWHL, ZVC_UI_COLOR_TRANSPARENT);
    hud_panel_col(HP_TRACK, ZVC_UI_COLOR_TRANSPARENT);
    hud_panel_col(HP_FILL, ZVC_UI_COLOR_TRANSPARENT);
    hud_panel_col(HP_TICK, ZVC_UI_COLOR_TRANSPARENT);
    hud_label_txt(HL_TITLE, "");
    hud_label_txt(HL_STATUS, "");
    for (u32 r = 0; r < HUD_ROW_COUNT; r++)
        hud_label_txt(HL_ROW0 + r, "");
    hud_label_txt(HL_VALUE, "");
    hud_panel_rect(HP_HINTBG, 8u, 440u, 624u, 32u);
    hud_panel_col(HP_HINTBG, ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_HUD_BG, 180u));
    const char *t = zvc_sd_lang_text(ZVC_TXT_HUD_HINT_HIDDEN);
    if (t && *t) {
        hud_label_txt(HL_HINT, t);
    } else {
        /* 兼容未更新 preload 语言表：退回本地化标题 + OK */
        char hb[96];
        char *q = hb;
        q = hud_put(q, zvc_sd_lang_text(ZVC_TXT_LCD));
        q = hud_put(q, " \xC2\xB7 OK");
        *q = 0;
        hud_label_txt(HL_HINT, hb);
    }
}

static void hud_restore_chrome(void)
{
    hud_panel_rect(HP_TOPBG, 8u, 8u, HUD_LIST_W, 44u);
    hud_panel_col(HP_TOPBG, ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_HUD_BG, 150u));
    hud_panel_rect(HP_LISTBG, HUD_LIST_X, 56u, HUD_LIST_W, 380u);
    hud_panel_col(HP_LISTBG, ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_HUD_BG, 150u));
    hud_panel_rect(HP_HINTBG, 8u, 440u, 624u, 32u);
    hud_panel_col(HP_HINTBG, ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_HUD_BG, 180u));
}

static void hud_draw(void)
{
    if (g_hud_ui_state != 1u)
        return;
    if (g_hud.hidden) {
        hud_draw_chrome_only();
        return;
    }
    hud_restore_chrome();
    u32 focus = g_hud.focus;
    if (focus > HUD_FOCUS_MAX)
        focus = HUD_FOCUS_AXIS0;
    char buf[160];
    char *p;

    /* 标题 + 状态 */
    hud_label_txt(HL_TITLE, zvc_sd_lang_text(ZVC_TXT_LCD));
    p = buf;
    p = hud_put(p, zvc_sd_lang_text(g_lcd.enabled ? ZVC_TXT_LCD_ON : ZVC_TXT_LCD_OFF));
    p = hud_put(p, " \xC2\xB7 ");
    p = hud_put(p, zvc_sd_lang_text(hud_preset_txt(g_hud.preset)));
    if (hud_profile_dirty())
        p = hud_put(p, " *");
    *p = 0;
    hud_label_txt(HL_STATUS, buf);

    /* 左侧竖排列表：选中行整行橙（恢复确认态红） */
    hud_panel_col(HP_ROWHL, g_hud.pending
                  ? ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_DANGER, 255u)
                  : ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_ACCENT, 235u));
    hud_panel_rect(HP_ROWHL, 12u,
                   HUD_ROW_Y0 + focus * HUD_ROW_STEP - 1u,
                   204u, HUD_ROW_H + 2u);

    p = buf;
    p = hud_put(p, zvc_sd_lang_text(ZVC_TXT_HUD_SWITCH));
    p = hud_put(p, "   ");
    p = hud_put(p, zvc_sd_lang_text(g_lcd.enabled ? ZVC_TXT_LCD_ON : ZVC_TXT_LCD_OFF));
    *p = 0;
    hud_label_txt(HL_ROW0, buf);

    p = buf;
    p = hud_put(p, zvc_sd_lang_text(ZVC_TXT_HUD_PRESET));
    p = hud_put(p, "   ");
    p = hud_put(p, zvc_sd_lang_text(hud_preset_txt(g_hud.preset)));
    *p = 0;
    hud_label_txt(HL_ROW1, buf);

    hud_label_txt(HL_ROW2, zvc_sd_lang_text(g_hud.pending ? ZVC_TXT_HUD_CONFIRM :
                                                               ZVC_TXT_LCD_RESET));

    const ZvcLcdProfile *pr = &g_lcd.profile[g_lcd.active];
    for (u32 a = 0; a < ZVC_LCD_CONTROLS; a++) {
        p = buf;
        p = hud_put(p, zvc_sd_lang_text(hud_axis_txt(a)));
        p = hud_put(p, "   ");
        p = hud_puts(p, (i32)pr->value[a]);
        *p = 0;
        hud_label_txt(HL_ROW0 + 3u + a, buf);
    }

    /* 选中轴时右上显示数值条 */
    int show_bar = (focus >= HUD_FOCUS_AXIS0 && !g_hud.browse);
    if (show_bar) {
        u32 ax = focus - HUD_FOCUS_AXIS0;
        i32 v = (i32)pr->value[ax];
        u32 aw = (u32)(v < 0 ? -v : v) * 3u;
        hud_panel_col(HP_TRACK, ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_DIVIDER, 200u));
        hud_panel_col(HP_TICK, ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_TEXT, 230u));
        if (aw == 0u) {
            hud_panel_col(HP_FILL, ZVC_UI_COLOR_TRANSPARENT);
        } else {
            hud_panel_col(HP_FILL, ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_ACCENT, 235u));
            if (v >= 0)
                hud_panel_rect(HP_FILL, 322u, 104u, aw, 8u);
            else
                hud_panel_rect(HP_FILL, 322u - aw, 104u, aw, 8u);
        }
        p = buf;
        p = hud_put(p, zvc_sd_lang_text(hud_axis_txt(ax)));
        p = hud_put(p, " ");
        p = hud_puts(p, v);
        *p = 0;
        hud_label_txt(HL_VALUE, buf);
    } else {
        hud_panel_col(HP_TRACK, ZVC_UI_COLOR_TRANSPARENT);
        hud_panel_col(HP_FILL, ZVC_UI_COLOR_TRANSPARENT);
        hud_panel_col(HP_TICK, ZVC_UI_COLOR_TRANSPARENT);
        hud_label_txt(HL_VALUE, "");
    }

    /* 提示行 */
    const char *hint;
    if (g_hud.pending)
        hint = zvc_sd_lang_text(ZVC_TXT_HUD_CONFIRM_HINT);
    else if (g_hud.notice)
        hint = hud_notice_text(g_hud.notice);
    else if (g_hud.browse)
        hint = zvc_sd_lang_text(ZVC_TXT_HUD_HINT_BROWSE);
    else if (g_hud.playback)
        hint = zvc_sd_lang_text(ZVC_TXT_HUD_HINT_PB);
    else
        hint = zvc_sd_lang_text(ZVC_TXT_HUD_HINT);
    hud_label_txt(HL_HINT, hint ? hint : "");
}

/* ---------------- UI 线程绘制泵 ---------------- */
/* 事件线程（EventManager::push hook）只改状态并置挂起位；控件写入在 UI 主
 * 线程每帧渲染入口 lcd_hud_ui_pump() 里完成（无并发、每帧最多重绘一次）。
 * 若泵跳板安装失败则退回旧行为：在调用线程直接重绘。 */
static void hud_ui_show_req(void)
{
    if (g_hud.pump_state == 1u)
        g_hud.ui_show_pending = 1u;
    else
        lcd_hud_retop();
}

static void hud_ui_hide_req(void)
{
    if (g_hud.pump_state == 1u)
        g_hud.ui_hide_pending = 1u;
    else
        hud_ui_hide();
}

static void hud_draw_req(void)
{
    if (g_hud.pump_state == 1u)
        g_hud.draw_pending = 1u;
    else
        hud_draw();
}

static int32_t lcd_hud_pump_cb(uint32_t mgr, uint32_t ev, uint32_t flag,
                               uint32_t arg);

void lcd_hud_ui_pump(void)
{
    /* SD 落盘统一在 UI 线程泵里做：连发期间合并，停手或松键后写一次 */
    if (g_hud.save_dirty) {
        if (!g_hud.active || g_hud.save_wait == 0u) {
            hud_sd_save();
            g_hud.save_dirty = 0u;
            g_hud.save_wait = 0u;
        } else {
            g_hud.save_wait--;
        }
    }
    if (g_hud.ui_hide_pending) {
        g_hud.ui_hide_pending = 0u;
        hud_ui_hide();
    }
    if (!g_hud.active) {
        g_hud.draw_pending = 0u;
        g_hud.ui_show_pending = 0u;
        /* 退出后的隐藏请求由本帧泵落掉；随后在这里摘除泵钩子，
         * 不能在 lcd_hud_exit 里提前摘除（否则隐藏永远不会执行）。 */
        if (g_hud.pump_state == 1u) {
            g_hud.pump_state = 0u;
            (void)a7c_ui_hook_del(A7C_HOOK_FRAME_PUMP, (void *)lcd_hud_pump_cb);
        }
        return;
    }
    if (g_hud.ui_show_pending) {
        g_hud.ui_show_pending = 0u;
        lcd_hud_retop();
    }
    if (g_hud.draw_pending) {
        g_hud.draw_pending = 0u;
        hud_draw();
    }
}

/* ---------------- 校准动作 ---------------- */
static int hud_lcd_apply(void)
{
    if (!g_lcd.enabled) {
        zvc_lcd_a7c_restore();
        return 0;
    }
    int st = zvc_lcd_a7c_open();
    g_lcd_ok = (st == ZVC_LCD_A7C_OPEN_RW) ? 1u : 0u;
    if (!g_lcd_ok) {
        g_hud.notice = (st == ZVC_LCD_A7C_OPEN_RO) ? HUD_NOTE_RO : HUD_NOTE_UNAVAIL;
        return -1;
    }
    ZvcLcdTables tables;
    if (zvc_lcd_render(&g_lcd.profile[g_lcd.active], &tables) != 0 ||
        zvc_lcd_a7c_apply(&tables) != 0) {
        g_hud.notice = HUD_NOTE_FAIL;
        return -1;
    }
    return 0;
}

/* 校准看守（事件驱动窗口）：
 * 按键事件只打开短暂 30 帧检测窗口，窗口内才读显示页寄存器并在被重置时
 * 重刷校准；稳态窗口为 0，每帧只做一次标量判断，不读寄存器、不写硬件。 */
static int32_t lcd_hud_guard_cb(uint32_t mgr, uint32_t ev, uint32_t flag,
                                uint32_t arg)
{
    (void)mgr; (void)ev; (void)flag; (void)arg;
    if (!g_reapply_window)
        return 0;
    if (!g_lcd.enabled || !g_lcd_ok) {
        g_reapply_window = 0;
        g_guard_miss = 0;
        return 0;
    }
    g_reapply_window--;
    if (!zvc_lcd_a7c_needs_reapply()) {
        g_guard_miss = 0;
        return 0;
    }
    /* 连续两帧偏离才重刷，避开按键线程正在写寄存器/切换参数的瞬时窗口。 */
    if (++g_guard_miss < 2u) {
        if (g_reapply_window == 0u)
            g_reapply_window = 2u;
        return 0;
    }
    g_guard_miss = 0;
    /* 每个按键窗口最多重刷 3 次，防止异常读回导致无限重刷卡住 UI。 */
    if (g_reapply_used >= 3u) {
        g_reapply_window = 0;
        return 0;
    }
    g_reapply_used++;
    ZvcLcdTables tables;
    if (zvc_lcd_render(&g_lcd.profile[g_lcd.active], &tables) == 0)
        (void)zvc_lcd_a7c_apply(&tables);
    g_reapply_window = 3u; /* 再确认几帧稳定后归零，避免持续读寄存器 */
    return 0;
}

/* 按键事件（EVT_PUSH）：出现可能切视图的按键时开启短暂看护窗口。 */
static int32_t lcd_hud_wake_evt_cb(uint32_t mgr, uint32_t ev, uint32_t flag,
                                   uint32_t arg)
{
    (void)mgr; (void)flag; (void)arg;
    if (!ev || !g_lcd.enabled || !g_lcd_ok)
        return 0;
    u32 id = *(volatile u32 *)(uintptr_t)(ev + 4u);
    if ((id >> 16) == 0x1501u && ((id & 0xFu) == 1u || (id & 0xFu) == 2u)) {
        g_reapply_used = 0;
        g_reapply_window = 30u;
    }
    return 0;
}

/* ---------------- SD 卡持久化 ---------------- */
static const A7cUiSdVt *hud_sd_vt(void)
{
    if (g_hud_sd)
        return g_hud_sd;
    const A7cUiService *s = a7c_ui_service_get(A7C_UI_SVC_SD, 1u);
    if (!s || s->version < 1u || s->size < A7C_UI_SVC_SIZE || !s->vt)
        return 0;
    g_hud_sd = (const A7cUiSdVt *)s->vt;
    return g_hud_sd;
}

static void hud_mark_dirty(void)
{
    g_hud.save_dirty = 1u;
    g_hud.save_wait = HUD_SAVE_SETTLE;
}

static void hud_sd_save(void)
{
    const A7cUiSdVt *sd = hud_sd_vt();
    if (!sd || !sd->mounted || !sd->mounted() || !sd->write)
        return;
    if (zvc_lcd_encode(&g_lcd, g_hud_sd_buf) != 0)
        return;
    g_hud_sd_buf[ZVC_LCD_FILE_BYTES] =
        (g_hud.preset < ZVC_LCD_PRESETS) ? g_hud.preset : 0u;
    (void)sd->write(HUD_SD_PATH, g_hud_sd_buf, (u32)HUD_SD_SIZE);
}

/* 模块加载时（或首次进入 HUD）读 SD 配置：解码成功才覆盖内存状态；
 * enabled 时先由 zvc_lcd_a7c_open() 拍下原厂快照再应用，保证「恢复原厂」正确。 */
void lcd_hud_preload(void)
{
    if (g_hud.sd_loaded)
        return;
    g_hud.sd_loaded = 1u;
    if (!g_guard_hooked &&
        a7c_ui_hook_add(A7C_HOOK_FRAME_PUMP, (void *)lcd_hud_guard_cb, 0u) == 0 &&
        a7c_ui_hook_add(A7C_HOOK_EVT_PUSH, (void *)lcd_hud_wake_evt_cb, 0u) == 0)
        g_guard_hooked = 1u;
    if (!g_guard_hooked) {
        (void)a7c_ui_hook_del(A7C_HOOK_FRAME_PUMP, (void *)lcd_hud_guard_cb);
        (void)a7c_ui_hook_del(A7C_HOOK_EVT_PUSH, (void *)lcd_hud_wake_evt_cb);
    }
    const A7cUiSdVt *sd = hud_sd_vt();
    if (!sd || !sd->mounted || !sd->mounted() || !sd->read)
        return;
    u32 n = 0u;
    if (sd->read(HUD_SD_PATH, 0u, g_hud_sd_buf, (u32)HUD_SD_SIZE, &n) !=
        A7C_UI_SD_OK)
        return;
    if (n < (u32)ZVC_LCD_FILE_BYTES)
        return;
    if (zvc_lcd_decode(&g_hud_sd_tmp, g_hud_sd_buf,
                       (unsigned)ZVC_LCD_FILE_BYTES) != 0)
        return;
    g_lcd.enabled = g_hud_sd_tmp.enabled;
    g_lcd.active = g_hud_sd_tmp.active;
    for (u32 i = 0; i < ZVC_LCD_LEVELS; i++)
        g_lcd.profile[i] = g_hud_sd_tmp.profile[i];
    g_hud.preset = (n > (u32)ZVC_LCD_FILE_BYTES &&
                    g_hud_sd_buf[ZVC_LCD_FILE_BYTES] < ZVC_LCD_PRESETS)
                       ? g_hud_sd_buf[ZVC_LCD_FILE_BYTES] : 0u;
    if (!g_lcd.enabled)
        return;
    int st = zvc_lcd_a7c_open();
    g_lcd_ok = (st == ZVC_LCD_A7C_OPEN_RW) ? 1u : 0u;
    if (!g_lcd_ok) {
        g_hud.notice = (st == ZVC_LCD_A7C_OPEN_RO) ? HUD_NOTE_RO : HUD_NOTE_UNAVAIL;
        return;
    }
    (void)hud_lcd_apply();
    g_reapply_used = 0;
    g_reapply_window = 60u; /* 开机显示初始化期间短暂看护，稳定后归零 */
}

static void hud_do_restore(void)
{
    zvc_lcd_reset(&g_lcd);
    g_lcd.enabled = 0u;
    g_lcd.active = 2u;
    g_hud.preset = 0u;
    g_hud.pending = 0u;
    (void)hud_lcd_apply(); /* enabled=0 → 写回首次快照 */
    g_hud.notice = HUD_NOTE_RESTORED;
    hud_mark_dirty();
}

static void hud_move_focus(int d)
{
    u32 f = g_hud.focus;
    if (f > HUD_FOCUS_MAX)
        f = HUD_FOCUS_AXIS0;
    if (d < 0)
        f = (f == 0u) ? HUD_FOCUS_MAX : f - 1u;
    else
        f = (f + 1u) % (HUD_FOCUS_MAX + 1u);
    g_hud.focus = (u8)f;
    g_hud.pending = 0u;
    g_hud.notice = HUD_NOTE_NONE;
}

static void hud_ok(void)
{
    if (g_hud.focus == HUD_FOCUS_RESTORE) {
        if (!g_hud.pending) {
            g_hud.pending = 1u;
            g_hud.notice = HUD_NOTE_NONE;
        } else {
            hud_do_restore();
        }
    } else {
        g_hud.pending = 0u;
        g_hud.notice = HUD_NOTE_NONE;
    }
}

static void hud_adjust(int d)
{
    g_hud.notice = HUD_NOTE_NONE;
    u32 focus = g_hud.focus;
    if (focus == HUD_FOCUS_SWITCH) {
        if (g_lcd.enabled) {
            g_lcd.enabled = 0u;
            (void)hud_lcd_apply(); /* 写回首次快照 */
            g_hud.notice = HUD_NOTE_OFF;
        } else {
            g_lcd.enabled = 1u;
            if (hud_lcd_apply() == 0)
                g_hud.notice = HUD_NOTE_APPLIED;
            else
                g_lcd.enabled = 0u;
        }
        g_hud.pending = 0u;
        hud_mark_dirty();
        return;
    }
    if (focus == HUD_FOCUS_PRESET) {
        u32 ps = g_hud.preset;
        ps = (ps + (d > 0 ? 1u : (ZVC_LCD_PRESETS - 1u))) % ZVC_LCD_PRESETS;
        g_hud.preset = (u8)ps;
        g_hud.pending = 0u;
        if (zvc_lcd_preset(&g_lcd, ps, g_lcd.active) != 0) {
            g_hud.notice = HUD_NOTE_FAIL;
        } else if (g_lcd.enabled) {
            if (hud_lcd_apply() == 0)
                g_hud.notice = HUD_NOTE_APPLIED;
        }
        hud_mark_dirty();
        return;
    }
    if (focus == HUD_FOCUS_RESTORE) {
        if (!g_hud.pending) {
            g_hud.pending = 1u;
        } else {
            hud_do_restore();
        }
        return;
    }
    if (focus < HUD_FOCUS_AXIS0 || focus > HUD_FOCUS_MAX)
        return;
    u32 axis = focus - HUD_FOCUS_AXIS0;
    ZvcLcdProfile *pr = &g_lcd.profile[g_lcd.active];
    i32 nv = (i32)pr->value[axis] + d;
    if (nv < -30)
        nv = -30;
    if (nv > 30)
        nv = 30;
    pr->value[axis] = (int8_t)nv;
    g_hud.pending = 0u;
    /* 调值即视为要生效：开关关闭时自动打开并应用 */
    int was_off = !g_lcd.enabled;
    if (was_off)
        g_lcd.enabled = 1u;
    if (hud_lcd_apply() == 0) {
        g_hud.notice = HUD_NOTE_APPLIED;
    } else if (was_off) {
        g_lcd.enabled = 0u;
    }
    hud_mark_dirty();
}

/* ---------------- EventManager hook ---------------- */
static void hud_trace_init(void)
{
    static const char marker[] = "/tmp/lcd_hud_trace";
    long fd = hud_sys3(5, (long)(uintptr_t)marker, 0, 0);
    if (fd >= 0) {
        hud_sys3(6, fd, 0, 0);
        g_hud.trace = 1u;
    }
}

static void hud_trace_event(u32 id)
{
    static const char path[] = "/tmp/lcd_hud.log";
    static const char hex[] = "0123456789abcdef";
    char line[12];
    for (u32 i = 0; i < 8u; i++)
        line[i] = hex[(id >> (28u - i * 4u)) & 0xfu];
    line[8] = '\n';
    long fd = hud_sys3(5, (long)(uintptr_t)path, 0x441L /* W|C|APPEND */, 0600L);
    if (fd >= 0) {
        hud_sys4(4, fd, (long)(uintptr_t)line, 9, 0);
        hud_sys3(6, fd, 0, 0);
    }
}

/* 返回 1 = 消费，0 = 放行 */
int lcd_hud_evt_hook(u32 mgr, u32 ev, u32 flag)
{
    (void)mgr;
    (void)flag;
    if (!ev)
        return 0;
    u32 id = *(volatile u32 *)(uintptr_t)(ev + 4u);
    if (g_hud.active && g_hud.trace && (id >> 16) == 0x1501u)
        hud_trace_event(id);
    if (id == 0 || (id >> 16) != 0x1501u)
        return 0;

    /* 回放键：只观察不消费（放行给原厂切视图）；记录当前是否在回放 */
    if (ZVC_HUD_KEY_PLAYBACK && id == ZVC_HUD_KEY_PLAYBACK) {
        if (g_hud.active) {
            g_hud.playback = g_hud.playback ? 0u : 1u;
            g_hud.browse = g_hud.playback;
            g_hud.pending = 0u;
            g_hud.notice = HUD_NOTE_NONE;
            hud_ui_show_req();
            hud_draw_req();
        }
        return 0;
    }

    u32 idx = 0xFFFFFFFFu;
    int rel = 0;
    int rep = 0;
    /* 低半字节：1 释放 / 2 按下 / 4 长按连发（trace 实测右键连发 0x15010074） */
    switch (id & 0xFFFFFFF0u) {
    case KEY_OK_P & 0xFFFFFFF0u:    idx = HK_OK; break;
    case KEY_UP_P & 0xFFFFFFF0u:    idx = HK_UP; break;
    case KEY_DOWN_P & 0xFFFFFFF0u:  idx = HK_DOWN; break;
    case KEY_RIGHT_P & 0xFFFFFFF0u: idx = HK_RIGHT; break;
    case KEY_LEFT_P & 0xFFFFFFF0u:  idx = HK_LEFT; break;
    case KEY_MENU_P & 0xFFFFFFF0u:  idx = HK_MENU; break;
    default:
        return 0;
    }
    switch (id & 0xFu) {
    case 1u: rel = 1; break;
    case 2u: break;
    case 4u: rep = 1; break;
    default:
        return 0;
    }

    /* 释放事件：若对应按下被消费则一并消费 */
    if (rel) {
        if (g_hud.cons_mask & (1u << idx)) {
            g_hud.cons_mask = (u16)(g_hud.cons_mask & ~(1u << idx));
            if (g_hud.save_dirty)
                g_hud.save_wait = 0u; /* 松键后下一帧落盘 */
            return 1;
        }
        return 0;
    }

    if (!g_hud.active)
        return 0;

    /* 长按连发只处理方向键（用于连续调值/移焦点），OK/MENU 连发放行 */
    if (rep && (idx == HK_OK || idx == HK_MENU))
        return 0;

    if (idx == HK_MENU) {
        if (g_hud.host)
            return 0; /* 宿主管理模式：MENU 放行关闭视图，HUD 保持激活 */
        g_hud.cons_mask = (u16)(g_hud.cons_mask | (1u << idx));
        lcd_hud_exit();
        return 1;
    }
    /* HUD 已隐藏：OK 重新显示；其余键放行回原厂（校准仍生效） */
    if (g_hud.hidden) {
        if (idx == HK_OK) {
            g_hud.cons_mask = (u16)(g_hud.cons_mask | (1u << idx));
            g_hud.hidden = 0u;
            hud_ui_show_req();
            hud_draw_req();
            return 1;
        }
        return 0;
    }
    /* 回放中 OK 是浏览/调节两态切换键；待恢复确认时优先作为确认 */
    if (g_hud.playback && idx == HK_OK) {
        g_hud.cons_mask = (u16)(g_hud.cons_mask | (1u << idx));
        if (g_hud.pending)
            hud_ok();
        else {
            g_hud.browse = g_hud.browse ? 0u : 1u;
            g_hud.notice = HUD_NOTE_NONE;
        }
        hud_draw_req();
        return 1;
    }
    if (g_hud.browse)
        return 0; /* 回放浏览态：方向键/OK 归原厂回放 */

    if (!g_hud.host && idx == HK_OK && g_hud.focus != HUD_FOCUS_RESTORE) {
        /* 取景界面：OK 仅切换 HUD 显隐（校准与 hook 保持，便于对比）；
         * 隐藏时保留底部提示条提示仍在 LCD 校准中 */
        g_hud.cons_mask = (u16)(g_hud.cons_mask | (1u << idx));
        g_hud.hidden = 1u;
        hud_draw_req();
        return 1;
    }

    g_hud.cons_mask = (u16)(g_hud.cons_mask | (1u << idx));
    switch (idx) {
    case HK_UP:    hud_move_focus(-1); break;
    case HK_DOWN:  hud_move_focus(1); break;
    case HK_LEFT:  hud_adjust(-1); break;
    case HK_RIGHT: hud_adjust(1); break;
    case HK_OK:    hud_ok(); break;
    default: break;
    }
    hud_draw_req();
    return 1;
}

/* ---------------- 对外 API ---------------- */
void lcd_hud_set_host(int on)
{
    g_hud.host = on ? 1u : 0u;
    if (on)
        lcd_hud_retop();
}

void lcd_hud_host_exited(void)
{
    g_hud.host = 0u;
    if (g_hud.active)
        lcd_hud_retop();
}

int lcd_hud_active(void)
{
    return g_hud.active ? 1 : 0;
}

static int32_t lcd_hud_evt_cb(uint32_t mgr, uint32_t ev, uint32_t flag,
                              uint32_t arg)
{
    (void)arg;
    return (int32_t)lcd_hud_evt_hook(mgr, ev, flag);
}

static int32_t lcd_hud_pump_cb(uint32_t mgr, uint32_t ev, uint32_t flag,
                               uint32_t arg)
{
    (void)mgr; (void)ev; (void)flag; (void)arg;
    lcd_hud_ui_pump();
    return 0;
}

void lcd_hud_enter(ZvcUi *ui)
{
    if (g_hud.active)
        return;
    g_hud.active = 1u;
    g_hud.pending = 0u;
    g_hud.browse = 0u;
    g_hud.playback = 0u;
    g_hud.hidden = 0u;
    g_hud.notice = HUD_NOTE_NONE;
    g_hud.cons_mask = 0u;
    g_hud.draw_pending = 0u;
    g_hud.ui_show_pending = 0u;
    g_hud.ui_hide_pending = 0u;
    if (g_hud.focus > HUD_FOCUS_MAX)
        g_hud.focus = HUD_FOCUS_AXIS0;
    hud_trace_init();
    lcd_hud_preload(); /* 首次进入兜底：读 SD 配置（模块初始化已读则跳过） */
    int st = zvc_lcd_a7c_open();
    g_lcd_ok = (st == ZVC_LCD_A7C_OPEN_RW) ? 1u : 0u;
    if (!g_lcd_ok)
        g_hud.notice = (st == ZVC_LCD_A7C_OPEN_RO) ? HUD_NOTE_RO : HUD_NOTE_UNAVAIL;
    else if (g_lcd.enabled)
        (void)hud_lcd_apply(); /* 已载入的开启态立即生效 */
    if (hud_ui_build(ui)) {
        hud_ui_show(ui);
        hud_draw();
    }
    g_hud.pump_state = (a7c_ui_hook_add(A7C_HOOK_FRAME_PUMP,
                                        (void *)lcd_hud_pump_cb, 0u) == 0)
                           ? 1u : 2u;
    g_hud.hook_state = (a7c_ui_hook_add(A7C_HOOK_EVT_PUSH,
                                        (void *)lcd_hud_evt_cb, 0u) == 0)
                           ? 1u : 2u;
}

void lcd_hud_exit(void)
{
    if (!g_hud.active)
        return;
    g_hud.active = 0u;
    g_hud.pending = 0u;
    g_hud.browse = 0u;
    g_hud.playback = 0u;
    g_hud.hidden = 0u;
    g_hud.notice = HUD_NOTE_NONE;
    hud_ui_hide_req();
    (void)a7c_ui_hook_del(A7C_HOOK_EVT_PUSH, (void *)lcd_hud_evt_cb);
    if (g_hud.pump_state != 1u) {
        (void)a7c_ui_hook_del(A7C_HOOK_FRAME_PUMP, (void *)lcd_hud_pump_cb);
        g_hud.pump_state = 0u;
    }
    /* pump_state==1 时保留泵钩子到下一帧 lcd_hud_ui_pump 落完隐藏后自摘。 */
    g_hud.hook_state = 0u;
}

int lcd_hud_host_action(u32 action)
{
    if (!g_hud.active)
        return 0;
    if (g_hud.browse)
        return 0;
    switch (action) {
    case 20u: hud_move_focus(-1); break;  /* 上 */
    case 21u: hud_move_focus(1); break;   /* 下 */
    case 6u:  hud_adjust(-1); break;      /* 左 */
    case 5u:  hud_adjust(1); break;       /* 右 */
    case 1u:  hud_ok(); break;            /* OK */
    default:
        return 0;
    }
    hud_draw();
    return 1;
}
