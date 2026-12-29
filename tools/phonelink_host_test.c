/* PHONELINK.7CM 主机单测：假 Host 服务（FS/SD/MEM v2/TIME/NET/PM/HOOK）+
 * 假 openView 入口 + 假 DLNA 库内存。覆盖：模块 init（钩子回放桩）、
 * openView/热点/DLNA 门禁拒绝、会话启动就绪（补丁生效 + 64321 监听探测）、
 * 离开页面保持/视图切换 leave 语义、7790 HTTP 契约与诊断字段、手动停止、
 * 原厂视图退出自动收尾（端口关闭 / 库卸载）、空闲超时与请求续期、启动超时回滚、
 * 端口占用回滚、DLNA RAW 补丁施加与撤销字节校验。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "phonelink_internal.h"
#include "phonelink_dlna.h"

extern const A7cUiModule zvc_mod_phonelink;
extern const A7cNativeHookDef a7c_mod_hooks;
extern int32_t a7c_mod_init(void);
extern int32_t pl_dlna_im_open_done(uint32_t id);
extern int32_t phonelink_host_bt_wifi(char *ssid, uint32_t ssid_cap,
                                      char *key, uint32_t key_cap);

/* 与 ui_phonelink.c 的 Label 索引一致（模块内部私有枚举）。 */
enum { PL_L_TITLE = 0, PL_L_STATE, PL_L_HERO1, PL_L_HERO2, PL_L_KEYCAP,
       PL_L_FEAT0, PL_L_FEAT1, PL_L_FEAT2, PL_L_INFO1, PL_L_INFO2, PL_L_INFO3,
       PL_L_NOTICE, PL_L_FOOT_L, PL_L_FOOT_R, PL_L_HUD_L, PL_L_HUD_R };

static int g_fail;
#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_fail = 1; } } while (0)

/* ---------------- 假时间 ---------------- */
static uint32_t g_now;
static uint32_t fake_uptime_ms(void) { return g_now; }
static A7cUiTimeVt g_time_vt = { .uptime_ms = fake_uptime_ms, .wall_epoch_s = 0 };

/* ---------------- 假文件系统（FS v2 / SD v1 共用内存表） ---------------- */
typedef struct { char path[192]; uint8_t *data; uint32_t len; } MemFile;
static MemFile g_files[64];
static int g_nfiles;

static MemFile *mem_find(const char *path)
{
    for (int i = 0; i < g_nfiles; i++)
        if (strcmp(g_files[i].path, path) == 0)
            return &g_files[i];
    return 0;
}
static MemFile *mem_add(const char *path)
{
    MemFile *f = mem_find(path);
    if (f) return f;
    if (g_nfiles >= 64) return 0;
    f = &g_files[g_nfiles++];
    memset(f, 0, sizeof(*f));
    snprintf(f->path, sizeof(f->path), "%s", path);
    return f;
}
static void mem_put(const char *path, const void *data, uint32_t len)
{
    MemFile *f = mem_add(path);
    if (!f) return;
    free(f->data);
    f->data = (uint8_t *)malloc(len ? len : 1);
    memcpy(f->data, data, len);
    f->len = len;
}
static int32_t mem_write(const char *path, const void *buf, uint32_t len)
{
    if (!path || !path[0]) return A7C_UI_FS_ERR_ARG;
    mem_put(path, buf, len);
    return 0;
}
static int32_t mem_read(const char *path, uint32_t off, void *buf, uint32_t cap, uint32_t *out_len)
{
    MemFile *f = mem_find(path);
    if (!f) return A7C_UI_FS_ERR_NOTFOUND;
    if (off > f->len) off = f->len;
    uint32_t n = f->len - off;
    if (n > cap) n = cap;
    memcpy(buf, f->data + off, n);
    if (out_len) *out_len = n;
    return 0;
}
static int32_t mem_remove(const char *path)
{
    MemFile *f = mem_find(path);
    if (!f) return A7C_UI_FS_ERR_NOTFOUND;
    free(f->data);
    f->data = 0;
    int idx = (int)(f - g_files);
    g_files[idx] = g_files[--g_nfiles];
    return 0;
}
static int32_t mem_stat(const char *path, A7cUiFsStat *out)
{
    MemFile *f = mem_find(path);
    if (!f) return A7C_UI_FS_ERR_NOTFOUND;
    if (out) { memset(out, 0, sizeof(*out)); out->size = f->len; }
    return 0;
}
static int32_t mem_list_dir(const char *dir, char names[][64], uint32_t *sizes, uint32_t cap, uint32_t *count)
{
    uint32_t n = 0, dl = (uint32_t)strlen(dir);
    for (int i = 0; i < g_nfiles; i++) {
        if (strncmp(g_files[i].path, dir, dl) != 0 || g_files[i].path[dl] != '/')
            continue;
        const char *rest = g_files[i].path + dl + 1;
        if (strchr(rest, '/')) continue;
        if (n < cap) {
            snprintf(names[n], 64, "%s", rest);
            sizes[n] = g_files[i].len;
        }
        n++;
    }
    *count = n;
    return 0;
}
static int32_t fake_fs_list(const char *dir, A7cUiFsEnt *out, uint32_t cap, uint32_t *count)
{
    char names[64][64]; uint32_t sizes[64]; uint32_t n = 0;
    mem_list_dir(dir, names, sizes, 32, &n);
    if (n > cap) n = cap;
    for (uint32_t i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        snprintf(out[i].name, sizeof(out[i].name), "%s", names[i]);
        out[i].size = sizes[i];
    }
    if (count) *count = n;
    return 0;
}
static int32_t fake_fs_replace(const char *path, const char *tmp, const void *buf, uint32_t len)
{
    (void)tmp;
    return mem_write(path, buf, len);
}
static A7cUiFsV2Vt g_fs_vt = {
    .stat = mem_stat, .list = fake_fs_list, .read = mem_read,
    .write = mem_write, .remove = mem_remove, .replace = fake_fs_replace,
    .mkdir = 0, .sync_dir = 0,
};

static int32_t fake_sd_mounted(void) { return 1; }
static int32_t fake_sd_list(const char *dir, A7cUiSdEnt *out, uint32_t cap, uint32_t *count)
{
    char names[64][64]; uint32_t sizes[64]; uint32_t n = 0;
    mem_list_dir(dir, names, sizes, 32, &n);
    if (n > cap) n = cap;
    for (uint32_t i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        snprintf(out[i].name, sizeof(out[i].name), "%s", names[i]);
        out[i].size = sizes[i];
    }
    if (count) *count = n;
    return 0;
}
static int32_t fake_sd_stat(const char *path, uint32_t *size)
{
    MemFile *f = mem_find(path);
    if (!f) return 0;
    if (size) *size = f->len;
    return 1;
}
static int32_t fake_sd_remove(const char *path) { return mem_remove(path) == 0 ? 0 : A7C_UI_SD_ERR_NOTFOUND; }
static A7cUiSdVt g_sd_vt = {
    .mounted = fake_sd_mounted, .list = fake_sd_list, .stat = fake_sd_stat,
    .read = mem_read, .write = mem_write, .remove = fake_sd_remove,
};

/* ---------------- 假 MEM v2：libObj 门禁 + DLNA 库内存 ---------------- */
#define FAKE_LIBOBJ_BASE 0x063DA000u
#define FAKE_DLNA_BASE   0x10000000u
#define FAKE_VU2_BASE    0x20000000u
#define FAKE_VU2_ISINVALID_OFF 0x6aaa9cu
static uint8_t g_vu2_code[64];
static const uint8_t g_isinvalid_gate[16] = {
    0x2d, 0xe9, 0xf0, 0x41, 0x84, 0xb0, 0x00, 0xaf,
    0x05, 0x46, 0x0e, 0xf0, 0xbf, 0xfc, 0x80, 0x46
};
static const uint8_t g_isinvalid_patch[4] = { 0x00, 0x20, 0x70, 0x47 };
#define FAKE_PVIEWMGR_ADDR (FAKE_LIBOBJ_BASE + 0x148d354u)
#define FAKE_VM_BASE 0x30000000u
#define FAKE_ENT_BASE 0x30001000u
#define FAKE_VIEW_BASE 0x30002000u
static uint32_t g_fake_vm[16];
static uint8_t g_fake_ent[64 * 16];
static uint8_t g_fake_view[0x400];
static int g_fake_view_creates = 1;
static int g_view_action_calls;
static int g_view_last_action = -1;
static uint32_t g_view_last_action_vp;
static void vm_reset(void)
{
    memset(g_fake_vm, 0, sizeof(g_fake_vm));
    memset(g_fake_ent, 0, sizeof(g_fake_ent));
    memset(g_fake_view, 0, sizeof(g_fake_view));
    uint32_t mode = 3u;
    memcpy(g_fake_view + 0x2f4, &mode, 4u);
    g_fake_view[0x306] = 1u;
    g_fake_vm[0] = 42u; /* 视图池容量 */
    g_fake_vm[0x20 / 4] = FAKE_ENT_BASE;
    g_view_action_calls = 0;
    g_view_last_action = -1;
    g_view_last_action_vp = 0u;
}
static void fake_view_close(void)
{
    memset(g_fake_ent, 0, sizeof(g_fake_ent));
}
static void vu2_reset(void)
{
    memset(g_vu2_code, 0, sizeof(g_vu2_code));
    memcpy(g_vu2_code, g_isinvalid_gate, sizeof(g_isinvalid_gate));
    vm_reset();
}
static int vu2_is_patched(void)
{
    return memcmp(g_vu2_code, g_isinvalid_patch, 4) == 0;
}
static int vu2_is_original(void)
{
    return memcmp(g_vu2_code, g_isinvalid_gate, 16) == 0;
}
static uint8_t g_dlna[0x40000];
static int g_dlna_present;
static uint32_t g_dlna_base = FAKE_DLNA_BASE;
static int g_dlna_write_fail_off = -1;
static int g_libobj_gate_ok = 1;

static const uint8_t g_openview_gate[16] = {
    0x80, 0xb5, 0x00, 0xaf, 0xff, 0xf7, 0xc0, 0xff,
    0xbd, 0xe8, 0x80, 0x40, 0xc8, 0xf7, 0x92, 0xb8
};
static const uint8_t g_dlna_gate[DLNA_RAW_GATE_LEN] = {
    0xc1, 0x49, 0x28, 0x46, 0x79, 0x44, 0xf0, 0xf7,
    0x4e, 0xee, 0xb8, 0xb1
};
static const uint8_t g_p1_orig[DLNA_RAW_PATCH1_LEN] = { 0x11, 0x20 };
static const uint8_t g_p1_new[DLNA_RAW_PATCH1_LEN]  = { 0xef, 0xe7 };
static const uint8_t g_p2_orig[DLNA_RAW_PATCH2_LEN] = { 0x04, 0xf5, 0x35, 0x73 };
static const uint8_t g_p2_new[DLNA_RAW_PATCH2_LEN]  = { 0x04, 0xf5, 0x0b, 0x73 };

static void dlna_reset_content(void)
{
    memset(g_dlna, 0, sizeof(g_dlna));
    memcpy(g_dlna + DLNA_RAW_OFF_GATE, g_dlna_gate, sizeof(g_dlna_gate));
    memcpy(g_dlna + DLNA_RAW_OFF_PATCH1, g_p1_orig, sizeof(g_p1_orig));
    memcpy(g_dlna + DLNA_RAW_OFF_PATCH2, g_p2_orig, sizeof(g_p2_orig));
    g_dlna_base = FAKE_DLNA_BASE;
    g_dlna_write_fail_off = -1;
}

static int32_t fake_mem_read(uint32_t va, void *buf, uint32_t len)
{
    if (va == FAKE_LIBOBJ_BASE + 0x140ddcu && len == 16u) {
        memcpy(buf, g_openview_gate, 16u);
        if (!g_libobj_gate_ok) ((uint8_t *)buf)[0] ^= 0xff;
        return 0;
    }
    if (va == FAKE_PVIEWMGR_ADDR && len == 4u) {
        uint32_t p = FAKE_VM_BASE;
        memcpy(buf, &p, 4u);
        return 0;
    }
    if (va >= FAKE_VM_BASE && va - FAKE_VM_BASE + len <= sizeof(g_fake_vm)) {
        memcpy(buf, (const uint8_t *)g_fake_vm + (va - FAKE_VM_BASE), len);
        return 0;
    }
    if (va >= FAKE_ENT_BASE && va - FAKE_ENT_BASE + len <= sizeof(g_fake_ent)) {
        memcpy(buf, g_fake_ent + (va - FAKE_ENT_BASE), len);
        return 0;
    }
    if (va >= FAKE_VIEW_BASE && va - FAKE_VIEW_BASE + len <= sizeof(g_fake_view)) {
        memcpy(buf, g_fake_view + (va - FAKE_VIEW_BASE), len);
        return 0;
    }
    uint32_t vu2_off = va - (FAKE_VU2_BASE + FAKE_VU2_ISINVALID_OFF);
    if (va >= FAKE_VU2_BASE + FAKE_VU2_ISINVALID_OFF && vu2_off + len <= sizeof(g_vu2_code)) {
        memcpy(buf, g_vu2_code + vu2_off, len);
        return 0;
    }
    if (!g_dlna_present || va < g_dlna_base)
        return -1;
    uint32_t off = va - g_dlna_base;
    if (off + len > sizeof(g_dlna))
        return -1;
    memcpy(buf, g_dlna + off, len);
    return 0;
}
static int32_t fake_mem_write(uint32_t va, const void *buf, uint32_t len)
{
    uint32_t vu2_off = va - (FAKE_VU2_BASE + FAKE_VU2_ISINVALID_OFF);
    if (va >= FAKE_VU2_BASE + FAKE_VU2_ISINVALID_OFF && vu2_off + len <= sizeof(g_vu2_code)) {
        memcpy(g_vu2_code + vu2_off, buf, len);
        return 0;
    }
    if (va >= FAKE_VIEW_BASE && va - FAKE_VIEW_BASE + len <= sizeof(g_fake_view)) {
        memcpy(g_fake_view + (va - FAKE_VIEW_BASE), buf, len);
        return 0;
    }
    if (!g_dlna_present || va < g_dlna_base)
        return -1;
    uint32_t off = va - g_dlna_base;
    if (off + len > sizeof(g_dlna))
        return -1;
    if (g_dlna_write_fail_off >= 0 && (int)off == g_dlna_write_fail_off)
        return -1;
    memcpy(g_dlna + off, buf, len);
    return 0;
}
static int32_t fake_module_base(const char *name, uint32_t *base)
{
    if (!name || !base)
        return -1;
    if (strcmp(name, "libObj.so") == 0) {
        *base = FAKE_LIBOBJ_BASE;
        return 0;
    }
    if (strcmp(name, DLNA_RAW_LIB_NAME) == 0) {
        if (!g_dlna_present)
            return -1;
        *base = g_dlna_base;
        return 0;
    }
    if (strcmp(name, "viewUnified2.so") == 0) {
        *base = FAKE_VU2_BASE;
        return 0;
    }
    return -1;
}
static void *fake_ws_alloc(uint32_t bytes) { return malloc(bytes); }
static void fake_ws_free(void *p, uint32_t bytes) { (void)bytes; free(p); }
static A7cUiMemVt g_mem_vt = {
    .workspace_alloc = fake_ws_alloc, .workspace_free = fake_ws_free,
    .read = fake_mem_read, .write = fake_mem_write, .protect = 0,
    .module_base = fake_module_base,
};

/* ---------------- 假 HOOK v1 ---------------- */
static int g_hook_present = 1;
static uint32_t g_replay_token = 0x12340001u;
static int g_replay_calls;
static uint32_t fake_replay(uint32_t index)
{
    g_replay_calls++;
    return index == 0u ? g_replay_token : 0u;
}
static int32_t fake_hook_enable(uint32_t index, uint32_t on) { (void)index; (void)on; return 0; }
static int32_t fake_hook_state(uint32_t index) { (void)index; return 1; }
static A7cUiHookSvcVt g_hook_vt = {
    .replay = fake_replay, .enable = fake_hook_enable, .state = fake_hook_state,
};

/* ---------------- 假 NET v1（7790 listener + 64321 探测） ---------------- */
static int g_listen_on;
static int g_listen_port;
static int g_listen_fail;
static int g_dlna_listening;
static int g_probe_calls;
static int g_probe_closed;
static int g_conn_fd;
static uint8_t g_req[80000]; static uint32_t g_req_len, g_req_pos;
static uint8_t g_resp[160000]; static uint32_t g_resp_len;
static int g_conn_closed;
static int g_req_pending;

static void net_reset_io(void)
{
    g_req_len = g_req_pos = 0; g_resp_len = 0; g_conn_closed = 0; g_req_pending = 0;
}
static int32_t fake_listen_tcp(uint32_t port)
{
    if (port == 64321u || port == 60151u) {
        g_probe_calls++;
        if (g_dlna_listening)
            return A7C_UI_NET_ERR_INUSE;
        return 9; /* 探测临时 fd，立即关闭 */
    }
    if (port != 7790u)
        return A7C_UI_NET_ERR_ARG;
    if (g_listen_fail) return A7C_UI_NET_ERR_INUSE;
    if (g_listen_on) return A7C_UI_NET_ERR_INUSE;
    g_listen_on = 1; g_listen_port = (int)port; return 1;
}
static int32_t fake_accept(int32_t lfd)
{
    if (lfd != 1 || !g_listen_on || !g_req_pending || g_conn_fd) return A7C_UI_NET_AGAIN;
    g_req_pending = 0; g_req_pos = 0; g_conn_fd = 2; g_conn_closed = 0; g_resp_len = 0;
    return 2;
}
static int32_t fake_recv(int32_t cfd, void *buf, uint32_t cap)
{
    if (cfd != 2 || !g_conn_fd) return A7C_UI_NET_AGAIN;
    if (g_req_pos >= g_req_len) return 0;
    uint32_t n = g_req_len - g_req_pos;
    if (n > 700u) n = 700u;
    if (n > cap) n = cap;
    memcpy(buf, g_req + g_req_pos, n);
    g_req_pos += n;
    return (int32_t)n;
}
static int32_t fake_send(int32_t cfd, const void *buf, uint32_t len)
{
    if (cfd != 2 || !g_conn_fd) return A7C_UI_NET_ERR_IO;
    if (g_resp_len + len > sizeof(g_resp)) len = (uint32_t)sizeof(g_resp) - g_resp_len;
    memcpy(g_resp + g_resp_len, buf, len);
    g_resp_len += len;
    return (int32_t)len;
}
static int32_t fake_close_fd(int32_t fd)
{
    if (fd == 1) { g_listen_on = 0; return 0; }
    if (fd == 2) { g_conn_fd = 0; g_conn_closed = 1; return 0; }
    if (fd == 9) { g_probe_closed++; return 0; }
    return 0;
}
static int32_t fake_local_ip(char *buf, uint32_t cap)
{
    if (buf && cap >= 13) { snprintf(buf, cap, "192.168.122.1"); return 1; }
    return 0;
}
static int32_t fake_net_status(int32_t fd, uint32_t *flags)
{
    if (fd == 1) { if (flags) *flags = A7C_UI_NET_FLAG_READABLE; return 0; }
    if (fd == 2 && g_conn_fd) {
        if (flags) *flags = A7C_UI_NET_FLAG_READABLE | A7C_UI_NET_FLAG_WRITABLE;
        return 0;
    }
    return -1;
}
static A7cUiNetVt g_net_vt = {
    .listen_tcp = fake_listen_tcp, .accept = fake_accept, .recv = fake_recv,
    .send = fake_send, .close_fd = fake_close_fd, .local_ip = fake_local_ip,
    .status = fake_net_status,
};

/* ---------------- 假 PM（自动关机抑制） ---------------- */
static int g_pm_inhibit_calls, g_pm_release_calls;
static int32_t fake_pm_inhibit(void) { g_pm_inhibit_calls++; return A7C_UI_PM_OK; }
static int32_t fake_pm_release(void) { g_pm_release_calls++; return A7C_UI_PM_OK; }
static A7cUiPmVt g_pm_vt = {
    .suspend_guard_install = 0,
    .auto_poweroff_inhibit = fake_pm_inhibit,
    .auto_poweroff_release = fake_pm_release,
};
static A7cUiService g_svc_pm = { .id = A7C_UI_SVC_PM, .version = 1, .size = sizeof(A7cUiService), .vt = &g_pm_vt };

/* ---------------- 服务表 ---------------- */
static A7cUiService g_svc_fs = { .id = A7C_UI_SVC_FS, .version = 2, .size = sizeof(A7cUiService), .vt = &g_fs_vt };
static A7cUiService g_svc_sd = { .id = A7C_UI_SVC_SD, .version = 1, .size = sizeof(A7cUiService), .vt = &g_sd_vt };
static A7cUiService g_svc_mem = { .id = A7C_UI_SVC_MEM, .version = 2, .size = sizeof(A7cUiService), .vt = &g_mem_vt };
static A7cUiService g_svc_hook = { .id = A7C_UI_SVC_HOOK, .version = 1, .size = sizeof(A7cUiService), .vt = &g_hook_vt };
static A7cUiService g_svc_time = { .id = A7C_UI_SVC_TIME, .version = 1, .size = sizeof(A7cUiService), .vt = &g_time_vt };
static A7cUiService g_svc_net = { .id = A7C_UI_SVC_NET, .version = 1, .size = sizeof(A7cUiService), .vt = &g_net_vt };

const A7cUiService *a7c_ui_service_get(uint32_t id, uint32_t min_version)
{
    const A7cUiService *s = 0;
    if (id == A7C_UI_SVC_FS) s = &g_svc_fs;
    else if (id == A7C_UI_SVC_SD) s = &g_svc_sd;
    else if (id == A7C_UI_SVC_MEM) s = &g_svc_mem;
    else if (id == A7C_UI_SVC_HOOK) s = g_hook_present ? &g_svc_hook : 0;
    else if (id == A7C_UI_SVC_TIME) s = &g_svc_time;
    else if (id == A7C_UI_SVC_NET) s = &g_svc_net;
    else if (id == A7C_UI_SVC_PM) s = &g_svc_pm;
    if (!s || min_version > s->version) return 0;
    return s;
}
uint32_t zvc_ui_libobj_base(void) { return FAKE_LIBOBJ_BASE; }
uint32_t a7c_ui_title_register(const char *txt) { (void)txt; return A7C_UI_TITLE_FAIL; }
const char *zvc_sd_lang_text(uint32_t id) { (void)id; return "T"; }
static int g_reopen_tab7_calls;
int32_t a7c_ui_reopen_menu_tab7(void) { g_reopen_tab7_calls++; return 0; }

/* ---------------- 假 UI / 钩子 ---------------- */
const uint32_t zvc_ui_label_attr[ZVC_UI_ATTR_COUNT] = {0};
static int g_layer_shown;
static uint32_t g_layer_count;
static uint32_t g_next_layer_id = 1u;
static uint32_t g_hud_layer_id;
static int g_hud_shown;
#define FAKE_POOL_BASE 0x10000000u /* 低 32 位假池基址：兼容模块 u32 指针存储 */
static char g_last_text[16][128];
static int g_hook_count;
static void *g_hook_fn;
static uint32_t g_hook_arg;

int zvc_ui_layer_new(ZvcUiLayer *ly, const char *name, int clear_flag)
{
    (void)clear_flag;
    uint32_t id = g_next_layer_id++;
    if (ly) { memset(ly, 0, sizeof(*ly)); ly->id = id; ly->layer = id; }
    if (name && strcmp(name, "ZVC_PL_HUD") == 0) {
        g_hud_layer_id = id;
        g_hud_shown = 0;
    }
    g_layer_count++;
    return 1;
}
void zvc_ui_layer_top(uint32_t layer) { (void)layer; }
void zvc_ui_layer_active(uint32_t layer, int on)
{
    if (layer && layer == g_hud_layer_id)
        g_hud_shown = on ? 1 : 0;
}
void zvc_ui_layer_show(uint32_t layer)
{
    if (layer && layer == g_hud_layer_id)
        g_hud_shown = 1;
    else
        g_layer_shown = 1;
}
void zvc_ui_layer_hide(uint32_t layer)
{
    if (layer && layer == g_hud_layer_id)
        g_hud_shown = 0;
    else
        g_layer_shown = 0;
}
void *zvc_ui_pool_alloc(uint32_t bytes) { return calloc(1, bytes); }
uint32_t zvc_ui_fbits(uint32_t v) { return v; }
void zvc_ui_panel_color(void *p, ZvcUiColor c) { (void)p; (void)c; }
void zvc_ui_panel_rect_i(void *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h) { (void)p;(void)x;(void)y;(void)w;(void)h; }
void zvc_ui_panel_rect(void *p, float x, float y, float w, float h) { (void)p;(void)x;(void)y;(void)w;(void)h; }
void zvc_ui_panel_init(const ZvcUiLayer *l, void *p, float x, float y, float w, float h, ZvcUiColor c) { (void)l;(void)p;(void)x;(void)y;(void)w;(void)h;(void)c; }
void zvc_ui_panel_init_i(const ZvcUiLayer *l, void *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, ZvcUiColor c) { (void)l;(void)p;(void)x;(void)y;(void)w;(void)h;(void)c; }
void zvc_ui_label_font(void *p, uint32_t a) { (void)p;(void)a; }
int zvc_ui_label_init(const ZvcUiLayer *l, void *p, float x, float y, float w, float h, uint32_t ha, const char *t, const uint32_t *a) { (void)l;(void)p;(void)x;(void)y;(void)w;(void)h;(void)ha;(void)t;(void)a; return 1; }
int zvc_ui_label_init_i(const ZvcUiLayer *l, void *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h, uint32_t ha, const char *t, const uint32_t *a) { (void)l;(void)p;(void)x;(void)y;(void)w;(void)h;(void)ha;(void)t;(void)a; return 1; }
void zvc_ui_label_text(void *p, const char *text)
{
    uintptr_t off = (uintptr_t)p - (uintptr_t)FAKE_POOL_BASE;
    int idx = -1;
    if (off >= PL_PANELS * ZVC_UI_PANEL_SLOT) {
        uintptr_t loff = off - PL_PANELS * ZVC_UI_PANEL_SLOT;
        idx = (int)(loff / ZVC_UI_LABEL_SLOT);
    }
    if (idx >= 0 && idx < 16) {
        snprintf(g_last_text[idx], sizeof(g_last_text[idx]), "%s", text ? text : "");
    }
}
void *zvc_ui_pool(ZvcUi *ui, uint32_t bytes)
{
    (void)ui; (void)bytes;
    return (void *)(uintptr_t)FAKE_POOL_BASE;
}
int32_t a7c_ui_hook_add(uint32_t kind, void *fn, uint32_t arg)
{
    if (kind != A7C_HOOK_FRAME_PUMP) return -1;
    g_hook_fn = fn; g_hook_arg = arg; g_hook_count++;
    return 0;
}
int32_t a7c_ui_hook_del(uint32_t kind, void *fn)
{
    if (kind != A7C_HOOK_FRAME_PUMP || g_hook_fn != fn) return -1;
    g_hook_fn = 0; g_hook_arg = 0; g_hook_count--;
    return 0;
}

/* ---------------- 假 openView 入口 ---------------- */
static int g_view_calls;
static int g_view_last_id = -1;
static int g_view_last_arg = -1;
static int g_view_patched_at_call;
void phonelink_host_test_open_view(int view_id, int arg)
{
    g_view_calls++;
    g_view_last_id = view_id;
    g_view_last_arg = arg;
    g_view_patched_at_call = vu2_is_patched();
    if (g_fake_view_creates && view_id == 0xB0 && arg == 0) {
        uint32_t vp = FAKE_VIEW_BASE, id = 0xB0u;
        memset(g_fake_view, 0, sizeof(g_fake_view));
        uint32_t mode = 3u;
        memcpy(g_fake_view + 0x2f4, &mode, 4u);
        g_fake_view[0x306] = 1u; /* ProductInitialize 已完成 */
        memcpy(g_fake_ent + 4, &vp, 4u);
        memcpy(g_fake_ent + 8, &id, 4u);
    }
}
int32_t phonelink_host_test_product_action(uint32_t view_ptr, int32_t action)
{
    g_view_action_calls++;
    g_view_last_action = action;
    g_view_last_action_vp = view_ptr;
    if (view_ptr == FAKE_VIEW_BASE) {
        if (action == 14 && g_fake_view[0x154] == 2u) {
            g_fake_view[0x15a] = 1u;
            g_fake_view[0x306] = 0u;
        } else if (action == 2 && g_fake_view[0x15a] == 1u) {
            g_fake_view[0x15c] = 1u;
            strcpy((char *)g_fake_view + 0x1b0, "DIRECT-TEST:cam");
            strcpy((char *)g_fake_view + 0x1d1, "pass1234");
        }
        return 0;
    }
    return -1;
}

/* ---------------- 驱动/HTTP 辅助 ---------------- */
static char g_ui_storage;
#define G_UI ((ZvcUi *)&g_ui_storage)
static void pump_once(void)
{
    if (g_hook_fn) ((int32_t (*)(uint32_t, uint32_t, uint32_t, uint32_t))g_hook_fn)(0, 0, 0, g_hook_arg);
}
static void pump_until_closed(void)
{
    for (int i = 0; i < 20000 && !g_conn_closed; i++) pump_once();
    CHECK(g_conn_closed);
}
static const char *resp_body(void)
{
    const char *p = strstr((const char *)g_resp, "\r\n\r\n");
    return p ? p + 4 : "";
}
static void http_req(const char *method, const char *path, const char *token, const void *body, uint32_t blen)
{
    net_reset_io();
    char head[512];
    int n = snprintf(head, sizeof(head),
                     "%s %s HTTP/1.1\r\nHost: 192.168.122.1:7790\r\nX-Cam-Token: %s\r\n"
                     "Connection: close\r\n", method, path, token ? token : "");
    if (blen) {
        n += snprintf(head + n, sizeof(head) - (size_t)n,
                      "Content-Type: application/octet-stream\r\nContent-Length: %u\r\n", blen);
    }
    n += snprintf(head + n, sizeof(head) - (size_t)n, "\r\n");
    g_req_len = 0;
    memcpy(g_req, head, (size_t)n);
    g_req_len = (uint32_t)n;
    if (blen) {
        memcpy(g_req + g_req_len, body, blen);
        g_req_len += blen;
    }
    g_req_pending = 1;
    g_conn_fd = 0;
    g_conn_closed = 0;
    g_resp_len = 0;
    pump_until_closed();
}
static int resp_status(void)
{
    int st = 0;
    sscanf((const char *)g_resp, "HTTP/1.%*d %d", &st);
    return st;
}

static uint8_t *load_file(const char *path, uint32_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *b = (uint8_t *)malloc((size_t)sz);
    if (fread(b, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); free(b); return 0; }
    fclose(f);
    *out_len = (uint32_t)sz;
    return b;
}

static int dlna_bytes_are(const uint8_t *want1, const uint8_t *want2)
{
    if (memcmp(g_dlna + DLNA_RAW_OFF_PATCH1, want1, DLNA_RAW_PATCH1_LEN) != 0)
        return 0;
    if (memcmp(g_dlna + DLNA_RAW_OFF_PATCH2, want2, DLNA_RAW_PATCH2_LEN) != 0)
        return 0;
    return 1;
}

/* 模拟原厂视图启动链路：库映射 + 固件打开 0x141 触发钩子后处理 + 64321 监听。 */
static void simulate_view_ready(void)
{
    g_dlna_present = 1;
    dlna_reset_content();
    g_dlna_listening = 1;
    (void)pl_dlna_im_open_done(DLNA_RAW_IMDB_ID_DLNA);
    CHECK(dlna_bytes_are(g_p1_new, g_p2_new));
    g_now += 100u;
    pump_once(); /* 视图池发现 0xB0 */
    g_now += 100u;
    pump_once(); /* 306=1 → 写 154=2 → action14 → action2 → 15c=1 + 轮询补丁生效 */
    CHECK(g_fake_view[0x154] == 2u);
    CHECK(g_fake_view[0x15a] == 1u);
    CHECK(g_fake_view[0x15c] == 1u);
    CHECK(g_hud_shown == 1);
    CHECK(g_view_action_calls >= 2 && g_view_last_action == 2 &&
          g_view_last_action_vp == FAKE_VIEW_BASE);
    CHECK(g_hud_shown == 1); /* 原厂页上叠加口令/地址条 */
    CHECK(strstr(g_last_text[PL_L_HUD_L], "口令") != 0);
    CHECK(strstr(g_last_text[PL_L_HUD_R], "192.168.122.1:7790") != 0);
    char ws[33], wk[65];
    CHECK(phonelink_host_bt_wifi(ws, (uint32_t)sizeof(ws), wk, (uint32_t)sizeof(wk)) == 1);
    CHECK(strcmp(ws, "DIRECT-TEST:cam") == 0);
    CHECK(strcmp(wk, "pass1234") == 0);
    g_now += PL_READY_DELAY_MS + 100u;
    pump_once(); /* 宽限后 view 仍在 + 15c=1 + dlna=2 → SERVING */
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: phonelink_host_test <sample18.bin>\n");
        return 2;
    }
    uint32_t pack_len = 0;
    uint8_t *pack = load_file(argv[1], &pack_len);
    if (!pack || pack_len < 100) { fprintf(stderr, "cannot load sample pack\n"); return 2; }
    mem_put("B:/7CM/LUTS/sample18.bin", pack, pack_len);

    g_now = 1000u;
    dlna_reset_content();
    g_dlna_present = 0;
    g_dlna_listening = 0;
    vu2_reset();

    /* 0) init：钩子回放桩缺失/服务缺失时拒载；成功时缓存回放桩 */
    CHECK(a7c_mod_hooks.magic == A7C_NHOOK_MAGIC);
    CHECK(a7c_mod_hooks.version == A7C_NHOOK_VERSION);
    CHECK(a7c_mod_hooks.count == 1u);
    CHECK(a7c_mod_hooks.hooks[0].base_kind == (uint32_t)A7C_NHOOK_BASE_ABS);
    CHECK(a7c_mod_hooks.hooks[0].offset == DLNA_RAW_IM_OPEN_VA);
    CHECK(a7c_mod_hooks.hooks[0].orig_len == DLNA_RAW_IM_OPEN_LEN);
    CHECK(a7c_mod_hooks.hooks[0].mode == (uint32_t)A7C_NHOOK_MODE_REPLACE);
    CHECK(a7c_mod_hooks.hooks[0].handler != 0u);
    g_hook_present = 0;
    CHECK(a7c_mod_init() == -1);
    g_hook_present = 1;
    g_replay_token = 0u;
    CHECK(a7c_mod_init() == -1);
    g_replay_token = 0x12340001u;
    g_replay_calls = 0;
    CHECK(a7c_mod_init() == 0);
    CHECK(g_replay_calls == 1);
    CHECK(strcmp(zvc_mod_phonelink.id, "phonelink") == 0);
    CHECK(zvc_mod_phonelink.panel_budget == PL_PANELS);
    CHECK(zvc_mod_phonelink.label_budget == PL_LABELS);

    /* 1) enter 显示页面 */
    CHECK(zvc_mod_phonelink.enter(G_UI, 0u) == 1);
    CHECK(g_layer_shown == 1);
    CHECK(strstr(g_last_text[PL_L_TITLE], "手机直连") != 0);
    CHECK(strstr(g_last_text[PL_L_STATE], "已停止") != 0);
    CHECK(strstr(g_last_text[PL_L_HERO1], "开启手机直连") != 0);
    CHECK(strstr(g_last_text[PL_L_KEYCAP], "OK") != 0);
    CHECK(strstr(g_last_text[PL_L_FEAT0], "照片接收") != 0);
    CHECK(strstr(g_last_text[PL_L_FEAT1], "DLNA RAW") != 0);
    CHECK(strstr(g_last_text[PL_L_FEAT2], "LUT 网页") != 0);

    /* 2) openView 门禁失败：不调用视图/不 arm 补丁/不监听 */
    g_libobj_gate_ok = 0;
    CHECK(zvc_mod_phonelink.action(G_UI, ZVC_UI_KEY_OK) == 1);
    CHECK(g_view_calls == 0 && g_hook_count == 1 && !g_listen_on);
    CHECK(strstr(g_last_text[PL_L_NOTICE], "门禁") != 0);
    g_libobj_gate_ok = 1;

    /* 3) DLNA 库已映射但门禁不符：arm 失败，不调用 openView */
    g_dlna_present = 1;
    g_dlna[DLNA_RAW_OFF_GATE] ^= 0x01u;
    CHECK(zvc_mod_phonelink.action(G_UI, ZVC_UI_KEY_OK) == 1);
    CHECK(g_view_calls == 0 && g_hook_count == 1 && !g_listen_on);
    CHECK(strstr(g_last_text[PL_L_NOTICE], "DLNA RAW") != 0);
    CHECK(dlna_bytes_are(g_p1_orig, g_p2_orig));
    g_dlna_present = 0;
    dlna_reset_content();

    /* 4) 正常开启：openView(0xB0,0) + 7790 + FRAME_PUMP + PM；等待 DLNA/64321 就绪 */
    CHECK(vu2_is_original());
    g_view_patched_at_call = 0;
    CHECK(zvc_mod_phonelink.action(G_UI, ZVC_UI_KEY_OK) == 1);
    CHECK(g_view_calls == 1 && g_view_last_id == 0xB0 && g_view_last_arg == 0);
    /* openView 前必须已把原厂可用性门禁补丁写入 viewUnified2，否则会被回滚。 */
    CHECK(g_view_patched_at_call == 1);
    CHECK(vu2_is_patched());
    CHECK(g_hook_count == 1 && g_hook_fn != 0);
    CHECK(g_listen_on && g_listen_port == 7790);
    CHECK(g_pm_inhibit_calls == 1 && g_pm_release_calls == 0);
    CHECK(strstr(g_last_text[PL_L_STATE], "启动中") != 0);
    CHECK(strstr(g_last_text[PL_L_HERO1], "正在打开") != 0);
    CHECK(strstr(g_last_text[PL_L_NOTICE], "请稍候") != 0);

    /* 4a) 切到原厂视图导致离开页面：leave 必须返回 CLOSE_TO_VIEW 阻止重开自绘菜单 */
    CHECK(zvc_mod_phonelink.leave(G_UI) == ZVC_UI_LEAVE_CLOSE_TO_VIEW);
    CHECK(g_layer_shown == 0);
    CHECK(g_hook_count == 1 && g_listen_on && g_pm_release_calls == 0);
    g_now += 100u;
    pump_once();
    CHECK(strstr(g_last_text[PL_L_STATE], "启动中") != 0); /* 尚未就绪 */

    /* 4b) 原厂打开 0x141 → 钩子补丁生效；64321 监听后进入服务中 */
    simulate_view_ready();
    CHECK(vu2_is_original()); /* DLNA 库映射后可用性门禁补丁已恢复 */
    CHECK(dlna_bytes_are(g_p1_new, g_p2_new));
    CHECK(g_view_action_calls >= 2 && g_fake_view[0x15c] == 1u);
    CHECK(zvc_mod_phonelink.enter(G_UI, 0u) == 1);
    CHECK(strstr(g_last_text[PL_L_STATE], "服务中") != 0);
    CHECK(strstr(g_last_text[PL_L_HERO1], "网页口令") != 0);
    CHECK(strstr(g_last_text[PL_L_KEYCAP], "7790") != 0);
    CHECK(strstr(g_last_text[PL_L_INFO1], "192.168.122.1:7790") != 0);
    CHECK(strstr(g_last_text[PL_L_INFO2], "手机连接相机热点") != 0);
    CHECK(strstr(g_last_text[PL_L_INFO3], "LUT 管理") != 0);
    CHECK(strstr(g_last_text[PL_L_FOOT_L], "OK 停止") != 0);
    CHECK(strstr(g_last_text[PL_L_FOOT_L], "\n") == 0);

    /* token 落盘，读取供 HTTP 使用 */
    MemFile *tf = mem_find("B:/7CM/WEB/CONFIG.TXT");
    CHECK(tf != 0 && tf->len >= 13);
    char tbuf[32] = {0};
    memcpy(tbuf, tf->data, tf->len < 31 ? tf->len : 31);
    char *tv = strstr(tbuf, "token=");
    CHECK(tv != 0);
    char token[16] = {0};
    if (tv) memcpy(token, tv + 6, 6);
    CHECK(strlen(token) == 6);

    /* 5) 页面内：会话仍在；HTTP 契约（发布版不暴露诊断字段） */
    CHECK(strstr(g_last_text[PL_L_STATE], "服务中") != 0);
    http_req("GET", "/api/v1/info", "bad-token", 0, 0);
    CHECK(resp_status() == 401);
    CHECK(strstr(resp_body(), "bad_token") != 0);

    http_req("GET", "/api/v1/info", token, 0, 0);
    CHECK(resp_status() == 200);
    CHECK(strstr(resp_body(), "\"ok\":true") != 0);
    CHECK(strstr(resp_body(), "\"port\":7790") != 0);
    CHECK(strstr(resp_body(), "\"token_required\":true") != 0);
    CHECK(strstr(resp_body(), "\"pump\":") == 0);
    CHECK(strstr(resp_body(), "\"sess\":") == 0);
    CHECK(strstr(resp_body(), "\"dlna\":") == 0);

    http_req("GET", "/api/v1/packs", token, 0, 0);
    CHECK(resp_status() == 200);
    CHECK(strstr(resp_body(), "sample18") != 0);
    CHECK(strstr(resp_body(), "\"valid\":true") != 0);
    CHECK(strstr(resp_body(), "\"looks\"") != 0);

    http_req("GET", "/api/v1/packs/sample18", token, 0, 0);
    CHECK(resp_status() == 200);
    CHECK(strstr(resp_body(), "\"count\":18") != 0);

    http_req("PUT", "/api/v1/packs/copy1", token, pack, pack_len);
    CHECK(resp_status() == 200);
    CHECK(strstr(resp_body(), "\"overwritten\":false") != 0);
    CHECK(mem_find("B:/7CM/LUTS/copy1.bin") != 0);

    http_req("PUT", "/api/v1/packs/bad", token, "JUNK", 4);
    CHECK(resp_status() == 422);
    CHECK(strstr(resp_body(), "bad_pack") != 0);

    http_req("DELETE", "/api/v1/packs/copy1", token, 0, 0);
    CHECK(resp_status() == 200);
    CHECK(strstr(resp_body(), "\"deleted\":\"copy1\"") != 0);
    CHECK(mem_find("B:/7CM/LUTS/copy1.bin") == 0);

    /* 5b) UTF-8 包名：中文上传/列表/详情/删除；非法 UTF-8 与超 56 字节拒绝 */
    static const char zh_utf8[] = "\xE4\xB8\xAD\xE6\x96\x87"; /* 中文 */
    static const char zh_path[] = "B:/7CM/LUTS/\xE4\xB8\xAD\xE6\x96\x87.bin";
    http_req("PUT", "/api/v1/packs/%E4%B8%AD%E6%96%87", token, pack, pack_len);
    CHECK(resp_status() == 200);
    CHECK(strstr(resp_body(), "\"overwritten\":false") != 0);
    CHECK(mem_find(zh_path) != 0);
    http_req("GET", "/api/v1/packs", token, 0, 0);
    CHECK(resp_status() == 200);
    CHECK(strstr(resp_body(), zh_utf8) != 0);
    http_req("GET", "/api/v1/packs/%E4%B8%AD%E6%96%87", token, 0, 0);
    CHECK(resp_status() == 200);
    CHECK(strstr(resp_body(), "\"valid\":true") != 0);
    http_req("DELETE", "/api/v1/packs/%E4%B8%AD%E6%96%87", token, 0, 0);
    CHECK(resp_status() == 200);
    CHECK(strstr(resp_body(), zh_utf8) != 0);
    CHECK(mem_find(zh_path) == 0);
    http_req("PUT", "/api/v1/packs/%FF", token, pack, pack_len);
    CHECK(resp_status() == 400);
    CHECK(strstr(resp_body(), "bad_name") != 0);
    /* 19 个中文 = 57 字节 > 56 字节上限 */
    http_req("PUT", "/api/v1/packs/%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD%E4%B8%AD", token, pack, pack_len);
    CHECK(resp_status() == 400);
    CHECK(strstr(resp_body(), "bad_name") != 0);

    /* 6) 页面 MENU 离开（非切视图）：回第 7 页签且会话保持；再进入 OK 停止 */
    CHECK(zvc_mod_phonelink.leave(G_UI) == ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    CHECK(g_hook_count == 1 && g_listen_on);
    CHECK(zvc_mod_phonelink.enter(G_UI, 0u) == 1);
    CHECK(zvc_mod_phonelink.action(G_UI, ZVC_UI_KEY_OK) == 1);
    CHECK(g_hook_count == 1 && !g_listen_on);
    CHECK(g_hud_shown == 0); /* 停止后叠加条收起 */
    CHECK(g_pm_inhibit_calls == 1 && g_pm_release_calls == 1);
    CHECK(dlna_bytes_are(g_p1_orig, g_p2_orig)); /* 补丁已撤销 */
    CHECK(g_reopen_tab7_calls == 0);
    CHECK(strstr(g_last_text[PL_L_STATE], "已停止") != 0);
    CHECK(strstr(g_last_text[PL_L_NOTICE], "已停止") != 0);

    /* 7) 原厂视图退出（64321 关闭、库仍映射）自动收尾 */
    g_dlna_present = 0;
    g_dlna_listening = 0;
    g_now += 100u;
    CHECK(zvc_mod_phonelink.action(G_UI, ZVC_UI_KEY_OK) == 1);
    CHECK(g_view_calls == 2);
    CHECK(zvc_mod_phonelink.leave(G_UI) == ZVC_UI_LEAVE_CLOSE_TO_VIEW);
    CHECK(zvc_mod_phonelink.enter(G_UI, 0u) == 1); /* 便于观察重绘 */
    simulate_view_ready();
    CHECK(strstr(g_last_text[PL_L_STATE], "服务中") != 0);
    fake_view_close(); /* 原厂退出：视图池 0xB0 消失 */
    g_now += 200u;
    pump_once();
    CHECK(g_hook_count == 1 && !g_listen_on);
    CHECK(g_hud_shown == 0); /* 原厂视图退出后叠加条收起 */
    CHECK(g_pm_inhibit_calls == 2 && g_pm_release_calls == 2);
    CHECK(dlna_bytes_are(g_p1_orig, g_p2_orig));
    CHECK(g_reopen_tab7_calls == 0);
    CHECK(strstr(g_last_text[PL_L_STATE], "已停止") != 0);
    CHECK(strstr(g_last_text[PL_L_NOTICE], "已退出") != 0);

    /* 8) 原厂视图退出（DLNA 库卸载）自动收尾 */
    g_dlna_present = 0;
    g_dlna_listening = 0;
    g_now += 100u;
    CHECK(zvc_mod_phonelink.action(G_UI, ZVC_UI_KEY_OK) == 1);
    CHECK(g_view_calls == 3);
    CHECK(zvc_mod_phonelink.leave(G_UI) == ZVC_UI_LEAVE_CLOSE_TO_VIEW);
    CHECK(zvc_mod_phonelink.enter(G_UI, 0u) == 1);
    simulate_view_ready();
    CHECK(strstr(g_last_text[PL_L_STATE], "服务中") != 0);
    g_dlna_present = 0; /* 库卸载 */
    g_now += 1000u;
    pump_once();
    CHECK(g_hook_count == 1 && !g_listen_on);
    CHECK(g_pm_inhibit_calls == 3 && g_pm_release_calls == 3);
    CHECK(strstr(g_last_text[PL_L_NOTICE], "已退出") != 0);

    /* 9) 空闲超时 vs 请求续期；超时合成 MENU 退出原厂视图 */
    g_dlna_present = 0;
    g_dlna_listening = 0;
    g_now += 100u;
    CHECK(zvc_mod_phonelink.action(G_UI, ZVC_UI_KEY_OK) == 1);
    CHECK(g_view_calls == 4);
    CHECK(zvc_mod_phonelink.leave(G_UI) == ZVC_UI_LEAVE_CLOSE_TO_VIEW);
    simulate_view_ready();
    int reopen_before = g_reopen_tab7_calls;
    int inhibit_before = g_pm_inhibit_calls, release_before = g_pm_release_calls;
    g_now += 9u * 60u * 1000u;
    http_req("GET", "/api/v1/info", token, 0, 0); /* 活动续期 */
    CHECK(resp_status() == 200);
    g_now += 2u * 60u * 1000u;
    pump_once();
    CHECK(g_hook_count == 1 && g_listen_on && g_pm_release_calls == release_before);
    CHECK(zvc_mod_phonelink.enter(G_UI, 0u) == 1); /* 进入页面后观察超时提示 */
    g_now += 10u * 60u * 1000u + 1000u;
    pump_once();
    CHECK(g_hook_count == 1 && !g_listen_on);
    CHECK(g_pm_inhibit_calls == inhibit_before && g_pm_release_calls == release_before + 1);
    CHECK(g_reopen_tab7_calls == reopen_before + 1);
    CHECK(dlna_bytes_are(g_p1_orig, g_p2_orig));
    CHECK(strstr(g_last_text[PL_L_STATE], "已停止") != 0);
    CHECK(strstr(g_last_text[PL_L_NOTICE], "超时") != 0);

    /* 10) 端口占用回滚：不调用 openView、补丁撤销、不抑制 PM */
    int view_before = g_view_calls;
    int open_view_inhibit_before = g_pm_inhibit_calls;
    int open_view_release_before = g_pm_release_calls;
    g_listen_fail = 1;
    CHECK(zvc_mod_phonelink.action(G_UI, ZVC_UI_KEY_OK) == 1);
    CHECK(g_view_calls == view_before);
    CHECK(g_hook_count == 1 && !g_listen_on);
    CHECK(g_pm_inhibit_calls == open_view_inhibit_before &&
          g_pm_release_calls == open_view_release_before);
    CHECK(dlna_bytes_are(g_p1_orig, g_p2_orig));
    CHECK(strstr(g_last_text[PL_L_NOTICE], "占用") != 0);
    g_listen_fail = 0;

    /* 11) 启动超时回滚：原厂视图已创建但 DLNA 一直未出现，超时合成 MENU 关闭原厂视图 */
    g_dlna_present = 0;
    g_dlna_listening = 0;
    reopen_before = g_reopen_tab7_calls;
    release_before = g_pm_release_calls;
    CHECK(zvc_mod_phonelink.action(G_UI, ZVC_UI_KEY_OK) == 1);
    CHECK(g_view_calls == view_before + 1);
    CHECK(zvc_mod_phonelink.leave(G_UI) == ZVC_UI_LEAVE_CLOSE_TO_VIEW);
    CHECK(zvc_mod_phonelink.enter(G_UI, 0u) == 1);
    g_now += PL_START_TIMEOUT_MS + 1u;
    pump_once();
    CHECK(g_hook_count == 1 && !g_listen_on);
    CHECK(g_pm_release_calls == release_before + 1);
    CHECK(g_reopen_tab7_calls == reopen_before + 1);
    CHECK(dlna_bytes_are(g_p1_orig, g_p2_orig));
    CHECK(strstr(g_last_text[PL_L_NOTICE], "超时") != 0);

    /* 12) openView 被原厂拒绝（视图池未出现 0xB0、未切走页面、DLNA 未出现）：快速失败并恢复门禁补丁 */
    vu2_reset();
    g_dlna_present = 0;
    g_dlna_listening = 0;
    g_fake_view_creates = 0;
    g_now += 100u;
    reopen_before = g_reopen_tab7_calls;
    release_before = g_pm_release_calls;
    view_before = g_view_calls;
    CHECK(zvc_mod_phonelink.action(G_UI, ZVC_UI_KEY_OK) == 1);
    CHECK(g_view_calls == view_before + 1);
    CHECK(vu2_is_patched());
    g_now += PL_VIEW_REJECT_MS + 1u;
    pump_once();
    g_fake_view_creates = 1;
    CHECK(g_hook_count == 1 && !g_listen_on);
    CHECK(g_pm_release_calls == release_before + 1);
    CHECK(g_reopen_tab7_calls == reopen_before);
    CHECK(vu2_is_original());
    CHECK(dlna_bytes_are(g_p1_orig, g_p2_orig));
    CHECK(strstr(g_last_text[PL_L_NOTICE], "拒绝") != 0);

    /* 13) 路线 B：BLE 连接事件置 pending，帧泵自动启动会话（无需按 OK；页面关闭也生效） */
    CHECK(zvc_mod_phonelink.leave(G_UI) == ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    {
        int view_b = g_view_calls;
        int inhibit_b = g_pm_inhibit_calls;
        int release_b = g_pm_release_calls;
        pl_bt_note_connection(0u); /* DISCONNECT 不应触发 */
        g_now += 100u;
        pump_once();
        CHECK(g_view_calls == view_b && !g_listen_on && g_hook_count == 1);
        pl_bt_note_connection(1u); /* CONNECT 触发 */
        pump_once();
        CHECK(g_view_calls == view_b + 1 && g_listen_on && g_hook_count == 1);
        CHECK(g_pm_inhibit_calls == inhibit_b + 1 && g_pm_release_calls == release_b);
        g_now += 150u;
        pump_once();
        CHECK(g_hud_shown == 1); /* 未打开 page7 时 BLE 触发也显示 HUD */
        CHECK(zvc_mod_phonelink.enter(G_UI, 0u) == 1);
        CHECK(zvc_mod_phonelink.action(G_UI, ZVC_UI_KEY_OK) == 1);
        CHECK(!g_listen_on && g_hook_count == 1);
        CHECK(g_pm_release_calls == release_b + 1);
        pl_bt_note_connection(1u); /* 残留 pending 清理验证 */
        CHECK(pl_bt_take_pending() == 1);
        CHECK(pl_bt_take_pending() == 0);
    }

    free(pack);
    if (g_fail) { fprintf(stderr, "phonelink host test FAILED\n"); return 1; }
    printf("phonelink ok\n");
    return 0;
}
