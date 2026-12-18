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
#include "../src/zvc_lang.h"

extern const A7cUiModule zvc_mod_wifi_shell;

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
static char g_labels[24][96];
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

void zvc_ui_panel_init_i(const ZvcUiLayer *ly, void *p, uint32_t x, uint32_t y,
                         uint32_t w, uint32_t h, ZvcUiColor c)
{
    (void)ly; (void)p; (void)x; (void)y; (void)w; (void)h; (void)c;
}

void zvc_ui_panel_color(void *p, ZvcUiColor c)
{
    (void)p; (void)c;
    g_panel_color_calls++;
}

void zvc_ui_panel_rect_i(void *p, uint32_t x, uint32_t y, uint32_t w,
                         uint32_t h)
{
    (void)p; (void)x; (void)y; (void)w; (void)h;
    g_panel_rect_calls++;
}

int zvc_ui_label_init_i(const ZvcUiLayer *ly, void *p, uint32_t x, uint32_t y,
                        uint32_t w, uint32_t h, uint32_t ha, const char *text,
                        const uint32_t *attr)
{
    (void)ly; (void)x; (void)y; (void)w; (void)h; (void)ha; (void)attr;
    int idx = label_index(p);
    if (g_fail_label || (g_label_fail_at >= 0 && g_label_init_calls == g_label_fail_at))
        return 0;
    g_label_init_calls++;
    if (idx >= 0 && idx < 24)
        snprintf(g_labels[idx], sizeof(g_labels[idx]), "%s", text ? text : "");
    return 1;
}

void zvc_ui_label_text(void *p, const char *text)
{
    int idx = label_index(p);
    g_label_text_calls++;
    if (idx >= 0 && idx < 24)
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
    case ZVC_TXT_BACK: return "BACK";
    default: return "?";
    }
}

static char g_dyn[64][96];
static uint32_t g_dyn_n;

uint32_t a7c_ui_title_register(const char *cn, const char *tw, const char *en)
{
    (void)tw; (void)en;
    for (uint32_t i = 0u; i < g_dyn_n; i++) {
        if (strcmp(g_dyn[i], cn ? cn : "") == 0)
            return 1000u + i;
    }
    if (g_dyn_n >= 64u)
        return A7C_UI_TITLE_FAIL;
    snprintf(g_dyn[g_dyn_n], sizeof(g_dyn[g_dyn_n]), "%s", cn ? cn : "");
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
static char f_active_port[8];
static char f_active_bind[20];
static int f_active_files;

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
    int n = snprintf(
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
        s->wpa_state, s->operstate, s->job_name, s->job_state, s->job_error,
        s->job_seq);
    return n;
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
                    "auto_reconnect=%d\n",
                    f_conf_port, f_conf_bind, f_wifi_mgmt, f_shell,
                    f_save_psk, f_auto_reconnect);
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

static int32_t fake_fs_stat(const char *path, A7cUiFsStat *out)
{
    (void)path;
    (void)out;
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
static const A7cUiIpcVt f_ipc_vt = {
    .send = fake_ipc_send,
    .poll = fake_ipc_poll,
    .status = fake_ipc_status,
};
static const A7cUiService f_svc_fs = {
    A7C_UI_SVC_FS, 1u, (uint32_t)sizeof(A7cUiService), 0u, &f_fs_vt,
};
static const A7cUiService f_svc_ipc = {
    A7C_UI_SVC_IPC, 1u, (uint32_t)sizeof(A7cUiService), 0u, &f_ipc_vt,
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

/* 服务注入状态：mask bit0=FS bit1=IPC；corrupt: 0 正常 1 reserved 2 size 3 vt。 */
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
        return &f_svc_fs;
    }
    if (id == A7C_UI_SVC_IPC && (f_svc_mask & 2u) &&
        min_version <= f_svc_version)
        return &f_svc_ipc;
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
    snprintf(f_active_port, sizeof(f_active_port), "7778");
    snprintf(f_active_bind, sizeof(f_active_bind), "0.0.0.0");
    f_active_files = 1;
    f_cmd_calls = 0;
    f_cmd_ret = A7C_WIFI_OK;
    f_last_cmd[0] = 0;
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

static int test_normal(void)
{
    int saved_calls;
    fixture_common();
    g_pool = 0;
    /* --- 进入：状态只读总览 --- */
    CHECK(mod_enter() == 1);
    CHECK(g_layer_new_calls == 1);
    CHECK(g_pool_alloc_calls == 1);
    CHECK(g_label_init_calls == 18);
    CHECK(g_mem_alloc_calls == 1 && g_mem_violations == 0);
    CHECK(g_layer_shown == 1u);
    CHECK(strcmp(g_labels[0], "Wi-Fi Shell") == 0);
    CHECK(strcmp(g_labels[1], "CONNECTED · catkin") == 0);
    CHECK(strcmp(g_labels[2], "STATUS") == 0);
    CHECK(strcmp(g_labels[3], "NET 2") == 0);
    CHECK(strcmp(g_labels[4], "操作") == 0);
    CHECK(strcmp(g_labels[5], "端口") == 0);
    CHECK(strcmp(g_labels[6], "功能") == 0);
    CHECK(strcmp(g_labels[7], "LINK") == 0);
    CHECK(strcmp(g_labels[8], "NET") == 0);
    CHECK(strcmp(g_labels[9], "IP") == 0);
    CHECK(strcmp(g_labels[10], "后台服务") == 0);
    CHECK(strcmp(g_labels[11], "JOB") == 0);
    CHECK(strcmp(g_labels[12], "CONNECTED") == 0);
    CHECK(strstr(g_labels[13], "catkin") != 0 &&
          strstr(g_labels[13], "-47 dBm") != 0);
    CHECK(strcmp(g_labels[14], "192.168.23.209/24") == 0);
    CHECK(strcmp(g_labels[15], "运行中 · 7778") == 0);
    CHECK(strcmp(g_labels[16], "IDLE") == 0);
    CHECK(strcmp(g_labels[17], "左右换页　MENU退出") == 0);
    CHECK(f_cmd_calls == 0);

    /* 状态页只读：上下/OK 均不下发命令 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_UP) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 0 && g_mem_alloc_calls == 1);

    /* 任务进行中/错误：状态行与提示条同步 */
    snprintf(f_snap.job_name, sizeof(f_snap.job_name), "disconnect");
    snprintf(f_snap.job_state, sizeof(f_snap.job_state), "queued");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DIAL) == 1);
    CHECK(strcmp(g_labels[17], "DISCONNECTING") == 0);
    CHECK(strstr(g_labels[16], "DISCONNECTING") != 0);
    snprintf(f_snap.job_state, sizeof(f_snap.job_state), "error");
    snprintf(f_snap.job_error, sizeof(f_snap.job_error),
             "external_supplicant");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DIAL) == 1);
    CHECK(strcmp(g_labels[17], "ERR_EXT") == 0);
    f_snap.job_state[0] = 0;
    f_snap.job_error[0] = 0;

    /* 网络页：列表/已连接/开放/加密标注 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[7], "catkin") == 0);
    CHECK(strcmp(g_labels[12], "-47 dBm · CONNECTED") == 0);
    CHECK(strcmp(g_labels[8], "open") == 0);
    CHECK(strcmp(g_labels[13], "-71 dBm · 开放") == 0);
    CHECK(strcmp(g_labels[17], "HINT_SCAN") == 0);

    /* 已保存 AP / 开放 AP 可连接 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 1 && strcmp(f_last_cmd, "connect catkin") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 2 && strcmp(f_last_cmd, "connect open") == 0);

    /* 加密未保存：本地拦截 */
    f_scan.items[1].flags = A7C_WIFI_SCAN_SECURED;
    saved_calls = f_cmd_calls;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls);
    CHECK(strcmp(g_labels[17], "NEED_PSK") == 0);
    f_scan.items[1].flags = 0u;

    /* 任务忙：拒绝新命令 */
    snprintf(f_snap.job_name, sizeof(f_snap.job_name), "scan");
    snprintf(f_snap.job_state, sizeof(f_snap.job_state), "running");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls);
    CHECK(strcmp(g_labels[17], "BUSY") == 0);
    f_snap.job_state[0] = 0;

    /* 空列表：提示按 OK 扫描 */
    f_scan.count = 0u;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(strcmp(g_labels[7], "NO_RESULTS") == 0);
    CHECK(strcmp(g_labels[17], "按 OK 扫描附近网络") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls + 1 && strcmp(f_last_cmd, "scan") == 0);
    f_scan.count = 2u;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);

    /* 操作页 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1); /* tab2 */
    CHECK(strcmp(g_labels[7], "扫描网络") == 0);
    CHECK(strcmp(g_labels[12], "2 个结果") == 0);
    CHECK(strcmp(g_labels[8], "DISCONNECT") == 0);
    CHECK(strcmp(g_labels[13], "catkin") == 0);
    CHECK(strcmp(g_labels[9], "REFRESH") == 0);
    CHECK(strcmp(g_labels[17], "上下选择　OK执行　左右换页") == 0);
    saved_calls = f_cmd_calls;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls + 1 && strcmp(f_last_cmd, "scan") == 0);
    CHECK(strcmp(g_labels[7], "catkin") == 0); /* 自动切到网络页 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls + 2 &&
          strcmp(f_last_cmd, "disconnect") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls + 2); /* 刷新不发命令 */

    /* 端口页：编辑 5 位（前导 0 原样提交，后端归一化） */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1); /* tab3 */
    CHECK(strcmp(g_labels[1], "运行中 · 7778") == 0);
    CHECK(strcmp(g_labels[7], "Shell 端口") == 0);
    CHECK(strcmp(g_labels[12], "7778") == 0);
    CHECK(strcmp(g_labels[8], "监听范围") == 0);
    CHECK(strcmp(g_labels[13], "全部网络") == 0);
    CHECK(strcmp(g_labels[9], "重启后台") == 0);
    CHECK(strcmp(g_labels[14], "应用配置") == 0);
    CHECK(strcmp(g_labels[17], "上下选择　OK编辑/切换　左右换页") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1); /* 编辑 */
    CHECK(strcmp(g_labels[12], "0777[8]") == 0);
    CHECK(strcmp(g_labels[17], "左右选位　上下改数　OK保存　MENU取消") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_LEFT) == 1);
    CHECK(strcmp(g_labels[12], "077[7]8") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_UP) == 1);
    CHECK(strcmp(g_labels[12], "077[8]8") == 0);
    snprintf(f_conf_port, sizeof(f_conf_port), "7788"); /* 模拟后端归一化 */
    saved_calls = f_cmd_calls;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls + 1 &&
          strcmp(f_last_cmd, "config set port 07788") == 0);
    CHECK(strcmp(g_labels[12], "7788") == 0);
    CHECK(strcmp(g_labels[17], "已保存　重启后台后生效") == 0);

    /* 监听范围切换 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    saved_calls = f_cmd_calls;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls + 1 &&
          strcmp(f_last_cmd, "config set bind 127.0.0.1") == 0);
    snprintf(f_conf_bind, sizeof(f_conf_bind), "127.0.0.1");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(strcmp(g_labels[13], "仅本机") == 0);
    CHECK(strcmp(g_labels[17], "已保存　重启后台后生效") == 0);

    /* 重启后台并等待生效 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    saved_calls = f_cmd_calls;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls + 1 && strcmp(f_last_cmd, "restart") == 0);
    snprintf(f_active_port, sizeof(f_active_port), "7788");
    snprintf(f_active_bind, sizeof(f_active_bind), "127.0.0.1");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(strcmp(g_labels[1], "运行中 · 7788") == 0);
    CHECK(strcmp(g_labels[17], "上下选择　OK编辑/切换　左右换页") == 0);

    /* 功能开关页 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1); /* tab4 */
    CHECK(strcmp(g_labels[7], "Wi-Fi 管理") == 0);
    CHECK(strcmp(g_labels[12], "开") == 0);
    CHECK(strcmp(g_labels[8], "Shell 命令") == 0);
    CHECK(strcmp(g_labels[13], "开") == 0);
    CHECK(strcmp(g_labels[9], "保存密码") == 0);
    CHECK(strcmp(g_labels[14], "开") == 0);
    CHECK(strcmp(g_labels[10], "自动重连") == 0);
    CHECK(strcmp(g_labels[15], "关") == 0);
    CHECK(strcmp(g_labels[17], "上下选择　OK切换　左右换页") == 0);

    saved_calls = f_cmd_calls;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls + 1 &&
          strcmp(f_last_cmd, "config set wifi_mgmt 0") == 0);
    CHECK(strcmp(g_labels[17], "SAVED") == 0);
    f_wifi_mgmt = 0;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);
    CHECK(strcmp(g_labels[12], "关") == 0);

    /* Wi-Fi 管理关闭时，网络/操作页本地拦截 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_LEFT) == 1); /* port */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_LEFT) == 1); /* actions */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_LEFT) == 1); /* network */
    saved_calls = f_cmd_calls;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls);
    CHECK(strcmp(g_labels[17], "Wi-Fi 管理已关闭") == 0);

    /* 其余开关命令 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1); /* feat */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(f_last_cmd, "config set shell 0") == 0);
    f_shell = 0;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(f_last_cmd, "config set save_psk 0") == 0);
    f_save_psk = 0;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(f_last_cmd, "config set auto_reconnect 1") == 0);
    f_auto_reconnect = 1;

    /* 离线：状态页显示停止态，网络页不下发 */
    f_snap.flags = 0u;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_LEFT) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_LEFT) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_LEFT) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_LEFT) == 1); /* status */
    CHECK(strcmp(g_labels[1], "STOPPED") == 0);
    CHECK(strcmp(g_labels[12], "STOPPED") == 0);
    CHECK(strcmp(g_labels[15], "STOPPED") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    f_wifi_mgmt = 1;
    saved_calls = f_cmd_calls;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls);
    CHECK(strcmp(g_labels[17], "STOPPED") == 0);
    f_snap.flags = A7C_WIFI_FLAG_ONLINE | A7C_WIFI_FLAG_PRESENT |
                   A7C_WIFI_FLAG_CONNECTED;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_REFRESH) == 1);

    /* 命令投递失败路径 */
    f_cmd_ret = A7C_WIFI_ERR_DAEMON;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[17], "CMD_FAIL") == 0);
    f_cmd_ret = A7C_WIFI_OK;

    /* 未映射键放行 */
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_BACK) == 0);

    /* --- 反复 enter/leave：控件池/层仅建一次，会话清零 --- */
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    CHECK(g_layer_shown == 0u);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 0);
    zvc_mod_wifi_shell.draw(g_ui); /* 未进入时 draw 安全空操作 */
    for (int i = 0; i < 4; i++) {
        int shown = g_layer_show_calls;
        int hidden = g_layer_hide_calls;
        CHECK(mod_enter() == 1);
        CHECK(g_layer_show_calls == shown + 1);
        CHECK(strcmp(g_labels[7], "LINK") == 0); /* 复位到状态页 */
        CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
        CHECK(g_layer_hide_calls == hidden + 1);
    }
    CHECK(g_pool_alloc_calls == 1);
    CHECK(g_layer_new_calls == 1);
    CHECK(g_label_init_calls == 18);
    CHECK(g_mem_alloc_calls == 5);
    CHECK(g_mem_violations == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7); /* 幂等 */
    printf("normal ok\n");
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
    CHECK(strcmp(g_labels[1], "STOPPED") == 0);
    CHECK(strcmp(g_labels[12], "STOPPED") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[7], "STOPPED") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 0);
    CHECK(strcmp(g_labels[17], "STOPPED") == 0);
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
    CHECK(strcmp(g_labels[1], "CONNECTED · catkin") == 0);
    CHECK(strstr(g_labels[13], "catkin") != 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1); /* 状态页只读 */
    CHECK(f_cmd_calls == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[7], "catkin") == 0);
    CHECK(strstr(g_labels[12], "CONNECTED") != 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 0);
    CHECK(strcmp(g_labels[17], "CMD_FAIL") == 0);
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
    CHECK(strcmp(g_labels[1], "STOPPED") == 0);
    CHECK(strcmp(g_labels[12], "STOPPED") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 0);
    CHECK(strcmp(g_labels[17], "STOPPED") == 0);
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
        CHECK(strcmp(g_labels[1], "STOPPED") == 0);
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
        CHECK(f_cmd_calls == 0);
        CHECK(strcmp(g_labels[17], "STOPPED") == 0);
        CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    }
    printf("corrupt ok\n");
    return 0;
}

/* 端口合法性：>65535 被拦截并保持编辑态；改位后可保存（5 位含前导 0）。 */
static int test_invalid_port(void)
{
    int saved_calls;
    fixture_common();
    g_pool = 0;
    snprintf(f_conf_port, sizeof(f_conf_port), "99999");
    snprintf(f_active_port, sizeof(f_active_port), "99999");
    CHECK(mod_enter() == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(strcmp(g_labels[12], "99999") == 0);
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[12], "9999[9]") == 0);
    saved_calls = f_cmd_calls;
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls);
    CHECK(strcmp(g_labels[17], "端口需为 1-65535") == 0);
    CHECK(strcmp(g_labels[12], "9999[9]") == 0); /* 仍处编辑态 */
    for (int i = 0; i < 4; i++)
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_LEFT) == 1);
    for (int i = 0; i < 4; i++)
        CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(strcmp(g_labels[12], "[5]9999") == 0);
    CHECK(strcmp(g_labels[17], "左右选位　上下改数　OK保存　MENU取消") == 0);
    snprintf(f_conf_port, sizeof(f_conf_port), "59999");
    CHECK(zvc_mod_wifi_shell.action(g_ui, ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == saved_calls + 1 &&
          strcmp(f_last_cmd, "config set port 59999") == 0);
    CHECK(strcmp(g_labels[12], "59999") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("invalid_port ok\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    if (strcmp(argv[1], "normal") == 0)
        return test_normal();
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
    return 2;
}
