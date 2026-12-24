/* ui_wifi.c -- Wi-Fi Shell 管理面板（640x480 四代菜单风格）
 *
 * 首页 + 4 子页：网络（扫描）/ 已保存网络 / 后台服务 / 设置；
 * 密码键盘 v3 与端口全屏数字软键盘为模态页（触屏 + 方向键/OK）。
 * 后台默认不启动：仅后台服务页行 0 OK 显式解压/拉起 daemon；daemon 启动后若持续
 * 60s 未连接 Wi-Fi 会自行关闭（停自有 supplicant/pump 并退出）以降低功耗。
 * 经 Host ABI v7 通用 FS/IPC 服务访问 wifi_shell daemon（/tmp/wifi_shell）：
 *   - FS 只读：state/{status,scan,job}、profiles.conf、wifi_shell.conf、
 *     wifi_shell.port、wifi_shell.bind；
 *   - IPC 通道 WIFI（非阻塞）：scan / connect / disconnect / restart /
 *     config set <key> <value>（host 自动附加 --async）。
 * 不直接做文件/网络 I/O、不起线程、不阻塞 UI 线程；draw 只用缓存状态。
 * 动态三语文案经 a7c_ui_title_register 注册（不修改核心静态文案表）。
 *
 * 控件预算：16 Panel + 49 Label（实际使用 11 Panel + 49 Label：
 * 3 基础 + 5×2 行 + 30 键 + 6 动作键；模态页经 WIDGET 热更新 Label 几何）。
 */
#include "../../ui_core/zvc_ui.h"
#include "../../ui_core/zvc_ui_widget.h"
#include "../../ui_core/a7c_ui_mod.h"
#include "../../zvc_lang.h"
#include "wifi_snap.h"
#include "wifi_embed.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t i32;

#define A7C_UI_MOD_RAM_BUDGET 12288u

#define WIFI_PANELS 16u
#define WIFI_LABELS 49u
#define WIFI_ROWS   5u
#define WIFI_SCREENS 5u
#define NET_AP_ROWS (WIFI_ROWS - 1u)

/* 模块私有描述符常量（不写回公共头）。 */
#define WIFI_MOD_ROUTE 0u
#define WIFI_MOD_ORDER 40
#define WIFI_P7_ORDER  40

enum {
    WT_TITLE = 0,
    WT_DAEMON,
    WT_RUNNING,
    WT_PORT,
    WT_LISTEN,
    WT_ALL_NET,
    WT_LOCAL_ONLY,
    WT_RESTART,
    WT_PENDING,
    WT_SAVED_RESTART,
    WT_ON,
    WT_OFF,
    WT_SETTINGS,
    WT_SAVED_NETS,
    WT_ITEMS,
    WT_RESULTS,
    WT_OPEN,
    WT_ENC,
    WT_CURRENT_NET,
    WT_NO_SAVED,
    WT_CONFIRM_DISC,
    WT_HINT_HOME,
    WT_HINT_NET,
    WT_HINT_SAVED,
    WT_HINT_SERVICE,
    WT_HINT_SETTINGS,
    WT_HINT_SCAN_EMPTY,
    WT_HINT_PWD,
    WT_HINT_PORTKBD,
    WT_PWD_TITLE,
    WT_PWD_PH,
    WT_PWD_DEL,
    WT_PWD_SPACE,
    WT_PWD_SYM,
    WT_PWD_PUNCT,
    WT_PWD_DIGIT,
    WT_PWD_SHORT,
    WT_WIFI_OFF,
    WT_PORT_RANGE,
    WT_PORT_PH,
    WT_CLEAR,
    WT_SAVE,
    WT_WIFI_MGMT,
    WT_SHELL_CMD,
    WT_SAVE_PSK,
    WT_AUTO_RECONN,
    WT_ALLOW_SLEEP,
    WT_COUNT
};
typedef char wifi_txt_count_check[((WT_COUNT <= 48) ? 1 : -1)];

/* 动态三语文案（静态 rodata；注册后经 a7c_ui_text 取当前语言）。 */
static const char *const g_cn[WT_COUNT] = {
    "Wi-Fi Shell", "后台服务", "运行中", "Shell 端口", "监听范围", "全部网络",
    "仅本机", "重启后台", "待应用", "已保存　重启后台后生效", "开", "关",
    "设置", "已保存网络", "项", "个结果", "开放", "加密", "当前网络",
    "暂无已保存网络", "再按 OK 断开",
    "上下选择　OK进入　MENU退出",
    "上下选择　OK连接/断开　左返回",
    "上下选择　OK连接　左返回",
    "上下选择　OK切换/编辑　左返回",
    "上下选择　OK切换　左返回",
    "按 OK 扫描附近网络",
    "方向键移动　OK 输入　MENU 退出",
    "方向键选键　OK 输入　MENU 退出",
    "Wi-Fi 密码", "输入 8-64 位密码", "删除", "空格", "符号", "标点",
    "数字", "密码需为 8-64 位", "Wi-Fi 管理已关闭", "端口需为 1-65535",
    "输入 1-65535", "清空", "保存", "Wi-Fi 管理", "Shell 命令", "保存密码",
    "自动重连", "允许休眠"
};
static const char *const g_tw[WT_COUNT] = {
    "Wi-Fi Shell", "後台服務", "執行中", "Shell 連接埠", "監聽範圍", "全部網路",
    "僅本機", "重啟後台", "待套用", "已儲存　重啟後台後生效", "開", "關",
    "設定", "已儲存網路", "項", "個結果", "開放", "加密", "目前網路",
    "暫無已儲存網路", "再按 OK 中斷連線",
    "上下選擇　OK進入　MENU結束",
    "上下選擇　OK連線/中斷　左返回",
    "上下選擇　OK連線　左返回",
    "上下選擇　OK切換/編輯　左返回",
    "上下選擇　OK切換　左返回",
    "按 OK 掃描附近網路",
    "方向鍵移動　OK 輸入　MENU 結束",
    "方向鍵選鍵　OK 輸入　MENU 結束",
    "Wi-Fi 密碼", "輸入 8-64 位密碼", "刪除", "空白", "符號", "標點",
    "數字", "密碼需為 8-64 位", "Wi-Fi 管理已關閉", "連接埠需為 1-65535",
    "輸入 1-65535", "清除", "儲存", "Wi-Fi 管理", "Shell 命令", "儲存密碼",
    "自動重新連線", "允許休眠"
};
static const char *const g_en[WT_COUNT] = {
    "Wi-Fi Shell", "Daemon", "Running", "Shell port", "Listen scope",
    "All networks", "Local only", "Restart daemon", "Pending apply",
    "Saved; restart daemon to apply", "On", "Off", "Settings",
    "Saved networks", "items", "results", "Open", "Encrypted",
    "Current network", "No saved networks", "Press OK again to disconnect",
    "Up/Dn select · OK open · MENU exit",
    "Up/Dn · OK connect/disc · Left back",
    "Up/Dn · OK connect · Left back",
    "Up/Dn · OK toggle/edit · Left back",
    "Up/Dn · OK toggle · Left back",
    "Press OK to scan",
    "D-pad move · OK input · MENU exit",
    "D-pad select · OK press · MENU exit",
    "Wi-Fi password", "Enter 8-64 chars", "Delete", "Space", "Sym", "Punct",
    "Digits", "Password must be 8-64 chars", "Wi-Fi control is off",
    "Port must be 1-65535", "Enter 1-65535", "Clear", "Save",
    "Wi-Fi control", "Shell commands", "Save passwords", "Auto reconnect",
    "Allow sleep"
};
static u32 g_tid[WT_COUNT];
static u8 g_txt_ready;

/* 控件索引（预算内复用）。 */
enum {
    WP_BG = 0,
    WP_ACCENT,
    WP_HDIV,
    WP_ROW0,               /* WP_ROW0..WP_ROW0+WIFI_ROWS-1 */
    WP_MARK = WP_ROW0 + WIFI_ROWS,
    WP_THUMB,
    WP_BAR,
};

enum {
    WL_TITLE = 0,
    WL_META,
    WL_BAR,
    WL_NAME0,                       /* 5 行名；模态下 0=输入框 */
    WL_STAT0 = WL_NAME0 + WIFI_ROWS, /* 5 行状态；模态下 0=右值 */
    WL_KEY0 = WL_STAT0 + WIFI_ROWS, /* 30 个键盘按键 Label */
    WL_ACT0 = WL_KEY0 + 30u,        /* 6 个键盘动作 Label（CENTER） */
    WL_USED = WL_ACT0 + 6u,
};
typedef char wifi_label_slot_check[((WL_USED <= WIFI_LABELS) ? 1 : -1)];

enum {
    SCR_HOME = 0,
    SCR_NET,
    SCR_SAVED,
    SCR_SERVICE,
    SCR_SETTINGS,
};

enum {
    MODAL_NONE = 0,
    MODAL_PWD = 1,
    MODAL_PORT = 2,
};

#define CONFIRM_NONE 0xFFFFFFFFu

/* 提示条颜色类型 */
#define NK_NEUTRAL 0u
#define NK_ACCENT  1u
#define NK_ERROR   2u

#define UI_X        20u
#define UI_W        600u
#define ROW_Y       80u
#define ROW_H       56u
#define ROW_PITCH   66u
#define BAR_Y       420u
#define BAR_H       34u
#define BACK_X1     300u
#define BACK_Y1     56u

#define PWD_MAX 64u
#define PWD_KBD_ROWS 4u /* 3 行键位 + 1 行动作栏 */
#define PWD_ACT_KEYS 6u /* 返回 / 大小写·符号页 / 123·abc / 空格 / 删除 / 连接 */
#define PWD_SYM_PAGES 3u /* 0=字母 1=数字符号 2=其余标点 */
#define PWD_TAIL_MAX 16u
#define PWD_BOX_X 20u
#define PWD_BOX_Y 64u
#define PWD_BOX_W 600u
#define PWD_BOX_H 50u
#define PWD_GRID_X 20u
#define PWD_GRID_W 600u
#define PWD_ROW0_Y 122u
#define PWD_ROW_PITCH 80u
#define PWD_ROW_H 72u
#define PWD_ACT_Y 362u
#define PWD_ACT_H 72u
#define PWD_CELL_W 60u
#define PWD_KB_BAR_Y 446u
#define PWD_ASCII_W 14u
#define PWD_SPACE_W 8u
#define PWD_CJK_W 28u

#define PORT_MAX_DIGITS 5u
#define PORT_COLS 4u
#define PORT_KEY_W 150u
#define PORT_ACT_W 300u

/* 字母页：行 1 为 a..l（9 键，col9 空）；动作行 6 个双宽键。 */
static const char *const g_pwd_letter_rows[3][10] = {
    {"q", "w", "e", "r", "t", "y", "u", "i", "o", "p"},
    {"a", "s", "d", "f", "g", "h", "j", "k", "l", 0},
    {"z", "x", "c", "v", "b", "n", "m", ",", ".", "/"}
};
/* 符号页 1：数字 10 + 常用符号 20 = 30 键。 */
static const char *const g_pwd_sym1[3][10] = {
    {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0"},
    {"!", "@", "#", "$", "%", "^", "&", "*", "(", ")"},
    {"-", "_", "=", "+", "[", "]", "{", "}", ";", ":"}
};
/* 符号页 2：其余 12 个 ASCII 标点（行 0 十键 + 行 1 两键；行 2 空）。 */
static const char *const g_pwd_sym2[3][10] = {
    {"\"", "'", ",", ".", "/", "<", ">", "?", "\\", "`"},
    {"|", "~", 0, 0, 0, 0, 0, 0, 0, 0},
    {0, 0, 0, 0, 0, 0, 0, 0, 0, 0}
};

typedef struct {
    A7cWifiSnap snap;
    A7cWifiScan scan;
    A7cWifiProfiles profs;
    A7cWifiConf conf;
    u32 screen; /* SCR_* */
    u32 sel[WIFI_SCREENS];
    u32 modal; /* MODAL_* */
    u32 notice_id; /* 0 或文案 ID */
    u8 notice_kind;
    u32 confirm_idx; /* 网络页断开确认的 AP 下标（CONFIRM_NONE 无） */
    u32 scan_wait; /* 0 无 / 1 已发 scan / 2 已看到 scan 忙碌 */
    u32 scan_seq; /* 发起 scan 时的 job_seq（用于判断新任务已落入快照） */
    /* 密码键盘 */
    u32 pwd_row;
    u32 pwd_col;
    u8 pwd_cols[5];
    u32 pwd_shift;
    u32 pwd_sym;
    u32 pwd_len;
    char pwd[65];
    char pwd_ssid[A7C_WIFI_SSID_MAX];
    /* 端口软键盘 */
    u32 port_row;
    u32 port_col;
    u32 port_len;
    char port[6];
    char rd[WIFI_SNAP_READ_BUF];
} WifiState;
typedef char wifi_state_size_check[((sizeof(WifiState) <= 12288u) ? 1 : -1)];

static ZvcUiLayer g_ly;
static void *g_pool;
static u8 g_built;
static u8 g_active;
static WifiState *g_ws;
/* 触屏状态（A7C_HOOK_TOUCH，docs/40-UI与菜单/51）：仅活跃模块使用，单实例。
 * kind: 0 无 / 1 键盘键 / 2 列表行 / 3 返回热区。 */
static ZvcUi *g_touch_ui;
static u32 g_touch_kind;
static u32 g_touch_row;
static u32 g_touch_col;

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

static u32 clamp_u32(u32 v, u32 lo, u32 hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

/* 无 libgcc：避免变量除法生成未定义的 __aeabi_uidiv（模块只允许 R_ARM_RELATIVE）。 */
static u32 udiv_u32(u32 a, u32 b)
{
    u32 q = 0u;
    u32 r = 0u;
    if (!b)
        return 0u;
    for (u32 i = 0u; i < 32u; i++) {
        r = (r << 1) | (a >> 31);
        a <<= 1;
        q <<= 1;
        if (r >= b) {
            r -= b;
            q |= 1u;
        }
    }
    return q;
}

static u32 scan_count(const WifiState *s)
{
    u32 n = s->scan.count;
    return n > A7C_WIFI_MAX_SCAN ? A7C_WIFI_MAX_SCAN : n;
}

static u32 prof_count(const WifiState *s)
{
    u32 n = s->profs.count;
    return n > A7C_WIFI_MAX_PROFILES ? A7C_WIFI_MAX_PROFILES : n;
}

static const char *wt(u32 i);
static u32 wt_id(u32 i);
static u8 *w_panel(u32 i);
static void w_pcol(u32 i, ZvcUiColor c);
static void w_ptext(u32 i, const char *s);
static void w_lrect(u32 i, u32 x, u32 y, u32 w, u32 h);
static int32_t wifi_action(ZvcUi *ui, ZvcUiKey key);

static u32 act_lbl_slot(u32 i)
{
    return WL_ACT0 + (i < PWD_ACT_KEYS ? i : PWD_ACT_KEYS - 1u);
}

/* ---------------- 文案注册 ---------------- */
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

/* ---------------- 控件池工具 ---------------- */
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

/* A7C_UI_SVC_WIDGET v1：Label 几何热更新（缺失时静默降级为不动）。 */
static const A7cUiWidgetVt *w_widget_vt(void)
{
    const A7cUiService *svc = a7c_ui_service_get(A7C_UI_SVC_WIDGET, 1u);
    if (!svc || svc->version < 1u || svc->reserved != 0u)
        return 0;
    if (svc->size < (u32)sizeof(A7cUiService))
        return 0;
    if (!svc->vt)
        return 0;
    return (const A7cUiWidgetVt *)svc->vt;
}

static void w_lrect(u32 i, u32 x, u32 y, u32 w, u32 h)
{
    const A7cUiWidgetVt *vt = w_widget_vt();
    if (vt && vt->label_rect_i)
        vt->label_rect_i(w_label(i), x, y, w, h);
}

/* ---------------- 快照/配置/状态辅助 ---------------- */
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

static void clear_confirm(WifiState *st)
{
    st->confirm_idx = CONFIRM_NONE;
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

/* 休眠协调：请宿主安装 WLAN 挂起/恢复保护钩子（生命周期内仅一次）。 */
static int g_pm_guard = 0;

static void wifi_pm_guard_ensure(void)
{
    WifiBackend be;
    if (g_pm_guard)
        return;
    w_zero(&be, (u32)sizeof be);
    (void)wifi_backend_open(&be);
    if (!be.pm || !be.pm->suspend_guard_install)
        return;
    if (be.pm->suspend_guard_install() == A7C_UI_PM_OK)
        g_pm_guard = 1;
}

/* 配置“连接后允许休眠”关闭时：连接/连接任务期间禁止自动关机。 */
static int g_pm_inhibited = 0;

static void wifi_pm_sync(const WifiState *s, WifiBackend *be)
{
    int want;
    if (!s || !be || !be->pm)
        return;
    if (!be->pm->auto_poweroff_inhibit || !be->pm->auto_poweroff_release)
        return;
    if (s->conf.allow_sleep)
        want = 0;
    else if (s_eq(s->snap.job_name, "disconnect") ||
             s_eq(s->snap.job_name, "down"))
        want = 0;
    else if (s->snap.flags & A7C_WIFI_FLAG_CONNECTED)
        want = 1;
    else if (job_busy(&s->snap) &&
             (s_eq(s->snap.job_name, "connect") ||
              s_eq(s->snap.job_name, "up")))
        want = 1;
    else
        want = 0;
    if (want == g_pm_inhibited)
        return;
    if (want) {
        if (be->pm->auto_poweroff_inhibit() == A7C_UI_PM_OK)
            g_pm_inhibited = 1;
    } else {
        if (be->pm->auto_poweroff_release() == A7C_UI_PM_OK)
            g_pm_inhibited = 0;
    }
}

/* ---------------- 快照读取与命令投递（FS/IPC 通用服务） ---------------- */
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
    if (!(s->snap.flags & A7C_WIFI_FLAG_ONLINE))
        w_zero(&s->scan, (u32)sizeof s->scan);
    (void)wifi_backend_profiles(&be, s->rd, (u32)sizeof s->rd, &s->profs);
    (void)wifi_backend_config(&be, s->rd, (u32)sizeof s->rd, &s->conf);
    wifi_pm_sync(s, &be);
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

static int build_pwd_connect_cmd(char *out, u32 cap, const char *ssid,
                                 const char *psk, int save)
{
    char *p = out;
    char *end = out + cap - 1u;
    const char *pre = "connect ";
    const char *mid = " --psk ";
    const char *suf = save ? " --save" : "";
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
    while (*mid && p < end)
        *p++ = *mid++;
    for (const char *q = psk; *q; q++) {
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
    while (*suf && p < end)
        *p++ = *suf++;
    if (p >= end)
        return 0;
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

/* ---------------- 布局：列表页 / 模态键盘 ---------------- */
static void layout_list(void)
{
    for (u32 i = 0u; i < WIFI_ROWS; i++) {
        u32 y = ROW_Y + i * ROW_PITCH;
        zvc_ui_panel_rect_i(w_panel(WP_ROW0 + i), UI_X, y, UI_W, ROW_H);
        w_lrect(WL_NAME0 + i, 36u, y + 4u, 284u, ROW_H - 8u);
        w_lrect(WL_STAT0 + i, 320u, y + 4u, 284u, ROW_H - 8u);
    }
    zvc_ui_panel_rect_i(w_panel(WP_THUMB), 624u, ROW_Y, 4u, 40u);
    zvc_ui_panel_rect_i(w_panel(WP_BAR), UI_X, BAR_Y, UI_W, BAR_H);
    w_lrect(WL_BAR, 32u, BAR_Y + 1u, UI_W - 24u, BAR_H - 2u);
    for (u32 k = 0u; k < 30u; k++)
        w_ptext(WL_KEY0 + k, "");
    for (u32 i = 0u; i < 6u; i++)
        w_ptext(WL_ACT0 + i, "");
}

static void layout_modal_base(void)
{
    zvc_ui_panel_rect_i(w_panel(WP_ROW0), PWD_BOX_X, PWD_BOX_Y, PWD_BOX_W,
                        PWD_BOX_H);
    for (u32 i = 0u; i < 3u; i++)
        zvc_ui_panel_rect_i(w_panel(WP_ROW0 + 1u + i), PWD_GRID_X,
                            PWD_ROW0_Y + i * PWD_ROW_PITCH, PWD_GRID_W,
                            PWD_ROW_H);
    zvc_ui_panel_rect_i(w_panel(WP_ROW0 + 4u), PWD_GRID_X, PWD_ACT_Y,
                        PWD_GRID_W, PWD_ACT_H);
    for (u32 i = 0u; i < 5u; i++)
        w_pcol(WP_ROW0 + i, ZVC_UI_COLOR_ROW_BG);
    w_pcol(WP_THUMB, ZVC_UI_COLOR_TRANSPARENT);
    zvc_ui_panel_rect_i(w_panel(WP_BAR), UI_X, PWD_KB_BAR_Y, UI_W, BAR_H);
    w_lrect(WL_BAR, 32u, PWD_KB_BAR_Y + 1u, UI_W - 24u, BAR_H - 2u);
    w_lrect(WL_NAME0, 34u, PWD_BOX_Y + 4u, 340u, 42u);
    w_lrect(WL_STAT0, 378u, PWD_BOX_Y + 4u, 228u, 42u);
    for (u32 i = 1u; i < WIFI_ROWS; i++) {
        w_ptext(WL_NAME0 + i, "");
        w_ptext(WL_STAT0 + i, "");
    }
}

static void layout_pwd(void)
{
    layout_modal_base();
    for (u32 row = 0u; row < 3u; row++) {
        for (u32 col = 0u; col < 10u; col++) {
            w_lrect(WL_KEY0 + row * 10u + col,
                    PWD_GRID_X + col * PWD_CELL_W,
                    PWD_ROW0_Y + row * PWD_ROW_PITCH + 15u, PWD_CELL_W,
                    42u);
        }
    }
    for (u32 i = 0u; i < PWD_ACT_KEYS; i++) {
        w_lrect(act_lbl_slot(i), PWD_GRID_X + i * 100u, PWD_ACT_Y + 15u,
                100u, 42u);
    }
}

static void layout_port(void)
{
    layout_modal_base();
    for (u32 row = 0u; row < 3u; row++) {
        for (u32 col = 0u; col < PORT_COLS; col++) {
            w_lrect(WL_KEY0 + row * PORT_COLS + col,
                    PWD_GRID_X + col * PORT_KEY_W,
                    PWD_ROW0_Y + row * PWD_ROW_PITCH + 15u, PORT_KEY_W,
                    42u);
        }
    }
    for (u32 k = 12u; k < 30u; k++)
        w_ptext(WL_KEY0 + k, "");
    w_lrect(act_lbl_slot(0u), PWD_GRID_X, PWD_ACT_Y + 15u, PORT_ACT_W,
            42u);
    w_lrect(act_lbl_slot(1u), PWD_GRID_X + PORT_ACT_W, PWD_ACT_Y + 15u,
            PORT_ACT_W, 42u);
    for (u32 i = 2u; i < PWD_ACT_KEYS; i++)
        w_ptext(act_lbl_slot(i), "");
}

static void reset_rows(void)
{
    for (u32 i = 0u; i < WIFI_ROWS; i++) {
        w_pcol(WP_ROW0 + i, ZVC_UI_COLOR_TRANSPARENT);
        w_ptext(WL_NAME0 + i, "");
        w_ptext(WL_STAT0 + i, "");
    }
    w_pcol(WP_MARK, ZVC_UI_COLOR_TRANSPARENT);
    w_pcol(WP_THUMB, ZVC_UI_COLOR_TRANSPARENT);
}

/* ---------------- 密码键盘逻辑（v3，保持既有行为） ---------------- */
static u32 pwd_band_y(u32 row)
{
    return row < 3u ? (PWD_ROW0_Y + row * PWD_ROW_PITCH) : PWD_ACT_Y;
}

static u32 pwd_grid_x(u32 col)
{
    return PWD_GRID_X + col * PWD_CELL_W;
}

static const char *pwd_cell_text(const WifiState *s, u32 row, u32 col,
                                 char *tmp)
{
    if (row == 3u) {
        if (col == 0u)
            return a7c_ui_text(ZVC_TXT_BACK);
        if (col == 1u) {
            if (s->pwd_sym == 1u)
                return wt(WT_PWD_PUNCT);
            if (s->pwd_sym == 2u)
                return wt(WT_PWD_DIGIT);
            return "Aa";
        }
        if (col == 2u)
            return s->pwd_sym ? "abc" : "123";
        if (col == 3u)
            return wt(WT_PWD_SPACE);
        if (col == 4u)
            return wt(WT_PWD_DEL);
        if (col == 5u)
            return a7c_ui_text(ZVC_TXT_WIFI_CONNECT);
        return "";
    }
    if (row > 3u || col >= 10u)
        return "";
    if (s->pwd_sym == 0u) {
        const char *t = g_pwd_letter_rows[row][col];
        if (!t || !t[0])
            return "";
        if (s->pwd_shift && t[0] >= 'a' && t[0] <= 'z' && t[1] == 0) {
            tmp[0] = (char)(t[0] - 'a' + 'A');
            tmp[1] = 0;
            return tmp;
        }
        return t;
    }
    if (s->pwd_sym == 1u) {
        const char *t = g_pwd_sym1[row][col];
        return t ? t : "";
    }
    {
        const char *t = g_pwd_sym2[row][col];
        return t ? t : "";
    }
}

static int pwd_cell_valid(const WifiState *s, u32 row, u32 col)
{
    char tmp[4];
    const char *t;
    if (row == 3u)
        return col < PWD_ACT_KEYS;
    if (col >= 10u)
        return 0;
    t = pwd_cell_text(s, row, col, tmp);
    return t && t[0] != 0;
}

static int pwd_row_has_keys(const WifiState *s, u32 row)
{
    if (row == 3u)
        return 1;
    for (u32 c = 0u; c < 10u; c++) {
        if (pwd_cell_valid(s, row, c))
            return 1;
    }
    return 0;
}

static u32 pwd_clamp_col(const WifiState *s, u32 row, u32 col)
{
    if (row == 3u)
        return col < PWD_ACT_KEYS ? col : PWD_ACT_KEYS - 1u;
    if (col > 9u)
        col = 9u;
    if (pwd_cell_valid(s, row, col))
        return col;
    for (u32 d = 1u; d < 10u; d++) {
        if (col >= d && pwd_cell_valid(s, row, col - d))
            return col - d;
        if (col + d < 10u && pwd_cell_valid(s, row, col + d))
            return col + d;
    }
    return 0u;
}

static u32 pwd_action_from_col(u32 col)
{
    u32 x = 50u + col * PWD_CELL_W;
    return (u32)(x >= 120u) + (u32)(x >= 220u) + (u32)(x >= 320u) +
           (u32)(x >= 420u) + (u32)(x >= 520u);
}

static void pwd_move_h(WifiState *s, int right)
{
    u32 n = (s->pwd_row == 3u) ? PWD_ACT_KEYS : 10u;
    u32 c = s->pwd_col;
    for (u32 k = 0u; k < n; k++) {
        if (right)
            c = (c + 1u >= n) ? 0u : (c + 1u);
        else
            c = (c == 0u) ? (n - 1u) : (c - 1u);
        if (pwd_cell_valid(s, s->pwd_row, c)) {
            s->pwd_col = c;
            break;
        }
    }
    s->pwd_cols[s->pwd_row] = (u8)s->pwd_col;
}

static void pwd_move_v(WifiState *s, int down)
{
    u32 cur = s->pwd_row;
    u32 nr = cur;
    for (u32 k = 0u; k < PWD_KBD_ROWS; k++) {
        if (down)
            nr = (nr + 1u >= PWD_KBD_ROWS) ? 0u : (nr + 1u);
        else
            nr = nr ? (nr - 1u) : (PWD_KBD_ROWS - 1u);
        if (pwd_row_has_keys(s, nr))
            break;
    }
    if (nr == cur)
        return;
    s->pwd_cols[cur] = (u8)s->pwd_col;
    if (nr == 3u)
        s->pwd_col = pwd_action_from_col(s->pwd_col);
    else if (cur == 3u)
        s->pwd_col = pwd_clamp_col(s, nr,
                                   s->pwd_col >= 5u ? 9u : s->pwd_col * 2u);
    else
        s->pwd_col = pwd_clamp_col(s, nr, s->pwd_col);
    s->pwd_row = nr;
    s->pwd_cols[nr] = (u8)s->pwd_col;
}

static void pwd_enter(WifiState *s, const char *ssid)
{
    u32 i = 0u;
    s->modal = MODAL_PWD;
    s->pwd_row = 1u; /* 默认落在主键行 a..l */
    s->pwd_col = 0u;
    s->pwd_shift = 0u;
    s->pwd_sym = 0u;
    s->pwd_len = 0u;
    s->pwd[0] = 0;
    for (u32 r = 0u; r < 5u; r++)
        s->pwd_cols[r] = 0u;
    while (ssid && ssid[i] && i + 1u < (u32)sizeof(s->pwd_ssid)) {
        s->pwd_ssid[i] = ssid[i];
        i++;
    }
    s->pwd_ssid[i] = 0;
    s->notice_id = 0u;
    s->notice_kind = NK_NEUTRAL;
    clear_confirm(s);
}

static void pwd_input_line(const WifiState *s, char *out)
{
    char *p = out;
    u32 start = 0u;
    if (s->pwd_len > PWD_TAIL_MAX)
        start = s->pwd_len - PWD_TAIL_MAX;
    if (start) {
        *p++ = (char)0xE2; /* "…" */
        *p++ = (char)0x80;
        *p++ = (char)0xA6;
    }
    for (u32 i = start; i < s->pwd_len; i++)
        *p++ = s->pwd[i];
    *p = 0;
}

/* UTF-8 首字符字节数与显示宽度（像素：ASCII 14、CJK/全角 28；em=28px）。 */
static u32 utf8_char(const char *t, u32 *len_out)
{
    u8 c = (u8)t[0];
    if (c < 0x80u) {
        *len_out = 1u;
        return PWD_ASCII_W;
    }
    if ((c & 0xE0u) == 0xC0u) {
        *len_out = t[1] ? 2u : 1u;
        return PWD_ASCII_W;
    }
    if ((c & 0xF0u) == 0xE0u) {
        *len_out = (t[1] && t[2]) ? 3u : 1u;
        return PWD_CJK_W;
    }
    if ((c & 0xF8u) == 0xF0u) {
        *len_out = (t[1] && t[2] && t[3]) ? 4u : 1u;
        return PWD_CJK_W;
    }
    *len_out = 1u;
    return PWD_ASCII_W;
}

/* 目标 SSID："→ " 前缀 + 按像素宽度截断（整行 ≤210px / 标签宽 228px）。 */
static void pwd_ssid_line(const char *ssid, char *out)
{
    char *p = out;
    const char *t = ssid ? ssid : "";
    u32 i = 0u;
    u32 total = 0u;
    u32 budget;
    u32 used = 0u;
    u32 prefix_w = PWD_CJK_W + PWD_SPACE_W; /* → + 空格 */
    u32 avail = 210u - prefix_w;
    *p++ = (char)0xE2; /* → */
    *p++ = (char)0x86;
    *p++ = (char)0x92;
    *p++ = ' ';
    while (t[i]) {
        u32 l;
        total += utf8_char(t + i, &l);
        i += l;
    }
    budget = total <= avail ? avail : (avail > PWD_CJK_W ? avail - PWD_CJK_W : 0u);
    i = 0u;
    while (t[i]) {
        u32 l;
        u32 u = utf8_char(t + i, &l);
        if (used + u > budget)
            break;
        for (u32 k = 0u; k < l; k++)
            *p++ = t[i + k];
        used += u;
        i += l;
    }
    if (total > avail) {
        *p++ = (char)0xE2; /* … */
        *p++ = (char)0x80;
        *p++ = (char)0xA6;
    }
    *p = 0;
}

static u32 pwd_input_width(const WifiState *s)
{
    u32 start = s->pwd_len > PWD_TAIL_MAX ? s->pwd_len - PWD_TAIL_MAX : 0u;
    u32 w = start ? PWD_CJK_W : 0u;
    for (u32 i = start; i < s->pwd_len; i++)
        w += (s->pwd[i] == ' ') ? PWD_SPACE_W : PWD_ASCII_W;
    return w;
}

/* ---------------- 端口软键盘逻辑 ---------------- */
static u32 port_band_y(u32 row)
{
    return row < 3u ? (PWD_ROW0_Y + row * PWD_ROW_PITCH) : PWD_ACT_Y;
}

static const char *port_cell_text(const WifiState *s, u32 row, u32 col)
{
    (void)s;
    if (row == 0u) {
        if (col < 4u) {
            static const char *const k0[4] = {"1", "2", "3", "4"};
            return k0[col];
        }
        return "";
    }
    if (row == 1u) {
        if (col < 4u) {
            static const char *const k1[4] = {"5", "6", "7", "8"};
            return k1[col];
        }
        return "";
    }
    if (row == 2u) {
        if (col == 0u)
            return "9";
        if (col == 1u)
            return "0";
        if (col == 2u)
            return wt(WT_PWD_DEL);
        if (col == 3u)
            return wt(WT_CLEAR);
        return "";
    }
    return "";
}

static void port_enter(WifiState *s)
{
    s->modal = MODAL_PORT;
    s->port_row = 0u;
    s->port_col = 0u;
    s->port_len = 0u;
    s->port[0] = 0;
    s->notice_id = 0u;
    s->notice_kind = NK_NEUTRAL;
    clear_confirm(s);
}

static void port_move_h(WifiState *s, int right)
{
    u32 n = (s->port_row == 3u) ? 2u : PORT_COLS;
    if (right)
        s->port_col = (s->port_col + 1u >= n) ? 0u : (s->port_col + 1u);
    else
        s->port_col = (s->port_col == 0u) ? (n - 1u) : (s->port_col - 1u);
}

static void port_move_v(WifiState *s, int down)
{
    u32 cur = s->port_row;
    u32 nr = cur;
    if (down)
        nr = (nr + 1u >= PWD_KBD_ROWS) ? 0u : (nr + 1u);
    else
        nr = nr ? (nr - 1u) : (PWD_KBD_ROWS - 1u);
    if (nr == cur)
        return;
    if (nr == 3u)
        s->port_col = (s->port_col >= 2u) ? 1u : 0u;
    else if (cur == 3u)
        s->port_col = s->port_col ? 2u : 0u;
    s->port_row = nr;
    if (s->port_col >= PORT_COLS)
        s->port_col = PORT_COLS - 1u;
}

static u32 port_value(const WifiState *s)
{
    u32 v = 0u;
    for (u32 i = 0u; i < s->port_len; i++)
        v = v * 10u + (u32)(s->port[i] - '0');
    return v;
}

/* ---------------- 列表页窗口辅助 ---------------- */
static u32 net_win_start(u32 cnt, u32 sel)
{
    u32 ap;
    u32 start;
    if (cnt <= NET_AP_ROWS)
        return 0u;
    ap = sel >= 1u ? sel - 1u : 0u;
    start = ap >= NET_AP_ROWS ? ap - (NET_AP_ROWS - 1u) : 0u;
    if (start > cnt - NET_AP_ROWS)
        start = cnt - NET_AP_ROWS;
    return start;
}

static u32 saved_win_start(u32 cnt, u32 sel)
{
    u32 start;
    if (cnt <= WIFI_ROWS)
        return 0u;
    start = sel >= WIFI_ROWS ? sel - (WIFI_ROWS - 1u) : 0u;
    if (start > cnt - WIFI_ROWS)
        start = cnt - WIFI_ROWS;
    return start;
}

/* ---------------- 绘制：模态键盘 ---------------- */
static void draw_pwd_keyboard(WifiState *s)
{
    char line[96];
    char t0[4];

    if (s->pwd_len == 0u) {
        w_ptext(WL_NAME0, wt(WT_PWD_PH));
        w_pcol(WP_THUMB, ZVC_UI_COLOR_TRANSPARENT);
    } else {
        pwd_input_line(s, line);
        w_ptext(WL_NAME0, line);
        w_pcol(WP_THUMB, ZVC_UI_COLOR_ACCENT);
        zvc_ui_panel_rect_i(w_panel(WP_THUMB), 34u + pwd_input_width(s) + 2u,
                            PWD_BOX_Y + 12u, 3u, 26u);
    }
    pwd_ssid_line(s->pwd_ssid, line);
    w_ptext(WL_STAT0, line);

    for (u32 row = 0u; row < 3u; row++) {
        for (u32 col = 0u; col < 10u; col++) {
            w_ptext(WL_KEY0 + row * 10u + col,
                    pwd_cell_text(s, row, col, t0));
        }
    }
    for (u32 i = 0u; i < PWD_ACT_KEYS; i++)
        w_ptext(act_lbl_slot(i), pwd_cell_text(s, 3u, i, t0));

    w_pcol(WP_MARK, ZVC_UI_COLOR_ACCENT);
    if (s->pwd_row == 3u) {
        zvc_ui_panel_rect_i(w_panel(WP_MARK),
                            PWD_GRID_X + s->pwd_col * 100u + 3u,
                            PWD_ACT_Y + 5u, 94u, 62u);
    } else {
        zvc_ui_panel_rect_i(w_panel(WP_MARK),
                            PWD_GRID_X + s->pwd_col * PWD_CELL_W + 3u,
                            pwd_band_y(s->pwd_row) + 5u, 54u, 62u);
    }
}

static void draw_port_keypad(WifiState *s)
{
    char buf[64];
    char *p;
    const char *cur;

    if (s->port_len == 0u) {
        w_ptext(WL_NAME0, wt(WT_PORT_PH));
        w_pcol(WP_THUMB, ZVC_UI_COLOR_TRANSPARENT);
    } else {
        w_ptext(WL_NAME0, s->port);
        w_pcol(WP_THUMB, ZVC_UI_COLOR_ACCENT);
        zvc_ui_panel_rect_i(w_panel(WP_THUMB),
                            34u + s->port_len * PWD_ASCII_W + 2u,
                            PWD_BOX_Y + 12u, 3u, 26u);
    }
    p = buf;
    p = app(p, a7c_ui_text(ZVC_TXT_CURRENT));
    p = app(p, " ");
    cur = (s->conf.has_active && s->conf.active_port[0])
              ? s->conf.active_port
              : s->conf.port;
    p = app(p, cur);
    *p = 0;
    w_ptext(WL_STAT0, buf);

    for (u32 row = 0u; row < 3u; row++) {
        for (u32 col = 0u; col < PORT_COLS; col++)
            w_ptext(WL_KEY0 + row * PORT_COLS + col,
                    port_cell_text(s, row, col));
    }
    w_ptext(act_lbl_slot(0u), a7c_ui_text(ZVC_TXT_BACK));
    w_ptext(act_lbl_slot(1u), wt(WT_SAVE));

    w_pcol(WP_MARK, ZVC_UI_COLOR_ACCENT);
    if (s->port_row == 3u) {
        zvc_ui_panel_rect_i(w_panel(WP_MARK),
                            PWD_GRID_X + s->port_col * PORT_ACT_W + 3u,
                            PWD_ACT_Y + 5u, PORT_ACT_W - 6u, 62u);
    } else {
        zvc_ui_panel_rect_i(w_panel(WP_MARK),
                            PWD_GRID_X + s->port_col * PORT_KEY_W + 3u,
                            port_band_y(s->port_row) + 5u, PORT_KEY_W - 6u,
                            62u);
    }
}

/* ---------------- 绘制：列表页 ---------------- */
static void marker_show(u32 row)
{
    w_pcol(WP_MARK, ZVC_UI_COLOR_TEXT);
    zvc_ui_panel_rect_i(w_panel(WP_MARK), UI_X, ROW_Y + row * ROW_PITCH,
                        4u, ROW_H);
}

static void row_show(u32 row, const char *name, const char *stat,
                     int selected, int danger)
{
    w_pcol(WP_ROW0 + row, danger ? ZVC_UI_COLOR_DANGER
                                 : (selected ? ZVC_UI_COLOR_ACCENT
                                             : ZVC_UI_COLOR_ROW_BG));
    w_ptext(WL_NAME0 + row, name ? name : "");
    w_ptext(WL_STAT0 + row, stat ? stat : "");
    if (selected || danger)
        marker_show(row);
}

static char *link_meta(const WifiState *s, char *buf)
{
    const A7cWifiSnap *sn = &s->snap;
    char *p = buf;
    if (!(sn->flags & A7C_WIFI_FLAG_ONLINE)) {
        p = app(p, a7c_ui_text(ZVC_TXT_WIFI_STOPPED));
    } else if (sn->flags & A7C_WIFI_FLAG_CONNECTED) {
        p = app(p, a7c_ui_text(ZVC_TXT_WIFI_CONNECTED));
        if (sn->ssid[0]) {
            p = app(p, " · ");
            p = app(p, sn->ssid);
        }
    } else {
        p = app(p, a7c_ui_text(ZVC_TXT_WIFI_DISCONNECTED));
    }
    *p = 0;
    return buf;
}

static char *daemon_meta(const WifiState *s, char *buf)
{
    const A7cWifiSnap *sn = &s->snap;
    char *p = buf;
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
    return buf;
}

static void draw_home(WifiState *s)
{
    char buf[160];
    char *p;
    u32 sel = clamp_u32(s->sel[SCR_HOME], 0u, 4u);
    const A7cWifiSnap *sn = &s->snap;
    s->sel[SCR_HOME] = sel;

    p = buf;
    if (!(sn->flags & A7C_WIFI_FLAG_ONLINE)) {
        p = app(p, a7c_ui_text(ZVC_TXT_WIFI_STOPPED));
    } else if (!(sn->flags & A7C_WIFI_FLAG_PRESENT)) {
        p = app(p, a7c_ui_text(ZVC_TXT_WIFI_NO_IFACE));
    } else if (sn->flags & A7C_WIFI_FLAG_CONNECTED) {
        p = app(p, a7c_ui_text(ZVC_TXT_WIFI_CONNECTED));
        p = app(p, " · ");
        p = appi(p, sn->signal);
        p = app(p, " dBm");
    } else {
        p = app(p, a7c_ui_text(ZVC_TXT_WIFI_DISCONNECTED));
    }
    *p = 0;
    row_show(0u, wt(WT_CURRENT_NET), buf, sel == 0u, 0);

    p = buf;
    if ((sn->flags & A7C_WIFI_FLAG_CONNECTED) && sn->ip[0]) {
        p = app(p, sn->ip);
        p = app(p, "/");
        p = appu(p, sn->prefix > 0 ? (u32)sn->prefix : 0u);
    } else {
        p = app(p, "--");
    }
    *p = 0;
    row_show(1u, a7c_ui_text(ZVC_TXT_WIFI_IP), buf, sel == 1u, 0);

    p = buf;
    p = appu(p, prof_count(s));
    p = app(p, " ");
    p = app(p, wt(WT_ITEMS));
    *p = 0;
    row_show(2u, wt(WT_SAVED_NETS), buf, sel == 2u, 0);

    daemon_meta(s, buf);
    row_show(3u, wt(WT_DAEMON), buf, sel == 3u, 0);

    p = buf;
    p = appu(p, 5u);
    p = app(p, " ");
    p = app(p, wt(WT_ITEMS));
    *p = 0;
    row_show(4u, wt(WT_SETTINGS), buf, sel == 4u, 0);
}

static void draw_net(WifiState *s)
{
    char buf[128];
    char *p;
    u32 cnt = scan_count(s);
    u32 sel = s->sel[SCR_NET];
    u32 start;
    const A7cWifiSnap *sn = &s->snap;

    if (cnt == 0u)
        sel = 0u;
    else if (sel > cnt)
        sel = cnt;
    s->sel[SCR_NET] = sel;

    p = buf;
    if (!(sn->flags & A7C_WIFI_FLAG_ONLINE)) {
        p = app(p, a7c_ui_text(ZVC_TXT_WIFI_STOPPED));
    } else if (wifi_disabled(s)) {
        p = app(p, wt(WT_WIFI_OFF));
    } else if (job_busy(sn) && s_eq(sn->job_name, "scan")) {
        p = app(p, a7c_ui_text(ZVC_TXT_WIFI_SCANNING));
    } else {
        p = appu(p, cnt);
        p = app(p, " ");
        p = app(p, wt(WT_RESULTS));
    }
    *p = 0;
    row_show(0u, a7c_ui_text(ZVC_TXT_WIFI_SCAN), buf, sel == 0u, 0);

    if (cnt == 0u) {
        const char *msg;
        if (!(sn->flags & A7C_WIFI_FLAG_ONLINE))
            msg = a7c_ui_text(ZVC_TXT_WIFI_STOPPED);
        else if (job_busy(sn) && s_eq(sn->job_name, "scan"))
            msg = a7c_ui_text(ZVC_TXT_WIFI_SCANNING);
        else
            msg = a7c_ui_text(ZVC_TXT_WIFI_NO_RESULTS);
        w_pcol(WP_ROW0 + 1u, ZVC_UI_COLOR_HUD_BG);
        w_ptext(WL_NAME0 + 1u, msg);
        w_ptext(WL_STAT0 + 1u, "");
        return;
    }

    start = net_win_start(cnt, sel);
    if (cnt > NET_AP_ROWS) {
        u32 track_y = ROW_Y + ROW_PITCH;
        u32 track_h = NET_AP_ROWS * ROW_PITCH;
        u32 max_start = cnt - NET_AP_ROWS;
        u32 ty = track_y;
        if (max_start)
            ty = track_y + udiv_u32(start * (track_h - 40u), max_start);
        w_pcol(WP_THUMB, ZVC_UI_COLOR_TEXT_DIM);
        zvc_ui_panel_rect_i(w_panel(WP_THUMB), 624u, ty, 4u, 40u);
    }
    for (u32 i = 1u; i < WIFI_ROWS; i++) {
        u32 idx = start + (i - 1u);
        const A7cWifiScanEnt *ent;
        int connected_this;
        int selected;
        int danger;
        if (idx >= cnt)
            break;
        ent = &s->scan.items[idx];
        connected_this = (sn->flags & A7C_WIFI_FLAG_CONNECTED) &&
                         ent->ssid[0] && s_eq(ent->ssid, sn->ssid);
        p = buf;
        p = appi(p, ent->signal);
        p = app(p, " dBm · ");
        if (connected_this)
            p = app(p, a7c_ui_text(ZVC_TXT_WIFI_CONNECTED));
        else if (ent->ssid[0] && profile_saved(&s->profs, ent->ssid))
            p = app(p, a7c_ui_text(ZVC_TXT_WIFI_SAVED));
        else if (ent->flags & A7C_WIFI_SCAN_SECURED)
            p = app(p, wt(WT_ENC));
        else
            p = app(p, wt(WT_OPEN));
        *p = 0;
        selected = (sel == idx + 1u);
        danger = (s->confirm_idx == idx);
        row_show(i, ent->ssid[0] ? ent->ssid : a7c_ui_text(ZVC_TXT_WIFI_HIDDEN),
                 buf, selected, danger);
    }
}

static void draw_saved(WifiState *s)
{
    u32 cnt = prof_count(s);
    u32 sel = s->sel[SCR_SAVED];
    u32 start;
    const A7cWifiSnap *sn = &s->snap;

    if (cnt == 0u)
        sel = 0u;
    else if (sel >= cnt)
        sel = cnt - 1u;
    s->sel[SCR_SAVED] = sel;
    if (cnt == 0u) {
        w_pcol(WP_ROW0, ZVC_UI_COLOR_HUD_BG);
        w_ptext(WL_NAME0, wt(WT_NO_SAVED));
        w_ptext(WL_STAT0, "");
        return;
    }
    start = saved_win_start(cnt, sel);
    if (cnt > WIFI_ROWS) {
        u32 track_y = ROW_Y;
        u32 track_h = WIFI_ROWS * ROW_PITCH;
        u32 max_start = cnt - WIFI_ROWS;
        u32 ty = track_y;
        if (max_start)
            ty = track_y + udiv_u32(start * (track_h - 40u), max_start);
        w_pcol(WP_THUMB, ZVC_UI_COLOR_TEXT_DIM);
        zvc_ui_panel_rect_i(w_panel(WP_THUMB), 624u, ty, 4u, 40u);
    }
    for (u32 i = 0u; i < WIFI_ROWS; i++) {
        u32 idx = start + i;
        const A7cWifiProfile *pr;
        int connected_this;
        if (idx >= cnt)
            break;
        pr = &s->profs.items[idx];
        connected_this = (sn->flags & A7C_WIFI_FLAG_ONLINE) &&
                         (sn->flags & A7C_WIFI_FLAG_CONNECTED) &&
                         sn->ssid[0] && s_eq(sn->ssid, pr->ssid);
        row_show(i, pr->ssid,
                 connected_this ? a7c_ui_text(ZVC_TXT_WIFI_CONNECTED)
                                : a7c_ui_text(ZVC_TXT_WIFI_SAVED),
                 sel == idx, 0);
    }
}

static void draw_service(WifiState *s)
{
    u32 sel = clamp_u32(s->sel[SCR_SERVICE], 0u, 3u);
    const A7cWifiSnap *sn = &s->snap;
    const char *bind_txt;
    s->sel[SCR_SERVICE] = sel;

    row_show(0u, wt(WT_DAEMON),
             (sn->flags & A7C_WIFI_FLAG_ONLINE) ? wt(WT_RUNNING)
                                                : a7c_ui_text(ZVC_TXT_WIFI_STOPPED),
             sel == 0u, 0);
    row_show(1u, wt(WT_PORT), s->conf.port, sel == 1u, 0);
    if (s_eq(s->conf.bind, "127.0.0.1"))
        bind_txt = wt(WT_LOCAL_ONLY);
    else if (s_eq(s->conf.bind, "0.0.0.0"))
        bind_txt = wt(WT_ALL_NET);
    else
        bind_txt = s->conf.bind;
    row_show(2u, wt(WT_LISTEN), bind_txt, sel == 2u, 0);
    row_show(3u, wt(WT_RESTART), conf_pending(s) ? wt(WT_PENDING) : "",
             sel == 3u, 0);
}

static void draw_settings(WifiState *s)
{
    u32 sel = clamp_u32(s->sel[SCR_SETTINGS], 0u, 4u);
    const char *on = wt(WT_ON);
    const char *off = wt(WT_OFF);
    s->sel[SCR_SETTINGS] = sel;
    row_show(0u, wt(WT_ALLOW_SLEEP), s->conf.allow_sleep ? on : off,
             sel == 0u, 0);
    row_show(1u, wt(WT_AUTO_RECONN), s->conf.auto_reconnect ? on : off,
             sel == 1u, 0);
    row_show(2u, wt(WT_SAVE_PSK), s->conf.save_psk ? on : off, sel == 2u,
             0);
    row_show(3u, wt(WT_WIFI_MGMT), s->conf.wifi_mgmt ? on : off, sel == 3u,
             0);
    row_show(4u, wt(WT_SHELL_CMD), s->conf.shell ? on : off, sel == 4u, 0);
}

static void draw_bar(WifiState *s)
{
    char buf[128];
    char *p;
    const char *bt = 0;
    ZvcUiColor bc = ZVC_UI_COLOR_ROW_BG;
    const A7cWifiSnap *sn = &s->snap;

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
    } else if (s->modal == MODAL_PWD) {
        bt = wt(WT_HINT_PWD);
    } else if (s->modal == MODAL_PORT) {
        bt = wt(WT_HINT_PORTKBD);
    } else if (s->screen == SCR_NET && s->confirm_idx != CONFIRM_NONE &&
               s->confirm_idx < scan_count(s) &&
               s->scan.items[s->confirm_idx].ssid[0]) {
        p = buf;
        p = app(p, wt(WT_CONFIRM_DISC));
        p = app(p, "　");
        p = app(p, s->scan.items[s->confirm_idx].ssid);
        *p = 0;
        bt = buf;
        bc = ZVC_UI_COLOR_DANGER_BG;
    } else if (s->screen == SCR_SERVICE && conf_pending(s)) {
        bt = wt(WT_SAVED_RESTART);
        bc = ZVC_UI_COLOR_ACCENT;
    } else if (s->screen == SCR_NET && scan_count(s) == 0u &&
               (sn->flags & A7C_WIFI_FLAG_ONLINE) && !wifi_disabled(s)) {
        bt = wt(WT_HINT_SCAN_EMPTY);
    } else if (s->screen == SCR_HOME) {
        bt = wt(WT_HINT_HOME);
    } else if (s->screen == SCR_NET) {
        bt = wt(WT_HINT_NET);
    } else if (s->screen == SCR_SAVED) {
        bt = wt(WT_HINT_SAVED);
    } else if (s->screen == SCR_SERVICE) {
        bt = wt(WT_HINT_SERVICE);
    } else {
        bt = wt(WT_HINT_SETTINGS);
    }
    w_pcol(WP_BAR, bc);
    w_ptext(WL_BAR, bt ? bt : "");
}

static void set_list_title_meta(WifiState *s)
{
    char title[64];
    char meta[160];
    char *p;
    const char *name;

    if (s->screen == SCR_HOME) {
        w_ptext(WL_TITLE, wt(WT_TITLE));
        link_meta(s, meta);
        w_ptext(WL_META, meta);
        return;
    }
    if (s->screen == SCR_NET)
        name = a7c_ui_text(ZVC_TXT_WIFI_NET);
    else if (s->screen == SCR_SAVED)
        name = wt(WT_SAVED_NETS);
    else if (s->screen == SCR_SERVICE)
        name = wt(WT_DAEMON);
    else
        name = wt(WT_SETTINGS);
    p = title;
    p = app(p, "< ");
    p = app(p, name);
    *p = 0;
    w_ptext(WL_TITLE, title);

    if (s->screen == SCR_SAVED) {
        p = meta;
        p = app(p, a7c_ui_text(ZVC_TXT_WIFI_SAVED));
        p = app(p, " ");
        p = appu(p, prof_count(s));
        p = app(p, " ");
        p = app(p, wt(WT_ITEMS));
        *p = 0;
        w_ptext(WL_META, meta);
    } else if (s->screen == SCR_SERVICE) {
        daemon_meta(s, meta);
        w_ptext(WL_META, meta);
    } else {
        link_meta(s, meta);
        w_ptext(WL_META, meta);
    }
}

static void wifi_draw(ZvcUi *ui)
{
    char buf[96];
    char *p;
    WifiState *s = g_ws;
    if (!ui || !s || g_built != 1u)
        return;

    if (s->modal == MODAL_PWD) {
        layout_pwd();
        w_ptext(WL_TITLE, wt(WT_PWD_TITLE));
        p = buf;
        if (s->pwd_sym == 0u) {
            p = app(p, s->pwd_shift ? "ABC" : "abc");
        } else {
            p = app(p, wt(WT_PWD_SYM));
            p = app(p, s->pwd_sym == 1u ? " 1/2" : " 2/2");
        }
        p = app(p, " · ");
        p = appu(p, s->pwd_len);
        p = app(p, "/64");
        *p = 0;
        w_ptext(WL_META, buf);
        draw_pwd_keyboard(s);
    } else if (s->modal == MODAL_PORT) {
        layout_port();
        w_ptext(WL_TITLE, wt(WT_PORT));
        p = buf;
        p = app(p, wt(WT_PWD_DIGIT));
        p = app(p, " · ");
        p = appu(p, s->port_len);
        p = app(p, "/5");
        *p = 0;
        w_ptext(WL_META, buf);
        draw_port_keypad(s);
    } else {
        if (s->screen >= SCR_HOME && s->screen <= SCR_SETTINGS) {
            layout_list();
            reset_rows();
            set_list_title_meta(s);
            if (s->screen == SCR_HOME)
                draw_home(s);
            else if (s->screen == SCR_NET)
                draw_net(s);
            else if (s->screen == SCR_SAVED)
                draw_saved(s);
            else if (s->screen == SCR_SERVICE)
                draw_service(s);
            else
                draw_settings(s);
        }
    }
    draw_bar(s);
}

/* ---------------- 输入：按键处理 ---------------- */
static void net_prefill(WifiState *s)
{
    u32 cnt = scan_count(s);
    u32 target = 0u;
    if (cnt > 0u && (s->snap.flags & A7C_WIFI_FLAG_ONLINE) &&
        (s->snap.flags & A7C_WIFI_FLAG_CONNECTED) && s->snap.ssid[0]) {
        for (u32 i = 0u; i < cnt; i++) {
            if (s->scan.items[i].ssid[0] &&
                s_eq(s->scan.items[i].ssid, s->snap.ssid)) {
                target = i + 1u;
                break;
            }
        }
    }
    s->sel[SCR_NET] = target;
}

static void scan_issue(WifiState *s)
{
    if (wifi_send(s, "scan")) {
        s->scan_wait = 1u;
        s->scan_seq = s->snap.job_seq;
    }
}

static int scan_advance(WifiState *s)
{
    u32 cnt;
    u32 cur;
    u32 target;
    if (!s->scan_wait)
        return 0;
    if (job_busy(&s->snap)) {
        if (s_eq(s->snap.job_name, "scan"))
            s->scan_wait = 2u;
        return 0;
    }
    if (s->scan_wait == 1u && s->snap.job_seq == s->scan_seq)
        return 0; /* 新 scan 任务尚未落入快照（或仍在排队） */
    s->scan_wait = 0u;
    if (s->screen != SCR_NET || s->modal != MODAL_NONE)
        return 0;
    cnt = scan_count(s);
    cur = s->sel[SCR_NET];
    if (cnt == 0u)
        return 0;
    if (cur != 0u && cur <= cnt)
        return 0; /* 用户已主动选行，不抢占 */
    target = 1u;
    if ((s->snap.flags & A7C_WIFI_FLAG_ONLINE) &&
        (s->snap.flags & A7C_WIFI_FLAG_CONNECTED) && s->snap.ssid[0]) {
        for (u32 i = 0u; i < cnt; i++) {
            if (s->scan.items[i].ssid[0] &&
                s_eq(s->scan.items[i].ssid, s->snap.ssid)) {
                target = i + 1u;
                break;
            }
        }
    }
    s->sel[SCR_NET] = target;
    return 1;
}

static void net_auto_scan(WifiState *s)
{
    if (!(s->snap.flags & A7C_WIFI_FLAG_ONLINE))
        return;
    if (job_busy(&s->snap))
        return;
    if (wifi_disabled(s))
        return;
    if (scan_count(s) != 0u)
        return;
    scan_issue(s);
}

static void pwd_ok(WifiState *s)
{
    if (s->pwd_row == 3u) {
        if (s->pwd_col == 0u) {
            /* 返回：取消本次密码输入并回到网络列表（不退出模块）。 */
            s->modal = MODAL_NONE;
            s->pwd_len = 0u;
            s->pwd[0] = 0;
            return;
        }
        if (s->pwd_col == 1u) {
            if (s->pwd_sym == 0u)
                s->pwd_shift = s->pwd_shift ? 0u : 1u;
            else if (s->pwd_sym == 1u)
                s->pwd_sym = 2u;
            else
                s->pwd_sym = 1u;
            return;
        }
        if (s->pwd_col == 2u) {
            s->pwd_sym = s->pwd_sym ? 0u : 1u;
            return;
        }
        if (s->pwd_col == 3u) {
            if (s->pwd_len < PWD_MAX) {
                s->pwd[s->pwd_len++] = ' ';
                s->pwd[s->pwd_len] = 0;
            }
            return;
        }
        if (s->pwd_col == 4u) {
            if (s->pwd_len > 0u) {
                s->pwd_len--;
                s->pwd[s->pwd_len] = 0;
            }
            return;
        }
        {
            char cmd[256];
            if (s->pwd_len < 8u) {
                set_notice(s, wt_id(WT_PWD_SHORT), NK_ERROR);
                return;
            }
            if (!(s->snap.flags & A7C_WIFI_FLAG_ONLINE)) {
                set_notice(s, ZVC_TXT_WIFI_STOPPED, NK_ERROR);
                return;
            }
            if (job_busy(&s->snap)) {
                set_notice(s, ZVC_TXT_WIFI_BUSY, NK_NEUTRAL);
                return;
            }
            if (!build_pwd_connect_cmd(cmd, (u32)sizeof cmd, s->pwd_ssid,
                                       s->pwd, s->conf.save_psk != 0u))
                return;
            if (wifi_send(s, cmd)) {
                s->modal = MODAL_NONE;
                s->pwd_len = 0u;
                s->pwd[0] = 0;
            }
        }
        return;
    }
    {
        char tmp[4];
        const char *tok = pwd_cell_text(s, s->pwd_row, s->pwd_col, tmp);
        char c = tok[0];
        if (c && s->pwd_len < PWD_MAX) {
            s->pwd[s->pwd_len++] = c;
            s->pwd[s->pwd_len] = 0;
        }
    }
}

static void port_ok(WifiState *s)
{
    if (s->port_row == 3u) {
        if (s->port_col == 0u) {
            s->modal = MODAL_NONE;
            s->port_len = 0u;
            s->port[0] = 0;
            return;
        }
        if (s->port_len == 0u) {
            set_notice(s, wt_id(WT_PORT_RANGE), NK_ERROR);
            return;
        }
        {
            u32 v = port_value(s);
            if (v < 1u || v > 65535u) {
                set_notice(s, wt_id(WT_PORT_RANGE), NK_ERROR);
                return;
            }
        }
        if (!(s->snap.flags & A7C_WIFI_FLAG_ONLINE)) {
            set_notice(s, ZVC_TXT_WIFI_STOPPED, NK_ERROR);
            return;
        }
        if (job_busy(&s->snap)) {
            set_notice(s, ZVC_TXT_WIFI_BUSY, NK_NEUTRAL);
            return;
        }
        {
            char cmd[64];
            char *p = cmd;
            const char *pre = "config set port ";
            while (*pre)
                *p++ = *pre++;
            for (u32 i = 0u; i < s->port_len; i++)
                *p++ = s->port[i];
            *p = 0;
            if (wifi_send(s, cmd)) {
                s->modal = MODAL_NONE;
                s->port_len = 0u;
                s->port[0] = 0;
            }
        }
        return;
    }
    {
        char c = 0;
        if (s->port_row == 0u) {
            static const char *const k0[4] = {"1", "2", "3", "4"};
            if (s->port_col < 4u)
                c = k0[s->port_col][0];
        } else if (s->port_row == 1u) {
            static const char *const k1[4] = {"5", "6", "7", "8"};
            if (s->port_col < 4u)
                c = k1[s->port_col][0];
        } else if (s->port_row == 2u) {
            if (s->port_col == 0u)
                c = '9';
            else if (s->port_col == 1u)
                c = '0';
            else if (s->port_col == 2u) {
                if (s->port_len > 0u) {
                    s->port_len--;
                    s->port[s->port_len] = 0;
                }
            } else if (s->port_col == 3u) {
                s->port_len = 0u;
                s->port[0] = 0;
            }
        }
        if (c && s->port_len < PORT_MAX_DIGITS) {
            s->port[s->port_len++] = c;
            s->port[s->port_len] = 0;
        }
    }
}

static void home_ok(WifiState *s)
{
    u32 sel = clamp_u32(s->sel[SCR_HOME], 0u, 4u);
    s->sel[SCR_HOME] = sel;
    if (sel == 0u) {
        s->screen = SCR_NET;
        clear_confirm(s);
        net_prefill(s);
        wifi_sync(s);
        net_auto_scan(s);
    } else if (sel == 2u) {
        s->screen = SCR_SAVED;
        clear_confirm(s);
        s->sel[SCR_SAVED] = clamp_u32(s->sel[SCR_SAVED], 0u,
                                      prof_count(s) ? prof_count(s) - 1u : 0u);
    } else if (sel == 3u) {
        s->screen = SCR_SERVICE;
        clear_confirm(s);
        s->sel[SCR_SERVICE] = clamp_u32(s->sel[SCR_SERVICE], 0u, 3u);
    } else if (sel == 4u) {
        s->screen = SCR_SETTINGS;
        clear_confirm(s);
        s->sel[SCR_SETTINGS] = clamp_u32(s->sel[SCR_SETTINGS], 0u, 4u);
    }
}

static void net_ok(WifiState *s)
{
    u32 cnt = scan_count(s);
    u32 sel = s->sel[SCR_NET];
    const A7cWifiSnap *sn = &s->snap;

    if (cnt == 0u)
        sel = 0u;
    else if (sel > cnt)
        sel = cnt;
    s->sel[SCR_NET] = sel;
    if (!(sn->flags & A7C_WIFI_FLAG_ONLINE)) {
        clear_confirm(s);
        set_notice(s, ZVC_TXT_WIFI_STOPPED, NK_ERROR);
        return;
    }
    if (job_busy(sn)) {
        clear_confirm(s);
        set_notice(s, ZVC_TXT_WIFI_BUSY, NK_NEUTRAL);
        return;
    }
    if (wifi_disabled(s)) {
        clear_confirm(s);
        set_notice(s, wt_id(WT_WIFI_OFF), NK_ERROR);
        return;
    }
    if (sel == 0u) {
        clear_confirm(s);
        scan_issue(s);
        return;
    }
    {
        u32 ap = sel - 1u;
        const A7cWifiScanEnt *ent;
        int connected_this;
        if (ap >= cnt) {
            clear_confirm(s);
            s->sel[SCR_NET] = 0u;
            return;
        }
        ent = &s->scan.items[ap];
        if (!ent->ssid[0]) {
            clear_confirm(s);
            set_notice(s, ZVC_TXT_WIFI_NEED_PSK, NK_ERROR);
            return;
        }
        connected_this = (sn->flags & A7C_WIFI_FLAG_CONNECTED) &&
                         ent->ssid[0] && s_eq(ent->ssid, sn->ssid);
        if (connected_this) {
            if (s->confirm_idx == ap) {
                clear_confirm(s);
                (void)wifi_send(s, "disconnect");
            } else {
                s->confirm_idx = ap;
            }
            return;
        }
        clear_confirm(s);
        if ((ent->flags & A7C_WIFI_SCAN_SECURED) &&
            !profile_saved(&s->profs, ent->ssid)) {
            pwd_enter(s, ent->ssid);
            return;
        }
        {
            char cmd[160];
            if (build_connect_cmd(cmd, (u32)sizeof cmd, ent->ssid))
                (void)wifi_send(s, cmd);
        }
    }
}

static void saved_ok(WifiState *s)
{
    u32 cnt = prof_count(s);
    u32 sel = s->sel[SCR_SAVED];
    char cmd[160];
    if (cnt == 0u)
        return;
    if (sel >= cnt)
        sel = cnt - 1u;
    s->sel[SCR_SAVED] = sel;
    if (!(s->snap.flags & A7C_WIFI_FLAG_ONLINE)) {
        set_notice(s, ZVC_TXT_WIFI_STOPPED, NK_ERROR);
        return;
    }
    if (job_busy(&s->snap)) {
        set_notice(s, ZVC_TXT_WIFI_BUSY, NK_NEUTRAL);
        return;
    }
    if (wifi_disabled(s)) {
        set_notice(s, wt_id(WT_WIFI_OFF), NK_ERROR);
        return;
    }
    if ((s->snap.flags & A7C_WIFI_FLAG_CONNECTED) && s->snap.ssid[0] &&
        s_eq(s->snap.ssid, s->profs.items[sel].ssid)) {
        set_notice(s, ZVC_TXT_WIFI_CONNECTED, NK_NEUTRAL);
        return;
    }
    if (build_connect_cmd(cmd, (u32)sizeof cmd, s->profs.items[sel].ssid))
        (void)wifi_send(s, cmd);
}

static void service_ok(WifiState *s)
{
    u32 sel = clamp_u32(s->sel[SCR_SERVICE], 0u, 3u);
    s->sel[SCR_SERVICE] = sel;
    if (sel == 0u) {
        if (s->snap.flags & A7C_WIFI_FLAG_ONLINE) {
            if (wifi_embed_set_enabled(0)) {
                wifi_embed_stop();
                set_notice(s, ZVC_TXT_WIFI_STOPPED, NK_ACCENT);
                wifi_sync(s);
            }
        } else {
            if (wifi_embed_set_enabled(1)) {
                if (wifi_embed_ensure()) {
                    wifi_pm_guard_ensure();
                    set_notice(s, wt_id(WT_RUNNING), NK_ACCENT);
                }
                wifi_sync(s);
            }
        }
        return;
    }
    if (!(s->snap.flags & A7C_WIFI_FLAG_ONLINE)) {
        set_notice(s, ZVC_TXT_WIFI_STOPPED, NK_ERROR);
        return;
    }
    if (job_busy(&s->snap)) {
        set_notice(s, ZVC_TXT_WIFI_BUSY, NK_NEUTRAL);
        return;
    }
    if (sel == 1u) {
        port_enter(s);
        return;
    }
    if (sel == 2u) {
        char cmd[64];
        const char *nb = s_eq(s->conf.bind, "127.0.0.1") ? "0.0.0.0"
                                                         : "127.0.0.1";
        if (build_set_cmd(cmd, (u32)sizeof cmd, "bind", nb))
            (void)wifi_send(s, cmd);
        return;
    }
    (void)wifi_send(s, "restart");
}

static void settings_ok(WifiState *s)
{
    static const char *const keys[5] = {
        "allow_sleep", "auto_reconnect", "save_psk", "wifi_mgmt", "shell"
    };
    u32 sel = clamp_u32(s->sel[SCR_SETTINGS], 0u, 4u);
    const char *key = keys[sel];
    u32 cur = 0u;
    const char *nv;
    char cmd[64];
    s->sel[SCR_SETTINGS] = sel;
    if (sel == 0u)
        cur = s->conf.allow_sleep;
    else if (sel == 1u)
        cur = s->conf.auto_reconnect;
    else if (sel == 2u)
        cur = s->conf.save_psk;
    else if (sel == 3u)
        cur = s->conf.wifi_mgmt;
    else
        cur = s->conf.shell;
    if (!(s->snap.flags & A7C_WIFI_FLAG_ONLINE)) {
        set_notice(s, ZVC_TXT_WIFI_STOPPED, NK_ERROR);
        return;
    }
    if (job_busy(&s->snap)) {
        set_notice(s, ZVC_TXT_WIFI_BUSY, NK_NEUTRAL);
        return;
    }
    nv = cur ? "0" : "1";
    if (!build_set_cmd(cmd, (u32)sizeof cmd, key, nv))
        return;
    if (wifi_send(s, cmd)) {
        set_notice(s, ZVC_TXT_WIFI_SAVED, NK_ACCENT);
        wifi_sync(s);
    }
}

static void handle_ok(WifiState *s)
{
    if (s->modal == MODAL_PWD) {
        pwd_ok(s);
        return;
    }
    if (s->modal == MODAL_PORT) {
        port_ok(s);
        return;
    }
    switch (s->screen) {
    case SCR_HOME:
        home_ok(s);
        break;
    case SCR_NET:
        net_ok(s);
        break;
    case SCR_SAVED:
        saved_ok(s);
        break;
    case SCR_SERVICE:
        service_ok(s);
        break;
    case SCR_SETTINGS:
        settings_ok(s);
        break;
    default:
        break;
    }
}

static void handle_left(WifiState *s)
{
    if (s->modal == MODAL_PWD) {
        pwd_move_h(s, 0);
        return;
    }
    if (s->modal == MODAL_PORT) {
        port_move_h(s, 0);
        return;
    }
    if (s->screen != SCR_HOME)
        s->screen = SCR_HOME;
}

static void handle_right(WifiState *s)
{
    if (s->modal == MODAL_PWD) {
        pwd_move_h(s, 1);
        return;
    }
    if (s->modal == MODAL_PORT) {
        port_move_h(s, 1);
        return;
    }
}

static void handle_ud(WifiState *s, int up)
{
    if (s->modal == MODAL_PWD) {
        pwd_move_v(s, !up);
        return;
    }
    if (s->modal == MODAL_PORT) {
        port_move_v(s, !up);
        return;
    }
    switch (s->screen) {
    case SCR_HOME: {
        u32 sel = clamp_u32(s->sel[SCR_HOME], 0u, 4u);
        if (up) {
            if (sel > 0u)
                sel--;
        } else if (sel < 4u) {
            sel++;
        }
        s->sel[SCR_HOME] = sel;
        break;
    }
    case SCR_NET: {
        u32 cnt = scan_count(s);
        u32 sel = s->sel[SCR_NET];
        if (cnt == 0u)
            sel = 0u;
        else if (sel > cnt)
            sel = cnt;
        if (up) {
            if (sel > 0u)
                sel--;
        } else if (sel < cnt) {
            sel++;
        }
        s->sel[SCR_NET] = sel;
        break;
    }
    case SCR_SAVED: {
        u32 cnt = prof_count(s);
        u32 sel = s->sel[SCR_SAVED];
        if (cnt == 0u)
            sel = 0u;
        else if (sel >= cnt)
            sel = cnt - 1u;
        if (up) {
            if (sel > 0u)
                sel--;
        } else if (cnt > 0u && sel + 1u < cnt) {
            sel++;
        }
        s->sel[SCR_SAVED] = sel;
        break;
    }
    case SCR_SERVICE: {
        u32 sel = clamp_u32(s->sel[SCR_SERVICE], 0u, 3u);
        if (up) {
            if (sel > 0u)
                sel--;
        } else if (sel < 3u) {
            sel++;
        }
        s->sel[SCR_SERVICE] = sel;
        break;
    }
    default: {
        u32 sel = clamp_u32(s->sel[SCR_SETTINGS], 0u, 4u);
        if (up) {
            if (sel > 0u)
                sel--;
        } else if (sel < 4u) {
            sel++;
        }
        s->sel[SCR_SETTINGS] = sel;
        break;
    }
    }
}

static void handle_refresh(WifiState *s)
{
    clear_notice(s);
    clear_confirm(s);
    /* 刷新/拨轮只做同步重绘：
     * - 扫描仅由网络页行 0 OK 或进入网络页时的一次自动扫描触发，避免高频 REFRESH/DIAL 重扫；
     * - 后台默认不启动，刷新也不再自动 ensure/拉起后端；仅后台服务页行 0 OK 启动。 */
}

/* ---------------- 触屏（A7C_HOOK_TOUCH；PAGE 全屏自绘页） ---------------- */
static int touch_to_pwd_key(const WifiState *s, int16_t x, int16_t y, u32 *row,
                            u32 *col)
{
    u32 r;
    u32 c = 0u;
    if (x < (int16_t)PWD_GRID_X || x >= (int16_t)(PWD_GRID_X + PWD_GRID_W))
        return 0;
    if (y < (int16_t)PWD_ROW0_Y ||
        y >= (int16_t)(PWD_ACT_Y + PWD_ACT_H + 8u))
        return 0;
    if (y < (int16_t)(PWD_ROW0_Y + PWD_ROW_PITCH))
        r = 0u;
    else if (y < (int16_t)(PWD_ROW0_Y + 2u * PWD_ROW_PITCH))
        r = 1u;
    else if (y < (int16_t)(PWD_ROW0_Y + 3u * PWD_ROW_PITCH))
        r = 2u;
    else if (y >= (int16_t)PWD_ACT_Y)
        r = 3u;
    else
        return 0;
    for (u32 i = 1u; i < 10u; i++) {
        if ((u32)x >= pwd_grid_x(i))
            c = i;
        else
            break;
    }
    if (r == 3u) {
        *row = 3u;
        *col = (u32)(x >= 120) + (u32)(x >= 220) + (u32)(x >= 320) +
               (u32)(x >= 420) + (u32)(x >= 520);
        return 1;
    }
    if (!pwd_cell_valid(s, r, c))
        return 0;
    *row = r;
    *col = c;
    return 1;
}

static int touch_to_port_key(int16_t x, int16_t y, u32 *row, u32 *col)
{
    u32 r;
    u32 c;
    if (x < (int16_t)PWD_GRID_X || x >= (int16_t)(PWD_GRID_X + PWD_GRID_W))
        return 0;
    if (y >= (int16_t)PWD_ROW0_Y &&
        y < (int16_t)(PWD_ROW0_Y + PWD_ROW_PITCH))
        r = 0u;
    else if (y >= (int16_t)(PWD_ROW0_Y + PWD_ROW_PITCH) &&
             y < (int16_t)(PWD_ROW0_Y + 2u * PWD_ROW_PITCH))
        r = 1u;
    else if (y >= (int16_t)(PWD_ROW0_Y + 2u * PWD_ROW_PITCH) &&
             y < (int16_t)(PWD_ROW0_Y + 3u * PWD_ROW_PITCH))
        r = 2u;
    else if (y >= (int16_t)PWD_ACT_Y &&
             y < (int16_t)(PWD_ACT_Y + PWD_ACT_H + 8u))
        r = 3u;
    else
        return 0;
    if (r == 3u) {
        c = (x >= (int16_t)(PWD_GRID_X + PORT_ACT_W)) ? 1u : 0u;
    } else {
        c = (u32)(x - (int16_t)PWD_GRID_X) / PORT_KEY_W;
        if (c >= PORT_COLS)
            c = PORT_COLS - 1u;
    }
    *row = r;
    *col = c;
    return 1;
}

static int touch_to_row(int16_t x, int16_t y, u32 *row)
{
    if (x < (int16_t)UI_X || x >= (int16_t)(UI_X + UI_W))
        return 0;
    if (y < (int16_t)ROW_Y)
        return 0;
    for (u32 i = 0u; i < WIFI_ROWS; i++) {
        int16_t y0 = (int16_t)(ROW_Y + i * ROW_PITCH);
        if (y >= y0 && y < (int16_t)(y0 + ROW_PITCH)) {
            *row = i;
            return 1;
        }
    }
    return 0;
}

static int touch_row_valid(const WifiState *s, u32 r)
{
    if (r >= WIFI_ROWS)
        return 0;
    if (s->screen == SCR_HOME)
        return r < 5u;
    if (s->screen == SCR_NET) {
        u32 cnt = scan_count(s);
        if (r == 0u)
            return 1u;
        if (cnt == 0u)
            return 0u;
        return (net_win_start(cnt, s->sel[SCR_NET]) + (r - 1u)) < cnt;
    }
    if (s->screen == SCR_SAVED) {
        u32 cnt = prof_count(s);
        if (cnt == 0u)
            return 0u;
        return (saved_win_start(cnt, s->sel[SCR_SAVED]) + r) < cnt;
    }
    if (s->screen == SCR_SERVICE)
        return r < 4u;
    if (s->screen == SCR_SETTINGS)
        return r < 5u;
    return 0;
}

static int touch_set_row(WifiState *s, u32 r)
{
    if (s->screen == SCR_HOME) {
        if (r >= 5u)
            return 0;
        s->sel[SCR_HOME] = r;
        return 1;
    }
    if (s->screen == SCR_NET) {
        u32 cnt = scan_count(s);
        u32 nsel;
        if (r == 0u) {
            nsel = 0u;
        } else {
            u32 start = net_win_start(cnt, s->sel[SCR_NET]);
            u32 idx = start + (r - 1u);
            if (cnt == 0u || idx >= cnt)
                return 0;
            nsel = idx + 1u;
        }
        if (nsel != s->sel[SCR_NET]) {
            s->sel[SCR_NET] = nsel;
            clear_confirm(s);
        }
        return 1;
    }
    if (s->screen == SCR_SAVED) {
        u32 cnt = prof_count(s);
        u32 start;
        u32 idx;
        if (cnt == 0u)
            return 0;
        start = saved_win_start(cnt, s->sel[SCR_SAVED]);
        idx = start + r;
        if (idx >= cnt)
            return 0;
        s->sel[SCR_SAVED] = idx;
        return 1;
    }
    if (s->screen == SCR_SERVICE) {
        if (r >= 4u)
            return 0;
        s->sel[SCR_SERVICE] = r;
        return 1;
    }
    if (s->screen == SCR_SETTINGS) {
        if (r >= 5u)
            return 0;
        s->sel[SCR_SETTINGS] = r;
        return 1;
    }
    return 0;
}

static int32_t wifi_touch(const ZvcUiTouchEvent *ev, uint32_t arg)
{
    WifiState *s = g_ws;
    (void)arg;
    if (!ev || !s || !g_active || g_built != 1u || !g_touch_ui)
        return 0;

    if (ev->phase == ZVC_UI_TOUCH_CANCEL) {
        g_touch_kind = 0u;
        return 1;
    }

    if (ev->phase == ZVC_UI_TOUCH_DOWN) {
        g_touch_kind = 0u;
        if (s->modal == MODAL_PWD) {
            u32 r, c;
            if (touch_to_pwd_key(s, ev->x, ev->y, &r, &c)) {
                s->pwd_row = r;
                s->pwd_col = c;
                s->pwd_cols[r] = (u8)c;
                g_touch_kind = 1u;
                g_touch_row = r;
                g_touch_col = c;
                wifi_draw(g_touch_ui);
                return 1;
            }
            if (ev->y >= (int16_t)PWD_BOX_Y &&
                ev->y < (int16_t)(PWD_ACT_Y + PWD_ACT_H))
                return 1;
            return 0;
        }
        if (s->modal == MODAL_PORT) {
            u32 r, c;
            if (touch_to_port_key(ev->x, ev->y, &r, &c)) {
                s->port_row = r;
                s->port_col = c;
                g_touch_kind = 1u;
                g_touch_row = r;
                g_touch_col = c;
                wifi_draw(g_touch_ui);
                return 1;
            }
            if (ev->y >= (int16_t)PWD_BOX_Y &&
                ev->y < (int16_t)(PWD_ACT_Y + PWD_ACT_H))
                return 1;
            return 0;
        }
        if (s->screen != SCR_HOME && ev->x >= (int16_t)UI_X &&
            ev->x < (int16_t)BACK_X1 && ev->y >= 0 &&
            ev->y < (int16_t)BACK_Y1) {
            g_touch_kind = 3u;
            g_touch_row = 0u;
            return 1;
        }
        {
            u32 r;
            if (touch_to_row(ev->x, ev->y, &r) && touch_row_valid(s, r) &&
                touch_set_row(s, r)) {
                g_touch_kind = 2u;
                g_touch_row = r;
                wifi_draw(g_touch_ui);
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
            if (s->modal == MODAL_PWD) {
                if (!touch_to_pwd_key(s, ev->x, ev->y, &r, &c))
                    return 1;
                s->pwd_row = r;
                s->pwd_col = c;
                s->pwd_cols[r] = (u8)c;
                if (r != g_touch_row || c != g_touch_col) {
                    wifi_draw(g_touch_ui);
                    return 1;
                }
                (void)wifi_action(g_touch_ui, ZVC_UI_KEY_OK);
                return 1;
            }
            if (s->modal == MODAL_PORT) {
                if (!touch_to_port_key(ev->x, ev->y, &r, &c))
                    return 1;
                s->port_row = r;
                s->port_col = c;
                if (r != g_touch_row || c != g_touch_col) {
                    wifi_draw(g_touch_ui);
                    return 1;
                }
                (void)wifi_action(g_touch_ui, ZVC_UI_KEY_OK);
                return 1;
            }
            return 0;
        }
        if (kind == 2u) {
            if (s->modal != MODAL_NONE)
                return 1;
            (void)wifi_action(g_touch_ui, ZVC_UI_KEY_OK);
            return 1;
        }
        if (kind == 3u) {
            if (s->modal != MODAL_NONE || s->screen == SCR_HOME)
                return 1;
            if (ev->x >= (int16_t)UI_X && ev->x < (int16_t)BACK_X1 &&
                ev->y >= 0 && ev->y < (int16_t)BACK_Y1)
                (void)wifi_action(g_touch_ui, ZVC_UI_KEY_LEFT);
            return 1;
        }
        return 0;
    }
    return 0;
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
    ok &= zvc_ui_label_init_i(&g_ly, w_label(WL_BAR), 32u, BAR_Y + 1u,
                              UI_W - 24u, BAR_H - 2u, ZVC_UI_HA_LEFT, "", 0);
    for (u32 i = 0u; i < WIFI_ROWS; i++) {
        u32 y = ROW_Y + i * ROW_PITCH;
        ok &= zvc_ui_label_init_i(&g_ly, w_label(WL_NAME0 + i), 36u,
                                  y + 4u, 284u, ROW_H - 8u, ZVC_UI_HA_LEFT,
                                  "", 0);
        ok &= zvc_ui_label_init_i(&g_ly, w_label(WL_STAT0 + i), 320u,
                                  y + 4u, 284u, ROW_H - 8u, ZVC_UI_HA_RIGHT,
                                  "", 0);
    }
    for (u32 k = 0u; k < 30u; k++) {
        ok &= zvc_ui_label_init_i(&g_ly, w_label(WL_KEY0 + k), 0u, 0u,
                                  PWD_CELL_W, 42u, ZVC_UI_HA_CENTER, "", 0);
    }
    for (u32 a = 0u; a < 6u; a++) {
        ok &= zvc_ui_label_init_i(&g_ly, w_label(WL_ACT0 + a), 0u, 0u,
                                  PWD_CELL_W, 42u, ZVC_UI_HA_CENTER, "", 0);
    }
    if (!ok) {
        g_built = 2u;
        return 0;
    }
    g_built = 1u;
    return 1;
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
    g_touch_kind = 0u;
    g_touch_row = 0u;
    g_touch_col = 0u;
    st->screen = SCR_HOME;
    st->modal = MODAL_NONE;
    st->confirm_idx = CONFIRM_NONE;
    /* 后台默认不启动：进入页面只同步只读快照，不自动解压/拉起后端；
     * 由后台服务页行 0 OK 显式启动（启动后 60s 未连接后端会自行关闭）。 */
    wifi_pm_guard_ensure();
    wifi_sync(st);
    g_active = 1u;
    zvc_ui_layer_show(g_ly.layer);
    g_touch_ui = ui;
    (void)a7c_ui_hook_add(A7C_HOOK_TOUCH, (void *)wifi_touch, 0u);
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
    if (scan_advance(st)) {
        if (key == ZVC_UI_KEY_UP || key == ZVC_UI_KEY_DOWN ||
            key == ZVC_UI_KEY_OK) {
            /* 扫描完成：焦点自动落到已连接/首个 AP，本次方向/确认键不再触发重扫 */
            clear_notice(st);
            clear_confirm(st);
            wifi_draw(ui);
            return 1;
        }
    }

    switch (key) {
    case ZVC_UI_KEY_LEFT:
    case ZVC_UI_KEY_RIGHT:
    case ZVC_UI_KEY_UP:
    case ZVC_UI_KEY_DOWN:
        clear_notice(st);
        clear_confirm(st);
        if (key == ZVC_UI_KEY_LEFT)
            handle_left(st);
        else if (key == ZVC_UI_KEY_RIGHT)
            handle_right(st);
        else
            handle_ud(st, key == ZVC_UI_KEY_UP);
        wifi_draw(ui);
        return 1;
    case ZVC_UI_KEY_OK:
        clear_notice(st);
        handle_ok(st);
        wifi_sync(st);
        wifi_draw(ui);
        return 1;
    case ZVC_UI_KEY_REFRESH:
    case ZVC_UI_KEY_DIAL:
        handle_refresh(st);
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
    (void)a7c_ui_hook_del(A7C_HOOK_TOUCH, (void *)wifi_touch);
    g_touch_ui = 0;
    g_touch_kind = 0u;
    if (!g_active)
        return (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7;
    if (g_ws)
        wifi_sync(g_ws);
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
