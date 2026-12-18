/* ui_wifi.c -- Wi-Fi Shell 管理面板（640x480 四代菜单风格）
 *
 * 5 页签：状态 / 网络 / 操作 / 端口 / 功能。
 * 经 Host ABI v7 通用 FS/IPC 服务访问 wifi_shell daemon（/tmp/wifi_shell）：
 *   - FS 只读：state/{status,scan,job}、profiles.conf、wifi_shell.conf、
 *     wifi_shell.port、wifi_shell.bind；
 *   - IPC 通道 WIFI（非阻塞）：scan / connect / disconnect / restart /
 *     config set <key> <value>（host 自动附加 --async）。
 * 不直接做文件/网络 I/O、不起线程、不阻塞 UI 线程；draw 只用缓存状态。
 * 动态三语文案经 a7c_ui_title_register 注册（不修改核心静态文案表）。
 *
 * 控件预算：16 Panel + 18 Label（全局 47/48 Panel、64/64 Label）。
 */
#include "../../ui_core/zvc_ui.h"
#include "../../ui_core/zvc_ui_widget.h"
#include "../../ui_core/a7c_ui_mod.h"
#include "../../zvc_lang.h"
#include "wifi_snap.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t i32;

#define A7C_UI_MOD_RAM_BUDGET 12288u

#define WIFI_PANELS 16u
#define WIFI_LABELS 18u
#define WIFI_TABS   5u
#define WIFI_ROWS   5u

/* 模块私有描述符常量（不写回公共头）。 */
#define WIFI_MOD_ROUTE 0u
#define WIFI_MOD_ORDER 30
#define WIFI_P7_ORDER  40

enum {
    WT_TITLE = 0,
    WT_ACTIONS,
    WT_PORT,
    WT_FEATURES,
    WT_DAEMON,
    WT_RUNNING,
    WT_SHELL_PORT,
    WT_LISTEN_SCOPE,
    WT_ALL_NET,
    WT_LOCAL_ONLY,
    WT_RESTART_DAEMON,
    WT_APPLY_CFG,
    WT_SAVED_RESTART,
    WT_FEAT_WIFI,
    WT_FEAT_SHELL,
    WT_FEAT_SAVE,
    WT_FEAT_AUTO,
    WT_ON,
    WT_OFF,
    WT_HINT_STATUS,
    WT_HINT_ACTIONS,
    WT_HINT_PORT,
    WT_HINT_EDIT,
    WT_HINT_FEAT,
    WT_SCAN_HINT,
    WT_WIFI_OFF,
    WT_PORT_RANGE,
    WT_RESULTS,
    WT_OPEN,
    WT_ENC,
    WT_SCAN_NET,
    WT_COUNT
};

/* 动态三语文案（静态 rodata；注册后经 a7c_ui_text 取当前语言）。 */
static const char *const g_cn[WT_COUNT] = {
    "Wi-Fi Shell", "操作", "端口", "功能", "后台服务", "运行中",
    "Shell 端口", "监听范围", "全部网络", "仅本机", "重启后台", "应用配置",
    "已保存　重启后台后生效", "Wi-Fi 管理", "Shell 命令", "保存密码",
    "自动重连", "开", "关", "左右换页　MENU退出",
    "上下选择　OK执行　左右换页", "上下选择　OK编辑/切换　左右换页",
    "左右选位　上下改数　OK保存　MENU取消", "上下选择　OK切换　左右换页",
    "按 OK 扫描附近网络", "Wi-Fi 管理已关闭", "端口需为 1-65535", "个结果",
    "开放", "加密", "扫描网络"
};
static const char *const g_tw[WT_COUNT] = {
    "Wi-Fi Shell", "操作", "連接埠", "功能", "後台服務", "執行中",
    "Shell 連接埠", "監聽範圍", "全部網路", "僅本機", "重啟後台", "套用設定",
    "已儲存　重啟後台後生效", "Wi-Fi 管理", "Shell 命令", "儲存密碼",
    "自動重新連線", "開", "關", "左右換頁　MENU結束",
    "上下選擇　OK執行　左右換頁", "上下選擇　OK編輯/切換　左右換頁",
    "左右選位　上下改數　OK儲存　MENU取消", "上下選擇　OK切換　左右換頁",
    "按 OK 掃描附近網路", "Wi-Fi 管理已關閉", "連接埠需為 1-65535", "個結果",
    "開放", "加密", "掃描網路"
};
static const char *const g_en[WT_COUNT] = {
    "Wi-Fi Shell", "Actions", "Port", "Features", "Daemon", "Running",
    "Shell port", "Listen scope", "All networks", "Local only",
    "Restart daemon", "Apply config", "Saved; restart daemon to apply",
    "Wi-Fi control", "Shell commands", "Save passwords", "Auto reconnect",
    "On", "Off", "L/R page · MENU exit",
    "Up/Dn · OK run · L/R", "Up/Dn · OK edit/toggle · L/R",
    "L/R digit · Up/Dn value · OK save · MENU cancel",
    "Up/Dn · OK toggle · L/R", "Press OK to scan",
    "Wi-Fi control is off", "Port must be 1-65535", "results",
    "Open", "Encrypted", "Scan networks"
};
static u32 g_tid[WT_COUNT];
static u8 g_txt_ready;

/* 控件索引（预算内复用）。 */
enum {
    WP_BG = 0,
    WP_ACCENT,
    WP_HDIV,
    WP_TAB0, /* WP_TAB0..WP_TAB0+WIFI_TABS-1 */
    WP_ROW0 = WP_TAB0 + WIFI_TABS, /* WP_ROW0..WP_ROW0+WIFI_ROWS-1 */
    WP_MARK = WP_ROW0 + WIFI_ROWS,
    WP_THUMB,
    WP_BAR,
};

enum {
    WL_TITLE = 0,
    WL_META,
    WL_TAB0, /* 5 */
    WL_NAME0 = WL_TAB0 + WIFI_TABS, /* 5 */
    WL_STAT0 = WL_NAME0 + WIFI_ROWS, /* 5 */
    WL_BAR = WL_STAT0 + WIFI_ROWS,
};

enum {
    WIFI_TAB_STATUS = 0,
    WIFI_TAB_NETWORK,
    WIFI_TAB_ACTIONS,
    WIFI_TAB_PORT,
    WIFI_TAB_FEATURES,
};

#define UI_X        20u
#define UI_W        600u
#define TAB_W       112u
#define TAB_STEP    122u
#define TAB_Y       68u
#define TAB_H       42u
#define ROW_Y       124u
#define ROW_H       50u
#define ROW_PITCH   57u
#define BAR_Y       420u
#define BAR_H       34u

/* 提示条颜色类型 */
#define NK_NEUTRAL 0u
#define NK_ACCENT  1u
#define NK_ERROR   2u

typedef struct {
    A7cWifiSnap snap;
    A7cWifiScan scan;
    A7cWifiProfiles profs;
    A7cWifiConf conf;
    u32 tab;
    u32 sel[WIFI_TABS];
    u32 edit; /* 端口编辑态 0/1 */
    u32 digit; /* 0..4 */
    char digits[6];
    u32 notice_id; /* 0 或文案 ID */
    u8 notice_kind;
    char rd[WIFI_SNAP_READ_BUF];
} WifiState;
typedef char wifi_state_size_check[((sizeof(WifiState) <= 12288u) ? 1 : -1)];

static ZvcUiLayer g_ly;
static void *g_pool;
static u8 g_built;
static u8 g_active;
static WifiState *g_ws;

/* ---------------- 无 libc 小工具 ---------------- */
static void w_zero(void *p, u32 n)
{
    u8 *d = (u8 *)p;
    for (u32 i = 0u; i < n; i++)
        d[i] = 0;
}

static int s_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static u32 s_len(const char *s)
{
    u32 n = 0u;
    while (s && s[n])
        n++;
    return n;
}

static char *app(char *p, const char *s)
{
    while (s && *s)
        *p++ = *s++;
    return p;
}

static char *appu(char *p, u32 v)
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

static char *appi(char *p, i32 v)
{
    if (v < 0) {
        *p++ = '-';
        return appu(p, (u32)(-v));
    }
    return appu(p, (u32)v);
}

static const char *wt(u32 i)
{
    if (i < (u32)WT_COUNT) {
        if (g_tid[i] != A7C_UI_TITLE_FAIL)
            return a7c_ui_text(g_tid[i]);
        return g_cn[i];
    }
    return "";
}

static u32 wt_id(u32 i)
{
    if (i < (u32)WT_COUNT && g_tid[i] != A7C_UI_TITLE_FAIL)
        return g_tid[i];
    return ZVC_TXT_WIFI_ERR_FAIL;
}

static void wifi_texts_init(void)
{
    if (g_txt_ready)
        return;
    g_txt_ready = 1u;
    for (u32 i = 0u; i < (u32)WT_COUNT; i++)
        g_tid[i] = a7c_ui_title_register(g_cn[i], g_tw[i], g_en[i]);
}

static u8 *w_panel(u32 i)
{
    return (u8 *)g_pool + i * ZVC_UI_PANEL_SLOT;
}

static u8 *w_label(u32 i)
{
    return (u8 *)g_pool + WIFI_PANELS * ZVC_UI_PANEL_SLOT +
           i * ZVC_UI_LABEL_SLOT;
}

static void w_pcol(u32 i, ZvcUiColor c)
{
    zvc_ui_panel_color(w_panel(i), c);
}

static void w_ptext(u32 i, const char *s)
{
    zvc_ui_label_text(w_label(i), s);
}

/* ---------------- 文案/状态辅助 ---------------- */
static int job_busy(const A7cWifiSnap *s)
{
    return s_eq(s->job_state, "queued") || s_eq(s->job_state, "running");
}

static const char *job_run_text(const A7cWifiSnap *s)
{
    if (s_eq(s->job_name, "scan"))
        return a7c_ui_text(ZVC_TXT_WIFI_SCANNING);
    if (s_eq(s->job_name, "connect"))
        return a7c_ui_text(ZVC_TXT_WIFI_CONNECTING);
    if (s_eq(s->job_name, "disconnect"))
        return a7c_ui_text(ZVC_TXT_WIFI_DISCONNECTING);
    if (s_eq(s->job_name, "up"))
        return a7c_ui_text(ZVC_TXT_WIFI_UP);
    if (s_eq(s->job_name, "down"))
        return a7c_ui_text(ZVC_TXT_WIFI_DOWN);
    return a7c_ui_text(ZVC_TXT_WIFI_BUSY);
}

static const char *job_err_text(const A7cWifiSnap *s)
{
    const char *e = s->job_error;
    if (!e[0])
        return 0;
    if (s_eq(e, "external_supplicant"))
        return a7c_ui_text(ZVC_TXT_WIFI_ERR_EXT);
    if (s_eq(e, "wpa_timeout"))
        return a7c_ui_text(ZVC_TXT_WIFI_ERR_WPA);
    if (s_eq(e, "dhcp_timeout"))
        return a7c_ui_text(ZVC_TXT_WIFI_ERR_DHCP);
    if (s_eq(e, "scan_timeout"))
        return a7c_ui_text(ZVC_TXT_WIFI_ERR_SCAN);
    if (s_eq(e, "bad_psk"))
        return a7c_ui_text(ZVC_TXT_WIFI_ERR_PSK);
    if (s_eq(e, "no_iface"))
        return a7c_ui_text(ZVC_TXT_WIFI_NO_IFACE);
    if (s_eq(e, "supplicant_start_failed") || s_eq(e, "wpa_unavailable"))
        return a7c_ui_text(ZVC_TXT_WIFI_ERR_DRV);
    if (s_eq(e, "lock_timeout"))
        return a7c_ui_text(ZVC_TXT_WIFI_ERR_LOCK);
    if (s_eq(e, "daemon_not_running") || s_eq(e, "daemon_unreachable"))
        return a7c_ui_text(ZVC_TXT_WIFI_STOPPED);
    if (s_eq(e, "wifi_disabled"))
        return wt(WT_WIFI_OFF);
    if (s_eq(e, "invalid_port"))
        return wt(WT_PORT_RANGE);
    return a7c_ui_text(ZVC_TXT_WIFI_ERR_FAIL);
}

static int profile_saved(const A7cWifiProfiles *pr, const char *ssid)
{
    u32 n = pr->count;
    if (n > A7C_WIFI_MAX_PROFILES)
        n = A7C_WIFI_MAX_PROFILES;
    for (u32 i = 0u; i < n; i++) {
        if (s_eq(pr->items[i].ssid, ssid))
            return 1;
    }
    return 0;
}

static void set_notice(WifiState *st, u32 id, u8 kind)
{
    st->notice_id = id;
    st->notice_kind = kind;
}

static void clear_notice(WifiState *st)
{
    st->notice_id = 0u;
    st->notice_kind = NK_NEUTRAL;
}

static int conf_pending(const WifiState *st)
{
    if (!(st->snap.flags & A7C_WIFI_FLAG_ONLINE))
        return 0;
    if (!st->conf.has_active)
        return 0;
    if (!s_eq(st->conf.active_port, st->conf.port))
        return 1;
    if (!s_eq(st->conf.active_bind, st->conf.bind))
        return 1;
    return 0;
}

static int wifi_disabled(const WifiState *st)
{
    return st->conf.wifi_mgmt == 0u;
}

/* ---------------- 惰性构建控件（仅首次 enter） ---------------- */
static int wifi_ui_build(ZvcUi *ui)
{
    int ok = 1;
    if (g_built == 1u)
        return 1;
    if (g_built == 2u)
        return 0;
    if (!g_pool) {
        g_pool = zvc_ui_pool(ui, ZVC_UI_BYTES(WIFI_PANELS, WIFI_LABELS));
        if (!g_pool) {
            g_built = 2u;
            return 0;
        }
    }
    if (!zvc_ui_layer_new(&g_ly, "A7C_WIFI_UI", 1)) {
        g_built = 2u;
        return 0;
    }
    wifi_texts_init();

    zvc_ui_panel_init_i(&g_ly, w_panel(WP_BG), 0u, 0u, ZVC_UI_SCREEN_W,
                        ZVC_UI_SCREEN_H, ZVC_UI_COLOR_BG);
    zvc_ui_panel_init_i(&g_ly, w_panel(WP_ACCENT), UI_X, 14u, 6u, 28u,
                        ZVC_UI_COLOR_ACCENT);
    zvc_ui_panel_init_i(&g_ly, w_panel(WP_HDIV), UI_X, 56u, UI_W, 1u,
                        ZVC_UI_COLOR_DIVIDER);
    for (u32 i = 0u; i < WIFI_TABS; i++)
        zvc_ui_panel_init_i(&g_ly, w_panel(WP_TAB0 + i),
                            UI_X + i * TAB_STEP, TAB_Y, TAB_W, TAB_H,
                            ZVC_UI_COLOR_ROW_BG);
    for (u32 i = 0u; i < WIFI_ROWS; i++)
        zvc_ui_panel_init_i(&g_ly, w_panel(WP_ROW0 + i), UI_X,
                            ROW_Y + i * ROW_PITCH, UI_W, ROW_H,
                            ZVC_UI_COLOR_ROW_BG);
    zvc_ui_panel_init_i(&g_ly, w_panel(WP_MARK), UI_X, ROW_Y, 4u, ROW_H,
                        ZVC_UI_COLOR_TRANSPARENT);
    zvc_ui_panel_init_i(&g_ly, w_panel(WP_THUMB), 624u, ROW_Y, 4u, 40u,
                        ZVC_UI_COLOR_TRANSPARENT);
    zvc_ui_panel_init_i(&g_ly, w_panel(WP_BAR), UI_X, BAR_Y, UI_W, BAR_H,
                        ZVC_UI_COLOR_ROW_BG);

    ok &= zvc_ui_label_init_i(&g_ly, w_label(WL_TITLE), 36u, 8u, 240u, 38u,
                              ZVC_UI_HA_LEFT, wt(WT_TITLE), 0);
    ok &= zvc_ui_label_init_i(&g_ly, w_label(WL_META), 280u, 10u, 340u, 34u,
                              ZVC_UI_HA_RIGHT, "", 0);
    for (u32 i = 0u; i < WIFI_TABS; i++)
        ok &= zvc_ui_label_init_i(&g_ly, w_label(WL_TAB0 + i),
                                  UI_X + i * TAB_STEP, TAB_Y + 1u,
                                  TAB_W, TAB_H - 4u, ZVC_UI_HA_CENTER, "", 0);
    for (u32 i = 0u; i < WIFI_ROWS; i++) {
        u32 y = ROW_Y + i * ROW_PITCH;
        ok &= zvc_ui_label_init_i(&g_ly, w_label(WL_NAME0 + i), 36u,
                                  y + 4u, 320u, ROW_H - 8u,
                                  ZVC_UI_HA_LEFT, "", 0);
        ok &= zvc_ui_label_init_i(&g_ly, w_label(WL_STAT0 + i), 360u,
                                  y + 4u, 244u, ROW_H - 8u,
                                  ZVC_UI_HA_RIGHT, "", 0);
    }
    ok &= zvc_ui_label_init_i(&g_ly, w_label(WL_BAR), 32u, BAR_Y + 1u,
                              UI_W - 24u, BAR_H - 2u, ZVC_UI_HA_LEFT, "", 0);
    if (!ok) {
        g_built = 2u;
        return 0;
    }
    g_built = 1u;
    return 1;
}

/* ---------------- 绘制（仅用缓存状态，无 I/O / 分配） ---------------- */
static void marker_clear(void)
{
    w_pcol(WP_MARK, ZVC_UI_COLOR_TRANSPARENT);
}

static void marker_show(u32 row)
{
    w_pcol(WP_MARK, ZVC_UI_COLOR_TEXT);
    zvc_ui_panel_rect_i(w_panel(WP_MARK), UI_X, ROW_Y + row * ROW_PITCH,
                        4u, ROW_H);
}

static void thumb_clear(void)
{
    w_pcol(WP_THUMB, ZVC_UI_COLOR_TRANSPARENT);
}

static void row_clear(u32 i)
{
    w_pcol(WP_ROW0 + i, ZVC_UI_COLOR_TRANSPARENT);
    w_ptext(WL_NAME0 + i, "");
    w_ptext(WL_STAT0 + i, "");
}

static void draw_status_tab(const WifiState *s)
{
    char buf[128];
    char *p;
    const A7cWifiSnap *sn = &s->snap;

    w_ptext(WL_NAME0 + 0, a7c_ui_text(ZVC_TXT_WIFI_LINK));
    if (!(sn->flags & A7C_WIFI_FLAG_ONLINE))
        p = app(buf, a7c_ui_text(ZVC_TXT_WIFI_STOPPED));
    else if (!(sn->flags & A7C_WIFI_FLAG_PRESENT))
        p = app(buf, a7c_ui_text(ZVC_TXT_WIFI_NO_IFACE));
    else if (sn->flags & A7C_WIFI_FLAG_CONNECTED)
        p = app(buf, a7c_ui_text(ZVC_TXT_WIFI_CONNECTED));
    else
        p = app(buf, a7c_ui_text(ZVC_TXT_WIFI_DISCONNECTED));
    *p = 0;
    w_ptext(WL_STAT0 + 0, buf);

    w_ptext(WL_NAME0 + 1, a7c_ui_text(ZVC_TXT_WIFI_NET));
    p = buf;
    if ((sn->flags & A7C_WIFI_FLAG_CONNECTED) && sn->ssid[0]) {
        p = app(p, sn->ssid);
        p = app(p, " · ");
        p = appi(p, sn->signal);
        p = app(p, " dBm");
    } else {
        p = app(p, "--");
    }
    *p = 0;
    w_ptext(WL_STAT0 + 1, buf);

    w_ptext(WL_NAME0 + 2, a7c_ui_text(ZVC_TXT_WIFI_IP));
    p = buf;
    if ((sn->flags & A7C_WIFI_FLAG_CONNECTED) && sn->ip[0]) {
        p = app(p, sn->ip);
        p = app(p, "/");
        p = appu(p, sn->prefix > 0 ? (u32)sn->prefix : 0u);
    } else {
        p = app(p, "--");
    }
    *p = 0;
    w_ptext(WL_STAT0 + 2, buf);

    w_ptext(WL_NAME0 + 3, wt(WT_DAEMON));
    p = buf;
    if (sn->flags & A7C_WIFI_FLAG_ONLINE) {
        p = app(p, wt(WT_RUNNING));
        p = app(p, " · ");
        if (s->conf.has_active && s->conf.active_port[0])
            p = app(p, s->conf.active_port);
        else
            p = app(p, s->conf.port);
    } else {
        p = app(p, a7c_ui_text(ZVC_TXT_WIFI_STOPPED));
    }
    *p = 0;
    w_ptext(WL_STAT0 + 3, buf);

    w_ptext(WL_NAME0 + 4, a7c_ui_text(ZVC_TXT_WIFI_JOB));
    if (job_busy(sn))
        w_ptext(WL_STAT0 + 4, job_run_text(sn));
    else if (s_eq(sn->job_state, "error")) {
        const char *je = job_err_text(sn);
        w_ptext(WL_STAT0 + 4, je ? je : a7c_ui_text(ZVC_TXT_WIFI_ERR_FAIL));
    } else
        w_ptext(WL_STAT0 + 4, a7c_ui_text(ZVC_TXT_WIFI_IDLE));
}

static void draw_network_tab(WifiState *s)
{
    char buf[128];
    char *p;
    u32 cnt = s->scan.count;
    u32 sel = s->sel[WIFI_TAB_NETWORK];
    u32 start = 0u;
    const A7cWifiSnap *sn = &s->snap;

    if (cnt > A7C_WIFI_MAX_SCAN)
        cnt = A7C_WIFI_MAX_SCAN;
    if (sel >= cnt)
        sel = cnt ? cnt - 1u : 0u;
    s->sel[WIFI_TAB_NETWORK] = sel;
    if (cnt == 0u) {
        w_pcol(WP_ROW0, ZVC_UI_COLOR_HUD_BG);
        w_ptext(WL_NAME0, (sn->flags & A7C_WIFI_FLAG_ONLINE)
                              ? (job_busy(sn) && s_eq(sn->job_name, "scan")
                                     ? a7c_ui_text(ZVC_TXT_WIFI_SCANNING)
                                     : a7c_ui_text(ZVC_TXT_WIFI_NO_RESULTS))
                              : a7c_ui_text(ZVC_TXT_WIFI_STOPPED));
        w_ptext(WL_STAT0, "");
        for (u32 i = 1u; i < WIFI_ROWS; i++)
            row_clear(i);
        return;
    }
    if (cnt > WIFI_ROWS) {
        start = sel >= WIFI_ROWS ? sel - (WIFI_ROWS - 1u) : 0u;
        if (start > cnt - WIFI_ROWS)
            start = cnt - WIFI_ROWS;
        {
            u32 y = ROW_Y;
            if (start > 0u) {
                if (start >= cnt - WIFI_ROWS)
                    y = ROW_Y + (WIFI_ROWS - 1u) * ROW_PITCH + ROW_H - 40u;
                else
                    y = ROW_Y + 100u;
            }
            w_pcol(WP_THUMB, ZVC_UI_COLOR_TEXT_DIM);
            zvc_ui_panel_rect_i(w_panel(WP_THUMB), 624u, y, 4u, 40u);
        }
    }
    for (u32 i = 0u; i < WIFI_ROWS; i++) {
        u32 idx = start + i;
        if (idx >= cnt) {
            row_clear(i);
            continue;
        }
        const A7cWifiScanEnt *ent = &s->scan.items[idx];
        int on = idx == sel;
        w_pcol(WP_ROW0 + i, on ? ZVC_UI_COLOR_ACCENT : ZVC_UI_COLOR_ROW_BG);
        if (on)
            marker_show(i);
        w_ptext(WL_NAME0 + i, ent->ssid[0] ? ent->ssid
                                           : a7c_ui_text(ZVC_TXT_WIFI_HIDDEN));
        p = buf;
        p = appi(p, ent->signal);
        p = app(p, " dBm · ");
        if ((sn->flags & A7C_WIFI_FLAG_CONNECTED) && ent->ssid[0] &&
            s_eq(ent->ssid, sn->ssid))
            p = app(p, a7c_ui_text(ZVC_TXT_WIFI_CONNECTED));
        else if (ent->ssid[0] && profile_saved(&s->profs, ent->ssid))
            p = app(p, a7c_ui_text(ZVC_TXT_WIFI_SAVED));
        else if (ent->flags & A7C_WIFI_SCAN_SECURED)
            p = app(p, wt(WT_ENC));
        else
            p = app(p, wt(WT_OPEN));
        *p = 0;
        w_ptext(WL_STAT0 + i, buf);
    }
}

static void draw_actions_tab(WifiState *s)
{
    char buf[128];
    char *p;
    u32 sel = s->sel[WIFI_TAB_ACTIONS];
    u32 cnt = s->scan.count;
    if (cnt > A7C_WIFI_MAX_SCAN)
        cnt = A7C_WIFI_MAX_SCAN;
    if (sel > 2u)
        sel = 2u;
    s->sel[WIFI_TAB_ACTIONS] = sel;

    w_ptext(WL_NAME0 + 0, wt(WT_SCAN_NET));
    p = buf;
    p = appu(p, cnt);
    p = app(p, " ");
    p = app(p, wt(WT_RESULTS));
    *p = 0;
    w_ptext(WL_STAT0 + 0, buf);

    w_ptext(WL_NAME0 + 1, a7c_ui_text(ZVC_TXT_WIFI_DISCONNECT));
    if ((s->snap.flags & A7C_WIFI_FLAG_CONNECTED) && s->snap.ssid[0])
        w_ptext(WL_STAT0 + 1, s->snap.ssid);
    else
        w_ptext(WL_STAT0 + 1, a7c_ui_text(ZVC_TXT_WIFI_DISCONNECTED));

    w_ptext(WL_NAME0 + 2, a7c_ui_text(ZVC_TXT_WIFI_REFRESH));
    w_ptext(WL_STAT0 + 2, "");

    for (u32 i = 0u; i < 3u; i++)
        w_pcol(WP_ROW0 + i, sel == i ? ZVC_UI_COLOR_ACCENT
                                     : ZVC_UI_COLOR_ROW_BG);
    marker_show(sel);
    row_clear(3u);
    row_clear(4u);
}

static void draw_port_tab(WifiState *s)
{
    char buf[128];
    char *p;
    u32 sel = s->edit ? 0u : s->sel[WIFI_TAB_PORT];
    if (sel > 2u)
        sel = 2u;
    if (!s->edit)
        s->sel[WIFI_TAB_PORT] = sel;

    w_ptext(WL_NAME0 + 0, wt(WT_SHELL_PORT));
    if (s->edit) {
        p = buf;
        for (u32 i = 0u; i < 5u; i++) {
            if (i == s->digit)
                p = app(p, "[");
            *p++ = s->digits[i];
            if (i == s->digit)
                p = app(p, "]");
        }
        *p = 0;
    } else {
        p = app(buf, s->conf.port);
        *p = 0;
    }
    w_ptext(WL_STAT0 + 0, buf);

    w_ptext(WL_NAME0 + 1, wt(WT_LISTEN_SCOPE));
    if (s_eq(s->conf.bind, "127.0.0.1"))
        w_ptext(WL_STAT0 + 1, wt(WT_LOCAL_ONLY));
    else if (s_eq(s->conf.bind, "0.0.0.0"))
        w_ptext(WL_STAT0 + 1, wt(WT_ALL_NET));
    else
        w_ptext(WL_STAT0 + 1, s->conf.bind);

    w_ptext(WL_NAME0 + 2, wt(WT_RESTART_DAEMON));
    w_ptext(WL_STAT0 + 2, wt(WT_APPLY_CFG));

    for (u32 i = 0u; i < 3u; i++)
        w_pcol(WP_ROW0 + i, sel == i ? ZVC_UI_COLOR_ACCENT
                                     : ZVC_UI_COLOR_ROW_BG);
    marker_show(sel);
    row_clear(3u);
    row_clear(4u);
}

static void draw_features_tab(WifiState *s)
{
    u32 sel = s->sel[WIFI_TAB_FEATURES];
    const char *on = wt(WT_ON);
    const char *off = wt(WT_OFF);
    if (sel > 3u)
        sel = 3u;
    s->sel[WIFI_TAB_FEATURES] = sel;

    w_ptext(WL_NAME0 + 0, wt(WT_FEAT_WIFI));
    w_ptext(WL_STAT0 + 0, s->conf.wifi_mgmt ? on : off);
    w_ptext(WL_NAME0 + 1, wt(WT_FEAT_SHELL));
    w_ptext(WL_STAT0 + 1, s->conf.shell ? on : off);
    w_ptext(WL_NAME0 + 2, wt(WT_FEAT_SAVE));
    w_ptext(WL_STAT0 + 2, s->conf.save_psk ? on : off);
    w_ptext(WL_NAME0 + 3, wt(WT_FEAT_AUTO));
    w_ptext(WL_STAT0 + 3, s->conf.auto_reconnect ? on : off);
    for (u32 i = 0u; i < 4u; i++)
        w_pcol(WP_ROW0 + i, sel == i ? ZVC_UI_COLOR_ACCENT
                                     : ZVC_UI_COLOR_ROW_BG);
    marker_show(sel);
    row_clear(4u);
}

static const char *default_hint(const WifiState *s)
{
    if (s->tab == WIFI_TAB_STATUS)
        return wt(WT_HINT_STATUS);
    if (s->tab == WIFI_TAB_NETWORK) {
        if (s->scan.count == 0u && !job_busy(&s->snap) &&
            (s->snap.flags & A7C_WIFI_FLAG_ONLINE))
            return wt(WT_SCAN_HINT);
        return a7c_ui_text(ZVC_TXT_WIFI_HINT_SCAN);
    }
    if (s->tab == WIFI_TAB_ACTIONS)
        return wt(WT_HINT_ACTIONS);
    if (s->tab == WIFI_TAB_PORT)
        return wt(s->edit ? WT_HINT_EDIT : WT_HINT_PORT);
    return wt(WT_HINT_FEAT);
}

static void wifi_draw(ZvcUi *ui)
{
    char line[96];
    char *p;
    WifiState *s = g_ws;
    const A7cWifiSnap *sn;
    if (!ui || !s || g_built != 1u)
        return;
    sn = &s->snap;

    /* 页签 */
    {
        u32 cnt = s->scan.count;
        if (cnt > A7C_WIFI_MAX_SCAN)
            cnt = A7C_WIFI_MAX_SCAN;
        w_ptext(WL_TAB0 + 0, a7c_ui_text(ZVC_TXT_WIFI_STATUS));
        p = line;
        p = app(p, a7c_ui_text(ZVC_TXT_WIFI_NET));
        p = app(p, " ");
        p = appu(p, cnt);
        *p = 0;
        w_ptext(WL_TAB0 + 1, line);
        w_ptext(WL_TAB0 + 2, wt(WT_ACTIONS));
        w_ptext(WL_TAB0 + 3, wt(WT_PORT));
        w_ptext(WL_TAB0 + 4, wt(WT_FEATURES));
        for (u32 i = 0u; i < WIFI_TABS; i++)
            w_pcol(WP_TAB0 + i, s->tab == i ? ZVC_UI_COLOR_ACCENT
                                            : ZVC_UI_COLOR_ROW_BG);
    }

    /* 右上角信息 */
    p = line;
    if (s->tab == WIFI_TAB_PORT) {
        if (sn->flags & A7C_WIFI_FLAG_ONLINE) {
            p = app(p, wt(WT_RUNNING));
            p = app(p, " · ");
            if (s->conf.has_active && s->conf.active_port[0])
                p = app(p, s->conf.active_port);
            else
                p = app(p, s->conf.port);
        } else {
            p = app(p, a7c_ui_text(ZVC_TXT_WIFI_STOPPED));
        }
    } else {
        if (!(sn->flags & A7C_WIFI_FLAG_ONLINE))
            p = app(p, a7c_ui_text(ZVC_TXT_WIFI_STOPPED));
        else if (sn->flags & A7C_WIFI_FLAG_CONNECTED) {
            p = app(p, a7c_ui_text(ZVC_TXT_WIFI_CONNECTED));
            if (sn->ssid[0]) {
                p = app(p, " · ");
                p = app(p, sn->ssid);
            }
        } else
            p = app(p, a7c_ui_text(ZVC_TXT_WIFI_DISCONNECTED));
    }
    *p = 0;
    w_ptext(WL_META, line);

    marker_clear();
    thumb_clear();
    for (u32 i = 0u; i < WIFI_ROWS; i++) {
        if (s->tab == WIFI_TAB_STATUS)
            w_pcol(WP_ROW0 + i, ZVC_UI_COLOR_ROW_BG);
    }

    if (s->tab == WIFI_TAB_STATUS)
        draw_status_tab(s);
    else if (s->tab == WIFI_TAB_NETWORK)
        draw_network_tab(s);
    else if (s->tab == WIFI_TAB_ACTIONS)
        draw_actions_tab(s);
    else if (s->tab == WIFI_TAB_PORT)
        draw_port_tab(s);
    else
        draw_features_tab(s);

    /* 底部提示/反馈条 */
    {
        const char *bt = 0;
        ZvcUiColor bc = ZVC_UI_COLOR_ROW_BG;
        if (s->notice_id) {
            bt = a7c_ui_text(s->notice_id);
            if (s->notice_kind == NK_ACCENT)
                bc = ZVC_UI_COLOR_ACCENT;
            else if (s->notice_kind == NK_ERROR)
                bc = ZVC_UI_COLOR_DANGER_BG;
        } else if (s_eq(sn->job_state, "error") && sn->job_error[0]) {
            const char *je = job_err_text(sn);
            bt = je ? je : a7c_ui_text(ZVC_TXT_WIFI_ERR_FAIL);
            bc = ZVC_UI_COLOR_DANGER_BG;
        } else if (job_busy(sn)) {
            bt = job_run_text(sn);
        } else if (s->tab == WIFI_TAB_PORT && !s->edit && conf_pending(s)) {
            bt = wt(WT_SAVED_RESTART);
            bc = ZVC_UI_COLOR_ACCENT;
        } else {
            bt = default_hint(s);
        }
        w_pcol(WP_BAR, bc);
        w_ptext(WL_BAR, bt ? bt : "");
    }
}

/* ---------------- 快照/配置读取（FS/IPC 通用服务） ---------------- */
static void wifi_sync(WifiState *s)
{
    WifiBackend be;
    w_zero(&be, (u32)sizeof be);
    (void)wifi_backend_open(&be);
    if (be.ipc && be.ipc->poll)
        wifi_backend_poll(&be);
    if (!be.fs) {
        w_zero(&s->snap, (u32)sizeof s->snap);
        w_zero(&s->scan, (u32)sizeof s->scan);
        w_zero(&s->profs, (u32)sizeof s->profs);
        w_zero(&s->conf, (u32)sizeof s->conf);
        return;
    }
    (void)wifi_backend_status(&be, s->rd, (u32)sizeof s->rd, &s->snap);
    (void)wifi_backend_scan(&be, s->rd, (u32)sizeof s->rd, &s->scan);
    (void)wifi_backend_profiles(&be, s->rd, (u32)sizeof s->rd, &s->profs);
    (void)wifi_backend_config(&be, s->rd, (u32)sizeof s->rd, &s->conf);
}

static int wifi_send(WifiState *s, const char *cmd)
{
    WifiBackend be;
    i32 rc;
    w_zero(&be, (u32)sizeof be);
    (void)wifi_backend_open(&be);
    rc = wifi_backend_cmd(&be, cmd);
    if (rc == A7C_WIFI_OK) {
        clear_notice(s);
        if (be.ipc && be.ipc->poll)
            wifi_backend_poll(&be);
        return 1;
    }
    if (rc == A7C_WIFI_ERR_DAEMON)
        set_notice(s, ZVC_TXT_WIFI_CMD_FAIL, NK_ERROR);
    else
        set_notice(s, ZVC_TXT_WIFI_ERR_FAIL, NK_ERROR);
    return 0;
}

static int build_connect_cmd(char *out, u32 cap, const char *ssid)
{
    char *p = out;
    char *end = out + cap - 1u;
    const char *pre = "connect ";
    while (*pre && p < end)
        *p++ = *pre++;
    for (const char *q = ssid; *q; q++) {
        char c = *q;
        if (c == ' ' || c == '\\' || c == '\t') {
            if (p + 2 >= end)
                return 0;
            *p++ = '\\';
        } else if (p >= end) {
            return 0;
        }
        *p++ = c;
    }
    *p = 0;
    return p > out;
}

static int build_set_cmd(char *out, u32 cap, const char *key, const char *val)
{
    char *p = out;
    char *end = out + cap - 1u;
    const char *pre = "config set ";
    while (*pre && p < end)
        *p++ = *pre++;
    while (*key && p < end)
        *p++ = *key++;
    if (p < end)
        *p++ = ' ';
    while (*val && p < end)
        *p++ = *val++;
    if (p >= end)
        return 0;
    *p = 0;
    return 1;
}

/* 端口编辑辅助 */
static void port_edit_begin(WifiState *s)
{
    u32 len = s_len(s->conf.port);
    u32 pad = 0u;
    if (len > 5u)
        len = 5u;
    pad = 5u - len;
    for (u32 i = 0u; i < 5u; i++) {
        if (i < pad)
            s->digits[i] = '0';
        else
            s->digits[i] = s->conf.port[i - pad];
    }
    s->digits[5] = 0;
    s->digit = 4u;
    s->edit = 1u;
}

static u32 port_digits_value(const WifiState *s)
{
    u32 v = 0u;
    for (u32 i = 0u; i < 5u; i++)
        v = v * 10u + (u32)(s->digits[i] - '0');
    return v;
}

static void digit_inc(WifiState *s, int up)
{
    char c = s->digits[s->digit];
    if (up) {
        c = (c == '9') ? '0' : (char)(c + 1);
    } else {
        c = (c == '0') ? '9' : (char)(c - 1);
    }
    s->digits[s->digit] = c;
}

/* ---------------- 按键处理 ---------------- */
static void do_ok(WifiState *s)
{
    if (s->tab == WIFI_TAB_STATUS)
        return;
    if (!(s->snap.flags & A7C_WIFI_FLAG_ONLINE)) {
        set_notice(s, ZVC_TXT_WIFI_STOPPED, NK_ERROR);
        return;
    }
    if (job_busy(&s->snap)) {
        set_notice(s, ZVC_TXT_WIFI_BUSY, NK_NEUTRAL);
        return;
    }

    if (s->tab == WIFI_TAB_NETWORK) {
        u32 cnt = s->scan.count;
        if (cnt > A7C_WIFI_MAX_SCAN)
            cnt = A7C_WIFI_MAX_SCAN;
        if (wifi_disabled(s)) {
            set_notice(s, wt_id(WT_WIFI_OFF), NK_ERROR);
            return;
        }
        if (cnt == 0u) {
            if (wifi_send(s, "scan"))
                wifi_sync(s);
            return;
        }
        {
            u32 sel = s->sel[WIFI_TAB_NETWORK];
            const A7cWifiScanEnt *ent;
            char cmd[160];
            if (sel >= cnt)
                sel = cnt - 1u;
            ent = &s->scan.items[sel];
            if (!ent->ssid[0]) {
                set_notice(s, ZVC_TXT_WIFI_NEED_PSK, NK_ERROR);
                return;
            }
            if ((ent->flags & A7C_WIFI_SCAN_SECURED) &&
                !profile_saved(&s->profs, ent->ssid)) {
                set_notice(s, ZVC_TXT_WIFI_NEED_PSK, NK_ERROR);
                return;
            }
            if (!build_connect_cmd(cmd, (u32)sizeof cmd, ent->ssid))
                return;
            if (wifi_send(s, cmd))
                wifi_sync(s);
        }
        return;
    }

    if (s->tab == WIFI_TAB_ACTIONS) {
        u32 sel = s->sel[WIFI_TAB_ACTIONS];
        if (sel == 0u) {
            if (wifi_disabled(s)) {
                set_notice(s, wt_id(WT_WIFI_OFF), NK_ERROR);
                return;
            }
            if (wifi_send(s, "scan")) {
                s->tab = WIFI_TAB_NETWORK;
                s->sel[WIFI_TAB_NETWORK] = 0u;
                wifi_sync(s);
            }
        } else if (sel == 1u) {
            if (wifi_disabled(s)) {
                set_notice(s, wt_id(WT_WIFI_OFF), NK_ERROR);
                return;
            }
            if (!(s->snap.flags & A7C_WIFI_FLAG_CONNECTED)) {
                set_notice(s, ZVC_TXT_WIFI_DISCONNECTED, NK_ERROR);
                return;
            }
            if (wifi_send(s, "disconnect"))
                wifi_sync(s);
        } else {
            wifi_sync(s);
        }
        return;
    }

    if (s->tab == WIFI_TAB_PORT) {
        if (s->edit) {
            u32 v = port_digits_value(s);
            char cmd[64];
            if (v < 1u || v > 65535u) {
                set_notice(s, wt_id(WT_PORT_RANGE), NK_ERROR);
                return;
            }
            {
                char *p = cmd;
                const char *pre = "config set port ";
                while (*pre)
                    *p++ = *pre++;
                for (u32 i = 0u; i < 5u; i++)
                    *p++ = s->digits[i];
                *p = 0;
            }
            if (wifi_send(s, cmd)) {
                s->edit = 0u;
                wifi_sync(s);
            } else {
                s->edit = 0u;
            }
            return;
        }
        if (s->sel[WIFI_TAB_PORT] == 0u) {
            port_edit_begin(s);
            clear_notice(s);
            return;
        }
        if (s->sel[WIFI_TAB_PORT] == 1u) {
            const char *nb = s_eq(s->conf.bind, "127.0.0.1") ? "0.0.0.0"
                                                             : "127.0.0.1";
            char cmd[64];
            if (!build_set_cmd(cmd, (u32)sizeof cmd, "bind", nb))
                return;
            if (wifi_send(s, cmd))
                wifi_sync(s);
            return;
        }
        if (s->sel[WIFI_TAB_PORT] == 2u) {
            if (wifi_send(s, "restart"))
                wifi_sync(s);
            return;
        }
        return;
    }

    /* 功能开关 */
    if (s->tab == WIFI_TAB_FEATURES) {
        static const char *const keys[4] = {
            "wifi_mgmt", "shell", "save_psk", "auto_reconnect"
        };
        const char *key = keys[s->sel[WIFI_TAB_FEATURES] <= 3u
                                   ? s->sel[WIFI_TAB_FEATURES] : 0u];
        u32 cur = 0u;
        const char *nv;
        char cmd[64];
        if (s->sel[WIFI_TAB_FEATURES] == 0u)
            cur = s->conf.wifi_mgmt;
        else if (s->sel[WIFI_TAB_FEATURES] == 1u)
            cur = s->conf.shell;
        else if (s->sel[WIFI_TAB_FEATURES] == 2u)
            cur = s->conf.save_psk;
        else
            cur = s->conf.auto_reconnect;
        nv = cur ? "0" : "1";
        if (!build_set_cmd(cmd, (u32)sizeof cmd, key, nv))
            return;
        if (wifi_send(s, cmd)) {
            set_notice(s, ZVC_TXT_WIFI_SAVED, NK_ACCENT);
            wifi_sync(s);
        }
    }
}

static void do_updown(WifiState *s, int up)
{
    u32 tab = s->tab;
    if (tab == WIFI_TAB_STATUS)
        return;
    if (tab == WIFI_TAB_NETWORK) {
        u32 cnt = s->scan.count;
        u32 sel = s->sel[WIFI_TAB_NETWORK];
        if (cnt > A7C_WIFI_MAX_SCAN)
            cnt = A7C_WIFI_MAX_SCAN;
        if (cnt == 0u) {
            s->sel[WIFI_TAB_NETWORK] = 0u;
            return;
        }
        if (up) {
            if (sel > 0u)
                s->sel[WIFI_TAB_NETWORK] = sel - 1u;
        } else {
            if (sel + 1u < cnt)
                s->sel[WIFI_TAB_NETWORK] = sel + 1u;
        }
        return;
    }
    if (tab == WIFI_TAB_ACTIONS) {
        u32 sel = s->sel[WIFI_TAB_ACTIONS];
        if (up) {
            if (sel > 0u)
                s->sel[WIFI_TAB_ACTIONS] = sel - 1u;
        } else {
            if (sel < 2u)
                s->sel[WIFI_TAB_ACTIONS] = sel + 1u;
        }
        return;
    }
    if (tab == WIFI_TAB_PORT) {
        if (s->edit) {
            digit_inc(s, up);
            return;
        }
        {
            u32 sel = s->sel[WIFI_TAB_PORT];
            if (up) {
                if (sel > 0u)
                    s->sel[WIFI_TAB_PORT] = sel - 1u;
            } else {
                if (sel < 2u)
                    s->sel[WIFI_TAB_PORT] = sel + 1u;
            }
        }
        return;
    }
    {
        u32 sel = s->sel[WIFI_TAB_FEATURES];
        if (up) {
            if (sel > 0u)
                s->sel[WIFI_TAB_FEATURES] = sel - 1u;
        } else {
            if (sel < 3u)
                s->sel[WIFI_TAB_FEATURES] = sel + 1u;
        }
    }
}

/* ---------------- 生命周期回调 ---------------- */
static int32_t wifi_enter(ZvcUi *ui, uint32_t route)
{
    WifiState *st;
    (void)route;
    if (g_active)
        return 0;
    wifi_texts_init();
    if (!wifi_ui_build(ui))
        return 0;
    st = (WifiState *)a7c_ui_mem_alloc((u32)sizeof(WifiState), 8u);
    if (!st)
        return 0;
    w_zero(st, (u32)sizeof(*st));
    g_ws = st;
    st->tab = 0u;
    wifi_sync(st);
    g_active = 1u;
    zvc_ui_layer_show(g_ly.layer);
    wifi_draw(ui);
    return 1;
}

static int32_t wifi_action(ZvcUi *ui, ZvcUiKey key)
{
    WifiState *st = g_ws;
    if (!st || !g_active)
        return 0;
    if (key == ZVC_UI_KEY_REFRESH_PASS) {
        wifi_sync(st);
        wifi_draw(ui);
        return 0;
    }
    wifi_sync(st);

    switch (key) {
    case ZVC_UI_KEY_LEFT:
    case ZVC_UI_KEY_RIGHT:
        if (st->edit) {
            if (key == ZVC_UI_KEY_LEFT && st->digit > 0u)
                st->digit--;
            else if (key == ZVC_UI_KEY_RIGHT && st->digit < 4u)
                st->digit++;
            clear_notice(st);
        } else {
            clear_notice(st);
            if (key == ZVC_UI_KEY_LEFT && st->tab > 0u)
                st->tab--;
            else if (key == ZVC_UI_KEY_RIGHT && st->tab + 1u < WIFI_TABS)
                st->tab++;
        }
        wifi_sync(st);
        wifi_draw(ui);
        return 1;
    case ZVC_UI_KEY_UP:
    case ZVC_UI_KEY_DOWN:
        clear_notice(st);
        do_updown(st, key == ZVC_UI_KEY_UP);
        wifi_draw(ui);
        return 1;
    case ZVC_UI_KEY_OK:
        clear_notice(st);
        do_ok(st);
        wifi_sync(st);
        wifi_draw(ui);
        return 1;
    case ZVC_UI_KEY_REFRESH:
    case ZVC_UI_KEY_DIAL:
        clear_notice(st);
        wifi_sync(st);
        wifi_draw(ui);
        return 1;
    default:
        wifi_draw(ui);
        return 0;
    }
}

static int32_t wifi_leave(ZvcUi *ui)
{
    (void)ui;
    if (!g_active)
        return (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7;
    zvc_ui_layer_hide(g_ly.layer);
    g_active = 0u;
    g_ws = 0;
    return (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7;
}

const A7cUiModule zvc_mod_wifi_shell = {
    .struct_size = sizeof(A7cUiModule),
    .id = "wifi_shell",
    .title = ZVC_TXT_WIFI,
    .kind = ZVC_UI_KIND_PAGE,
    .route = WIFI_MOD_ROUTE,
    .order = WIFI_MOD_ORDER,
    .panel_budget = WIFI_PANELS,
    .label_budget = WIFI_LABELS,
    .enter = wifi_enter,
    .action = wifi_action,
    .draw = wifi_draw,
    .leave = wifi_leave,
};
#if !defined(A7C_UI_DYNAMIC)
A7C_UI_MODULE_REGISTER(zvc_mod_wifi_shell);
#endif

__attribute__((visibility("default")))
const A7cPage7Def a7c_mod_page7 = {
    .count = 1u,
    .entries = {
        { .title = ZVC_TXT_WIFI, .route = 0u,
          .kind = A7C_PAGE7_KIND_PAGE, .order = WIFI_P7_ORDER },
    },
};
