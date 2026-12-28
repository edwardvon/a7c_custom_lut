/* wsh_lite_host_test.c -- wifi_shell_lite 独立模块主机单测（无 libc 模块侧 fake 宿主）
 *
 * 编译 src/mods/wifi_shell_lite/{ui_wsh.c,wifi_snap.c,wifi_embed.c} + 本文件，
 * 覆盖：单页三行渲染/wifi_mgmt=0 不受限、启停异步状态机、端口紧凑键盘、
 * 开机自启在线/离线保留未知键、boot 延迟启动。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "../src/ui_core/a7c_ui_mod.h"
#include "../src/mods/wifi_shell_lite/wifi_snap.h"
#include "../src/mods/wifi_shell_lite/wifi_embed.h"
#include "embedded_backend.h"
#include "../src/zvc_lang.h"

extern const A7cUiModule zvc_mod_wifi_shell_lite;
extern int32_t a7c_mod_init(void);

/* 布局与本模块 ui_wsh.c 一致。 */
#define LB_TITLE 0
#define LB_META 1
#define LB_BAR 2
#define LB_RN(i) (3 + (int)(i))
#define LB_RV(i) (6 + (int)(i))
#define LB_INPUT 9
#define LB_KEY0 10
#define PN_ROW0 3
#define PN_ROW1 4
#define PN_ROW2 5
#define PN_MARK 8

#define CHECK(cond) do { \
    if (!(cond)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static void *g_pool;
static uint32_t g_pool_bytes;
static uint8_t g_layer_shown;
static char g_labels[32][96];
static int16_t g_panel_rect[16][4];
static ZvcUiColor g_panel_color[16];
static int g_label_init_calls;
static int g_panel_rect_calls;
static int g_fail_label;
static int g_fail_pool;
static int g_fail_hook;
static int g_layer_show_calls;

static ZvcUi *const g_ui = (ZvcUi *)0x1234;

static int panel_index(const void *p)
{
    uintptr_t off = (uintptr_t)p - (uintptr_t)g_pool;
    if (!g_pool || (uintptr_t)p < (uintptr_t)g_pool)
        return -1;
    return (int)(off / 0x200u);
}

static int label_index(const void *p)
{
    uintptr_t base = (uintptr_t)g_pool +
                     (uintptr_t)zvc_mod_wifi_shell_lite.panel_budget * 0x200u;
    uintptr_t off = (uintptr_t)p - base;
    if (!g_pool || (uintptr_t)p < base)
        return -1;
    return (int)(off / 0x400u);
}

void *zvc_ui_pool(ZvcUi *ui, uint32_t bytes)
{
    (void)ui;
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
    g_layer_shown = 0u;
}

void zvc_ui_panel_init_i(const ZvcUiLayer *ly, void *p, uint32_t x, uint32_t y,
                         uint32_t w, uint32_t h, ZvcUiColor c)
{
    int idx;
    (void)ly;
    idx = panel_index(p);
    if (idx >= 0 && idx < 16) {
        g_panel_rect[idx][0] = (int16_t)x;
        g_panel_rect[idx][1] = (int16_t)y;
        g_panel_rect[idx][2] = (int16_t)w;
        g_panel_rect[idx][3] = (int16_t)h;
        g_panel_color[idx] = c;
    }
}

void zvc_ui_panel_color(void *p, ZvcUiColor c)
{
    int idx = panel_index(p);
    if (idx >= 0 && idx < 16)
        g_panel_color[idx] = c;
}

void zvc_ui_panel_rect_i(void *p, uint32_t x, uint32_t y, uint32_t w,
                         uint32_t h)
{
    int idx = panel_index(p);
    if (idx >= 0 && idx < 16) {
        g_panel_rect[idx][0] = (int16_t)x;
        g_panel_rect[idx][1] = (int16_t)y;
        g_panel_rect[idx][2] = (int16_t)w;
        g_panel_rect[idx][3] = (int16_t)h;
    }
    g_panel_rect_calls++;
}

int zvc_ui_label_init_i(const ZvcUiLayer *ly, void *p, uint32_t x, uint32_t y,
                        uint32_t w, uint32_t h, uint32_t ha, const char *text,
                        const uint32_t *attr)
{
    int idx;
    (void)ly;
    (void)ha;
    (void)attr;
    if (g_fail_label)
        return 0;
    g_label_init_calls++;
    idx = label_index(p);
    if (idx >= 0 && idx < 32)
        snprintf(g_labels[idx], sizeof(g_labels[idx]), "%s", text ? text : "");
    (void)x; (void)y; (void)w; (void)h;
    return 1;
}

void zvc_ui_label_text(void *p, const char *text)
{
    int idx = label_index(p);
    if (idx >= 0 && idx < 32)
        snprintf(g_labels[idx], sizeof(g_labels[idx]), "%s", text ? text : "");
}

static uint8_t g_arena[16384];
static uint32_t g_arena_used;

void *a7c_ui_mem_alloc(uint32_t bytes, uint32_t align)
{
    uint32_t off;
    if (!bytes || align == 0)
        return 0;
    off = (g_arena_used + align - 1u) & ~(align - 1u);
    if (off + bytes > sizeof(g_arena))
        return 0;
    g_arena_used = off + bytes;
    return g_arena + off;
}

const char *a7c_ui_text(uint32_t id)
{
    switch (id) {
    case ZVC_TXT_WIFI: return "WIFI";
    case ZVC_TXT_WIFI_STOPPED: return "STOPPED";
    case ZVC_TXT_WIFI_CMD_FAIL: return "CMD_FAIL";
    default: return "?";
    }
}

uint32_t a7c_ui_title_register(const char *txt)
{
    (void)txt;
    return 1000u;
}

static void *g_touch_hook;
static uint32_t g_touch_arg;
static void *g_pump_hook;

int32_t a7c_ui_hook_add(uint32_t kind, void *fn, uint32_t arg)
{
    if (!fn || g_fail_hook)
        return -1;
    if (kind == A7C_HOOK_TOUCH) {
        g_touch_hook = fn;
        g_touch_arg = arg;
        return 0;
    }
    if (kind == A7C_HOOK_FRAME_PUMP) {
        g_pump_hook = fn;
        return 0;
    }
    return -1;
}

int32_t a7c_ui_hook_del(uint32_t kind, void *fn)
{
    if (kind == A7C_HOOK_TOUCH) {
        if (g_touch_hook == fn)
            g_touch_hook = 0;
        return 0;
    }
    if (kind == A7C_HOOK_FRAME_PUMP) {
        if (g_pump_hook != fn)
            return -1;
        g_pump_hook = 0;
        return 0;
    }
    return -1;
}

static void pump_fire(uint32_t ticks)
{
    for (uint32_t i = 0u; i < ticks; i++) {
        void *fn = g_pump_hook;
        if (!fn)
            return;
        ((void (*)(void))fn)();
    }
}

static int32_t touch_fire(uint32_t phase, int16_t x, int16_t y)
{
    A7cUiTouchFn fn = (A7cUiTouchFn)g_touch_hook;
    ZvcUiTouchEvent ev;
    if (!fn)
        return 0;
    ev.phase = phase;
    ev.x = x;
    ev.y = y;
    ev.sx = x;
    ev.sy = y;
    ev.flags = 0u;
    return fn(&ev, g_touch_arg);
}

static void touch_tap(int16_t x, int16_t y)
{
    (void)touch_fire(ZVC_UI_TOUCH_DOWN, x, y);
    (void)touch_fire(ZVC_UI_TOUCH_UP, x, y);
}

/* ---------------- fake 通用服务 ---------------- */
static A7cWifiSnap f_snap;
static char f_conf_port[8];
static char f_conf_bind[20];
static int f_wifi_mgmt;
static int f_autostart;
static int f_daemon_disabled;
static int f_daemon_off_writes;
static int f_daemon_off_removes;
static char f_active_port[8];
static int f_active_files;
static char f_conf_extra[128];
static char f_conf_written[1024];
static int f_cmd_calls;
static int f_cmd_ret;
static char f_last_cmd[128];
static uint8_t f_deploy_bin[100000];
static uint32_t f_deploy_size;
static char f_marker[96];
static char f_pidfile[24];
static int f_replace_calls, f_spawn_calls;
static char f_spawn_argv0[32];
static char f_spawn_argv1[32];
static uint8_t f_ws_buf[100000];
static int f_ws_active;
static int f_pm_install_calls;
static uint32_t f_svc_mask;
static uint32_t f_svc_version;

static int f_build_status(char *b, size_t cap)
{
    const A7cWifiSnap *s = &f_snap;
    return snprintf(
        b, cap,
        "{\"schema\":%u,\"seq\":%u,\"updated_ms\":0,"
        "\"daemon\":{\"running\":%s,\"pid\":1234,\"port\":7778},"
        "\"job\":{\"name\":\"\",\"state\":\"idle\",\"error\":\"\","
        "\"jseq\":0,\"seq\":%u}}",
        s->schema, s->seq,
        (s->flags & A7C_WIFI_FLAG_ONLINE) ? "true" : "false", s->seq);
}

static int f_build_conf(char *b, size_t cap)
{
    return snprintf(b, cap,
                    "port=%s\nbind=%s\nwifi_mgmt=%d\nshell=1\nsave_psk=1\n"
                    "auto_reconnect=0\nallow_sleep=1\nautostart=%d\n%s",
                    f_conf_port, f_conf_bind, f_wifi_mgmt, f_autostart,
                    f_conf_extra);
}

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
    return A7C_UI_FS_ERR_NOTFOUND;
}

static int32_t fake_fs_read(const char *path, uint32_t off, void *buf,
                            uint32_t cap, uint32_t *out_len)
{
    char tmp[4096];
    int n = -1;
    uint32_t len;
    if (!path || !buf || !out_len || cap == 0u)
        return A7C_UI_FS_ERR_ARG;
    if (strcmp(path, "/tmp/wifi_shell/state/status") == 0)
        n = f_build_status(tmp, sizeof tmp);
    else if (strcmp(path, "/tmp/wifi_shell/wifi_shell.conf") == 0)
        n = f_build_conf(tmp, sizeof tmp);
    else if (f_active_files &&
             strcmp(path, "/tmp/wifi_shell/wifi_shell.port") == 0)
        n = snprintf(tmp, sizeof tmp, "%s\n", f_active_port);
    else if (f_active_files &&
             strcmp(path, "/tmp/wifi_shell/wifi_shell.bind") == 0)
        n = snprintf(tmp, sizeof tmp, "0.0.0.0\n");
    else if (strcmp(path, "/tmp/wifi_shell/wifi_shell.pid") == 0) {
        n = snprintf(tmp, sizeof tmp, "%s", f_pidfile);
    } else if (strcmp(path, "/tmp/wifi_shell/.backend_ver") == 0) {
        n = snprintf(tmp, sizeof tmp, "%s", f_marker);
    } else
        return A7C_UI_FS_ERR_NOTFOUND;
    if (n < 0)
        return A7C_UI_FS_ERR_IO;
    len = (uint32_t)n;
    if (off >= len) {
        *out_len = 0u;
        return A7C_UI_FS_OK;
    }
    if (len - off > cap)
        len = off + cap;
    memcpy(buf, tmp + off, len - off);
    *out_len = len - off;
    return A7C_UI_FS_OK;
}

static int32_t fake_fs2_write(const char *path, const void *buf, uint32_t len)
{
    if (!path || !buf)
        return A7C_UI_FS_ERR_ARG;
    if (strcmp(path, "/tmp/wifi_shell/wifi_shell.conf") == 0) {
        char t[1024];
        uint32_t n = len < sizeof t - 1u ? len : (uint32_t)sizeof t - 1u;
        const char *q;
        memcpy(t, buf, n);
        t[n] = 0;
        snprintf(f_conf_written, sizeof(f_conf_written), "%s", t);
        q = strstr(t, "autostart=");
        if (q)
            f_autostart = (q[10] == '1') ? 1 : 0;
        return A7C_UI_FS_OK;
    }
    if (strcmp(path, "/tmp/wifi_shell/wifi_shell") == 0) {
        if (len <= sizeof f_deploy_bin) {
            memcpy(f_deploy_bin, buf, len);
            f_deploy_size = len;
        }
        return A7C_UI_FS_OK;
    }
    if (strcmp(path, "/tmp/wifi_shell/.backend_ver") == 0) {
        uint32_t n = len < sizeof f_marker - 1u ? len : (uint32_t)sizeof f_marker - 1u;
        memcpy(f_marker, buf, n);
        f_marker[n] = 0;
        return A7C_UI_FS_OK;
    }
    if (strcmp(path, "/tmp/wifi_shell/state/daemon_off") == 0) {
        f_daemon_disabled = 1;
        f_daemon_off_writes++;
        return A7C_UI_FS_OK;
    }
    return A7C_UI_FS_OK;
}

static int32_t fake_fs2_remove(const char *path)
{
    if (strcmp(path, "/tmp/wifi_shell/state/daemon_off") == 0) {
        if (f_daemon_disabled)
            f_daemon_off_removes++;
        f_daemon_disabled = 0;
        return A7C_UI_FS_OK;
    }
    return A7C_UI_FS_OK;
}

static int32_t fake_fs2_replace(const char *path, const char *tmp,
                                const void *buf, uint32_t len)
{
    (void)tmp;
    if (strcmp(path, "/tmp/wifi_shell/wifi_shell.conf") == 0)
        return fake_fs2_write(path, buf, len);
    if (len == WIFI_EMBED_RAW_SIZE && sizeof f_ws_buf >= len) {
        memcpy(f_ws_buf, buf, len);
        f_replace_calls++;
        f_deploy_size = len;
        memcpy(f_deploy_bin, buf, len < sizeof f_deploy_bin ? len : sizeof f_deploy_bin);
    }
    return A7C_UI_FS_OK;
}

static int32_t fake_fs2_mkdir(const char *path)
{
    (void)path;
    return A7C_UI_FS_OK;
}

static int32_t fake_fs2_sync_dir(const char *path)
{
    (void)path;
    return A7C_UI_FS_OK;
}

static int32_t fake_ipc_send(uint32_t chan, const void *req, uint32_t len)
{
    char tmp[256];
    uint32_t n;
    (void)chan;
    if (f_cmd_ret != A7C_WIFI_OK)
        return A7C_UI_IPC_ERR_DOWN;
    f_cmd_calls++;
    n = len < sizeof tmp - 1u ? len : (uint32_t)sizeof tmp - 1u;
    memcpy(tmp, req, n);
    tmp[n] = 0;
    while (n > 0u && (tmp[n - 1u] == '\n' || tmp[n - 1u] == '\r' || tmp[n - 1u] == ' '))
        tmp[--n] = 0;
    snprintf(f_last_cmd, sizeof(f_last_cmd), "%s", tmp);
    if (strncmp(tmp, "config set port ", 16) == 0)
        snprintf(f_conf_port, sizeof(f_conf_port), "%s", tmp + 16);
    if (strncmp(tmp, "config set autostart ", 21) == 0)
        f_autostart = (tmp[21] == '1') ? 1 : 0;
    return A7C_UI_IPC_OK;
}

static int32_t fake_ipc_poll(uint32_t chan, void *reply, uint32_t cap,
                             uint32_t *out_len)
{
    (void)chan; (void)reply; (void)cap;
    if (out_len)
        *out_len = 0u;
    return A7C_UI_IPC_ERR_DOWN;
}

static int32_t fake_ipc_status(uint32_t chan, uint32_t *flags, uint32_t *seq)
{
    (void)chan;
    if (flags)
        *flags = 0u;
    if (seq)
        *seq = 0u;
    return A7C_UI_IPC_OK;
}

static void *fake_ws_alloc(uint32_t bytes)
{
    if (bytes > sizeof f_ws_buf)
        return 0;
    f_ws_active = 1;
    return f_ws_buf;
}

static void fake_ws_free(void *p, uint32_t bytes)
{
    (void)p;
    (void)bytes;
    f_ws_active = 0;
}

static int f_spawn_effect;
static int f_spawn_ret;

static int32_t fake_proc_spawn(const char *path, const char *const *argv,
                               const char *const *envp, int32_t *out_pid)
{
    (void)path;
    (void)envp;
    f_spawn_calls++;
    snprintf(f_spawn_argv0, sizeof f_spawn_argv0, "%s",
             argv && argv[0] ? argv[0] : "");
    snprintf(f_spawn_argv1, sizeof f_spawn_argv1, "%s",
             argv && argv[1] ? argv[1] : "");
    if (f_spawn_ret != A7C_UI_PROC_OK)
        return f_spawn_ret;
    if (f_spawn_effect) {
        if (strcmp(f_spawn_argv1, "run") == 0) {
            f_snap.flags |= A7C_WIFI_FLAG_ONLINE;
            f_snap.seq++;
        } else if (strcmp(f_spawn_argv1, "shutdown") == 0) {
            f_snap.flags &= ~A7C_WIFI_FLAG_ONLINE;
            f_snap.seq++;
        }
    }
    if (out_pid)
        *out_pid = 4321;
    return A7C_UI_PROC_OK;
}

static int32_t fake_proc_alive(int32_t pid)
{
    return pid == 1234 ? 1 : 0;
}

static int32_t fake_proc_kill(int32_t pid, int32_t sig)
{
    (void)pid; (void)sig;
    return 0;
}

static int32_t fake_proc_chmod(const char *path, uint32_t mode)
{
    (void)path; (void)mode;
    return A7C_UI_PROC_OK;
}

static int32_t fake_pm_guard(void)
{
    f_pm_install_calls++;
    return A7C_UI_PM_OK;
}

static int32_t fake_pm_other(void)
{
    return A7C_UI_PM_OK;
}

static const A7cUiFsVt g_fs_vt = {
    fake_fs_stat, 0, fake_fs_read
};
static const A7cUiFsV2Vt g_fs2_vt = {
    fake_fs_stat, 0, fake_fs_read,
    fake_fs2_write, fake_fs2_remove, fake_fs2_replace,
    fake_fs2_mkdir, fake_fs2_sync_dir
};
static const A7cUiIpcVt g_ipc_vt = {
    fake_ipc_send, fake_ipc_poll, fake_ipc_status
};
static const A7cUiMemVt g_mem_vt = {
    fake_ws_alloc, fake_ws_free, 0, 0, 0, 0
};
static const A7cUiProcVt g_proc_vt = {
    fake_proc_spawn, fake_proc_alive, fake_proc_kill, fake_proc_chmod
};
static const A7cUiPmVt g_pm_vt = {
    fake_pm_guard, fake_pm_other, fake_pm_other
};

const A7cUiService *a7c_ui_service_get(uint32_t id, uint32_t minv)
{
    static A7cUiService s;
    const void *vt = 0;
    if (id == A7C_UI_SVC_FS) {
        if (!(f_svc_mask & (1u << 0)))
            return 0;
        vt = f_svc_version >= 2u ? (const void *)&g_fs2_vt : (const void *)&g_fs_vt;
    } else if (id == A7C_UI_SVC_IPC) {
        if (!(f_svc_mask & (1u << 1)))
            return 0;
        vt = &g_ipc_vt;
    } else if (id == A7C_UI_SVC_MEM) {
        if (!(f_svc_mask & (1u << 2)))
            return 0;
        vt = &g_mem_vt;
    } else if (id == A7C_UI_SVC_PROC) {
        if (!(f_svc_mask & (1u << 3)))
            return 0;
        vt = &g_proc_vt;
    } else if (id == A7C_UI_SVC_PM) {
        if (!(f_svc_mask & (1u << 4)))
            return 0;
        vt = &g_pm_vt;
    } else {
        return 0;
    }
    if ((id == A7C_UI_SVC_FS && f_svc_version < minv) ||
        (id != A7C_UI_SVC_FS && minv > 1u))
        return 0;
    s.id = id;
    s.version = (id == A7C_UI_SVC_FS) ? f_svc_version : 1u;
    s.size = sizeof(A7cUiService);
    s.reserved = 0u;
    s.vt = vt;
    return &s;
}

static void fixture_common(void)
{
    memset(&f_snap, 0, sizeof f_snap);
    f_snap.schema = 1u;
    f_snap.seq = 41u;
    f_snap.flags = 0u; /* 离线，daemon 未运行 */
    snprintf(f_conf_port, sizeof f_conf_port, "7778");
    snprintf(f_conf_bind, sizeof f_conf_bind, "0.0.0.0");
    f_wifi_mgmt = 0; /* 故意关闭 Wi-Fi 管理：lite 不受其约束 */
    f_autostart = 0;
    f_daemon_disabled = 0;
    f_daemon_off_writes = f_daemon_off_removes = 0;
    f_active_port[0] = 0;
    f_active_files = 0;
    f_conf_extra[0] = 0;
    f_conf_written[0] = 0;
    f_cmd_calls = 0;
    f_cmd_ret = A7C_WIFI_OK;
    f_last_cmd[0] = 0;
    f_deploy_size = 0;
    f_marker[0] = 0;
    f_pidfile[0] = 0;
    f_replace_calls = f_spawn_calls = 0;
    f_spawn_effect = 1;
    f_spawn_ret = A7C_UI_PROC_OK;
    f_spawn_argv0[0] = f_spawn_argv1[0] = 0;
    memset(g_panel_color, 0, sizeof g_panel_color);
    f_ws_active = 0;
    f_pm_install_calls = 0;
    f_svc_mask = 0x1fu;
    f_svc_version = 2u;
    g_touch_hook = 0;
    g_pump_hook = 0;
    g_fail_hook = 0;
    g_fail_label = 0;
    g_fail_pool = 0;
    g_touch_arg = 0u;
}

static int mod_enter(void)
{
    return zvc_mod_wifi_shell_lite.enter
               ? zvc_mod_wifi_shell_lite.enter(g_ui, 0u)
               : 0;
}

static int mod_leave(void)
{
    return zvc_mod_wifi_shell_lite.leave
               ? zvc_mod_wifi_shell_lite.leave(g_ui)
               : 0;
}

static int32_t act(ZvcUiKey key)
{
    return zvc_mod_wifi_shell_lite.action
               ? zvc_mod_wifi_shell_lite.action(g_ui, key)
               : 0;
}

static int color_eq(ZvcUiColor c, ZvcUiColor w)
{
    return c.r == w.r && c.g == w.g && c.b == w.b && c.a == w.a;
}

static void tap_key(uint32_t row, uint32_t col)
{
    int16_t x, y;
    if (row < 4u) {
        x = (int16_t)(20 + col * 200 + 100);
        y = (int16_t)(116 + row * 58 + 25);
    } else {
        x = (int16_t)(col ? 20 + 294 + 12 + 147 : 20 + 147);
        y = (int16_t)(348 + 25);
    }
    touch_tap(x, y);
}

/* ---------------- 用例 ---------------- */
static int case_normal(void)
{
    fixture_common();
    CHECK(mod_enter() == 1);
    CHECK(g_layer_shown == 1u);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi Shell") == 0);
    CHECK(strcmp(g_labels[LB_RN(0)], "后台服务") == 0);
    CHECK(strcmp(g_labels[LB_RV(0)], "已停止") == 0);
    CHECK(strcmp(g_labels[LB_RN(1)], "Shell 端口") == 0);
    CHECK(strcmp(g_labels[LB_RV(1)], "7778") == 0);
    CHECK(strcmp(g_labels[LB_RN(2)], "开机自启") == 0);
    CHECK(strcmp(g_labels[LB_RV(2)], "关") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "上下选择　OK切换/编辑　MENU退出") == 0);
    CHECK(g_panel_rect[PN_MARK][1] == 80);
    CHECK(color_eq(g_panel_color[PN_ROW0], ZVC_UI_COLOR_ROW_BG));
    CHECK(color_eq(g_panel_color[PN_ROW1], ZVC_UI_COLOR_ROW_BG));
    CHECK(color_eq(g_panel_color[PN_ROW2], ZVC_UI_COLOR_ROW_BG));
    /* 模块预算与行选择 */
    CHECK(zvc_mod_wifi_shell_lite.panel_budget == 9u);
    CHECK(zvc_mod_wifi_shell_lite.label_budget == 24u);
    CHECK(act(ZVC_UI_KEY_DOWN) == 1);
    CHECK(g_panel_rect[PN_MARK][1] == 146);
    CHECK(act(ZVC_UI_KEY_DOWN) == 1);
    CHECK(g_panel_rect[PN_MARK][1] == 212);
    CHECK(act(ZVC_UI_KEY_DOWN) == 1);
    CHECK(g_panel_rect[PN_MARK][1] == 212); /* 边界停住 */
    /* 触屏点行 0 选中（按下后取消，不触发启动） */
    (void)touch_fire(ZVC_UI_TOUCH_DOWN, 100, 100);
    CHECK(g_panel_rect[PN_MARK][1] == 80);
    (void)touch_fire(ZVC_UI_TOUCH_CANCEL, 100, 100);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    CHECK(g_layer_shown == 0u && g_touch_hook == 0 && g_pump_hook == 0);
    printf("normal ok\n");
    return 0;
}

static int case_start(void)
{
    fixture_common();
    CHECK(mod_enter() == 1);
    CHECK(act(ZVC_UI_KEY_OK) == 1); /* 行 0 启动 */
    CHECK(strcmp(g_labels[LB_BAR], "启动中") == 0);
    CHECK(strcmp(g_labels[LB_RV(0)], "启动中") == 0);
    CHECK(f_replace_calls == 0 && f_spawn_calls == 0);
    pump_fire(1u); /* prepare */
    CHECK(f_replace_calls == 1);
    CHECK(f_deploy_size == WIFI_EMBED_RAW_SIZE);
    CHECK(f_spawn_calls == 0);
    CHECK(strcmp(g_labels[LB_RV(0)], "启动中") == 0);
    pump_fire(1u); /* spawn：fake spawn 将 status 置为 ONLINE，待确认 */
    CHECK(f_spawn_calls == 1);
    CHECK(strcmp(f_spawn_argv0, "wifi_shell") == 0);
    CHECK(strcmp(f_spawn_argv1, "run") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "启动中") == 0);
    CHECK(strcmp(g_labels[LB_RV(0)], "启动中") == 0);
    pump_fire(1u); /* 确认 ONLINE -> 运行中 */
    CHECK(strcmp(g_labels[LB_BAR], "运行中") == 0);
    CHECK(strcmp(g_labels[LB_RV(0)], "运行中") == 0);
    CHECK(f_daemon_disabled == 0);
    /* 按行 0 停止：进入“停止中”，等待 status 离线确认 */
    CHECK(act(ZVC_UI_KEY_OK) == 1);
    CHECK(f_daemon_disabled == 1 && f_daemon_off_writes == 1);
    CHECK(f_spawn_calls == 2 && strcmp(f_spawn_argv1, "shutdown") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "停止中") == 0);
    CHECK(strcmp(g_labels[LB_RV(0)], "停止中") == 0);
    pump_fire(1u); /* fake shutdown 已清 ONLINE -> 确认停止 */
    CHECK(strcmp(g_labels[LB_BAR], "STOPPED") == 0);
    CHECK(strcmp(g_labels[LB_RV(0)], "已停止") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("start ok\n");
    return 0;
}

static int case_timeout(void)
{
    fixture_common();
    f_spawn_effect = 0; /* spawn 成功但 status 始终不 ONLINE */
    CHECK(mod_enter() == 1);
    CHECK(act(ZVC_UI_KEY_OK) == 1);
    pump_fire(1u); /* prepare */
    pump_fire(1u); /* spawn */
    CHECK(strcmp(g_labels[LB_RV(0)], "启动中") == 0);
    pump_fire(60u); /* 启动确认超时 -> 操作失败 */
    CHECK(strcmp(g_labels[LB_BAR], "操作失败") == 0);
    CHECK(strcmp(g_labels[LB_RV(0)], "已停止") == 0);
    /* 停止确认超时：先让状态在线，再按行 0 停止但 fake 不清 ONLINE */
    f_snap.flags = A7C_WIFI_FLAG_ONLINE;
    f_snap.seq++;
    CHECK(act(ZVC_UI_KEY_REFRESH) == 1);
    CHECK(act(ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_BAR], "停止中") == 0);
    pump_fire(180u);
    CHECK(strcmp(g_labels[LB_BAR], "操作失败") == 0);
    CHECK(strcmp(g_labels[LB_RV(0)], "运行中") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("timeout ok\n");
    return 0;
}

static int case_port(void)
{
    fixture_common();
    f_snap.flags = A7C_WIFI_FLAG_ONLINE;
    f_active_files = 1;
    snprintf(f_active_port, sizeof f_active_port, "7778");
    CHECK(mod_enter() == 1);
    CHECK(act(ZVC_UI_KEY_DOWN) == 1); /* 行 1 端口 */
    CHECK(act(ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "Shell 端口") == 0);
    CHECK(strcmp(g_labels[LB_INPUT], "7778") == 0);
    /* 键盘页隐藏主页面三行背景，避免与按键行错位重叠 */
    CHECK(color_eq(g_panel_color[PN_ROW0], ZVC_UI_COLOR_TRANSPARENT));
    CHECK(color_eq(g_panel_color[PN_ROW1], ZVC_UI_COLOR_TRANSPARENT));
    CHECK(color_eq(g_panel_color[PN_ROW2], ZVC_UI_COLOR_TRANSPARENT));
    /* 清空（row3 col2）-> 输入 8 0 8 0 -> 保存（row4 col1） */
    tap_key(3u, 2u);
    CHECK(strcmp(g_labels[LB_INPUT], "输入 1-65535") == 0);
    tap_key(2u, 1u); /* 8 */
    tap_key(3u, 1u); /* 0 */
    tap_key(2u, 1u); /* 8 */
    tap_key(3u, 1u); /* 0 */
    CHECK(strcmp(g_labels[LB_INPUT], "8080") == 0);
    tap_key(4u, 1u); /* 保存 */
    CHECK(f_cmd_calls == 1);
    CHECK(strcmp(f_last_cmd, "config set port 8080") == 0);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi Shell") == 0); /* 已返回主页面 */
    CHECK(color_eq(g_panel_color[PN_ROW0], ZVC_UI_COLOR_ROW_BG));
    CHECK(color_eq(g_panel_color[PN_ROW1], ZVC_UI_COLOR_ROW_BG));
    CHECK(color_eq(g_panel_color[PN_ROW2], ZVC_UI_COLOR_ROW_BG));
    CHECK(strcmp(g_labels[LB_RV(1)], "8080") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "已保存") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "已保存") == 0);
    /* 端口待应用提示（active 仍 7778） */
    act(ZVC_UI_KEY_REFRESH);
    CHECK(strcmp(g_labels[LB_BAR], "已保存　重启后台后生效") == 0);
    /* 非法端口：0 -> 保存应拒绝 */
    CHECK(act(ZVC_UI_KEY_OK) == 1); /* 打开键盘 */
    tap_key(3u, 2u); /* 清空 */
    tap_key(3u, 1u); /* 0 */
    tap_key(4u, 1u); /* 保存 */
    CHECK(strcmp(g_labels[LB_BAR], "端口需为 1-65535") == 0);
    CHECK(f_cmd_calls == 1);
    /* 返回（row4 col0） */
    tap_key(4u, 0u);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi Shell") == 0);
    /* 离线打开端口：提示 STOPPED 且不进入键盘 */
    f_snap.flags = 0u;
    f_snap.seq++;
    act(ZVC_UI_KEY_REFRESH);
    CHECK(act(ZVC_UI_KEY_OK) == 1);
    CHECK(strcmp(g_labels[LB_TITLE], "Wi-Fi Shell") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "STOPPED") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("port ok\n");
    return 0;
}

static int case_autostart(void)
{
    fixture_common();
    f_snap.flags = A7C_WIFI_FLAG_ONLINE;
    CHECK(mod_enter() == 1);
    CHECK(act(ZVC_UI_KEY_DOWN) == 1);
    CHECK(act(ZVC_UI_KEY_DOWN) == 1); /* 行 2 开机自启 */
    CHECK(act(ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 1);
    CHECK(strcmp(f_last_cmd, "config set autostart 1") == 0);
    CHECK(strcmp(g_labels[LB_RV(2)], "开") == 0);
    CHECK(strcmp(g_labels[LB_BAR], "已保存") == 0);
    /* 离线切换：FS v2 原位改写保留未知键 */
    f_snap.flags = 0u;
    f_snap.seq++;
    snprintf(f_conf_extra, sizeof f_conf_extra, "# keep\nfuture_key=abc\n");
    CHECK(act(ZVC_UI_KEY_OK) == 1);
    CHECK(f_cmd_calls == 1);
    CHECK(f_autostart == 0);
    CHECK(strstr(f_conf_written, "future_key=abc") != 0);
    CHECK(strstr(f_conf_written, "# keep") != 0);
    CHECK(strstr(f_conf_written, "autostart=0") != 0);
    CHECK(strcmp(g_labels[LB_RV(2)], "关") == 0);
    CHECK(mod_leave() == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    printf("autostart ok\n");
    return 0;
}

static int case_boot(void)
{
    fixture_common();
    f_autostart = 1;
    f_daemon_disabled = 1; /* 旧显式关闭标记应被开机自启清除 */
    a7c_mod_init();
    CHECK(f_daemon_disabled == 0);
    CHECK(f_pm_install_calls == 1);
    CHECK(f_replace_calls == 0 && f_spawn_calls == 0);
    CHECK(g_pump_hook != 0);
    pump_fire(15u);
    CHECK(f_replace_calls == 0 && f_spawn_calls == 0);
    pump_fire(1u);
    CHECK(f_replace_calls == 1 && f_spawn_calls == 0);
    pump_fire(1u);
    CHECK(f_spawn_calls == 1);
    CHECK(strcmp(f_spawn_argv1, "run") == 0);
    CHECK(g_pump_hook != 0); /* 等待 ONLINE 确认 */
    pump_fire(1u);
    CHECK(g_pump_hook == 0);
    printf("boot ok\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2)
        return 2;
    if (strcmp(argv[1], "normal") == 0)
        return case_normal();
    if (strcmp(argv[1], "start") == 0)
        return case_start();
    if (strcmp(argv[1], "port") == 0)
        return case_port();
    if (strcmp(argv[1], "autostart") == 0)
        return case_autostart();
    if (strcmp(argv[1], "boot") == 0)
        return case_boot();
    if (strcmp(argv[1], "timeout") == 0)
        return case_timeout();
    return 2;
}
