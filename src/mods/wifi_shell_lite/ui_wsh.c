/* ui_wsh.c -- Wi-Fi Shell Lite 独立模块（仅启停 / 端口 / 开机自启）
 *
 * 独立于 Wi-Fi 管理模块（wifi_shell）：不提供网络扫描/连接/已保存/设置页，
 * 不读取也不受 wifi_shell.conf 的 wifi_mgmt 开关约束；内嵌后端为精简版
 * （无 wpa_supplicant/扫描/连接/profiles/Wi-Fi 状态栈，仅 TCP Shell + 启停控制）。
 * 页面：单页 3 行 —— 后台服务（启停）、Shell 端口（1-65535）、开机自启；
 * 端口使用紧凑数字键盘模态页（5 行：1-9 / 删除 0 清空 / 返回 保存）。
 * 后台默认不启动：行 0 OK 经 FRAME_PUMP 分步 prepare→spawn 拉起内嵌 daemon，
 * spawn 成功后等待 status ONLINE 确认；停止 spawn shutdown 后等待 status 离线确认，
 * 超时提示操作失败。开机自启（配置 autostart）默认关，首次进菜单加载 boot 模块时
 * 由 a7c_mod_init 延迟拉起（不打开菜单不启动）；后端无 60s 自动关闭，启动后保持
 * 运行直到手动停止。
 *
 * 经 Host ABI v7 通用服务 FS v2 / IPC(WIFI) / MEM / PROC / PM 访问 daemon；
 * 不直接做文件/网络 I/O、不起线程、不阻塞 UI 线程；私有简中文案直出。
 *
 * 控件预算：9 Panel + 24 Label（主页面 3 行 + 模态键盘固定几何，无 WIDGET 依赖）。
 */
#include "../../ui_core/zvc_ui.h"
#include "../../ui_core/a7c_ui_mod.h"
#include "../../zvc_lang.h"
#include "wifi_snap.h"
#include "wifi_embed.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t i32;

#define A7C_UI_MOD_RAM_BUDGET 12288u
#define A7C_UI_MOD_POLICY 1u

#define WS_PANELS 9u
#define WS_LABELS 24u
#define WS_ROWS 3u
#define WS_KEYS 14u

#define WS_MOD_ROUTE 0u
#define WS_MOD_ORDER 35
#define WS_P7_ORDER 35

/* 文案（私有简中直出，不占动态标题池）。 */
enum {
    WT_TITLE = 0,
    WT_SERVICE,
    WT_PORT,
    WT_AUTOSTART,
    WT_RUNNING,
    WT_STOPPED,
    WT_STARTING,
    WT_STOPPING,
    WT_ON,
    WT_OFF,
    WT_PENDING_HINT,
    WT_HINT_MAIN,
    WT_PORT_TITLE,
    WT_INPUT_PH,
    WT_HINT_PORT,
    WT_KEY_DEL,
    WT_KEY_CLEAR,
    WT_KEY_BACK,
    WT_KEY_SAVE,
    WT_PORT_RANGE,
    WT_SAVED,
    WT_FAIL,
    WT_COUNT
};
static const char *const g_txt[WT_COUNT] = {
    "Wi-Fi Shell", "后台服务", "Shell 端口", "开机自启",
    "运行中", "已停止", "启动中", "停止中", "开", "关",
    "已保存　重启后台后生效",
    "上下选择　OK切换/编辑　MENU退出",
    "Shell 端口", "输入 1-65535", "方向键选键　OK 输入　MENU 退出",
    "删除", "清空", "返回", "保存",
    "端口需为 1-65535", "已保存", "操作失败"
};

/* 控件索引。 */
enum {
    WP_BG = 0,
    WP_ACCENT,
    WP_HDIV,
    WP_ROW0,
    WP_INPUT = WP_ROW0 + WS_ROWS,
    WP_BAR,
    WP_MARK,
};
typedef char ws_panel_slot_check[((WP_MARK + 1u <= WS_PANELS) ? 1 : -1)];

enum {
    WL_TITLE = 0,
    WL_META,
    WL_BAR,
    WL_RN0,
    WL_RV0 = WL_RN0 + WS_ROWS,
    WL_INPUT = WL_RV0 + WS_ROWS,
    WL_KEY0,
    WL_USED = WL_KEY0 + WS_KEYS,
};
typedef char ws_label_slot_check[((WL_USED <= WS_LABELS) ? 1 : -1)];

enum {
    MODAL_NONE = 0,
    MODAL_PORT = 1,
};

#define NK_NEUTRAL 0u
#define NK_ACCENT 1u
#define NK_ERROR 2u

#define UI_X 20u
#define UI_W 600u
#define ROW_Y 80u
#define ROW_H 56u
#define ROW_PITCH 66u
#define BAR_Y 420u
#define BAR_H 34u

#define INPUT_Y 64u
#define INPUT_H 46u
#define KB_ROW_Y0 116u
#define KB_ROW_PITCH 58u
#define KB_CELL_H 50u
#define KB_CELL_W 200u
#define KB_ACT_Y 348u
#define KB_ACT_W 294u
#define KB_ACT_GAP 12u
#define PORT_MAX_DIGITS 5u

typedef struct {
    A7cWifiSnap snap;
    A7cWifiConf conf;
    u32 sel;
    u32 modal;
    const char *notice;
    u8 notice_kind;
    u32 notice_ttl;
    u32 kp_row;
    u32 kp_col;
    u32 port_len;
    char port[6];
    char rd[2048];
} WsState;
typedef char ws_state_size_check[((sizeof(WsState) <= 12288u) ? 1 : -1)];

static ZvcUiLayer g_ly;
static void *g_pool;
static u8 g_built;
static u8 g_active;
static WsState *g_ws;
static ZvcUi *g_touch_ui;
static u32 g_touch_kind; /* 0 无 / 1 键盘键 / 2 列表行 */
static u32 g_touch_row;
static u32 g_touch_col;

/* 启动/停止状态机 + 页内节流刷新。 */
#define WS_POLL_TICKS 15u
#define WS_BOOT_DELAY_TICKS 15u
#define WS_START_CONFIRM_TICKS 60u /* spawn 成功后等待 status ONLINE 确认 */
#define WS_STOP_CONFIRM_TICKS 180u /* shutdown 成功后等待 status 离线确认 */
#define WS_NOTICE_TICKS 120u       /* 底部提示自动消退 */
static u8 g_pump_on;
static u32 g_pump_ticks;
static u8 g_start_pending;
static u8 g_start_phase; /* 0 无 / 1 待 prepare / 2 待 spawn */
static u8 g_start_confirm;
static u32 g_start_confirm_ticks;
static u8 g_stop_confirm;
static u32 g_stop_confirm_ticks;
static u32 g_start_wait;
static int g_pm_guard;

static int ws_starting(void)
{
    return g_start_pending || g_start_phase || g_start_confirm;
}

/* ---------------- 无 libc 小工具 ---------------- */
static void ws_zero(void *p, u32 n)
{
    u8 *d = (u8 *)p;
    for (u32 i = 0u; i < n; i++)
        d[i] = 0;
}

static int ws_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static char *ws_app(char *p, const char *s)
{
    while (s && *s)
        *p++ = *s++;
    return p;
}

static char *ws_appu(char *p, u32 v)
{
    char t[12];
    u32 n = 0u;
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

static const char *wt(u32 i)
{
    return i < (u32)WT_COUNT ? g_txt[i] : "";
}

/* ---------------- 控件池 ---------------- */
static u8 *ws_panel(u32 i)
{
    return (u8 *)g_pool + i * ZVC_UI_PANEL_SLOT;
}

static u8 *ws_label(u32 i)
{
    return (u8 *)g_pool + WS_PANELS * ZVC_UI_PANEL_SLOT +
           i * ZVC_UI_LABEL_SLOT;
}

static void ws_pcol(u32 i, ZvcUiColor c)
{
    zvc_ui_panel_color(ws_panel(i), c);
}

static void ws_ptext(u32 i, const char *s)
{
    zvc_ui_label_text(ws_label(i), s);
}

static void ws_notice(WsState *s, const char *text, u8 kind)
{
    s->notice = text;
    s->notice_kind = kind;
    s->notice_ttl = WS_NOTICE_TICKS;
}

static void ws_clear_notice(WsState *s)
{
    s->notice = 0;
    s->notice_kind = NK_NEUTRAL;
    s->notice_ttl = 0u;
}

/* ---------------- 后端访问 ---------------- */
static void ws_pm_guard_ensure(void)
{
    WifiBackend be;
    if (g_pm_guard)
        return;
    ws_zero(&be, (u32)sizeof be);
    (void)wifi_backend_open(&be);
    if (!be.pm || !be.pm->suspend_guard_install)
        return;
    if (be.pm->suspend_guard_install() == A7C_UI_PM_OK)
        g_pm_guard = 1;
}

static void ws_sync(WsState *s)
{
    WifiBackend be;
    ws_zero(&be, (u32)sizeof be);
    (void)wifi_backend_open(&be);
    if (be.ipc && be.ipc->poll)
        wifi_backend_poll(&be);
    if (!be.fs) {
        ws_zero(&s->snap, (u32)sizeof s->snap);
        ws_zero(&s->conf, (u32)sizeof s->conf);
        return;
    }
    (void)wifi_backend_status(&be, s->rd, (u32)sizeof s->rd, &s->snap);
    (void)wifi_backend_config(&be, s->rd, (u32)sizeof s->rd, &s->conf);
}

/* 帧泵内轻量探测 daemon 是否在线（不依赖页面状态，boot 自启未进页面也可用）。 */
static int ws_online_probe(void)
{
    WifiBackend be;
    A7cWifiSnap sn;
    char rd[512];
    ws_zero(&be, (u32)sizeof be);
    (void)wifi_backend_open(&be);
    if (be.ipc && be.ipc->poll)
        wifi_backend_poll(&be);
    if (!be.fs)
        return 0;
    if (wifi_backend_status(&be, rd, (u32)sizeof rd, &sn) != 0)
        return 0;
    return (sn.flags & A7C_WIFI_FLAG_ONLINE) ? 1 : 0;
}

static int ws_send(WsState *s, const char *cmd)
{
    WifiBackend be;
    i32 rc;
    ws_zero(&be, (u32)sizeof be);
    (void)wifi_backend_open(&be);
    rc = wifi_backend_cmd(&be, cmd);
    if (rc == A7C_WIFI_OK) {
        ws_clear_notice(s);
        if (be.ipc && be.ipc->poll)
            wifi_backend_poll(&be);
        return 1;
    }
    if (rc == A7C_WIFI_ERR_DAEMON)
        ws_notice(s, a7c_ui_text(ZVC_TXT_WIFI_CMD_FAIL), NK_ERROR);
    else
        ws_notice(s, wt(WT_FAIL), NK_ERROR);
    return 0;
}

static int ws_send_port(WsState *s, u32 port)
{
    char cmd[48];
    char *p = cmd;
    p = ws_app(p, "config set port ");
    p = ws_appu(p, port);
    *p = 0;
    return ws_send(s, cmd);
}

static int ws_send_autostart(WsState *s, u32 on)
{
    char cmd[48];
    char *p = cmd;
    p = ws_app(p, "config set autostart ");
    p = ws_appu(p, on);
    *p = 0;
    return ws_send(s, cmd);
}

/* ---------------- 启动状态机 ---------------- */
static void ws_pump_maybe_stop(void);
static void wsh_pump_cb(void);

static int ws_pump_add(void)
{
    if (g_pump_on)
        return 1;
    if (a7c_ui_hook_add(A7C_HOOK_FRAME_PUMP, (void *)wsh_pump_cb, 0u) != 0)
        return 0;
    g_pump_on = 1u;
    return 1;
}

static void ws_pump_maybe_stop(void)
{
    if (!g_pump_on)
        return;
    if (g_active || g_start_pending || g_start_phase || g_start_confirm ||
        g_stop_confirm)
        return;
    (void)a7c_ui_hook_del(A7C_HOOK_FRAME_PUMP, (void *)wsh_pump_cb);
    g_pump_on = 0u;
}

static void wsh_draw(ZvcUi *ui);

static void ws_start_finish(int ok)
{
    g_start_phase = 0u;
    g_start_confirm = 0u;
    if (ok) {
        ws_pm_guard_ensure();
        if (g_active && g_ws)
            ws_notice(g_ws, wt(WT_RUNNING), NK_ACCENT);
    } else if (g_active && g_ws) {
        ws_notice(g_ws, wt(WT_FAIL), NK_ERROR);
    }
    if (g_active && g_ws && g_touch_ui) {
        ws_sync(g_ws);
        wsh_draw(g_touch_ui);
    }
    ws_pump_maybe_stop();
}

static int ws_start_schedule(u8 from_boot)
{
    if (g_start_pending || g_start_phase || g_start_confirm)
        return 1;
    g_start_pending = 1u;
    g_start_wait = from_boot ? WS_BOOT_DELAY_TICKS : 0u;
    if (!ws_pump_add()) {
        /* 钩子不可用：退回同步 ensure */
        int ok = wifi_embed_ensure();
        g_start_pending = 0u;
        ws_start_finish(ok);
        return ok;
    }
    return 1;
}

static void wsh_poll(void)
{
    WsState *s = g_ws;
    u32 old_seq, old_flags;
    char old_port[8], old_active[8];
    u32 old_autostart, old_has_active;
    if (!s || !g_active || s->modal != MODAL_NONE || ws_starting() ||
        g_stop_confirm)
        return;
    old_seq = s->snap.seq;
    old_flags = s->snap.flags;
    old_autostart = s->conf.autostart;
    old_has_active = s->conf.has_active;
    for (u32 i = 0u; i < (u32)sizeof old_port; i++) {
        old_port[i] = s->conf.port[i];
        old_active[i] = s->conf.active_port[i];
    }
    ws_sync(s);
    if (s->snap.seq != old_seq || s->snap.flags != old_flags ||
        s->conf.autostart != old_autostart ||
        s->conf.has_active != old_has_active ||
        !ws_eq(s->conf.port, old_port) ||
        !ws_eq(s->conf.active_port, old_active)) {
        if (g_touch_ui)
            wsh_draw(g_touch_ui);
    }
}

static void wsh_pump_cb(void)
{
    g_pump_ticks++;
    if (g_start_pending) {
        if (g_start_wait) {
            g_start_wait--;
        } else {
            g_start_pending = 0u;
            g_start_phase = 1u;
            if (g_active && g_ws && g_touch_ui) {
                ws_notice(g_ws, wt(WT_STARTING), NK_ACCENT);
                wsh_draw(g_touch_ui);
            }
        }
        if (g_start_pending)
            return;
    }
    if (g_start_phase == 1u) {
        if (wifi_embed_prepare())
            g_start_phase = 2u;
        else
            ws_start_finish(0);
        return;
    }
    if (g_start_phase == 2u) {
        if (wifi_embed_spawn()) {
            /* spawn 仅代表 exec 成功，需等 status 出现 ONLINE 才确认启动完成。 */
            g_start_phase = 0u;
            g_start_confirm = 1u;
            g_start_confirm_ticks = WS_START_CONFIRM_TICKS;
        } else {
            ws_start_finish(0);
        }
        return;
    }
    if (g_start_confirm) {
        if (ws_online_probe()) {
            ws_start_finish(1);
            return;
        }
        if (g_start_confirm_ticks)
            g_start_confirm_ticks--;
        if (!g_start_confirm_ticks) {
            ws_start_finish(0);
            return;
        }
        return;
    }
    if (g_stop_confirm) {
        if (!ws_online_probe()) {
            g_stop_confirm = 0u;
            if (g_active && g_ws) {
                ws_notice(g_ws, a7c_ui_text(ZVC_TXT_WIFI_STOPPED), NK_ACCENT);
                if (g_touch_ui) {
                    ws_sync(g_ws);
                    wsh_draw(g_touch_ui);
                }
            }
        } else {
            if (g_stop_confirm_ticks)
                g_stop_confirm_ticks--;
            if (!g_stop_confirm_ticks) {
                g_stop_confirm = 0u;
                if (g_active && g_ws) {
                    ws_notice(g_ws, wt(WT_FAIL), NK_ERROR);
                    if (g_touch_ui) {
                        ws_sync(g_ws);
                        wsh_draw(g_touch_ui);
                    }
                }
            }
        }
        if (g_stop_confirm)
            return;
    }
    if ((g_pump_ticks % WS_POLL_TICKS) == 0u)
        wsh_poll();
    if (g_active && g_ws && g_ws->notice && g_ws->notice_ttl) {
        if (--g_ws->notice_ttl == 0u) {
            ws_clear_notice(g_ws);
            if (g_touch_ui)
                wsh_draw(g_touch_ui);
        }
    }
    ws_pump_maybe_stop();
}

/* ---------------- 端口键盘逻辑 ---------------- */
static const char *wsh_key_text(u32 row, u32 col)
{
    u32 idx;
    if (row >= 4u)
        return col == 0u ? wt(WT_KEY_BACK) : wt(WT_KEY_SAVE);
    idx = row * 3u + col;
    if (idx < 9u) {
        static const char *const digits[9] = {
            "1", "2", "3", "4", "5", "6", "7", "8", "9"
        };
        return digits[idx];
    }
    if (idx == 9u)
        return wt(WT_KEY_DEL);
    if (idx == 10u)
        return "0";
    return wt(WT_KEY_CLEAR);
}

static u32 wsh_row_cols(u32 row)
{
    return row < 4u ? 3u : 2u;
}

static u32 wsh_band_y(u32 row)
{
    return row < 4u ? (KB_ROW_Y0 + row * KB_ROW_PITCH) : KB_ACT_Y;
}

static void wsh_key_rect(u32 row, u32 col, u32 *x, u32 *y, u32 *w, u32 *h)
{
    if (row >= 4u) {
        *x = col ? (UI_X + KB_ACT_W + KB_ACT_GAP) : UI_X;
        *y = KB_ACT_Y;
        *w = KB_ACT_W;
        *h = KB_CELL_H;
        return;
    }
    *x = UI_X + col * KB_CELL_W;
    *y = KB_ROW_Y0 + row * KB_ROW_PITCH;
    *w = KB_CELL_W - 8u;
    *h = KB_CELL_H;
}

static int wsh_key_hit(int16_t x, int16_t y, u32 *row, u32 *col)
{
    u32 r;
    u32 c;
    if (x < (int16_t)UI_X || x >= (int16_t)(UI_X + UI_W))
        return 0;
    if (y >= (int16_t)KB_ACT_Y && y < (int16_t)(KB_ACT_Y + KB_CELL_H)) {
        *row = 4u;
        *col = (u32)(x >= (int16_t)(UI_X + KB_ACT_W + KB_ACT_GAP / 2)) ? 1u : 0u;
        return 1;
    }
    if (y < (int16_t)KB_ROW_Y0 ||
        y >= (int16_t)(KB_ROW_Y0 + 4u * KB_ROW_PITCH - (KB_ROW_PITCH - KB_CELL_H)))
        return 0;
    r = (u32)(y - (int16_t)KB_ROW_Y0) / KB_ROW_PITCH;
    if (r >= 4u)
        return 0;
    if ((u32)(y - (int16_t)KB_ROW_Y0) % KB_ROW_PITCH >= KB_CELL_H)
        return 0;
    c = (u32)(x - (int16_t)UI_X) / KB_CELL_W;
    if (c >= 3u)
        return 0;
    *row = r;
    *col = c;
    return 1;
}

static void wsh_kp_move_h(WsState *s, int right)
{
    u32 n = wsh_row_cols(s->kp_row);
    if (right)
        s->kp_col = (s->kp_col + 1u >= n) ? 0u : (s->kp_col + 1u);
    else
        s->kp_col = (s->kp_col == 0u) ? (n - 1u) : (s->kp_col - 1u);
}

static void wsh_kp_move_v(WsState *s, int down)
{
    if (down)
        s->kp_row = (s->kp_row + 1u >= 5u) ? 0u : (s->kp_row + 1u);
    else
        s->kp_row = (s->kp_row == 0u) ? 4u : (s->kp_row - 1u);
    if (s->kp_col >= wsh_row_cols(s->kp_row))
        s->kp_col = wsh_row_cols(s->kp_row) - 1u;
}

static void wsh_port_enter(WsState *s)
{
    u32 n = 0u;
    while (s->conf.port[n] && n < PORT_MAX_DIGITS &&
           s->conf.port[n] >= '0' && s->conf.port[n] <= '9') {
        s->port[n] = s->conf.port[n];
        n++;
    }
    s->port[n] = 0;
    s->port_len = n;
    s->kp_row = 0u;
    s->kp_col = 0u;
    s->modal = MODAL_PORT;
    ws_clear_notice(s);
}

static void wsh_port_ok(WsState *s)
{
    u32 r = s->kp_row;
    u32 c = s->kp_col;
    if (r < 4u) {
        u32 idx = r * 3u + c;
        if (idx < 9u || idx == 10u) {
            char d = (idx < 9u) ? (char)('1' + idx) : '0';
            if (s->port_len < PORT_MAX_DIGITS) {
                s->port[s->port_len++] = d;
                s->port[s->port_len] = 0;
            }
            ws_clear_notice(s);
            return;
        }
        if (idx == 9u) { /* 删除 */
            if (s->port_len > 0u) {
                s->port_len--;
                s->port[s->port_len] = 0;
            }
            ws_clear_notice(s);
            return;
        }
        /* 清空 */
        s->port_len = 0u;
        s->port[0] = 0;
        ws_clear_notice(s);
        return;
    }
    if (c == 0u) { /* 返回 */
        s->modal = MODAL_NONE;
        ws_clear_notice(s);
        return;
    }
    /* 保存 */
    {
        u32 v = 0u;
        if (s->port_len == 0u) {
            ws_notice(s, wt(WT_PORT_RANGE), NK_ERROR);
            return;
        }
        for (u32 i = 0u; i < s->port_len; i++)
            v = v * 10u + (u32)(s->port[i] - '0');
        if (v < 1u || v > 65535u) {
            ws_notice(s, wt(WT_PORT_RANGE), NK_ERROR);
            return;
        }
        if (!(s->snap.flags & A7C_WIFI_FLAG_ONLINE)) {
            ws_notice(s, a7c_ui_text(ZVC_TXT_WIFI_STOPPED), NK_ERROR);
            return;
        }
        if (ws_send_port(s, v)) {
            s->modal = MODAL_NONE;
            ws_notice(s, wt(WT_SAVED), NK_ACCENT);
        }
    }
}

/* ---------------- 绘制 ---------------- */
static int wsh_port_pending(const WsState *s)
{
    if (!(s->snap.flags & A7C_WIFI_FLAG_ONLINE) || !s->conf.has_active)
        return 0;
    return !ws_eq(s->conf.active_port, s->conf.port);
}

static void wsh_draw_bar(WsState *s)
{
    const char *bt = 0;
    ZvcUiColor bc = ZVC_UI_COLOR_ROW_BG;
    if (s->notice) {
        bt = s->notice;
        if (s->notice_kind == NK_ACCENT)
            bc = ZVC_UI_COLOR_ACCENT;
        else if (s->notice_kind == NK_ERROR)
            bc = ZVC_UI_COLOR_DANGER_BG;
    } else if (s->modal == MODAL_PORT) {
        bt = wt(WT_HINT_PORT);
    } else if (wsh_port_pending(s)) {
        bt = wt(WT_PENDING_HINT);
    } else {
        bt = wt(WT_HINT_MAIN);
    }
    ws_pcol(WP_BAR, bc);
    ws_ptext(WL_BAR, bt);
}

static void wsh_draw_main(WsState *s)
{
    char meta[64];
    char *p;
    const char *st;
    u32 sel = s->sel;
    if (sel >= WS_ROWS)
        sel = WS_ROWS - 1u;
    s->sel = sel;

    if (s->snap.flags & A7C_WIFI_FLAG_ONLINE)
        st = wt(WT_RUNNING);
    else if (ws_starting())
        st = wt(WT_STARTING);
    else if (g_stop_confirm)
        st = wt(WT_STOPPING);
    else
        st = wt(WT_STOPPED);

    for (u32 i = 0u; i < WS_ROWS; i++)
        ws_pcol(WP_ROW0 + i, ZVC_UI_COLOR_ROW_BG);
    ws_pcol(WP_INPUT, ZVC_UI_COLOR_TRANSPARENT);
    ws_ptext(WL_INPUT, "");
    for (u32 i = 0u; i < WS_KEYS; i++)
        ws_ptext(WL_KEY0 + i, "");

    ws_ptext(WL_TITLE, wt(WT_TITLE));
    p = meta;
    p = ws_app(p, st);
    if (s->snap.flags & A7C_WIFI_FLAG_ONLINE) {
        p = ws_app(p, " · ");
        p = ws_app(p, s->conf.has_active && s->conf.active_port[0]
                          ? s->conf.active_port
                          : s->conf.port);
    }
    *p = 0;
    ws_ptext(WL_META, meta);

    ws_ptext(WL_RN0 + 0u, wt(WT_SERVICE));
    ws_ptext(WL_RN0 + 1u, wt(WT_PORT));
    ws_ptext(WL_RN0 + 2u, wt(WT_AUTOSTART));
    ws_ptext(WL_RV0 + 0u, st);
    ws_ptext(WL_RV0 + 1u, s->conf.port[0] ? s->conf.port : "7778");
    ws_ptext(WL_RV0 + 2u, s->conf.autostart ? wt(WT_ON) : wt(WT_OFF));

    ws_pcol(WP_MARK, ZVC_UI_COLOR_ACCENT);
    zvc_ui_panel_rect_i(ws_panel(WP_MARK), UI_X, ROW_Y + sel * ROW_PITCH,
                        4u, ROW_H);
}

static void wsh_draw_port(WsState *s)
{
    ws_ptext(WL_TITLE, wt(WT_PORT_TITLE));
    ws_ptext(WL_META, "");
    for (u32 i = 0u; i < WS_ROWS; i++) {
        ws_pcol(WP_ROW0 + i, ZVC_UI_COLOR_TRANSPARENT);
        ws_ptext(WL_RN0 + i, "");
        ws_ptext(WL_RV0 + i, "");
    }
    ws_pcol(WP_INPUT, ZVC_UI_COLOR_ROW_BG);
    ws_ptext(WL_INPUT, s->port_len ? s->port : wt(WT_INPUT_PH));
    for (u32 r = 0u; r < 5u; r++) {
        for (u32 c = 0u; c < wsh_row_cols(r); c++)
            ws_ptext(WL_KEY0 + (r < 4u ? r * 3u + c : 12u + c),
                     wsh_key_text(r, c));
    }
    {
        u32 x, y, w, h;
        wsh_key_rect(s->kp_row, s->kp_col, &x, &y, &w, &h);
        ws_pcol(WP_MARK, ZVC_UI_COLOR_ACCENT);
        zvc_ui_panel_rect_i(ws_panel(WP_MARK), x, y, w, h);
    }
}

static void wsh_draw(ZvcUi *ui)
{
    WsState *s = g_ws;
    (void)ui;
    if (!s || g_built != 1u)
        return;
    if (s->modal == MODAL_PORT)
        wsh_draw_port(s);
    else
        wsh_draw_main(s);
    wsh_draw_bar(s);
}

/* ---------------- 输入处理 ---------------- */
static int wsh_port_hit(int16_t x, int16_t y, u32 *row, u32 *col)
{
    return wsh_key_hit(x, y, row, col);
}

static int wsh_row_hit(int16_t x, int16_t y, u32 *row)
{
    u32 r;
    if (x < (int16_t)UI_X || x >= (int16_t)(UI_X + UI_W))
        return 0;
    if (y < (int16_t)ROW_Y)
        return 0;
    r = (u32)(y - (int16_t)ROW_Y) / ROW_PITCH;
    if (r >= WS_ROWS)
        return 0;
    if ((u32)(y - (int16_t)ROW_Y) % ROW_PITCH >= ROW_H)
        return 0;
    *row = r;
    return 1;
}

static int32_t wsh_action(ZvcUi *ui, ZvcUiKey key)
{
    WsState *s = g_ws;
    if (!s || !g_active)
        return 0;
    if (key == ZVC_UI_KEY_REFRESH_PASS) {
        ws_sync(s);
        wsh_draw(ui);
        return 0;
    }

    if (s->modal == MODAL_PORT) {
        /* 键盘内方向键只移动焦点，不必每次读 status/conf。 */
        if (key == ZVC_UI_KEY_LEFT || key == ZVC_UI_KEY_RIGHT ||
            key == ZVC_UI_KEY_UP || key == ZVC_UI_KEY_DOWN) {
            ws_clear_notice(s);
            if (key == ZVC_UI_KEY_LEFT)
                wsh_kp_move_h(s, 0);
            else if (key == ZVC_UI_KEY_RIGHT)
                wsh_kp_move_h(s, 1);
            else if (key == ZVC_UI_KEY_UP)
                wsh_kp_move_v(s, 0);
            else
                wsh_kp_move_v(s, 1);
            wsh_draw(ui);
            return 1;
        }
        ws_sync(s);
        switch (key) {
        case ZVC_UI_KEY_OK:
            wsh_port_ok(s);
            ws_sync(s);
            wsh_draw(ui);
            return 1;
        case ZVC_UI_KEY_REFRESH:
        case ZVC_UI_KEY_DIAL:
            ws_clear_notice(s);
            wsh_draw(ui);
            return 1;
        default:
            wsh_draw(ui);
            return 0;
        }
    }

    ws_sync(s);
    switch (key) {
    case ZVC_UI_KEY_LEFT:
    case ZVC_UI_KEY_RIGHT:
        ws_clear_notice(s);
        wsh_draw(ui);
        return 1;
    case ZVC_UI_KEY_UP:
        ws_clear_notice(s);
        if (s->sel > 0u)
            s->sel--;
        wsh_draw(ui);
        return 1;
    case ZVC_UI_KEY_DOWN:
        ws_clear_notice(s);
        if (s->sel + 1u < WS_ROWS)
            s->sel++;
        wsh_draw(ui);
        return 1;
    case ZVC_UI_KEY_OK:
        ws_clear_notice(s);
        if (g_stop_confirm) {
            ws_notice(s, wt(WT_STOPPING), NK_ACCENT);
        } else if (s->sel == 0u) {
            if (ws_starting()) {
                ws_notice(s, wt(WT_STARTING), NK_ACCENT);
            } else if (s->snap.flags & A7C_WIFI_FLAG_ONLINE) {
                if (wifi_embed_set_enabled(0)) {
                    if (wifi_embed_stop()) {
                        g_stop_confirm = 1u;
                        g_stop_confirm_ticks = WS_STOP_CONFIRM_TICKS;
                        ws_notice(s, wt(WT_STOPPING), NK_ACCENT);
                    } else {
                        ws_notice(s, wt(WT_FAIL), NK_ERROR);
                    }
                } else {
                    ws_notice(s, wt(WT_FAIL), NK_ERROR);
                }
            } else {
                if (wifi_embed_set_enabled(1)) {
                    ws_notice(s, wt(WT_STARTING), NK_ACCENT);
                    (void)ws_start_schedule(0u);
                } else {
                    ws_notice(s, wt(WT_FAIL), NK_ERROR);
                }
            }
        } else if (s->sel == 1u) {
            if (!(s->snap.flags & A7C_WIFI_FLAG_ONLINE)) {
                ws_notice(s, a7c_ui_text(ZVC_TXT_WIFI_STOPPED), NK_ERROR);
            } else {
                wsh_port_enter(s);
            }
        } else {
            u32 nv = s->conf.autostart ? 0u : 1u;
            if (s->snap.flags & A7C_WIFI_FLAG_ONLINE) {
                if (ws_send_autostart(s, nv)) {
                    if (!s->conf.autostart)
                        (void)wifi_embed_set_enabled(1);
                    s->conf.autostart = nv;
                    ws_notice(s, wt(WT_SAVED), NK_ACCENT);
                }
            } else {
                WifiBackend be;
                int ok;
                ws_zero(&be, (u32)sizeof be);
                (void)wifi_backend_open(&be);
                ok = wifi_backend_write_conf(&be, s->rd, (u32)sizeof s->rd,
                                             &s->conf, nv);
                if (ok) {
                    if (nv)
                        (void)wifi_embed_set_enabled(1);
                    s->conf.autostart = nv;
                    ws_notice(s, wt(WT_SAVED), NK_ACCENT);
                } else {
                    ws_notice(s, wt(WT_FAIL), NK_ERROR);
                }
            }
        }
        ws_sync(s);
        wsh_draw(ui);
        return 1;
    case ZVC_UI_KEY_REFRESH:
    case ZVC_UI_KEY_DIAL:
        ws_clear_notice(s);
        ws_sync(s);
        wsh_draw(ui);
        return 1;
    default:
        wsh_draw(ui);
        return 0;
    }
}

static int32_t wsh_touch(const ZvcUiTouchEvent *ev, uint32_t arg)
{
    WsState *s = g_ws;
    (void)arg;
    if (!ev || !s || !g_active || g_built != 1u || !g_touch_ui)
        return 0;
    if (ev->phase == ZVC_UI_TOUCH_CANCEL) {
        g_touch_kind = 0u;
        return 1;
    }
    if (ev->phase == ZVC_UI_TOUCH_DOWN) {
        g_touch_kind = 0u;
        if (s->modal == MODAL_PORT) {
            u32 r, c;
            if (wsh_port_hit(ev->x, ev->y, &r, &c)) {
                s->kp_row = r;
                s->kp_col = c;
                g_touch_kind = 1u;
                g_touch_row = r;
                g_touch_col = c;
                ws_clear_notice(s);
                wsh_draw(g_touch_ui);
                return 1;
            }
            if (ev->y >= (int16_t)INPUT_Y &&
                ev->y < (int16_t)(KB_ACT_Y + KB_CELL_H))
                return 1;
            return 0;
        }
        {
            u32 r;
            if (wsh_row_hit(ev->x, ev->y, &r)) {
                s->sel = r;
                g_touch_kind = 2u;
                g_touch_row = r;
                ws_clear_notice(s);
                wsh_draw(g_touch_ui);
                return 1;
            }
        }
        return 0;
    }
    if (ev->phase == ZVC_UI_TOUCH_UP) {
        u32 kind = g_touch_kind;
        g_touch_kind = 0u;
        if (ev->flags & ZVC_UI_TOUCH_FLAG_MOVED)
            return kind ? 1 : 0;
        if (kind == 1u) {
            u32 r, c;
            if (s->modal != MODAL_PORT)
                return 0;
            if (!wsh_port_hit(ev->x, ev->y, &r, &c))
                return 1;
            s->kp_row = r;
            s->kp_col = c;
            if (r != g_touch_row || c != g_touch_col) {
                wsh_draw(g_touch_ui);
                return 1;
            }
            (void)wsh_action(g_touch_ui, ZVC_UI_KEY_OK);
            return 1;
        }
        if (kind == 2u) {
            u32 r;
            if (s->modal != MODAL_NONE)
                return 1;
            if (!wsh_row_hit(ev->x, ev->y, &r) || r != g_touch_row)
                return 1;
            (void)wsh_action(g_touch_ui, ZVC_UI_KEY_OK);
            return 1;
        }
        return 0;
    }
    return 0;
}

/* ---------------- 控件构建 ---------------- */
static int wsh_ui_build(ZvcUi *ui)
{
    int ok = 1;
    if (g_built == 1u)
        return 1;
    if (g_built == 2u)
        return 0;
    if (!g_pool) {
        g_pool = zvc_ui_pool(ui, ZVC_UI_BYTES(WS_PANELS, WS_LABELS));
        if (!g_pool) {
            g_built = 2u;
            return 0;
        }
    }
    if (!zvc_ui_layer_new(&g_ly, "A7C_WSH_UI", 1)) {
        g_built = 2u;
        return 0;
    }
    zvc_ui_panel_init_i(&g_ly, ws_panel(WP_BG), 0u, 0u, ZVC_UI_SCREEN_W,
                        ZVC_UI_SCREEN_H, ZVC_UI_COLOR_BG);
    zvc_ui_panel_init_i(&g_ly, ws_panel(WP_ACCENT), UI_X, 14u, 6u, 28u,
                        ZVC_UI_COLOR_ACCENT);
    zvc_ui_panel_init_i(&g_ly, ws_panel(WP_HDIV), UI_X, 56u, UI_W, 1u,
                        ZVC_UI_COLOR_DIVIDER);
    for (u32 i = 0u; i < WS_ROWS; i++)
        zvc_ui_panel_init_i(&g_ly, ws_panel(WP_ROW0 + i), UI_X,
                            ROW_Y + i * ROW_PITCH, UI_W, ROW_H,
                            ZVC_UI_COLOR_ROW_BG);
    zvc_ui_panel_init_i(&g_ly, ws_panel(WP_INPUT), UI_X, INPUT_Y, UI_W,
                        INPUT_H, ZVC_UI_COLOR_TRANSPARENT);
    zvc_ui_panel_init_i(&g_ly, ws_panel(WP_BAR), UI_X, BAR_Y, UI_W, BAR_H,
                        ZVC_UI_COLOR_ROW_BG);
    zvc_ui_panel_init_i(&g_ly, ws_panel(WP_MARK), UI_X, ROW_Y, 4u, ROW_H,
                        ZVC_UI_COLOR_ACCENT);

    ok &= zvc_ui_label_init_i(&g_ly, ws_label(WL_TITLE), 36u, 8u, 280u,
                              38u, ZVC_UI_HA_LEFT, wt(WT_TITLE), 0);
    ok &= zvc_ui_label_init_i(&g_ly, ws_label(WL_META), 320u, 10u, 300u,
                              34u, ZVC_UI_HA_RIGHT, "", 0);
    ok &= zvc_ui_label_init_i(&g_ly, ws_label(WL_BAR), 32u, BAR_Y + 1u,
                              UI_W - 24u, BAR_H - 2u, ZVC_UI_HA_LEFT, "", 0);
    for (u32 i = 0u; i < WS_ROWS; i++) {
        u32 y = ROW_Y + i * ROW_PITCH;
        ok &= zvc_ui_label_init_i(&g_ly, ws_label(WL_RN0 + i), 36u,
                                  y + 4u, 284u, ROW_H - 8u, ZVC_UI_HA_LEFT,
                                  "", 0);
        ok &= zvc_ui_label_init_i(&g_ly, ws_label(WL_RV0 + i), 320u,
                                  y + 4u, 284u, ROW_H - 8u, ZVC_UI_HA_RIGHT,
                                  "", 0);
    }
    ok &= zvc_ui_label_init_i(&g_ly, ws_label(WL_INPUT), 36u,
                              INPUT_Y + 6u, 568u, INPUT_H - 12u,
                              ZVC_UI_HA_CENTER, "", 0);
    for (u32 r = 0u; r < 5u; r++) {
        for (u32 c = 0u; c < wsh_row_cols(r); c++) {
            u32 li = r < 4u ? r * 3u + c : 12u + c;
            u32 x, y, w, h;
            wsh_key_rect(r, c, &x, &y, &w, &h);
            ok &= zvc_ui_label_init_i(&g_ly, ws_label(WL_KEY0 + li), x,
                                      y + 2u, w, h - 4u,
                                      ZVC_UI_HA_CENTER, "", 0);
        }
    }
    if (!ok) {
        g_built = 2u;
        return 0;
    }
    g_built = 1u;
    return 1;
}

/* ---------------- 生命周期回调 ---------------- */
static int32_t wsh_enter(ZvcUi *ui, uint32_t route)
{
    WsState *s;
    (void)route;
    if (g_active)
        return 0;
    if (!wsh_ui_build(ui))
        return 0;
    s = (WsState *)a7c_ui_mem_alloc((u32)sizeof(WsState), 8u);
    if (!s)
        return 0;
    ws_zero(s, (u32)sizeof(*s));
    g_ws = s;
    g_touch_kind = 0u;
    g_touch_row = 0u;
    g_touch_col = 0u;
    s->sel = 0u;
    s->modal = MODAL_NONE;
    /* 后台默认不启动：进入页面只同步只读快照；不检查 wifi_mgmt。 */
    ws_pm_guard_ensure();
    ws_sync(s);
    g_active = 1u;
    zvc_ui_layer_show(g_ly.layer);
    g_touch_ui = ui;
    if (a7c_ui_hook_add(A7C_HOOK_TOUCH, (void *)wsh_touch, 0u) != 0) {
        zvc_ui_layer_hide(g_ly.layer);
        g_touch_ui = 0;
        g_touch_kind = 0u;
        g_ws = 0;
        g_active = 0u;
        return 0;
    }
    (void)ws_pump_add();
    wsh_draw(ui);
    return 1;
}

static void wsh_draw_cb(ZvcUi *ui)
{
    wsh_draw(ui);
}

static int32_t wsh_leave(ZvcUi *ui)
{
    (void)ui;
    (void)a7c_ui_hook_del(A7C_HOOK_TOUCH, (void *)wsh_touch);
    g_touch_ui = 0;
    g_touch_kind = 0u;
    if (!g_active)
        return (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7;
    zvc_ui_layer_hide(g_ly.layer);
    g_active = 0u;
    g_ws = 0;
    ws_pump_maybe_stop();
    return (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7;
}

/* 首次进入菜单加载 boot 模块时由装载器调用：autostart=1 时清除 daemon_off、
 * 装 PM 保护钩子并延迟 15 tick 预约分步启动；不检查 wifi_mgmt。
 * 注意：A7C deferred preload 下触发点为首次进入菜单，不是上电瞬间。 */
__attribute__((visibility("default")))
int32_t a7c_mod_init(void)
{
    WifiBackend be;
    A7cWifiConf c;
    char rd[512];
    ws_zero(&be, (u32)sizeof be);
    ws_zero(&c, (u32)sizeof c);
    if (!wifi_backend_open(&be))
        return 0;
    if (wifi_backend_config(&be, rd, (u32)sizeof rd, &c) != A7C_WIFI_OK ||
        !c.autostart)
        return 0;
    (void)wifi_embed_set_enabled(1);
    ws_pm_guard_ensure();
    (void)ws_start_schedule(1u);
    return 0;
}

const A7cUiModule zvc_mod_wifi_shell_lite = {
    .struct_size = sizeof(A7cUiModule),
    .id = "wifi_shell_lite",
    .title = ZVC_TXT_WIFI,
    .kind = ZVC_UI_KIND_PAGE,
    .route = WS_MOD_ROUTE,
    .order = WS_MOD_ORDER,
    .panel_budget = WS_PANELS,
    .label_budget = WS_LABELS,
    .enter = wsh_enter,
    .action = wsh_action,
    .draw = wsh_draw_cb,
    .leave = wsh_leave,
};
#if !defined(A7C_UI_DYNAMIC)
A7C_UI_MODULE_REGISTER(zvc_mod_wifi_shell_lite);
#endif

__attribute__((visibility("default")))
const A7cPage7Def a7c_mod_page7 = {
    .count = 1u,
    .entries = {
        { .title = ZVC_TXT_WIFI, .route = 0u,
          .kind = A7C_PAGE7_KIND_PAGE, .order = WS_P7_ORDER },
    },
};
