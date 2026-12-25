/* wifi_shell 模块 UI 主机单测（docs/40-UI与菜单/42 §8.8 step 7）。
 *
 * 编译 src/mods/wifi_shell/ui_wifi.c + 本文件的 fake 原语/Host 服务，
 * 序列按键、重复 enter/leave、注入失败，断言资源与退出残留行为。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "../src/ui_core/a7c_ui_mod.h"
#include "../src/mods/wifi_shell/wifi_snap.h"
#include "../src/mods/wifi_shell/wifi_embed.h"
#include "embedded_backend.h"
#include "../src/zvc_lang.h"

extern const A7cUiModule zvc_mod_wifi_shell;

#define LB_TITLE 0
#define LB_META 1
#define LB_BAR 2
#define LB_NAME(i) (3 + (int)(i))
#define LB_STAT(i) (8 + (int)(i))
#define LB_KEY0 13
#define LB_KEY(r, c) (13 + (int)(r) * 10 + (int)(c))
#define LB_KEY4(r, c) (13 + (int)(r) * 4 + (int)(c))
#define LB_ACT(i) (43 + (int)(i))
#define PN_MARK 8
#define PN_THUMB 9
#define PN_BAR 10

#define CHECK(cond) do { \
    if (!(cond)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

/* ---------------- fake 原语/Host ---------------- */
static void *g_pool;
static uint32_t g_pool_bytes;
static int g_pool_alloc_calls;
static int g_fail_pool;
static int g_fail_layer;
static int g_fail_label;
static int g_label_fail_at = -1;
static int g_label_init_calls;
static int g_layer_new_calls;
static int g_layer_show_calls;
static int g_layer_hide_calls;
static char g_labels[64][96];
static int g_panel_rect_calls;
static int g_label_text_calls;
static uint8_t g_layer_shown;
static int g_panel_color_calls;

static ZvcUi *const g_ui = (ZvcUi *)0x1234;

static int label_index(const void *p)
{
    uintptr_t base = (uintptr_t)g_pool +
                     (uintptr_t)zvc_mod_wifi_shell.panel_budget * 0x200u;
    uintptr_t off = (uintptr_t)p - base;
    if (!g_pool || (uintptr_t)p < base)
        return -1;
    return (int)(off / 0x400u);
}

void *zvc_ui_pool(ZvcUi *ui, uint32_t bytes)
{
    (void)ui;
    g_pool_alloc_calls++;
    if (g_fail_pool || !bytes)
        return 0;
    if (!g_pool) {
        g_pool = calloc(1u, bytes);
        g_pool_bytes = bytes;
    }
    return g_pool;
}

int zvc_ui_layer_new(ZvcUiLayer *ly, const char *name, int clear_flag)
{
    (void)name;
    (void)clear_flag;
    g_layer_new_calls++;
    if (g_fail_layer)
        return 0;
    if (ly) {
        ly->id = 1u;
        ly->layer = 2u;
    }
    return 1;
}

void zvc_ui_layer_show(uint32_t layer)
{
    (void)layer;
    g_layer_show_calls++;
    g_layer_shown = 1u;
}

void zvc_ui_layer_hide(uint32_t layer)
{
    (void)layer;
    g_layer_hide_calls++;
    g_layer_shown = 0u;
}

static int16_t g_panel_rect[24][4];
static int16_t g_label_rect[64][4];

static int panel_index(const void *p)
{
    uintptr_t off = (uintptr_t)p - (uintptr_t)g_pool;
    if (!g_pool || (uintptr_t)p < (uintptr_t)g_pool)
        return -1;
    return (int)(off / 0x200u);
}

void zvc_ui_panel_init_i(const ZvcUiLayer *ly, void *p, uint32_t x, uint32_t y,
                         uint32_t w, uint32_t h, ZvcUiColor c)
{
    (void)ly; (void)c;
    int idx = panel_index(p);
    if (idx >= 0 && idx < 24) {
        g_panel_rect[idx][0] = (int16_t)x;
        g_panel_rect[idx][1] = (int16_t)y;
        g_panel_rect[idx][2] = (int16_t)w;
        g_panel_rect[idx][3] = (int16_t)h;
    }
}

void zvc_ui_panel_color(void *p, ZvcUiColor c)
{
    (void)p; (void)c;
    g_panel_color_calls++;
}

void zvc_ui_panel_rect_i(void *p, uint32_t x, uint32_t y, uint32_t w,
                         uint32_t h)
{
    int idx = panel_index(p);
    if (idx >= 0 && idx < 24) {
        g_panel_rect[idx][0] = (int16_t)x;
        g_panel_rect[idx][1] = (int16_t)y;
        g_panel_rect[idx][2] = (int16_t)w;
        g_panel_rect[idx][3] = (int16_t)h;
    }
    g_panel_rect_calls++;
}

static void fake_label_rect_i(void *p, uint32_t x, uint32_t y, uint32_t w,
                              uint32_t h)
{
    int idx = label_index(p);
    if (idx >= 0 && idx < 64) {
        g_label_rect[idx][0] = (int16_t)x;
        g_label_rect[idx][1] = (int16_t)y;
        g_label_rect[idx][2] = (int16_t)w;
        g_label_rect[idx][3] = (int16_t)h;
    }
}

int zvc_ui_label_init_i(const ZvcUiLayer *ly, void *p, uint32_t x, uint32_t y,
                        uint32_t w, uint32_t h, uint32_t ha, const char *text,
                        const uint32_t *attr)
{
    (void)ly; (void)ha; (void)attr;
    int idx = label_index(p);
    if (g_fail_label || (g_label_fail_at >= 0 && g_label_init_calls == g_label_fail_at))
        return 0;
    g_label_init_calls++;
    if (idx >= 0 && idx < 64) {
        snprintf(g_labels[idx], sizeof(g_labels[idx]), "%s", text ? text : "");
        g_label_rect[idx][0] = (int16_t)x;
        g_label_rect[idx][1] = (int16_t)y;
        g_label_rect[idx][2] = (int16_t)w;
        g_label_rect[idx][3] = (int16_t)h;
    }
    return 1;
}

void zvc_ui_label_text(void *p, const char *text)
{
    int idx = label_index(p);
    g_label_text_calls++;
    if (idx >= 0 && idx < 64)
        snprintf(g_labels[idx], sizeof(g_labels[idx]), "%s", text ? text : "");
}

static uint8_t g_arena[16384];
static uint32_t g_arena_used;
static int g_in_enter;
static int g_mem_alloc_calls;
static int g_mem_violations;
static int g_fail_mem;

void *a7c_ui_mem_alloc(uint32_t bytes, uint32_t align)
{
    g_mem_alloc_calls++;
    if (!g_in_enter) {
        g_mem_violations++;
        return 0;
    }
    if (g_fail_mem || !bytes || align == 0)
        return 0;
    uint32_t off = (g_arena_used + align - 1u) & ~(align - 1u);
    if (off + bytes > sizeof(g_arena))
        return 0;
    g_arena_used = off + bytes;
    return g_arena + off;
}

static const char *text_for(uint32_t id)
{
    switch (id) {
    case ZVC_TXT_WIFI: return "WIFI";
    case ZVC_TXT_WIFI_STATUS: return "STATUS";
    case ZVC_TXT_WIFI_SCAN: return "SCAN";
    case ZVC_TXT_WIFI_LINK: return "LINK";
    case ZVC_TXT_WIFI_NET: return "NET";
    case ZVC_TXT_WIFI_IP: return "IP";
    case ZVC_TXT_WIFI_SIGNAL: return "SIG";
    case ZVC_TXT_WIFI_JOB: return "JOB";
    case ZVC_TXT_WIFI_CONNECTED: return "CONNECTED";
    case ZVC_TXT_WIFI_DISCONNECTED: return "DISCONNECTED";
    case ZVC_TXT_WIFI_STOPPED: return "STOPPED";
    case ZVC_TXT_WIFI_NO_IFACE: return "NO_IFACE";
    case ZVC_TXT_WIFI_IDLE: return "IDLE";
    case ZVC_TXT_WIFI_BUSY: return "BUSY";
    case ZVC_TXT_WIFI_SCANNING: return "SCANNING";
    case ZVC_TXT_WIFI_CONNECTING: return "CONNECTING";
    case ZVC_TXT_WIFI_DISCONNECTING: return "DISCONNECTING";
    case ZVC_TXT_WIFI_UP: return "UP";
    case ZVC_TXT_WIFI_DOWN: return "DOWN";
    case ZVC_TXT_WIFI_DISCONNECT: return "DISCONNECT";
    case ZVC_TXT_WIFI_CONNECT: return "CONNECT";
    case ZVC_TXT_WIFI_REFRESH: return "REFRESH";
    case ZVC_TXT_WIFI_SAVED: return "SAVED";
    case ZVC_TXT_WIFI_HIDDEN: return "HIDDEN";
    case ZVC_TXT_WIFI_NO_RESULTS: return "NO_RESULTS";
    case ZVC_TXT_WIFI_HINT_STATUS: return "HINT_STATUS";
    case ZVC_TXT_WIFI_HINT_SCAN: return "HINT_SCAN";
    case ZVC_TXT_WIFI_NEED_PSK: return "NEED_PSK";
    case ZVC_TXT_WIFI_ERR_EXT: return "ERR_EXT";
    case ZVC_TXT_WIFI_ERR_WPA: return "ERR_WPA";
    case ZVC_TXT_WIFI_ERR_DHCP: return "ERR_DHCP";
    case ZVC_TXT_WIFI_ERR_SCAN: return "ERR_SCAN";
    case ZVC_TXT_WIFI_ERR_PSK: return "ERR_PSK";
    case ZVC_TXT_WIFI_ERR_DRV: return "ERR_DRV";
    case ZVC_TXT_WIFI_ERR_LOCK: return "ERR_LOCK";
    case ZVC_TXT_WIFI_ERR_FAIL: return "ERR_FAIL";
    case ZVC_TXT_WIFI_CMD_FAIL: return "CMD_FAIL";
    case ZVC_TXT_CURRENT: return "CURRENT";
    case ZVC_TXT_BACK: return "BACK";
    default: return "?";
    }
}

static void *g_touch_hook;
static uint32_t g_touch_hook_arg;
static int g_touch_add_calls;
static int g_touch_del_calls;
static void *g_pump_hook;
static uint32_t g_pump_hook_arg;
static int g_pump_add_calls;
static int g_pump_del_calls;
static int g_fail_pump_hook;

int32_t a7c_ui_hook_add(uint32_t kind, void *fn, uint32_t arg)
{
    if (!fn)
        return -1;
    if (kind == A7C_HOOK_TOUCH) {
        g_touch_hook = fn;
        g_touch_hook_arg = arg;
        g_touch_add_calls++;
        return 0;
    }
    if (kind == A7C_HOOK_FRAME_PUMP) {
        if (g_fail_pump_hook)
            return -1;
        g_pump_hook = fn;
        g_pump_hook_arg = arg;
        g_pump_add_calls++;
        return 0;
    }
    return -1;
}

int32_t a7c_ui_hook_del(uint32_t kind, void *fn)
{
    if (kind == A7C_HOOK_TOUCH) {
        if (g_touch_hook == fn)
            g_touch_hook = 0;
        g_touch_del_calls++;
        return 0;
    }
    if (kind == A7C_HOOK_FRAME_PUMP) {
        if (g_pump_hook != fn)
            return -1;
        g_pump_hook = 0;
        g_pump_del_calls++;
        return 0;
    }
    return -1;
}

/* 模拟核心帧泵分发 FRAME_PUMP 钩子（每 tick 一次 UI 帧）。 */
static void pump_fire(uint32_t ticks)
{
    for (uint32_t i = 0u; i < ticks; i++) {
        void *fn = g_pump_hook;
        if (!fn)
            return;
        ((void (*)(void))fn)();
    }
}

static int32_t touch_fire(uint32_t phase, int16_t x, int16_t y,
                          int16_t sx, int16_t sy, uint32_t flags)
{
    A7cUiTouchFn fn = (A7cUiTouchFn)g_touch_hook;
    ZvcUiTouchEvent ev;
    if (!fn)
        return 0;
    ev.phase = phase;
    ev.x = x;
    ev.y = y;
    ev.sx = sx;
    ev.sy = sy;
    ev.flags = flags;
    return fn(&ev, g_touch_hook_arg);
}

static void touch_tap(int16_t x, int16_t y)
{
    (void)touch_fire(ZVC_UI_TOUCH_DOWN, x, y, x, y, 0u);
    (void)touch_fire(ZVC_UI_TOUCH_UP, x, y, x, y, 0u);
}

static char g_dyn[64][96];
static uint32_t g_dyn_n;

uint32_t a7c_ui_title_register(const char *txt)
{
    for (uint32_t i = 0u; i < g_dyn_n; i++) {
        if (strcmp(g_dyn[i], txt ? txt : "") == 0)
            return 1000u + i;
    }
    if (g_dyn_n >= 64u)
        return A7C_UI_TITLE_FAIL;
    snprintf(g_dyn[g_dyn_n], sizeof(g_dyn[g_dyn_n]), "%s", txt ? txt : "");
    return 1000u + g_dyn_n++;
}

const char *a7c_ui_text(uint32_t id)
{
    if (id >= 1000u && id < 1000u + 64u)
        return g_dyn[id - 1000u];
    return text_for(id);
}

static A7cWifiSnap f_snap;
static A7cWifiScan f_scan;
static A7cWifiProfiles f_prof;
static int f_cmd_calls;
static char f_last_cmd[128];
static int f_cmd_ret;
static char f_conf_port[8];
static char f_conf_bind[20];
static int f_wifi_mgmt;
static int f_shell;
static int f_save_psk;
static int f_auto_reconnect;
static int f_allow_sleep;
static int f_autostart;
static int f_daemon_disabled;
static int f_daemon_off_writes;
static int f_daemon_off_removes;
static char f_active_port[8];
static char f_active_bind[20];
static int f_active_files;
static char f_conf_extra[128];
static char f_conf_written[1024];
static int f_legacy_no_jseq;
static int f_stat_cache_mode;
static uint32_t f_stat_mtime;
static int f_read_calls;
static int f_read_status;
static int f_read_job;
static int f_read_scan;
static int f_read_prof;
static int f_read_conf;
static int f_read_port;
static int f_read_bind;

/* --- fake 通用服务（FS/IPC）：把 f_* 夹具序列化成 daemon 文本快照 --- */
static char f_gen[8192];

static void f_hex_append(char *dst, size_t cap, const char *s)
{
    static const char hx[] = "0123456789abcdef";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (o + 2u >= cap)
            break;
        dst[o++] = hx[*p >> 4];
        dst[o++] = hx[*p & 15u];
    }
    dst[o] = 0;
}

static int f_build_status(char *b, size_t cap)
{
    const A7cWifiSnap *s = &f_snap;
    if (f_legacy_no_jseq) {
        return snprintf(
            b, cap,
            "{\"schema\":%u,\"seq\":%u,"
            "\"daemon\":{\"running\":%s,\"pid\":1234,\"port\":7778},"
            "\"wifi\":{\"present\":%s,\"connected\":%s,\"stale_ip\":%s,"
            "\"freq\":%d,\"signal\":%d,\"prefix\":%d,"
            "\"ssid\":\"%s\",\"bssid\":\"%s\",\"ip\":\"%s\",\"gw\":\"%s\","
            "\"wpa_state\":\"%s\",\"operstate\":\"%s\"},"
            "\"job\":{\"name\":\"%s\",\"state\":\"%s\",\"error\":\"%s\","
            "\"seq\":%u}}",
            s->schema, s->seq,
            (s->flags & A7C_WIFI_FLAG_ONLINE) ? "true" : "false",
            (s->flags & A7C_WIFI_FLAG_PRESENT) ? "true" : "false",
            (s->flags & A7C_WIFI_FLAG_CONNECTED) ? "true" : "false",
            (s->flags & A7C_WIFI_FLAG_STALE_IP) ? "true" : "false",
            s->freq, s->signal, s->prefix, s->ssid, s->bssid, s->ip, s->gw,
            s->wpa_state, s->operstate, s->job_name, s->job_state,
            s->job_error, s->job_seq);
    }
    return snprintf(
        b, cap,
        "{\"schema\":%u,\"seq\":%u,"
        "\"daemon\":{\"running\":%s,\"pid\":1234,\"port\":7778},"
        "\"wifi\":{\"present\":%s,\"connected\":%s,\"stale_ip\":%s,"
        "\"freq\":%d,\"signal\":%d,\"prefix\":%d,"
        "\"ssid\":\"%s\",\"bssid\":\"%s\",\"ip\":\"%s\",\"gw\":\"%s\","
        "\"wpa_state\":\"%s\",\"operstate\":\"%s\"},"
        "\"job\":{\"name\":\"%s\",\"state\":\"%s\",\"error\":\"%s\","
        "\"jseq\":%u,\"seq\":%u}}",
        s->schema, s->seq,
        (s->flags & A7C_WIFI_FLAG_ONLINE) ? "true" : "false",
        (s->flags & A7C_WIFI_FLAG_PRESENT) ? "true" : "false",
        (s->flags & A7C_WIFI_FLAG_CONNECTED) ? "true" : "false",
        (s->flags & A7C_WIFI_FLAG_STALE_IP) ? "true" : "false",
        s->freq, s->signal, s->prefix, s->ssid, s->bssid, s->ip, s->gw,
        s->wpa_state, s->operstate, s->job_name, s->job_state, s->job_error,
        s->job_seq, s->job_seq);
}

static int f_build_job(char *b, size_t cap)
{
    const A7cWifiSnap *s = &f_snap;
    return snprintf(b, cap,
                    "{\"seq\":%u,\"name\":\"%s\",\"state\":\"%s\","
                    "\"error\":\"%s\"}",
                    s->job_seq, s->job_name, s->job_state, s->job_error);
}

static int f_build_scan(char *b, size_t cap)
{
    int o = snprintf(b, cap,
                     "{\"schema\":%u,\"seq\":%u,\"state\":\"%s\","
                     "\"results\":[",
                     f_scan.schema, f_scan.seq,
                     f_scan.state ? "done" : "scanning");
    if (o < 0 || (size_t)o >= cap)
        return 0;
    for (uint32_t i = 0u; i < f_scan.count && i < A7C_WIFI_MAX_SCAN; i++) {
        const A7cWifiScanEnt *e = &f_scan.items[i];
        int m = snprintf(
            b + o, cap - (size_t)o,
            "%s{\"ssid\":\"%s\",\"bssid\":\"%s\",\"freq\":%d,"
            "\"signal\":%d,\"flags\":\"%s\"}",
            i ? "," : "", e->ssid, e->bssid, e->freq, e->signal,
            (e->flags & A7C_WIFI_SCAN_SECURED)
                ? "[WPA2-PSK-CCMP][ESS]"
                : "[ESS]");
        if (m < 0 || (size_t)(o + m) >= cap)
            break;
        o += m;
    }
    {
        int m = snprintf(b + o, cap - (size_t)o, "]}");
        if (m > 0 && (size_t)(o + m) < cap)
            o += m;
    }
    return o;
}

static int f_build_profiles(char *b, size_t cap)
{
    int o = 0;
    for (uint32_t i = 0u; i < f_prof.count && i < A7C_WIFI_MAX_PROFILES; i++) {
        const A7cWifiProfile *p = &f_prof.items[i];
        char hex[A7C_WIFI_SSID_MAX * 2u];
        f_hex_append(hex, sizeof hex, p->ssid);
        int m = snprintf(b + o, cap - (size_t)o,
                         "ssid_hex=%s psk_hex=%s key_mgmt=%s\n",
                         hex, p->has_psk ? "00" : "", p->key_mgmt);
        if (m < 0 || (size_t)(o + m) >= cap)
            break;
        o += m;
    }
    return o;
}

static int f_build_conf(char *b, size_t cap)
{
    return snprintf(b, cap,
                    "port=%s\nbind=%s\nwifi_mgmt=%d\nshell=%d\nsave_psk=%d\n"
                    "auto_reconnect=%d\nallow_sleep=%d\nautostart=%d\n%s",
                    f_conf_port, f_conf_bind, f_wifi_mgmt, f_shell,
                    f_save_psk, f_auto_reconnect, f_allow_sleep, f_autostart,
                    f_conf_extra);
}

static int f_build_file(const char *path, char *b, size_t cap)
{
    if (strcmp(path, "/tmp/wifi_shell/state/status") == 0)
        return f_build_status(b, cap);
    if (strcmp(path, "/tmp/wifi_shell/state/job") == 0)
        return f_build_job(b, cap);
    if (strcmp(path, "/tmp/wifi_shell/state/scan") == 0)
        return f_build_scan(b, cap);
    if (strcmp(path, "/tmp/wifi_shell/profiles.conf") == 0)
        return f_build_profiles(b, cap);
    if (strcmp(path, "/tmp/wifi_shell/wifi_shell.conf") == 0)
        return f_build_conf(b, cap);
    if (f_active_files &&
        strcmp(path, "/tmp/wifi_shell/wifi_shell.port") == 0)
        return snprintf(b, cap, "%s\n", f_active_port);
    if (f_active_files &&
        strcmp(path, "/tmp/wifi_shell/wifi_shell.bind") == 0)
        return snprintf(b, cap, "%s\n", f_active_bind);
    return -1;
}

/* 内嵌落盘/启动 fake 状态（embed 用例专用；默认无 v2/MEM/PROC 服务） */
static uint8_t f_deploy_bin[100000];
static uint32_t f_deploy_size;
static char f_marker[96];
static char f_pidfile[24];
static int f_mkdir_calls, f_replace_calls, f_spawn_calls, f_alive_calls;
static int f_chmod_calls;
static uint32_t f_chmod_mode;
static char f_spawn_path[128];
static char f_chmod_path[128];
static char f_spawn_argv0[32];
static char f_spawn_argv1[32];
static int32_t f_alive_pid;
static uint8_t f_ws_buf[100000];
static int f_ws_active;

static int32_t fake_fs_stat(const char *path, A7cUiFsStat *out)
{
    if (!path || !out)
        return A7C_UI_FS_ERR_ARG;
    memset(out, 0, sizeof(*out));
    if (strcmp(path, "/tmp/wifi_shell/wifi_shell") == 0 && f_deploy_size) {
        out->size = f_deploy_size;
        return A7C_UI_FS_OK;
    }
    if (strcmp(path, "/tmp/wifi_shell/.backend_ver") == 0 && f_marker[0]) {
        out->size = (uint32_t)strlen(f_marker);
        return A7C_UI_FS_OK;
    }
    if (strcmp(path, "/tmp/wifi_shell/state/daemon_off") == 0 &&
        f_daemon_disabled) {
        out->size = 1u;
        return A7C_UI_FS_OK;
    }
    if (f_stat_cache_mode &&
        (strcmp(path, "/tmp/wifi_shell/state/status") == 0 ||
         strcmp(path, "/tmp/wifi_shell/state/scan") == 0 ||
         strcmp(path, "/tmp/wifi_shell/profiles.conf") == 0 ||
         strcmp(path, "/tmp/wifi_shell/wifi_shell.conf") == 0 ||
         strcmp(path, "/tmp/wifi_shell/wifi_shell.port") == 0 ||
         strcmp(path, "/tmp/wifi_shell/wifi_shell.bind") == 0)) {
        char tmp[8192];
        int n = f_build_file(path, tmp, sizeof tmp);
        if (n < 0)
            return A7C_UI_FS_ERR_NOTFOUND;
        out->size = (uint32_t)n;
        out->mtime = f_stat_mtime;
        out->is_dir = 0u;
        return A7C_UI_FS_OK;
    }
    return A7C_UI_FS_ERR_NOTFOUND;
}

static int32_t fake_fs_list(const char *path, A7cUiFsEnt *out, uint32_t cap,
                            uint32_t *count)
{
    (void)path; (void)out; (void)cap;
    if (count)
        *count = 0u;
    return A7C_UI_FS_OK;
}

static int32_t fake_fs_read(const char *path, uint32_t off, void *buf,
                            uint32_t cap, uint32_t *out_len)
{
    if (!buf || !out_len || cap == 0u)
        return A7C_UI_FS_ERR_ARG;
    if (off == 0u && path) {
        f_read_calls++;
        if (strcmp(path, "/tmp/wifi_shell/state/status") == 0)
            f_read_status++;
        else if (strcmp(path, "/tmp/wifi_shell/state/job") == 0)
            f_read_job++;
        else if (strcmp(path, "/tmp/wifi_shell/state/scan") == 0)
            f_read_scan++;
        else if (strcmp(path, "/tmp/wifi_shell/profiles.conf") == 0)
            f_read_prof++;
        else if (strcmp(path, "/tmp/wifi_shell/wifi_shell.conf") == 0)
            f_read_conf++;
        else if (strcmp(path, "/tmp/wifi_shell/wifi_shell.port") == 0)
            f_read_port++;
        else if (strcmp(path, "/tmp/wifi_shell/wifi_shell.bind") == 0)
            f_read_bind++;
    }
    if (strcmp(path, "/tmp/wifi_shell/.backend_ver") == 0) {
        if (!f_marker[0])
            return A7C_UI_FS_ERR_NOTFOUND;
        int n = (int)strlen(f_marker);
        if (off >= (uint32_t)n) {
            *out_len = 0u;
            return A7C_UI_FS_OK;
        }
        uint32_t take = (uint32_t)n - off < cap ? (uint32_t)n - off : cap;
        memcpy(buf, f_marker + off, take);
        *out_len = take;
        return A7C_UI_FS_OK;
    }
    if (strcmp(path, "/tmp/wifi_shell/wifi_shell.pid") == 0) {
        if (!f_pidfile[0])
            return A7C_UI_FS_ERR_NOTFOUND;
        int n = (int)strlen(f_pidfile);
        if (off >= (uint32_t)n) {
            *out_len = 0u;
            return A7C_UI_FS_OK;
        }
        uint32_t take = (uint32_t)n - off < cap ? (uint32_t)n - off : cap;
        memcpy(buf, f_pidfile + off, take);
        *out_len = take;
        return A7C_UI_FS_OK;
    }
    int n = f_build_file(path, f_gen, sizeof f_gen);
    if (n < 0)
        return A7C_UI_FS_ERR_NOTFOUND;
    if ((size_t)n >= sizeof f_gen)
        n = (int)(sizeof f_gen - 1u);
    if (off >= (uint32_t)n) {
        *out_len = 0u;
        return A7C_UI_FS_OK;
    }
    uint32_t avail = (uint32_t)n - off;
    uint32_t take = cap < avail ? cap : avail;
    memcpy(buf, f_gen + off, take);
    *out_len = take;
    return A7C_UI_FS_OK;
}

static int32_t fake_fs2_write(const char *path, const void *buf, uint32_t len)
{
    if (!path || (!buf && len))
        return A7C_UI_FS_ERR_ARG;
    if (strcmp(path, "/tmp/wifi_shell/wifi_shell") == 0) {
        if (len > (uint32_t)sizeof(f_deploy_bin))
            return A7C_UI_FS_ERR_FULL;
        memcpy(f_deploy_bin, buf, len);
        f_deploy_size = len;
        return A7C_UI_FS_OK;
    }
    if (strcmp(path, "/tmp/wifi_shell/.backend_ver") == 0) {
        uint32_t n = len < (uint32_t)sizeof(f_marker) - 1u
                         ? len : (uint32_t)sizeof(f_marker) - 1u;
        memcpy(f_marker, buf, n);
        f_marker[n] = 0;
        return A7C_UI_FS_OK;
    }
    if (strcmp(path, "/tmp/wifi_shell/state/daemon_off") == 0) {
        f_daemon_disabled = 1;
        f_daemon_off_writes++;
        return A7C_UI_FS_OK;
    }
    if (strcmp(path, "/tmp/wifi_shell/wifi_shell.conf") == 0) {
        /* 离线切换 autostart：抓取写入文本并回填夹具 */
        char t[1024];
        uint32_t n = len < sizeof t - 1u ? len : (uint32_t)sizeof t - 1u;
        memcpy(t, buf, n);
        t[n] = 0;
        snprintf(f_conf_written, sizeof(f_conf_written), "%s", t);
        {
            const char *q = strstr(t, "autostart=");
            if (q)
                f_autostart = (q[10] == '1') ? 1 : 0;
        }
        return A7C_UI_FS_OK;
    }
    return A7C_UI_FS_OK;
}

static int32_t fake_fs2_remove(const char *path)
{
    if (path && strcmp(path, "/tmp/wifi_shell/state/daemon_off") == 0) {
        f_daemon_disabled = 0;
        f_daemon_off_removes++;
    }
    return A7C_UI_FS_OK;
}

static int32_t fake_fs2_replace(const char *path, const char *tmp,
                                const void *buf, uint32_t len)
{
    (void)tmp;
    f_replace_calls++;
    return fake_fs2_write(path, buf, len);
}

static int32_t fake_fs2_mkdir(const char *path)
{
    (void)path;
    f_mkdir_calls++;
    return A7C_UI_FS_OK;
}

static int32_t fake_fs2_sync(const char *path)
{
    (void)path;
    return A7C_UI_FS_OK;
}

static void *fake_mem_alloc(uint32_t bytes)
{
    if (f_ws_active || bytes > (uint32_t)sizeof(f_ws_buf))
        return 0;
    f_ws_active = 1;
    return f_ws_buf;
}

static void fake_mem_free(void *p, uint32_t bytes)
{
    (void)bytes;
    if (p == f_ws_buf)
        f_ws_active = 0;
}

static int32_t fake_mem_read(uint32_t va, void *buf, uint32_t len)
{
    (void)va; (void)buf; (void)len;
    return -1;
}

static int32_t fake_mem_write(uint32_t va, const void *buf, uint32_t len)
{
    (void)va; (void)buf; (void)len;
    return -1;
}

static int32_t fake_mem_protect(uint32_t va, uint32_t len, uint32_t prot)
{
    (void)va; (void)len; (void)prot;
    return -1;
}

static int32_t fake_proc_spawn(const char *path, const char *const *argv,
                               const char *const *envp, int32_t *out_pid)
{
    (void)envp;
    if (!path || !argv || !out_pid)
        return A7C_UI_PROC_ERR_ARG;
    f_spawn_calls++;
    snprintf(f_spawn_path, sizeof(f_spawn_path), "%s", path);
    snprintf(f_spawn_argv0, sizeof(f_spawn_argv0), "%s", argv[0] ? argv[0] : "");
    snprintf(f_spawn_argv1, sizeof(f_spawn_argv1), "%s",
             argv[1] ? argv[1] : "");
    *out_pid = 4242;
    snprintf(f_pidfile, sizeof(f_pidfile), "4242\n");
    f_alive_pid = 4242;
    return A7C_UI_PROC_OK;
}

static int32_t fake_proc_alive(int32_t pid)
{
    f_alive_calls++;
    return pid > 0 && pid == f_alive_pid ? 1 : 0;
}

static int32_t fake_proc_kill(int32_t pid, int32_t sig)
{
    (void)pid; (void)sig;
    return A7C_UI_PROC_OK;
}

static int32_t fake_proc_chmod(const char *path, uint32_t mode)
{
    if (!path)
        return A7C_UI_PROC_ERR_ARG;
    f_chmod_calls++;
    f_chmod_mode = mode;
    snprintf(f_chmod_path, sizeof(f_chmod_path), "%s", path);
    return A7C_UI_PROC_OK;
}

static int32_t fake_ipc_send(uint32_t chan, const void *req, uint32_t len)
{
    if (chan != A7C_UI_IPC_CH_WIFI)
        return A7C_UI_IPC_ERR_ARG;
    f_cmd_calls++;
    size_t n = len < sizeof(f_last_cmd) - 1u ? len : sizeof(f_last_cmd) - 1u;
    memcpy(f_last_cmd, req, n);
    f_last_cmd[n] = 0;
    return f_cmd_ret;
}

static int32_t fake_ipc_poll(uint32_t chan, void *reply, uint32_t cap,
                             uint32_t *out_len)
{
    (void)chan; (void)reply; (void)cap;
    if (out_len)
        *out_len = 0u;
    return 0;
}

static int32_t fake_ipc_status(uint32_t chan, uint32_t *flags, uint32_t *seq)
{
    (void)chan;
    if (flags)
        *flags = (f_snap.flags & A7C_WIFI_FLAG_ONLINE) ? 1u : 0u;
    if (seq)
        *seq = 0u;
    return A7C_UI_IPC_OK;
}

static const A7cUiFsVt f_fs_vt = {
    .stat = fake_fs_stat,
    .list = fake_fs_list,
    .read = fake_fs_read,
};
static const A7cUiFsV2Vt f_fs2_vt = {
    .stat = fake_fs_stat,
    .list = fake_fs_list,
    .read = fake_fs_read,
    .write = fake_fs2_write,
    .remove = fake_fs2_remove,
    .replace = fake_fs2_replace,
    .mkdir = fake_fs2_mkdir,
    .sync_dir = fake_fs2_sync,
};
static const A7cUiIpcVt f_ipc_vt = {
    .send = fake_ipc_send,
    .poll = fake_ipc_poll,
    .status = fake_ipc_status,
};
static const A7cUiMemVt f_mem_vt = {
    .workspace_alloc = fake_mem_alloc,
    .workspace_free = fake_mem_free,
    .read = fake_mem_read,
    .write = fake_mem_write,
    .protect = fake_mem_protect,
};
static const A7cUiProcVt f_proc_vt = {
    .spawn = fake_proc_spawn,
    .alive = fake_proc_alive,
    .kill = fake_proc_kill,
    .chmod = fake_proc_chmod,
};
static const A7cUiService f_svc_fs = {
    A7C_UI_SVC_FS, 1u, (uint32_t)sizeof(A7cUiService), 0u, &f_fs_vt,
};
static const A7cUiService f_svc_fs2 = {
    A7C_UI_SVC_FS, 2u, (uint32_t)sizeof(A7cUiService), 0u, &f_fs2_vt,
};
static const A7cUiService f_svc_ipc = {
    A7C_UI_SVC_IPC, 1u, (uint32_t)sizeof(A7cUiService), 0u, &f_ipc_vt,
};
static const A7cUiService f_svc_mem = {
    A7C_UI_SVC_MEM, 1u, (uint32_t)sizeof(A7cUiService), 0u, &f_mem_vt,
};
static const A7cUiService f_svc_proc = {
    A7C_UI_SVC_PROC, 1u, (uint32_t)sizeof(A7cUiService), 0u, &f_proc_vt,
};
static const A7cUiWidgetVt f_widget_vt = {
    .label_rect_i = fake_label_rect_i,
};
static const A7cUiService f_svc_widget = {
    A7C_UI_SVC_WIDGET, 1u, (uint32_t)sizeof(A7cUiService), 0u, &f_widget_vt,
};
static int f_pm_install_calls;
static int f_pm_inhibit_calls;
static int f_pm_release_calls;
static int32_t fake_pm_install(void)
{
    f_pm_install_calls++;
    return A7C_UI_PM_OK;
}
static int32_t fake_pm_inhibit(void)
{
    f_pm_inhibit_calls++;
    return A7C_UI_PM_OK;
}
static int32_t fake_pm_release(void)
{
    f_pm_release_calls++;
    return A7C_UI_PM_OK;
}
static const A7cUiPmVt f_pm_vt = {
    .suspend_guard_install = fake_pm_install,
    .auto_poweroff_inhibit = fake_pm_inhibit,
    .auto_poweroff_release = fake_pm_release,
};
static const A7cUiService f_svc_pm = {
    A7C_UI_SVC_PM, 1u, (uint32_t)sizeof(A7cUiService), 0u, &f_pm_vt,
};
/* reserved 非 0 / size 过小 / vt=NULL 的损坏服务描述（降级用例）。 */
static const A7cUiService f_svc_fs_bad = {
    A7C_UI_SVC_FS, 1u, (uint32_t)sizeof(A7cUiService), 1u, &f_fs_vt,
};
static const A7cUiService f_svc_fs_small = {
    A7C_UI_SVC_FS, 1u, 4u, 0u, &f_fs_vt,
};
static const A7cUiService f_svc_fs_novt = {
    A7C_UI_SVC_FS, 1u, (uint32_t)sizeof(A7cUiService), 0u, 0,
};

/* 服务注入状态：mask bit0=FS bit1=IPC bit2=MEM bit3=PROC bit4=PM；
 * corrupt: 0 正常 1 reserved 2 size 3 vt。version<2 时 FS 仅提供 v1 视图。 */
static uint32_t f_svc_mask = 3u;
static uint32_t f_svc_version = 1u;
static int f_svc_corrupt;

const A7cUiService *a7c_ui_service_get(uint32_t id, uint32_t min_version)
{
    if (id == A7C_UI_SVC_FS && (f_svc_mask & 1u) &&
        min_version <= f_svc_version) {
        if (f_svc_corrupt == 1)
            return &f_svc_fs_bad;
        if (f_svc_corrupt == 2)
            return &f_svc_fs_small;
        if (f_svc_corrupt == 3)
            return &f_svc_fs_novt;
        if (f_svc_version >= 2u)
            return &f_svc_fs2;
        return &f_svc_fs;
    }
    if (id == A7C_UI_SVC_IPC && (f_svc_mask & 2u) &&
        min_version <= f_svc_version)
        return &f_svc_ipc;
    if (id == A7C_UI_SVC_MEM && (f_svc_mask & 4u) && min_version <= 1u)
        return &f_svc_mem;
    if (id == A7C_UI_SVC_PROC && (f_svc_mask & 8u) && min_version <= 1u)
        return &f_svc_proc;
    if (id == A7C_UI_SVC_WIDGET && min_version <= 1u)
        return &f_svc_widget;
    if (id == A7C_UI_SVC_PM && (f_svc_mask & 16u) && min_version <= 1u)
        return &f_svc_pm;
    return 0;
}

static void fixture_common(void)
{
    memset(&f_snap, 0, sizeof(f_snap));
    memset(&f_scan, 0, sizeof(f_scan));
    memset(&f_prof, 0, sizeof(f_prof));
    f_snap.schema = 1u;
    f_snap.seq = 42u;
    f_snap.flags = A7C_WIFI_FLAG_ONLINE | A7C_WIFI_FLAG_PRESENT |
                   A7C_WIFI_FLAG_CONNECTED;
    f_snap.freq = 5745;
    f_snap.signal = -47;
    f_snap.prefix = 24;
    snprintf(f_snap.ssid, sizeof(f_snap.ssid), "catkin");
    snprintf(f_snap.ip, sizeof(f_snap.ip), "192.168.23.209");
    snprintf(f_snap.wpa_state, sizeof(f_snap.wpa_state), "COMPLETED");
    snprintf(f_snap.job_state, sizeof(f_snap.job_state), "idle");

    f_scan.schema = 1u;
    f_scan.seq = 17u;
    f_scan.state = 1u;
    f_scan.count = 2u;
    snprintf(f_scan.items[0].ssid, sizeof(f_scan.items[0].ssid), "catkin");
    f_scan.items[0].freq = 5745;
    f_scan.items[0].signal = -47;
    f_scan.items[0].flags = A7C_WIFI_SCAN_SECURED;
    snprintf(f_scan.items[1].ssid, sizeof(f_scan.items[1].ssid), "open");
    f_scan.items[1].freq = 2412;
    f_scan.items[1].signal = -71;
    f_scan.items[1].flags = 0u;

    f_prof.count = 1u;
    snprintf(f_prof.items[0].ssid, sizeof(f_prof.items[0].ssid), "catkin");
    snprintf(f_prof.items[0].key_mgmt, sizeof(f_prof.items[0].key_mgmt),
             "WPA-PSK");
    f_prof.items[0].has_psk = 1u;

    snprintf(f_conf_port, sizeof(f_conf_port), "7778");
    snprintf(f_conf_bind, sizeof(f_conf_bind), "0.0.0.0");
    f_wifi_mgmt = 1;
    f_shell = 1;
    f_save_psk = 1;
    f_auto_reconnect = 0;
    f_allow_sleep = 1;
    f_autostart = 0;
    f_daemon_disabled = 0;
    f_daemon_off_writes = 0;
    f_daemon_off_removes = 0;
    snprintf(f_active_port, sizeof(f_active_port), "7778");
    snprintf(f_active_bind, sizeof(f_active_bind), "0.0.0.0");
    f_active_files = 1;
    f_cmd_calls = 0;
    f_cmd_ret = A7C_WIFI_OK;
    f_last_cmd[0] = 0;
    f_legacy_no_jseq = 0;
    f_conf_extra[0] = 0;
    f_conf_written[0] = 0;
    f_stat_cache_mode = 0;
    f_stat_mtime = 100u;
    f_read_calls = f_read_status = f_read_job = f_read_scan = 0;
    f_read_prof = f_read_conf = f_read_port = f_read_bind = 0;
    g_touch_hook = 0;
    g_touch_hook_arg = 0u;
    g_touch_add_calls = 0;
    g_touch_del_calls = 0;
    g_pump_hook = 0;
    g_pump_hook_arg = 0u;
    g_pump_add_calls = 0;
    g_pump_del_calls = 0;
    g_fail_pump_hook = 0;
    memset(g_panel_rect, 0, sizeof(g_panel_rect));
    memset(g_label_rect, 0, sizeof(g_label_rect));
}

static int32_t mod_enter(void)
{
    g_in_enter = 1;
    g_arena_used = 0;
    int32_t rc = zvc_mod_wifi_shell.enter(g_ui, 0u);
    g_in_enter = 0;
    return rc;
}

static int32_t mod_leave(void)
{
    int32_t rc = zvc_mod_wifi_shell.leave(g_ui);
    g_arena_used = 0;
    return rc;
}

typedef struct {
    uint8_t row;
    uint8_t col;
    uint8_t mem[5];
} PwdNav;

/* 镜像 ui_wifi.c v3 的字母/符号页（满行）导航用于测试脚本跟踪。 */
static void pwd_sync_v(PwdNav *n, int down)
{
    uint8_t nr = down ? (uint8_t)((n->row + 1u) % 4u)
                      : (uint8_t)((n->row + 3u) % 4u);
    n->mem[n->row] = n->col;
    if (nr == 3u) {
        uint8_t c = n->col;
        n->col = (uint8_t)(c <= 2u ? 0u : (c <= 4u ? 1u : (c <= 6u ? 2u : 3u)));
    } else if (n->row == 3u) {
        n->col = (uint8_t)(n->col * 2u + 1u);
    }
    n->row = nr;
    n->mem[nr] = n->col;
}

static void pwd_sync_h(PwdNav *n, int right)
{
    uint8_t lim = n->row == 3u ? 4u : 10u;
    if (right)
        n->col = (uint8_t)((n->col + 1u) % lim);
    else
        n->col = (uint8_t)((n->col + lim - 1u) % lim);
    n->mem[n->row] = n->col;
}

static int pwd_goto(PwdNav *n, uint8_t tr, uint8_t tc)
{
    int guard = 0;
    while (n->row != tr) {
        int down = n->row < tr;
        CHECK(zvc_mod_wifi_shell.action(g_ui,
                                        down ? ZVC_UI_KEY_DOWN
                                             : ZVC_UI_KEY_UP) == 1);
        pwd_sync_v(n, down);
        CHECK(++guard < 16);
    }
    guard = 0;
    {
        uint8_t lim = n->row == 3u ? 4u : 10u;
        CHECK(tc < lim);
        while (n->col != tc) {
            CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
            pwd_sync_h(n, 1);
            CHECK(++guard < 16);
        }
    }
    return 0;
}

static int pwd_press(PwdNav *n, uint8_t tr, uint8_t tc)
{
    CHECK(pwd_goto(n, tr, tc) == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    return 0;
}

static int test_normal(void)
{
    int saved_calls;
    fixture_common();
    g_pool = 0;
    /* --- 进入：首页（概览 + 入口） --- */
    CHECK(mod_enter() == 1);
    CHECK(g_layer_new_calls == 1);
    CHECK(g_pool_alloc_calls == 1);
    CHECK(g_label_init_calls == 49);
    CHECK(g_mem_alloc_calls == 1 && g_mem_violations == 0);
    CHECK(g_layer_shown == 1u);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi Shell") == 0);
    CHECK(strcmp(g_labels[LB_META], "CONNECTED · catkin") == 0);
    CHECK(strcmp(g_labels[LB_NAME(0)], "当前网络") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "CONNECTED · -47 dBm") == 0);
    CHECK(strcmp(g_labels[LB_NAME(1)], "IP") == 0);
    CHECK(strcmp(g_labels[LB_STAT(1)], "192.168.23.209/24") == 0);
    CHECK(strcmp(g_labels[LB_NAME(2)], "已保存网络") == 0);
    CHECK(strcmp(g_labels[LB_STAT(2)], "1 项") == 0);
    CHECK(strcmp(g_labels[LB_NAME(3)], "后台服务") == 0);
    CHECK(strcmp(g_labels[LB_STAT(3)], "运行中 · 7778") == 0);
    CHECK(strcmp(g_labels[LB_NAME(4)], "设置") == 0);
    CHECK(strcmp(g_labels[LB_STAT(4)], "5 项") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "上下选择　OK进入　MENU退出") == 0);
    CHECK(strcmp(g_labels[LB_KEY0], "") == 0);
    /* 行几何与首页选中标（行 0） */
    CHECK(g_panel_rect[3][0] == 20 && g_panel_rect[3][1] == 80 &&
          g_panel_rect[3][2] == 600 && g_panel_rect[3][3] == 56);
    CHECK(g_panel_rect[PN_MARK][0] == 20 && g_panel_rect[PN_MARK][1] == 80 &&
          g_panel_rect[PN_MARK][2] == 4 && g_panel_rect[PN_MARK][3] == 56);
    CHECK(g_label_rect[LB_NAME(0)][0] == 36 &&
          g_label_rect[LB_NAME(0)][1] == 84 &&
          g_label_rect[LB_NAME(0)][2] == 284);
    CHECK(f_cmd_calls == 0);

    /* 首页行 1（IP）OK 只刷新，不发命令 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 0);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi Shell") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_UP) == 1);

    /* 行 0 OK 进入网络页：预选已连接 AP catkin（sel=1） */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< NET") == 0);
    CHECK(strcmp(g_labels[LB_META], "CONNECTED · catkin") == 0);
    CHECK(strcmp(g_labels[LB_NAME(0)], "SCAN") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "2 个结果") == 0);
    CHECK(strcmp(g_labels[LB_NAME(1)], "catkin") == 0);
    CHECK(strcmp(g_labels[LB_STAT(1)], "-47 dBm · CONNECTED") == 0);
    CHECK(strcmp(g_labels[LB_NAME(2)], "open") == 0);
    CHECK(strcmp(g_labels[LB_STAT(2)], "-71 dBm · 开放") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "上下选择　OK连接/断开　左返回") == 0);
    CHECK(g_panel_rect[PN_MARK][1] == 146); /* 行 1：80 + 66 */
    CHECK(f_cmd_calls == 0);

    /* 已连接 AP：第一次 OK 进入二次确认，不立即断开 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 0);
    CHECK(strcmp(g_labels[LB_BAR], "再按 OK 断开　catkin") == 0);
    /* 移动取消确认 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(strcmp(g_labels[LB_BAR], "上下选择　OK连接/断开　左返回") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_UP) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_BAR], "再按 OK 断开　catkin") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 1 && strcmp(f_last_cmd, "disconnect") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "上下选择　OK连接/断开　左返回") == 0);

    /* 模拟断开后：已保存加密 AP 直接 connect（复用已存密码） */
    f_snap.flags = A7C_WIFI_FLAG_ONLINE | A7C_WIFI_FLAG_PRESENT;
    f_snap.ssid[0] = 0;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[LB_STAT(1)], "-47 dBm · SAVED") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 2 && strcmp(f_last_cmd, "connect catkin") == 0);

    /* 扫描行 OK -> scan；开放 AP 直接连接 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_UP) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 3 && strcmp(f_last_cmd, "scan") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 4 && strcmp(f_last_cmd, "connect open") == 0);

    /* 加密未保存：进入密码键盘（v3） */
    f_scan.items[1].flags = A7C_WIFI_SCAN_SECURED;
    saved_calls = f_cmd_calls;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi 密码") == 0);
    CHECK(strcmp(g_labels[LB_META], "abc · 0/64") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "方向键移动　OK 输入　MENU 退出") == 0);
    CHECK(strcmp(g_labels[LB_NAME(0)], "输入 8-64 位密码") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "→ open") == 0);
    CHECK(strcmp(g_labels[LB_KEY(0, 0)], "q") == 0);
    CHECK(strcmp(g_labels[LB_KEY(0, 4)], "t") == 0);
    CHECK(strcmp(g_labels[LB_KEY(0, 9)], "p") == 0);
    CHECK(strcmp(g_labels[LB_KEY(1, 0)], "a") == 0);
    CHECK(strcmp(g_labels[LB_KEY(1, 8)], "l") == 0);
    CHECK(g_labels[LB_KEY(1, 9)][0] == 0);
    CHECK(strcmp(g_labels[LB_KEY(2, 0)], "z") == 0);
    CHECK(strcmp(g_labels[LB_KEY(2, 9)], "/") == 0);
    CHECK(strcmp(g_labels[LB_ACT(0)], "BACK") == 0);
    CHECK(strcmp(g_labels[LB_ACT(1)], "Aa") == 0);
    CHECK(strcmp(g_labels[LB_ACT(2)], "123") == 0);
    CHECK(strcmp(g_labels[LB_ACT(3)], "空格") == 0);
    CHECK(strcmp(g_labels[LB_ACT(4)], "删除") == 0);
    CHECK(strcmp(g_labels[LB_ACT(5)], "CONNECT") == 0);
    CHECK(g_labels[LB_STAT(2)][0] == 0 && g_labels[LB_STAT(3)][0] == 0);
    /* 模态几何 */
    CHECK(g_panel_rect[3][0] == 20 && g_panel_rect[3][1] == 64 &&
          g_panel_rect[3][2] == 600 && g_panel_rect[3][3] == 50);
    CHECK(g_panel_rect[4][1] == 122 && g_panel_rect[4][3] == 72 &&
          g_panel_rect[5][1] == 202 && g_panel_rect[6][1] == 282 &&
          g_panel_rect[7][1] == 362 && g_panel_rect[7][3] == 72);
    CHECK(g_panel_rect[PN_BAR][1] == 446 && g_panel_rect[PN_BAR][3] == 34);
    CHECK(g_label_rect[LB_BAR][1] == 447);
    CHECK(g_label_rect[LB_NAME(0)][0] == 34 &&
          g_label_rect[LB_NAME(0)][1] == 68 &&
          g_label_rect[LB_NAME(0)][2] == 340 &&
          g_label_rect[LB_NAME(0)][3] == 42);
    CHECK(g_label_rect[LB_STAT(0)][0] == 378 &&
          g_label_rect[LB_STAT(0)][2] == 228);
    CHECK(g_label_rect[LB_KEY(0, 0)][0] == 20 &&
          g_label_rect[LB_KEY(0, 0)][1] == 137 &&
          g_label_rect[LB_KEY(0, 0)][2] == 60 &&
          g_label_rect[LB_KEY(0, 0)][3] == 42);
    CHECK(g_label_rect[LB_KEY(0, 9)][0] == 560 &&
          g_label_rect[LB_KEY(0, 9)][1] == 137);
    CHECK(g_label_rect[LB_KEY(1, 0)][0] == 20 &&
          g_label_rect[LB_KEY(1, 0)][1] == 217);
    CHECK(g_label_rect[LB_ACT(0)][0] == 20 &&
          g_label_rect[LB_ACT(0)][1] == 377 &&
          g_label_rect[LB_ACT(0)][2] == 100);
    CHECK(g_label_rect[LB_ACT(4)][0] == 420 &&
          g_label_rect[LB_ACT(4)][2] == 100);
    CHECK(g_label_rect[LB_ACT(5)][0] == 520 &&
          g_label_rect[LB_ACT(5)][1] == 377 &&
          g_label_rect[LB_ACT(5)][2] == 100);
    CHECK(g_panel_rect[PN_MARK][0] == 23 && g_panel_rect[PN_MARK][1] == 207 &&
          g_panel_rect[PN_MARK][2] == 54 && g_panel_rect[PN_MARK][3] == 62);

    /* 空密码直接点连接：长度错误，不发命令 */
    touch_tap(570, 398);
    CHECK(f_cmd_calls == saved_calls);
    CHECK(strcmp(g_labels[LB_BAR], "密码需为 8-64 位") == 0);
    CHECK(g_panel_rect[PN_MARK][0] == 523 && g_panel_rect[PN_MARK][1] == 367 &&
          g_panel_rect[PN_MARK][2] == 94 && g_panel_rect[PN_MARK][3] == 62);

    /* 点 t：占位符被替换、光标块跟在文本后 */
    touch_tap(290, 158);
    CHECK(strcmp(g_labels[LB_NAME(0)], "t") == 0);
    CHECK(strcmp(g_labels[LB_META], "abc · 1/64") == 0);
    CHECK(g_panel_rect[PN_THUMB][0] == 50 && g_panel_rect[PN_THUMB][1] == 76 &&
          g_panel_rect[PN_THUMB][2] == 3 && g_panel_rect[PN_THUMB][3] == 26);

    /* D-pad：t -> g -> h -> y，再删除 4 次 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_UP) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_NAME(0)], "tghy") == 0);
    for (int i = 0; i < 4; i++)
        touch_tap(470, 398);
    CHECK(strcmp(g_labels[LB_NAME(0)], "输入 8-64 位密码") == 0);
    CHECK(strcmp(g_labels[LB_META], "abc · 0/64") == 0);

    /* 大写切换 */
    touch_tap(170, 398);
    CHECK(strcmp(g_labels[LB_META], "ABC · 0/64") == 0);
    CHECK(strcmp(g_labels[LB_KEY(0, 0)], "Q") == 0 &&
          strcmp(g_labels[LB_KEY(0, 4)], "T") == 0);
    CHECK(strcmp(g_labels[LB_ACT(1)], "Aa") == 0);
    touch_tap(170, 398);
    CHECK(strcmp(g_labels[LB_META], "abc · 0/64") == 0);
    CHECK(strcmp(g_labels[LB_KEY(0, 0)], "q") == 0 &&
          strcmp(g_labels[LB_KEY(0, 4)], "t") == 0);

    /* 123 -> 符号页 1 -> 标点 -> 符号页 2 -> abc */
    touch_tap(270, 398);
    CHECK(strcmp(g_labels[LB_META], "符号 1/2 · 0/64") == 0);
    CHECK(strcmp(g_labels[LB_ACT(1)], "标点") == 0);
    CHECK(strcmp(g_labels[LB_ACT(2)], "abc") == 0);
    CHECK(strcmp(g_labels[LB_KEY(0, 0)], "1") == 0 &&
          strcmp(g_labels[LB_KEY(0, 4)], "5") == 0 &&
          strcmp(g_labels[LB_KEY(0, 5)], "6") == 0 &&
          strcmp(g_labels[LB_KEY(0, 9)], "0") == 0);
    CHECK(strcmp(g_labels[LB_KEY(1, 0)], "!") == 0 &&
          strcmp(g_labels[LB_KEY(1, 4)], "%") == 0 &&
          strcmp(g_labels[LB_KEY(1, 5)], "^") == 0 &&
          strcmp(g_labels[LB_KEY(1, 9)], ")") == 0);
    CHECK(strcmp(g_labels[LB_KEY(2, 0)], "-") == 0 &&
          strcmp(g_labels[LB_KEY(2, 4)], "[") == 0 &&
          strcmp(g_labels[LB_KEY(2, 5)], "]") == 0 &&
          strcmp(g_labels[LB_KEY(2, 9)], ":") == 0);
    touch_tap(170, 398);
    CHECK(strcmp(g_labels[LB_META], "符号 2/2 · 0/64") == 0);
    CHECK(strcmp(g_labels[LB_ACT(1)], "数字") == 0);
    CHECK(strcmp(g_labels[LB_KEY(0, 0)], "\"") == 0 &&
          strcmp(g_labels[LB_KEY(0, 4)], "/") == 0 &&
          strcmp(g_labels[LB_KEY(0, 5)], "<") == 0 &&
          strcmp(g_labels[LB_KEY(0, 9)], "`") == 0);
    CHECK(strcmp(g_labels[LB_KEY(1, 0)], "|") == 0 &&
          strcmp(g_labels[LB_KEY(1, 1)], "~") == 0);
    CHECK(g_labels[LB_KEY(1, 2)][0] == 0 && g_labels[LB_KEY(2, 0)][0] == 0);
    touch_tap(270, 398);
    CHECK(strcmp(g_labels[LB_META], "abc · 0/64") == 0);

    /* 输入 test1234 并连接 */
    touch_tap(290, 158); /* t */
    touch_tap(170, 158); /* e */
    touch_tap(110, 238); /* s */
    touch_tap(290, 158); /* t */
    CHECK(strcmp(g_labels[LB_NAME(0)], "test") == 0);
    touch_tap(270, 398); /* 123 */
    touch_tap(50, 158);  /* 1 */
    touch_tap(110, 158); /* 2 */
    touch_tap(170, 158); /* 3 */
    touch_tap(230, 158); /* 4 */
    CHECK(strcmp(g_labels[LB_NAME(0)], "test1234") == 0);
    CHECK(strcmp(g_labels[LB_META], "符号 1/2 · 8/64") == 0);
    touch_tap(570, 398); /* 连接 */
    CHECK(f_cmd_calls == saved_calls + 1 &&
          strcmp(f_last_cmd, "connect open --psk test1234 --save") == 0);
    CHECK(strcmp(g_labels[LB_TITLE], "< NET") == 0);
    CHECK(g_label_rect[LB_NAME(0)][0] == 36 &&
          g_label_rect[LB_NAME(0)][1] == 84 &&
          g_label_rect[LB_NAME(0)][2] == 284);
    CHECK(g_panel_rect[3][1] == 80);
    CHECK(g_panel_rect[PN_BAR][1] == 420);
    CHECK(g_labels[LB_KEY(0, 0)][0] == 0 && g_labels[LB_KEY(2, 9)][0] == 0);
    f_scan.items[1].flags = 0u;
    saved_calls = f_cmd_calls;

    /* 任务忙：拒绝新命令 */
    snprintf(f_snap.job_name, sizeof(f_snap.job_name), "scan");
    snprintf(f_snap.job_state, sizeof(f_snap.job_state), "running");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls);
    CHECK(strcmp(g_labels[LB_BAR], "BUSY") == 0);
    f_snap.job_state[0] = 0;

    /* 空列表：刷新/拨轮只同步重绘不重扫；行 1 显示空态，OK 才发起扫描 */
    f_scan.count = 0u;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(f_cmd_calls == saved_calls);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DIAL) == 1);
    CHECK(f_cmd_calls == saved_calls);
    CHECK(strcmp(g_labels[LB_STAT(0)], "0 个结果") == 0);
    CHECK(strcmp(g_labels[LB_NAME(1)], "NO_RESULTS") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "按 OK 扫描附近网络") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls + 1 && strcmp(f_last_cmd, "scan") == 0);
    f_scan.count = 2u;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[LB_NAME(1)], "catkin") == 0);

    /* 离线：状态显示已停止，网络页动作本地拦截 */
    f_snap.flags = 0u;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[LB_META], "STOPPED") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "STOPPED") == 0);
    CHECK(strcmp(g_labels[LB_NAME(1)], "STOPPED") == 0);
    saved_calls = f_cmd_calls;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls);
    CHECK(strcmp(g_labels[LB_BAR], "STOPPED") == 0);
    f_snap.flags = A7C_WIFI_FLAG_ONLINE | A7C_WIFI_FLAG_PRESENT |
                   A7C_WIFI_FLAG_CONNECTED;
    snprintf(f_snap.ssid, sizeof(f_snap.ssid), "catkin");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);

    /* 命令投递失败路径 */
    saved_calls = f_cmd_calls;
    f_cmd_ret = A7C_WIFI_ERR_DAEMON;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls + 1);
    CHECK(strcmp(g_labels[LB_BAR], "CMD_FAIL") == 0);
    f_cmd_ret = A7C_WIFI_OK;

    /* 未映射键放行 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_BACK) == 0);

    /* --- 反复 enter/leave：控件池/层仅建一次，会话清零 --- */
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    CHECK(g_layer_shown == 0u);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 0);
    zvc_mod_wifi_shell.draw(g_ui);
    for (int i = 0; i < 4; i++) {
        int shown = g_layer_show_calls;
        int hidden = g_layer_hide_calls;
        CHECK(mod_enter() == 1);
        CHECK(g_layer_show_calls == shown + 1);
        CHECK(strcmp(g_labels[LB_NAME(0)], "当前网络") == 0);
        CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
        CHECK(g_layer_hide_calls == hidden + 1);
    }
    CHECK(g_pool_alloc_calls == 1);
    CHECK(g_layer_new_calls == 1);
    CHECK(g_label_init_calls == 49);
    CHECK(g_mem_alloc_calls == 5);
    CHECK(g_mem_violations == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("normal ok\n");
    return 0;
}

/* 已保存网络 / 后台服务 / 设置页。 */
static int test_pages(void)
{
    fixture_common();
    g_pool = 0;
    f_scan.count = 0u;
    CHECK(mod_enter() == 1);
    CHECK(f_cmd_calls == 0);
    /* 首次进入网络页：无缓存结果 -> 自动扫描一次；刷新/拨轮不重复触发 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< NET") == 0);
    CHECK(f_cmd_calls == 1 && strcmp(f_last_cmd, "scan") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "0 个结果") == 0);
    CHECK(strcmp(g_labels[LB_NAME(1)], "NO_RESULTS") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DIAL) == 1);
    CHECK(f_cmd_calls == 1);
    /* 模拟扫描完成（job_seq 变化 + 结果写入）：焦点自动落到已连接 AP，
     * 此时按 OK 不再重扫（改为进入断开二次确认） */
    f_scan.count = 2u;
    f_snap.job_seq = 1u;
    snprintf(f_snap.job_name, sizeof(f_snap.job_name), "scan");
    snprintf(f_snap.job_state, sizeof(f_snap.job_state), "done");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[LB_NAME(1)], "catkin") == 0);
    CHECK(strcmp(g_labels[LB_NAME(2)], "open") == 0);
    CHECK(g_panel_rect[PN_MARK][1] == 146); /* 行 1：已连接 AP 预选 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 1);
    CHECK(strcmp(g_labels[LB_BAR], "再按 OK 断开　catkin") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(strcmp(g_labels[LB_BAR], "上下选择　OK连接/断开　左返回") == 0);
    /* 显式选扫描行重扫：发一次 scan，结果返回后同样自动落到 AP */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_UP) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_UP) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 2 && strcmp(f_last_cmd, "scan") == 0);
    f_snap.job_seq = 2u;
    f_snap.job_state[0] = 0;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 2); /* 刚完成 scan 的 OK 不再触发重扫 */
    CHECK(g_panel_rect[PN_MARK][1] == 146);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_LEFT) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi Shell") == 0);

    /* 已保存网络页 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< 已保存网络") == 0);
    CHECK(strcmp(g_labels[LB_META], "SAVED 1 项") == 0);
    CHECK(strcmp(g_labels[LB_NAME(0)], "catkin") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "CONNECTED") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "上下选择　OK连接　左返回") == 0);
    /* 已连接同一 SSID：提示已连接，不发命令 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 2);
    CHECK(strcmp(g_labels[LB_BAR], "CONNECTED") == 0);
    /* 断开后：OK 发送 connect <ssid> */
    f_snap.flags = A7C_WIFI_FLAG_ONLINE | A7C_WIFI_FLAG_PRESENT;
    f_snap.ssid[0] = 0;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[LB_STAT(0)], "SAVED") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 3 && strcmp(f_last_cmd, "connect catkin") == 0);
    f_snap.flags |= A7C_WIFI_FLAG_CONNECTED;
    snprintf(f_snap.ssid, sizeof(f_snap.ssid), "catkin");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    /* 空态 */
    f_prof.count = 0u;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[LB_NAME(0)], "暂无已保存网络") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 3);
    f_prof.count = 1u;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_LEFT) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi Shell") == 0);
    /* 首页原本选中的是第 3 行（后台服务），按 DOWN 到第 4 行再回第 3 行 */
    /* 上面 LEFT 回到首页时 sel 仍为 2；下移一次选择后台服务 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< 后台服务") == 0);
    CHECK(strcmp(g_labels[LB_META], "运行中 · 7778") == 0);
    CHECK(strcmp(g_labels[LB_NAME(0)], "后台服务") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "运行中") == 0);
    CHECK(strcmp(g_labels[LB_NAME(1)], "Shell 端口") == 0);
    CHECK(strcmp(g_labels[LB_STAT(1)], "7778") == 0);
    CHECK(strcmp(g_labels[LB_NAME(2)], "监听范围") == 0);
    CHECK(strcmp(g_labels[LB_STAT(2)], "全部网络") == 0);
    CHECK(strcmp(g_labels[LB_NAME(3)], "重启后台") == 0);
    CHECK(g_labels[LB_STAT(3)][0] == 0);
    CHECK(strcmp(g_labels[LB_NAME(4)], "开机自启") == 0);
    CHECK(strcmp(g_labels[LB_STAT(4)], "关") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "上下选择　OK切换/编辑　左返回") == 0);
    CHECK(f_cmd_calls == 3);

    /* 监听范围切换 -> 待应用橙条 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 4 &&
          strcmp(f_last_cmd, "config set bind 127.0.0.1") == 0);
    snprintf(f_conf_bind, sizeof(f_conf_bind), "127.0.0.1");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(strcmp(g_labels[LB_STAT(2)], "仅本机") == 0);
    CHECK(strcmp(g_labels[LB_STAT(3)], "待应用") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "已保存　重启后台后生效") == 0);

    /* 重启后台并等待生效 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 5 && strcmp(f_last_cmd, "restart") == 0);
    snprintf(f_active_bind, sizeof(f_active_bind), "127.0.0.1");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(strcmp(g_labels[LB_META], "运行中 · 7778") == 0);
    CHECK(g_labels[LB_STAT(3)][0] == 0);
    CHECK(strcmp(g_labels[LB_BAR], "上下选择　OK切换/编辑　左返回") == 0);

    /* 设置页：5 个开关 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_LEFT) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi Shell") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< 设置") == 0);
    CHECK(strcmp(g_labels[LB_META], "CONNECTED · catkin") == 0);
    CHECK(strcmp(g_labels[LB_NAME(0)], "允许休眠") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "开") == 0);
    CHECK(strcmp(g_labels[LB_NAME(1)], "自动重连") == 0);
    CHECK(strcmp(g_labels[LB_STAT(1)], "关") == 0);
    CHECK(strcmp(g_labels[LB_NAME(2)], "保存密码") == 0);
    CHECK(strcmp(g_labels[LB_STAT(2)], "开") == 0);
    CHECK(strcmp(g_labels[LB_NAME(3)], "Wi-Fi 管理") == 0);
    CHECK(strcmp(g_labels[LB_STAT(3)], "开") == 0);
    CHECK(strcmp(g_labels[LB_NAME(4)], "Shell 命令") == 0);
    CHECK(strcmp(g_labels[LB_STAT(4)], "开") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "上下选择　OK切换　左返回") == 0);

    /* wifi_mgmt */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 6 &&
          strcmp(f_last_cmd, "config set wifi_mgmt 0") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "SAVED") == 0);
    f_wifi_mgmt = 0;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[LB_STAT(3)], "关") == 0);
    /* shell */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 7 && strcmp(f_last_cmd, "config set shell 0") == 0);
    f_shell = 0;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[LB_STAT(4)], "关") == 0);
    /* save_psk */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_UP) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_UP) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 8 && strcmp(f_last_cmd, "config set save_psk 0") == 0);
    f_save_psk = 0;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[LB_STAT(2)], "关") == 0);
    /* auto_reconnect */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_UP) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 9 &&
          strcmp(f_last_cmd, "config set auto_reconnect 1") == 0);
    f_auto_reconnect = 1;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[LB_STAT(1)], "开") == 0);

    /* Wi-Fi 管理关闭：网络页扫描行提示并拦截 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_LEFT) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi Shell") == 0);
    /* 返回首页时 sel 仍为 4（设置）；移到第 0 行进入网络页 */
    for (int i = 0; i < 4; i++)
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_UP) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< NET") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "Wi-Fi 管理已关闭") == 0);
    /* 预选已连接 catkin（sel=1）；上移到扫描行后 OK 被拦截 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_UP) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 9);
    CHECK(strcmp(g_labels[LB_BAR], "Wi-Fi 管理已关闭") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("pages ok\n");
    return 0;
}

/* 内嵌后端：首次进入解压落盘到 /tmp/wifi_shell/wifi_shell 并经 PROC spawn 拉起；
 * 已部署/已运行后再次进入不重复写/spawn；缺 PROC 时静默降级。 */
static int test_embed(void)
{
    fixture_common();
    f_svc_mask = 15u; /* FS v2 + IPC + MEM + PROC */
    f_svc_version = 2u;
    f_svc_corrupt = 0;
    g_pool = 0;
    f_snap.flags = A7C_WIFI_FLAG_PRESENT; /* 初始 daemon 离线 */
    f_deploy_size = 0u;
    f_marker[0] = 0;
    f_pidfile[0] = 0;
    f_alive_pid = 0;
    f_mkdir_calls = f_replace_calls = f_spawn_calls = f_alive_calls = 0;
    f_chmod_calls = 0;
    f_chmod_mode = 0;
    f_chmod_path[0] = 0;
    f_ws_active = 0;

    /* 后台默认不启动：进入页面/离线刷新都不解压、不落盘、不 spawn */
    CHECK(mod_enter() == 1);
    CHECK(f_replace_calls == 0 && f_spawn_calls == 0);
    CHECK(f_mkdir_calls == 0 && f_chmod_calls == 0);
    CHECK(f_deploy_size == 0u && f_marker[0] == 0);
    CHECK(strcmp(g_labels[LB_META], "STOPPED") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "STOPPED") == 0);

    /* 再次进入：仍不自动启动 */
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    CHECK(mod_enter() == 1);
    CHECK(f_replace_calls == 0 && f_spawn_calls == 0 && f_chmod_calls == 0);

    /* 离线刷新：仅同步重绘，不 ensure/拉起 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(f_replace_calls == 0 && f_spawn_calls == 0);
    CHECK(strcmp(g_labels[LB_META], "STOPPED") == 0);

    /* 显式启动：首页下×3 进后台服务页，行 0 OK -> 解压落盘 + chmod + spawn run */
    for (int i = 0; i < 3; i++)
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< 后台服务") == 0);
    CHECK(strcmp(g_labels[LB_NAME(0)], "后台服务") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "STOPPED") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_BAR], "启动中") == 0); /* 异步启动先给反馈 */
    CHECK(strcmp(g_labels[LB_STAT(0)], "启动中") == 0); /* 行 0 状态列同步显示 */
    CHECK(f_replace_calls == 0 && f_spawn_calls == 0 && f_chmod_calls == 0);
    pump_fire(1u); /* tick1: prepare（解压/落盘/marker） */
    CHECK(f_replace_calls == 1);
    CHECK(f_deploy_size == WIFI_EMBED_RAW_SIZE);
    CHECK(f_deploy_bin[0] == 0x7fu && f_deploy_bin[1] == 'E' &&
          f_deploy_bin[2] == 'L' && f_deploy_bin[3] == 'F');
    CHECK(f_mkdir_calls >= 2);
    CHECK(strcmp(f_marker, WIFI_EMBED_ID) == 0);
    CHECK(f_ws_active == 0);
    CHECK(f_spawn_calls == 0 && f_chmod_calls == 0);
    /* 启动中再次 OK 行 0：保持「启动中」，不重复调度/重置状态 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_BAR], "启动中") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "启动中") == 0);
    CHECK(f_replace_calls == 1 && f_spawn_calls == 0);
    pump_fire(1u); /* tick2: spawn + 完成刷新 */
    CHECK(f_spawn_calls == 1);
    CHECK(f_chmod_calls == 1 && f_chmod_mode == 0755u);
    CHECK(strcmp(f_chmod_path, "/tmp/wifi_shell/wifi_shell") == 0);
    CHECK(strcmp(f_spawn_path, "/tmp/wifi_shell/wifi_shell") == 0);
    CHECK(strcmp(f_spawn_argv0, "wifi_shell") == 0);
    CHECK(strcmp(f_spawn_argv1, "run") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "运行中") == 0); /* notice 橙条反馈 */
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);

    /* 再次进入：默认不启动，即便 marker/pid 已存在也不自动 ensure */
    CHECK(mod_enter() == 1);
    CHECK(f_replace_calls == 1 && f_spawn_calls == 1 && f_chmod_calls == 1);
    CHECK(strcmp(g_labels[LB_META], "STOPPED") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);

    /* 缺 PROC 服务：显式启动仍完成落盘，但无法拉起，静默降级 */
    f_svc_mask = 7u; /* FS v1/v2 + IPC + MEM，无 PROC */
    f_marker[0] = 0;
    f_deploy_size = 0u;
    CHECK(mod_enter() == 1);
    CHECK(f_replace_calls == 1 && f_spawn_calls == 1); /* 进入不 ensure */
    for (int i = 0; i < 3; i++)
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< 后台服务") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    pump_fire(2u); /* prepare + spawn（spawn 缺 PROC 失败） */
    CHECK(f_replace_calls == 2 && f_spawn_calls == 1 && f_chmod_calls == 1);
    CHECK(strcmp(g_labels[LB_BAR], "ERR_FAIL") == 0);
    CHECK(strcmp(g_labels[LB_META], "STOPPED") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);

    /* autostart=1 只影响冷开机 a7c_mod_init：进入页面仍不自动 ensure/拉起 */
    f_svc_mask = 15u; /* FS v2 + IPC + MEM + PROC */
    f_autostart = 1;
    f_marker[0] = 0;
    f_deploy_size = 0u;
    f_alive_pid = 0;
    CHECK(mod_enter() == 1);
    CHECK(f_replace_calls == 2 && f_spawn_calls == 1 && f_chmod_calls == 1);
    CHECK(strcmp(g_labels[LB_META], "STOPPED") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("embed ok\n");
    return 0;
}

/* 开机自启：冷开机 a7c_mod_init 按 autostart 决定是否拉起后端并安装休眠保护钩子。 */
extern int32_t a7c_mod_init(void);
static int test_boot(void)
{
    fixture_common();
    f_svc_mask = 31u; /* FS v2 + IPC + MEM + PROC + PM */
    f_svc_version = 2u;
    f_svc_corrupt = 0;
    g_pool = 0;
    f_deploy_size = 0u;
    f_marker[0] = 0;
    f_alive_pid = 0;
    f_pm_install_calls = 0;
    f_autostart = 0;

    /* 默认关：不 ensure、不装 PM 钩子 */
    a7c_mod_init();
    CHECK(f_replace_calls == 0 && f_spawn_calls == 0 && f_chmod_calls == 0);
    CHECK(f_pm_install_calls == 0);
    CHECK(f_deploy_size == 0u);

    /* 残留显式关闭标记不应拦住开机自启：init 清标记、装 PM 钩子并预约帧泵延迟启动 */
    f_daemon_disabled = 1;
    f_autostart = 1;
    a7c_mod_init();
    CHECK(f_daemon_disabled == 0);
    CHECK(f_pm_install_calls == 1);
    CHECK(f_replace_calls == 0 && f_chmod_calls == 0 && f_spawn_calls == 0);
    CHECK(g_pump_hook != 0 && g_pump_add_calls == 1);
    pump_fire(15u); /* 延迟期内不启动 */
    CHECK(f_replace_calls == 0 && f_spawn_calls == 0);
    pump_fire(1u); /* prepare */
    CHECK(f_replace_calls == 1 && f_spawn_calls == 0);
    pump_fire(1u); /* spawn + 完成（无活跃页，摘除帧泵钩子） */
    CHECK(f_chmod_calls == 1 && f_spawn_calls == 1);
    CHECK(f_deploy_size == WIFI_EMBED_RAW_SIZE);
    CHECK(strcmp(f_marker, WIFI_EMBED_ID) == 0);
    CHECK(strcmp(f_spawn_argv0, "wifi_shell") == 0);
    CHECK(strcmp(f_spawn_argv1, "run") == 0);
    CHECK(g_pump_hook == 0 && g_pump_del_calls == 1);

    /* 帧泵钩子不可用：回退同步 ensure，保证开机自启不失效 */
    fixture_common();
    f_svc_mask = 31u;
    f_svc_version = 2u;
    g_fail_pump_hook = 1;
    f_daemon_disabled = 1;
    f_autostart = 1;
    a7c_mod_init();
    CHECK(f_replace_calls == 1 && f_chmod_calls == 1 && f_spawn_calls == 1);
    CHECK(g_pump_hook == 0);
    printf("boot ok\n");
    return 0;
}

/* 后台服务页「开机自启」选项：默认关；OK 切换写 config set autostart 并刷新显示。 */
static int test_autostart(void)
{
    fixture_common();
    f_svc_mask = 3u; /* FS v2 + IPC（离线写 wifi_shell.conf 需要 FS v2） */
    f_svc_version = 2u;
    f_svc_corrupt = 0;
    g_pool = 0;
    CHECK(f_autostart == 0);
    CHECK(mod_enter() == 1);
    for (int i = 0; i < 3; i++)
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< 后台服务") == 0);
    CHECK(strcmp(g_labels[LB_NAME(4)], "开机自启") == 0);
    CHECK(strcmp(g_labels[LB_STAT(4)], "关") == 0);
    for (int i = 0; i < 4; i++)
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 1 &&
          strcmp(f_last_cmd, "config set autostart 1") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "SAVED") == 0);
    f_autostart = 1;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[LB_STAT(4)], "开") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "上下选择　OK切换/编辑　左返回") == 0);
    /* DOWN 边界停在行 4；UP 可回行 3 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(strcmp(g_labels[LB_STAT(4)], "开") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_UP) == 1);
    CHECK(strcmp(g_labels[LB_NAME(3)], "重启后台") == 0);
    /* 回到行 4；后台停止时也能切换：经 FS v2 原子写 wifi_shell.conf */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    f_snap.flags = A7C_WIFI_FLAG_PRESENT;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[LB_STAT(4)], "开") == 0);
    snprintf(f_conf_extra, sizeof(f_conf_extra),
             "# user comment\nfuture_key=keepme\n");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_autostart == 0);
    CHECK(f_cmd_calls == 1); /* 不经过 IPC */
    CHECK(f_replace_calls >= 1);
    CHECK(strstr(f_conf_written, "future_key=keepme") != 0);
    CHECK(strstr(f_conf_written, "# user comment") != 0);
    CHECK(strstr(f_conf_written, "port=7778") != 0);
    CHECK(strstr(f_conf_written, "autostart=0") != 0);
    CHECK(strcmp(g_labels[LB_BAR], "SAVED") == 0);
    CHECK(strcmp(g_labels[LB_STAT(4)], "关") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("autostart ok\n");
    return 0;
}

/* 后端停止时后台服务页行 3「重启后台」等价于显式启动（清标记 + ensure + 错误提示）。 */
static int test_restart_offline(void)
{
    fixture_common();
    f_svc_mask = 15u;
    f_svc_version = 2u;
    f_svc_corrupt = 0;
    f_snap.flags = A7C_WIFI_FLAG_PRESENT; /* 离线 */
    f_daemon_disabled = 1;
    f_deploy_size = 0u;
    f_marker[0] = 0;
    g_pool = 0;
    CHECK(mod_enter() == 1);
    CHECK(f_replace_calls == 0 && f_spawn_calls == 0);
    for (int i = 0; i < 3; i++)
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    for (int i = 0; i < 3; i++)
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(strcmp(g_labels[LB_NAME(3)], "重启后台") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_daemon_disabled == 0);
    CHECK(strcmp(g_labels[LB_BAR], "启动中") == 0);
    pump_fire(2u);
    CHECK(f_replace_calls == 1 && f_spawn_calls == 1 && f_chmod_calls == 1);
    CHECK(strcmp(g_labels[LB_BAR], "运行中") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("restart_offline ok\n");
    return 0;
}

static int test_fail_pool(void)
{
    fixture_common();
    g_fail_pool = 1;
    CHECK(mod_enter() == 0);
    CHECK(g_pool_alloc_calls == 1);
    CHECK(g_layer_new_calls == 0);
    CHECK(g_layer_shown == 0u);
    CHECK(g_mem_alloc_calls == 0);
    printf("fail_pool ok\n");
    return 0;
}

static int test_fail_layer(void)
{
    fixture_common();
    g_fail_layer = 1;
    CHECK(mod_enter() == 0);
    CHECK(g_pool_alloc_calls == 1);
    CHECK(g_layer_new_calls == 1);
    CHECK(g_layer_shown == 0u);
    CHECK(g_mem_alloc_calls == 0);
    printf("fail_layer ok\n");
    return 0;
}

static int test_fail_label(void)
{
    fixture_common();
    g_fail_label = 1;
    CHECK(mod_enter() == 0);
    CHECK(g_layer_shown == 0u);
    printf("fail_label ok\n");
    return 0;
}

static int test_fail_mem(void)
{
    fixture_common();
    g_fail_mem = 1;
    CHECK(mod_enter() == 0);
    CHECK(g_layer_shown == 0u);
    CHECK(g_layer_new_calls == 1);
    CHECK(g_mem_alloc_calls == 1);
    printf("fail_mem ok\n");
    return 0;
}

/* 缺服务降级：service_get 全返回 NULL，模块仍可进入并显示停止态，不崩/不下发命令。 */
static int test_nosvc(void)
{
    fixture_common();
    f_svc_mask = 0u;
    g_pool = 0;
    CHECK(mod_enter() == 1);
    CHECK(g_layer_shown == 1u);
    CHECK(strcmp(g_labels[LB_META], "STOPPED") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "STOPPED") == 0);
    /* 进入网络页：离线提示停止 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< NET") == 0);
    CHECK(strcmp(g_labels[LB_NAME(1)], "STOPPED") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 0);
    CHECK(strcmp(g_labels[LB_BAR], "STOPPED") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    CHECK(g_layer_shown == 0u);
    printf("nosvc ok\n");
    return 0;
}

/* 部分服务缺失：仅 FS -> 可读快照/扫描，IPC 命令返回失败且不下发。 */
static int test_partial(void)
{
    fixture_common();
    f_svc_mask = 1u; /* FS only */
    g_pool = 0;
    CHECK(mod_enter() == 1);
    CHECK(strcmp(g_labels[LB_META], "CONNECTED · catkin") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "CONNECTED · -47 dBm") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 0);
    CHECK(strcmp(g_labels[LB_TITLE], "< NET") == 0);
    CHECK(strcmp(g_labels[LB_NAME(1)], "catkin") == 0);
    CHECK(strcmp(g_labels[LB_STAT(1)], "-47 dBm · CONNECTED") == 0);
    /* 已连接 AP 二次确认断开 -> wifi_send 失败提示 CMD_FAIL */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 0);
    CHECK(strcmp(g_labels[LB_BAR], "再按 OK 断开　catkin") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 0);
    CHECK(strcmp(g_labels[LB_BAR], "CMD_FAIL") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("partial ok\n");
    return 0;
}

/* 服务最低版本不满足：service_get 返回 NULL，按缺服务降级。 */
static int test_lowver(void)
{
    fixture_common();
    f_svc_mask = 3u;
    f_svc_version = 0u;
    g_pool = 0;
    CHECK(mod_enter() == 1);
    CHECK(strcmp(g_labels[LB_META], "STOPPED") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "STOPPED") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 0);
    CHECK(strcmp(g_labels[LB_BAR], "STOPPED") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("lowver ok\n");
    return 0;
}

/* 损坏服务描述（reserved/size/vt）：模块校验后拒绝该服务并降级。 */
static int test_corrupt(void)
{
    g_pool = 0;
    for (int mode = 1; mode <= 3; mode++) {
        fixture_common();
        f_svc_mask = 3u;
        f_svc_version = 1u;
        f_svc_corrupt = mode;
        CHECK(mod_enter() == 1);
        CHECK(strcmp(g_labels[LB_META], "STOPPED") == 0);
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
        CHECK(f_cmd_calls == 0);
        CHECK(strcmp(g_labels[LB_BAR], "STOPPED") == 0);
        CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    }
    printf("corrupt ok\n");
    return 0;
}

/* 端口软键盘：输入/删除/清空/返回/保存；1-65535 校验与前导 0。 */
static int test_invalid_port(void)
{
    int saved_calls;
    fixture_common();
    g_pool = 0;
    snprintf(f_conf_port, sizeof(f_conf_port), "99999");
    snprintf(f_active_port, sizeof(f_active_port), "99999");
    CHECK(mod_enter() == 1);
    /* 首页选中第 3 行（后台服务）进入 */
    for (int i = 0; i < 3; i++)
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< 后台服务") == 0);
    CHECK(strcmp(g_labels[LB_STAT(1)], "99999") == 0);
    /* 行 1：Shell 端口 -> 端口软键盘 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "Shell 端口") == 0);
    CHECK(strcmp(g_labels[LB_META], "数字 · 0/5") == 0);
    CHECK(strcmp(g_labels[LB_NAME(0)], "输入 1-65535") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "CURRENT 99999") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "方向键选键　OK 输入　MENU 退出") == 0);
    CHECK(strcmp(g_labels[LB_KEY4(0, 0)], "1") == 0 &&
          strcmp(g_labels[LB_KEY4(0, 3)], "4") == 0);
    CHECK(strcmp(g_labels[LB_KEY4(1, 0)], "5") == 0 &&
          strcmp(g_labels[LB_KEY4(1, 3)], "8") == 0);
    CHECK(strcmp(g_labels[LB_KEY4(2, 0)], "9") == 0 &&
          strcmp(g_labels[LB_KEY4(2, 1)], "0") == 0);
    CHECK(strcmp(g_labels[LB_KEY4(2, 2)], "删除") == 0);
    CHECK(strcmp(g_labels[LB_KEY4(2, 3)], "清空") == 0);
    CHECK(g_labels[LB_KEY0 + 12][0] == 0 && g_labels[LB_KEY0 + 29][0] == 0);
    CHECK(strcmp(g_labels[LB_ACT(0)], "BACK") == 0);
    CHECK(strcmp(g_labels[LB_ACT(1)], "保存") == 0);
    CHECK(g_labels[LB_ACT(2)][0] == 0);
    CHECK(g_panel_rect[PN_MARK][0] == 23 && g_panel_rect[PN_MARK][1] == 127 &&
          g_panel_rect[PN_MARK][2] == 144 && g_panel_rect[PN_MARK][3] == 62);
    CHECK(g_label_rect[LB_KEY4(0, 0)][0] == 20 &&
          g_label_rect[LB_KEY4(0, 0)][1] == 137 &&
          g_label_rect[LB_KEY4(0, 0)][2] == 150);
    CHECK(g_label_rect[LB_ACT(0)][0] == 20 &&
          g_label_rect[LB_ACT(0)][2] == 300);

    /* D-pad 选键：RIGHT -> col1，DOWN -> row1，RIGHT -> col2，OK 输入 7 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_NAME(0)], "7") == 0);
    CHECK(strcmp(g_labels[LB_META], "数字 · 1/5") == 0);
    CHECK(g_panel_rect[PN_THUMB][0] == 50 && g_panel_rect[PN_THUMB][1] == 76 &&
          g_panel_rect[PN_THUMB][2] == 3 && g_panel_rect[PN_THUMB][3] == 26);

    /* 点清空 -> 占位；点 9 五次 -> 99999；保存 -> 范围错误，仍在键盘态 */
    touch_tap(545, 318);
    CHECK(strcmp(g_labels[LB_NAME(0)], "输入 1-65535") == 0);
    CHECK(strcmp(g_labels[LB_META], "数字 · 0/5") == 0);
    saved_calls = f_cmd_calls;
    for (int i = 0; i < 5; i++)
        touch_tap(95, 318);
    CHECK(strcmp(g_labels[LB_NAME(0)], "99999") == 0);
    CHECK(strcmp(g_labels[LB_META], "数字 · 5/5") == 0);
    touch_tap(470, 398); /* 保存 */
    CHECK(f_cmd_calls == saved_calls);
    CHECK(strcmp(g_labels[LB_BAR], "端口需为 1-65535") == 0);
    CHECK(strcmp(g_labels[LB_TITLE], "Shell 端口") == 0);

    /* 清空后输入 07788，保存成功并提示待应用 */
    touch_tap(545, 318); /* 清空 */
    touch_tap(245, 318); /* 0 */
    touch_tap(395, 238); /* 7 */
    touch_tap(395, 238); /* 7 */
    touch_tap(545, 238); /* 8 */
    touch_tap(545, 238); /* 8 */
    CHECK(strcmp(g_labels[LB_NAME(0)], "07788") == 0);
    snprintf(f_conf_port, sizeof(f_conf_port), "7788"); /* 模拟后端归一化 */
    touch_tap(470, 398); /* 保存 */
    CHECK(f_cmd_calls == saved_calls + 1 &&
          strcmp(f_last_cmd, "config set port 07788") == 0);
    CHECK(strcmp(g_labels[LB_TITLE], "< 后台服务") == 0);
    CHECK(strcmp(g_labels[LB_STAT(1)], "7788") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "已保存　重启后台后生效") == 0);

    /* 再次进入：缓冲区已清空；返回取消不保存 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "Shell 端口") == 0);
    CHECK(strcmp(g_labels[LB_NAME(0)], "输入 1-65535") == 0);
    touch_tap(170, 398); /* 返回 */
    CHECK(strcmp(g_labels[LB_TITLE], "< 后台服务") == 0);
    CHECK(f_cmd_calls == saved_calls + 1);

    /* 空输入保存 -> 范围错误 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    touch_tap(470, 398);
    CHECK(f_cmd_calls == saved_calls + 1);
    CHECK(strcmp(g_labels[LB_BAR], "端口需为 1-65535") == 0);
    touch_tap(170, 398);
    CHECK(strcmp(g_labels[LB_TITLE], "< 后台服务") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("invalid_port ok\n");
    return 0;
}

/* 键盘边界：尾部窗口/64 上限、save_psk=0 不带 --save、符号页 2 稀疏导航与空行跳过、
 * 返回字母页与短密码提示。 */
static int test_pwd_edge(void)
{
    char exp[32];
    int ep;
    fixture_common();
    g_pool = 0;
    f_scan.items[1].flags = A7C_WIFI_SCAN_SECURED;
    CHECK(mod_enter() == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1); /* NET */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1); /* open */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi 密码") == 0);
    CHECK(strcmp(g_labels[LB_META], "abc · 0/64") == 0);

    /* 初始焦点 a：连按 17 次 -> 尾部 16 字符并带 … */
    for (int i = 0; i < 17; i++)
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    ep = snprintf(exp, sizeof exp, "…");
    for (int i = 0; i < 16; i++)
        exp[ep++] = 'a';
    exp[ep] = 0;
    CHECK(strcmp(g_labels[LB_META], "abc · 17/64") == 0);
    CHECK(strcmp(g_labels[LB_NAME(0)], exp) == 0);
    CHECK(g_panel_rect[PN_THUMB][0] == 288 && g_panel_rect[PN_THUMB][2] == 3);

    /* 64 位上限 */
    for (int i = 0; i < 50; i++)
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_META], "abc · 64/64") == 0);
    CHECK(strcmp(g_labels[LB_NAME(0)], exp) == 0);

    /* 删除到 8 位：点删除键一次，再连按 OK 55 次 */
    touch_tap(470, 398);
    for (int i = 0; i < 55; i++)
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_META], "abc · 8/64") == 0);
    CHECK(strcmp(g_labels[LB_NAME(0)], "aaaaaaaa") == 0);
    f_save_psk = 0;
    touch_tap(570, 398); /* 连接 */
    CHECK(f_last_cmd[0] != 0 &&
          strcmp(f_last_cmd, "connect open --psk aaaaaaaa") == 0);
    CHECK(strcmp(g_labels[LB_TITLE], "< NET") == 0);

    /* 再次进入键盘：123 -> 标点 切到符号页 2，验证稀疏键位与空行跳过 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi 密码") == 0);
    touch_tap(270, 398); /* 123 -> 符号页 1 */
    touch_tap(170, 398); /* 标点 -> 符号页 2 */
    CHECK(strcmp(g_labels[LB_META], "符号 2/2 · 0/64") == 0);
    CHECK(strcmp(g_labels[LB_ACT(1)], "数字") == 0);
    CHECK(strcmp(g_labels[LB_ACT(2)], "abc") == 0);
    CHECK(strcmp(g_labels[LB_KEY(1, 0)], "|") == 0 &&
          strcmp(g_labels[LB_KEY(1, 1)], "~") == 0);
    touch_tap(110, 238); /* ~ */
    CHECK(strcmp(g_labels[LB_NAME(0)], "~") == 0);
    CHECK(strcmp(g_labels[LB_META], "符号 2/2 · 1/64") == 0);
    /* DOWN 跳过空 row2 落到动作行 col0（返回，键帽 94x62 @ 23,367） */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(g_panel_rect[PN_MARK][0] == 23 && g_panel_rect[PN_MARK][1] == 367 &&
          g_panel_rect[PN_MARK][2] == 94 && g_panel_rect[PN_MARK][3] == 62);
    /* 改点 abc（动作 2）返回字母页 */
    touch_tap(270, 398);
    CHECK(strcmp(g_labels[LB_META], "abc · 1/64") == 0);
    CHECK(strcmp(g_labels[LB_KEY(0, 0)], "q") == 0 &&
          strcmp(g_labels[LB_KEY(0, 4)], "t") == 0);
    /* 空格 + 短密码连接报错 */
    touch_tap(370, 398); /* 空格 */
    CHECK(strcmp(g_labels[LB_NAME(0)], "~ ") == 0);
    touch_tap(570, 398); /* 连接 */
    CHECK(strcmp(g_labels[LB_BAR], "密码需为 8-64 位") == 0);
    /* 返回键（动作 0）：取消并回网络列表，不退出模块、不发命令 */
    {
        int before = f_cmd_calls;
        touch_tap(70, 398);
        CHECK(strcmp(g_labels[LB_TITLE], "< NET") == 0);
        CHECK(f_cmd_calls == before);
        CHECK(g_label_rect[LB_NAME(0)][0] == 36 &&
              g_label_rect[LB_NAME(0)][1] == 84);
        CHECK(g_panel_rect[3][1] == 80);
        CHECK(g_labels[LB_KEY0][0] == 0);
    }
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("pwd_edge ok\n");
    return 0;
}

/* 触屏：首页行点击进入、子页返回热区、网络行选择进入键盘、键盘点按/漂移/CANCEL、
 * 端口软键盘点按/返回、leave 摘除钩子。 */
static int test_touch(void)
{
    fixture_common();
    g_pool = 0;
    f_scan.items[1].flags = A7C_WIFI_SCAN_SECURED;
    CHECK(mod_enter() == 1);
    CHECK(g_touch_hook != 0 && g_touch_add_calls == 1);

    /* 点首页第 4 行（设置）进入设置页 */
    touch_tap(300, 372);
    CHECK(strcmp(g_labels[LB_TITLE], "< 设置") == 0);
    CHECK(strcmp(g_labels[LB_NAME(0)], "允许休眠") == 0);
    CHECK(strcmp(g_labels[LB_STAT(4)], "开") == 0);

    /* 点标题返回热区回首页 */
    touch_tap(100, 20);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi Shell") == 0);

    /* 点首页第 0 行（当前网络）进入网络页；默认预选已连接 catkin */
    touch_tap(300, 108);
    CHECK(strcmp(g_labels[LB_TITLE], "< NET") == 0);
    CHECK(strcmp(g_labels[LB_NAME(1)], "catkin") == 0);

    /* 点第 2 行 open（加密未保存）进入密码键盘 */
    touch_tap(300, 240);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi 密码") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "→ open") == 0);

    /* 点 a（row1 col0 中心 50,238） */
    touch_tap(50, 238);
    CHECK(strcmp(g_labels[LB_NAME(0)], "a") == 0);
    CHECK(strcmp(g_labels[LB_META], "abc · 1/64") == 0);
    CHECK(g_panel_rect[PN_MARK][0] == 23 && g_panel_rect[PN_MARK][1] == 207 &&
          g_panel_rect[PN_MARK][2] == 54 && g_panel_rect[PN_MARK][3] == 62);

    /* DOWN 在 s（col1）-> UP 漂到 d（col2）且带 MOVED：不触发输入 */
    CHECK(touch_fire(ZVC_UI_TOUCH_DOWN, 110, 238, 110, 238, 0u) == 1);
    CHECK(touch_fire(ZVC_UI_TOUCH_UP, 170, 238, 110, 238,
                     ZVC_UI_TOUCH_FLAG_MOVED) == 1);
    CHECK(strcmp(g_labels[LB_NAME(0)], "a") == 0);
    CHECK(strcmp(g_labels[LB_META], "abc · 1/64") == 0);

    /* DOWN 后 CANCEL：不输入 */
    CHECK(touch_fire(ZVC_UI_TOUCH_DOWN, 50, 238, 50, 238, 0u) == 1);
    CHECK(touch_fire(ZVC_UI_TOUCH_CANCEL, 50, 238, 50, 238, 0u) == 1);
    CHECK(strcmp(g_labels[LB_NAME(0)], "a") == 0);

    /* 123 切符号页 1，点数字 1（row0 col0 50,158） */
    touch_tap(270, 398);
    CHECK(strcmp(g_labels[LB_META], "符号 1/2 · 1/64") == 0);
    touch_tap(50, 158);
    CHECK(strcmp(g_labels[LB_NAME(0)], "a1") == 0);
    CHECK(strcmp(g_labels[LB_META], "符号 1/2 · 2/64") == 0);

    /* 键盘态点顶部输入框区域（原页签位置）不误触 */
    touch_tap(198, 89);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi 密码") == 0);

    /* 动作行：abc（x=270）、删除（x=470）、连接（x=570） */
    touch_tap(270, 398);
    CHECK(strcmp(g_labels[LB_META], "abc · 2/64") == 0);
    CHECK(strcmp(g_labels[LB_KEY(0, 0)], "q") == 0 &&
          strcmp(g_labels[LB_KEY(0, 4)], "t") == 0);
    touch_tap(470, 398);
    CHECK(strcmp(g_labels[LB_NAME(0)], "a") == 0);
    CHECK(strcmp(g_labels[LB_META], "abc · 1/64") == 0);
    touch_tap(570, 398);
    CHECK(strcmp(g_labels[LB_BAR], "密码需为 8-64 位") == 0);
    /* 返回取消回网络页 */
    touch_tap(70, 398);
    CHECK(strcmp(g_labels[LB_TITLE], "< NET") == 0);

    /* 返回首页 -> 后台服务 -> 端口软键盘点按 7 并返回 */
    touch_tap(100, 20);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi Shell") == 0);
    touch_tap(300, 306); /* 第 3 行 后台服务 */
    CHECK(strcmp(g_labels[LB_TITLE], "< 后台服务") == 0);
    touch_tap(300, 174); /* 第 1 行 Shell 端口 */
    CHECK(strcmp(g_labels[LB_TITLE], "Shell 端口") == 0);
    CHECK(strcmp(g_labels[LB_META], "数字 · 0/5") == 0);
    touch_tap(395, 238); /* 7 */
    CHECK(strcmp(g_labels[LB_NAME(0)], "7") == 0);
    CHECK(strcmp(g_labels[LB_META], "数字 · 1/5") == 0);
    touch_tap(170, 398); /* 返回 */
    CHECK(strcmp(g_labels[LB_TITLE], "< 后台服务") == 0);

    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    CHECK(g_touch_hook == 0);
    CHECK(g_touch_del_calls == 1);
    printf("touch ok\n");
    return 0;
}

/* PM 服务：首次进入安装休眠保护钩子（只一次）；allow_sleep=0 时连接期间
 * 抑制自动关机、断开/恢复允许后释放。 */
static int test_pm(void)
{
    fixture_common();
    f_svc_mask = 31u; /* FS v2 + IPC + MEM + PROC + PM */
    f_svc_version = 2u;
    f_svc_corrupt = 0;
    g_pool = 0;
    f_pm_install_calls = 0;
    f_pm_inhibit_calls = 0;
    f_pm_release_calls = 0;
    f_cmd_ret = A7C_WIFI_OK;

    CHECK(mod_enter() == 1);
    CHECK(f_pm_install_calls == 1);
    /* 默认 allow_sleep=1：连接也不抑制自动关机 */
    CHECK(f_pm_inhibit_calls == 0 && f_pm_release_calls == 0);

    /* allow_sleep=0 且已连接：抑制 */
    f_allow_sleep = 0;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(f_pm_inhibit_calls == 1 && f_pm_release_calls == 0);

    /* 断开：释放 */
    f_snap.flags = A7C_WIFI_FLAG_ONLINE | A7C_WIFI_FLAG_PRESENT;
    snprintf(f_snap.job_name, sizeof(f_snap.job_name), "idle");
    snprintf(f_snap.job_state, sizeof(f_snap.job_state), "idle");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(f_pm_inhibit_calls == 1 && f_pm_release_calls == 1);

    /* connect 任务排队：提前抑制 */
    snprintf(f_snap.job_name, sizeof(f_snap.job_name), "connect");
    snprintf(f_snap.job_state, sizeof(f_snap.job_state), "queued");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(f_pm_inhibit_calls == 2 && f_pm_release_calls == 1);

    /* 连接成功且仍不允许休眠：保持抑制，不重复调用 */
    f_snap.flags = A7C_WIFI_FLAG_ONLINE | A7C_WIFI_FLAG_PRESENT |
                   A7C_WIFI_FLAG_CONNECTED;
    snprintf(f_snap.job_state, sizeof(f_snap.job_state), "done");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(f_pm_inhibit_calls == 2 && f_pm_release_calls == 1);

    /* 打开允许休眠：释放 */
    f_allow_sleep = 1;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(f_pm_inhibit_calls == 2 && f_pm_release_calls == 2);

    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    CHECK(mod_enter() == 1);
    CHECK(f_pm_install_calls == 1);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("pm ok\n");
    return 0;
}

/* 开关：后台服务启停（持久标记 + shutdown）与允许休眠（设置页 config set）。 */
static int test_actions_sw(void)
{
    fixture_common();
    f_svc_mask = 18u; /* IPC + PM：进入时不拉起/解压内嵌后端 */
    f_svc_version = 2u;
    f_svc_corrupt = 0;
    g_pool = 0;
    f_cmd_calls = 0;
    f_cmd_ret = A7C_WIFI_OK;
    f_spawn_calls = 0;
    f_last_cmd[0] = 0;
    f_alive_pid = 1234;
    CHECK(mod_enter() == 1);
    f_svc_mask = 31u; /* 开关需要 FS v2 + PROC */

    /* 首页下×4 进入设置页，行 0 允许休眠 OK -> config set allow_sleep 0 */
    for (int i = 0; i < 4; i++)
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< 设置") == 0);
    CHECK(strcmp(g_labels[LB_NAME(0)], "允许休眠") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 1);
    CHECK(strcmp(f_last_cmd, "config set allow_sleep 0") == 0);

    /* 回首页（选设置行）-> 上移到后台服务进入 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_LEFT) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi Shell") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_UP) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< 后台服务") == 0);
    CHECK(strcmp(g_labels[LB_NAME(0)], "后台服务") == 0);

    /* 运行中 -> OK 关闭：写禁用标记并请求 shutdown */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_daemon_disabled == 1);
    CHECK(f_daemon_off_writes == 1);
    CHECK(f_spawn_calls == 1);
    CHECK(strcmp(f_spawn_path, "/tmp/wifi_shell/wifi_shell") == 0);
    CHECK(strcmp(f_spawn_argv0, "wifi_shell") == 0);
    CHECK(strcmp(f_spawn_argv1, "shutdown") == 0);

    /* 已停止 -> OK 打开：清禁用标记并拉起 */
    f_snap.flags = A7C_WIFI_FLAG_PRESENT;
    f_alive_pid = 0;
    f_spawn_calls = 0;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_daemon_disabled == 0);
    CHECK(f_daemon_off_removes == 1);
    pump_fire(2u);
    CHECK(f_spawn_calls == 1);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("actions_sw ok\n");
    return 0;
}

/* 同步精简/缓存/旧后端回退：按页读取、去重 job、stat 缓存、退出不读。 */
static int test_sync(void)
{
    int rc;
    fixture_common();
    g_pool = 0;

    /* 首页：只读 status(含 jseq)/profiles/conf，不读 scan/job */
    CHECK(mod_enter() == 1);
    CHECK(g_pump_hook != 0);
    CHECK(f_read_status == 1 && f_read_job == 0);
    CHECK(f_read_scan == 0);
    CHECK(f_read_prof == 1 && f_read_conf == 1);
    /* 退出不再做无用全量同步，并摘除帧泵钩子 */
    rc = f_read_calls;
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    CHECK(f_read_calls == rc);
    CHECK(g_pump_hook == 0 && g_pump_del_calls == 1);

    /* 已保存网络页：导航只读 status+profiles，不读 scan/conf */
    fixture_common();
    CHECK(mod_enter() == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< 已保存网络") == 0);
    rc = f_read_calls;
    f_read_status = f_read_prof = f_read_conf = f_read_scan = 0;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(f_read_status == 1 && f_read_prof == 1);
    CHECK(f_read_conf == 0 && f_read_scan == 0);
    rc = f_read_calls;
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    CHECK(f_read_calls == rc);

    /* stat 缓存：size/mtime 未变时跳过 conf/profiles 读取，变化后重读 */
    fixture_common();
    f_stat_cache_mode = 1;
    CHECK(mod_enter() == 1);
    f_read_calls = 0;
    f_read_status = f_read_conf = f_read_prof = f_read_scan = 0;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(f_read_status == 1);
    CHECK(f_read_conf == 0 && f_read_prof == 0 && f_read_scan == 0);
    f_stat_mtime++;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(f_read_conf == 1 && f_read_prof == 1);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);

    /* 选中归一化：已保存数量归零后刷新/重绘自动夹紧，不残留悬空焦点 */
    fixture_common();
    CHECK(mod_enter() == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< 已保存网络") == 0);
    f_prof.count = 0u;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(strcmp(g_labels[LB_NAME(0)], "暂无已保存网络") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);

    /* 旧后端 status 无 jseq：回退读 state/job */
    fixture_common();
    f_legacy_no_jseq = 1;
    CHECK(mod_enter() == 1);
    CHECK(f_read_job >= 1);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("sync ok\n");
    return 0;
}

/* 页内定时刷新：扫描完成无需按键，FRAME_PUMP 节流轮询自动落焦点并重绘。 */
static int test_pump(void)
{
    fixture_common();
    f_scan.count = 0u; /* 无缓存结果 -> 进入网络页自动扫描一次 */
    g_pool = 0;
    CHECK(mod_enter() == 1);
    CHECK(g_pump_hook != 0);
    /* 首页空闲：连续 pump 不读文件 */
    {
        int rc = f_read_calls;
        pump_fire(30u);
        CHECK(f_read_calls == rc);
    }
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "< NET") == 0);
    CHECK(f_cmd_calls == 1 && strcmp(f_last_cmd, "scan") == 0);
    CHECK(strcmp(g_labels[LB_STAT(0)], "0 个结果") == 0);
    /* 模拟扫描完成：等待节流轮询自动推进，无需按键 */
    f_scan.count = 2u;
    f_snap.job_seq = 1u;
    snprintf(f_snap.job_name, sizeof(f_snap.job_name), "scan");
    snprintf(f_snap.job_state, sizeof(f_snap.job_state), "done");
    f_read_calls = 0;
    pump_fire(14u);
    CHECK(f_read_calls == 0);
    pump_fire(1u);
    CHECK(f_read_status >= 1 && f_read_scan >= 1);
    CHECK(strcmp(g_labels[LB_NAME(1)], "catkin") == 0);
    CHECK(strcmp(g_labels[LB_NAME(2)], "open") == 0);
    CHECK(g_panel_rect[PN_MARK][1] == 146); /* 焦点自动落到已连接 AP */
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    CHECK(g_pump_hook == 0 && g_pump_del_calls == 1);
    printf("pump ok\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    if (strcmp(argv[1], "normal") == 0)
        return test_normal();
    if (strcmp(argv[1], "pages") == 0)
        return test_pages();
    if (strcmp(argv[1], "embed") == 0)
        return test_embed();
    if (strcmp(argv[1], "autostart") == 0)
        return test_autostart();
    if (strcmp(argv[1], "boot") == 0)
        return test_boot();
    if (strcmp(argv[1], "restart_offline") == 0)
        return test_restart_offline();
    if (strcmp(argv[1], "fail_pool") == 0)
        return test_fail_pool();
    if (strcmp(argv[1], "fail_layer") == 0)
        return test_fail_layer();
    if (strcmp(argv[1], "fail_label") == 0)
        return test_fail_label();
    if (strcmp(argv[1], "fail_mem") == 0)
        return test_fail_mem();
    if (strcmp(argv[1], "nosvc") == 0)
        return test_nosvc();
    if (strcmp(argv[1], "partial") == 0)
        return test_partial();
    if (strcmp(argv[1], "lowver") == 0)
        return test_lowver();
    if (strcmp(argv[1], "corrupt") == 0)
        return test_corrupt();
    if (strcmp(argv[1], "invalid_port") == 0)
        return test_invalid_port();
    if (strcmp(argv[1], "pwd_edge") == 0)
        return test_pwd_edge();
    if (strcmp(argv[1], "touch") == 0)
        return test_touch();
    if (strcmp(argv[1], "pm") == 0)
        return test_pm();
    if (strcmp(argv[1], "actions_sw") == 0)
        return test_actions_sw();
    if (strcmp(argv[1], "sync") == 0)
        return test_sync();
    if (strcmp(argv[1], "pump") == 0)
        return test_pump();
    return 2;
}
