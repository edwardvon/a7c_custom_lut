/* 动态模块装载/arena/services 主机单测驱动（docs/40-UI与菜单/42 §9.3）。
 * 由 tools/test_ui_mod_loader.py 调用，每次一个子场景独立进程。
 * 直接 include a7c_ui_services.c 以覆盖其内部设备胶水（dev_* / 静态表）。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "../src/zvc_platform.h"
#include "../src/zvc_boot/pack_import_sd.h"
#include "../src/ui_core/a7c_ui_services.c"
#include "../src/host_svc/a7c_ui_svc.h"

/* ---------------- 链接桩 ---------------- */
static int g_pool_alloc_calls;
static int g_pool_alloc_fail;

const uint32_t zvc_ui_label_attr[ZVC_UI_ATTR_COUNT] = {0};

uint32_t zvc_ui_libobj_base(void) { return 0x12340000u; }
uint32_t zvc_ui_libobj_addr(uint32_t off) { return 0x12340000u + off; }
int zvc_ui_layer_new(ZvcUiLayer *ly, const char *name, int clear_flag)
{ (void)name; (void)clear_flag; if (ly) { ly->id = 1u; ly->layer = 2u; } return 1; }
void zvc_ui_layer_top(uint32_t layer) { (void)layer; }
void zvc_ui_layer_active(uint32_t layer, int on) { (void)layer; (void)on; }
void zvc_ui_layer_show(uint32_t layer) { (void)layer; }
void zvc_ui_layer_hide(uint32_t layer) { (void)layer; }
void *zvc_ui_pool_alloc(uint32_t bytes)
{
    g_pool_alloc_calls++;
    if (g_pool_alloc_fail || !bytes) return 0;
    return calloc(1u, bytes);
}
uint32_t zvc_ui_fbits(uint32_t v) { return v; }
void zvc_ui_panel_color(void *p, ZvcUiColor c) { (void)p; (void)c; }
void zvc_ui_panel_rect_i(void *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{ (void)p; (void)x; (void)y; (void)w; (void)h; }
void zvc_ui_panel_rect(void *p, float x, float y, float w, float h)
{ (void)p; (void)x; (void)y; (void)w; (void)h; }
void zvc_ui_panel_init(const ZvcUiLayer *ly, void *p, float x, float y,
                       float w, float h, ZvcUiColor c)
{ (void)ly; (void)p; (void)x; (void)y; (void)w; (void)h; (void)c; }
void zvc_ui_panel_init_i(const ZvcUiLayer *ly, void *p, uint32_t x, uint32_t y,
                         uint32_t w, uint32_t h, ZvcUiColor c)
{ (void)ly; (void)p; (void)x; (void)y; (void)w; (void)h; (void)c; }
void zvc_ui_label_font(void *p, uint32_t font_attr) { (void)p; (void)font_attr; }
int zvc_ui_label_init(const ZvcUiLayer *ly, void *p, float x, float y,
                      float w, float h, uint32_t ha, const char *text,
                      const uint32_t *attr)
{ (void)ly; (void)p; (void)x; (void)y; (void)w; (void)h; (void)ha; (void)text; (void)attr; return 1; }
int zvc_ui_label_init_i(const ZvcUiLayer *ly, void *p, uint32_t x, uint32_t y,
                        uint32_t w, uint32_t h, uint32_t ha, const char *text,
                        const uint32_t *attr)
{ (void)ly; (void)p; (void)x; (void)y; (void)w; (void)h; (void)ha; (void)text; (void)attr; return 1; }
static char g_label_log[32][40];
static int g_label_log_n;
void zvc_ui_label_rect_i(void *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    (void)p; (void)x; (void)y; (void)w; (void)h;
}

void zvc_ui_label_text(void *p, const char *text)
{
    (void)p;
    if (g_label_log_n < 32) {
        int i = 0;
        while (i < 39 && text && text[i]) {
            g_label_log[g_label_log_n][i] = text[i];
            i++;
        }
        g_label_log[g_label_log_n][i] = 0;
        g_label_log_n++;
    }
}
uint32_t zvc_ui_view(const ZvcUi *ui) { (void)ui; return 0x20u; }
void *zvc_ui_pool(ZvcUi *ui, uint32_t bytes) { (void)ui; return zvc_ui_pool_alloc(bytes); }
int32_t zvc_ui_launch(ZvcUi *ui, const A7cUiModule *mod) { (void)ui; (void)mod; return 0; }
const char *zvc_sd_lang_text(uint32_t id)
{
    static char b[32];
    snprintf(b, sizeof(b), "S%u", (unsigned)id);
    return b;
}

/* ---------------- 业务服务组（pack/lv）桩 ---------------- */
ZvcUiRouteState zvc_ui_route_state;
char g_lut_code[19][5];
ZvcUiBinding zvc_ui_binding;
static int g_fake_lv_reloads;
uint32_t lv_reload_bundle(void) { g_fake_lv_reloads++; return 0; }

/* v3 共享 pack 状态后端桩 */
static int g_pack_load_state_calls;
static int g_pack_save_state_calls;
static uint32_t g_pack_save_sel;
static int g_pack_sync_state_calls;
static int g_reopen_calls;
int lv_biz_pack_load_state(void) { g_pack_load_state_calls++; return 0; }
int lv_biz_pack_save_state(uint32_t sel)
{
    g_pack_save_state_calls++;
    g_pack_save_sel = sel;
    return 0;
}
int lv_biz_pack_sync_state(void) { g_pack_sync_state_calls++; return 0; }
void zvc_ui_reopen_menu_tab7(void) { g_reopen_calls++; }

static char g_fake_active[ZVC_PACK_NAME_BYTES];
static char g_fake_last_name[ZVC_PACK_NAME_BYTES];
static int g_fake_scan_rc;
static uint32_t g_fake_scan_count;
static int g_fake_one_rc;
static int g_fake_activate_rc;
static int g_fake_sink_delete_rc;
static int g_fake_sink_set_active_calls;
static int g_fake_sink_activate_calls;

void zvc_make_look_code(const char *look_id, char out[5])
{
    (void)look_id;
    out[0] = 0;
}

uint32_t zvc_name_length(const char *s)
{
    uint32_t n = 0;
    while (s && s[n]) n++;
    return n;
}
int zvc_pack_name_valid(const char *name)
{
    if (!name || !name[0]) return 0;
    uint32_t n = zvc_name_length(name);
    if (n >= ZVC_PACK_NAME_BYTES) return 0;
    for (uint32_t i = 0; i < n; i++) {
        char ch = name[i];
        if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' ||
            (unsigned char)ch < 32u)
            return 0;
    }
    return 1;
}
int zvc_pack_compare(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}
int zvc_walk_packs(int (*visit)(long, const char *, void *), void *arg)
{
    (void)visit; (void)arg;
    return 0;
}
int zvc_read_pack(long dir, const char *name, uint8_t *buf)
{
    (void)dir; (void)name; (void)buf;
    return -2;
}
int zvc_active_name(char *name)
{
    snprintf(name, ZVC_PACK_NAME_BYTES, "%s", g_fake_active);
    return (int)strlen(name);
}
int zvc_write_active_name(const char *name)
{
    snprintf(g_fake_active, sizeof(g_fake_active), "%s", name ? name : "");
    return 0;
}
int zvc_clear_active_name(void)
{
    g_fake_active[0] = 0;
    return 0;
}
int zvc_sync_directory(const char *path)
{
    (void)path;
    return 0;
}
static int fake_delete_stored(void *ctx, const char *name)
{
    (void)ctx;
    snprintf(g_fake_last_name, ZVC_PACK_NAME_BYTES, "%s", name);
    return g_fake_sink_delete_rc;
}
static int fake_set_active(void *ctx, const char *name)
{
    (void)ctx; (void)name;
    g_fake_sink_set_active_calls++;
    return 0;
}
static int fake_activate(void *ctx, const char *name)
{
    (void)ctx; (void)name;
    g_fake_sink_activate_calls++;
    return 0;
}
void zvc_import_dir_source(ZvcImportDirCtx *ctx, const char *dir,
                           ZvcImportSource *out)
{
    (void)dir;
    memset(out, 0, sizeof(*out));
    out->ctx = ctx;
}
void zvc_import_sd_source(ZvcImportSdCtx *ctx, const ZvcFsysApi *api,
                          const char *dir, ZvcImportSource *out)
{
    (void)api; (void)dir;
    memset(out, 0, sizeof(*out));
    out->ctx = ctx;
}
void zvc_import_pair_source(ZvcImportPairCtx *ctx, const ZvcImportSource *first,
                            const ZvcImportSource *second, ZvcImportSource *out)
{
    (void)first; (void)second;
    memset(out, 0, sizeof(*out));
    out->ctx = ctx;
}
void zvc_import_pack_sink_init(ZvcImportSink *sink, ZvcImportPackSink *ctx,
                               ZvcImportWorkspace *ws,
                               int (*activate)(void *, const char *),
                               void *activate_ctx)
{
    memset(ctx, 0, sizeof(*ctx));
    ctx->ws = ws;
    ctx->activate = activate;
    ctx->activate_ctx = activate_ctx;
    memset(sink, 0, sizeof(*sink));
    sink->ctx = ctx;
    sink->delete_stored = fake_delete_stored;
    sink->set_active = fake_set_active;
    sink->activate = fake_activate;
}
int zvc_import_scan(const ZvcImportSource *src, ZvcImportWorkspace *ws,
                    ZvcImportItem *items, uint32_t cap, uint32_t *out_count)
{
    (void)src; (void)ws;
    if (out_count) *out_count = g_fake_scan_count;
    if (g_fake_scan_count > 0u && cap > 0u && items) {
        snprintf(items[0].name, sizeof(items[0].name), "ImpA");
        items[0].size = 4242u;
    }
    return g_fake_scan_rc;
}
int zvc_import_one(const ZvcImportSource *src, const ZvcImportSink *sink,
                   ZvcImportWorkspace *ws, const char *name, int make_active)
{
    (void)src; (void)sink; (void)ws; (void)make_active;
    snprintf(g_fake_last_name, ZVC_PACK_NAME_BYTES, "%s", name);
    return g_fake_one_rc;
}
int zvc_import_activate_stored(const ZvcImportSink *sink,
                               ZvcImportWorkspace *ws, const char *name)
{
    (void)sink; (void)ws;
    snprintf(g_fake_last_name, ZVC_PACK_NAME_BYTES, "%s", name);
    return g_fake_activate_rc;
}

static int g_reg_add_calls, g_reg_remove_calls;
static int g_reg_add_rc;
static const A7cUiModule *g_reg_last;
int32_t zvc_ui_registry_add(const A7cUiModule *m)
{
    g_reg_add_calls++;
    g_reg_last = m;
    return g_reg_add_rc;
}
void zvc_ui_registry_remove(const A7cUiModule *m)
{
    (void)m;
    g_reg_remove_calls++;
}
static int g_page7_reg_calls;
static int g_page7_remove_calls;
static const A7cUiModule *g_page7_owner;
static const A7cPage7Def *g_page7_def;
void a7c_ui_page7_register(const A7cUiModule *m, const A7cPage7Def *def)
{
    g_page7_reg_calls++;
    g_page7_owner = m;
    g_page7_def = def;
}
void a7c_ui_page7_remove(const A7cUiModule *m)
{
    (void)m;
    g_page7_remove_calls++;
}

static int g_evt_install_calls, g_pump_install_calls;
static int g_evt_install_rc, g_pump_install_rc;
int32_t a7c_ui_evt_hook_install(void)
{
    g_evt_install_calls++;
    return g_evt_install_rc;
}
int32_t a7c_ui_pump_hook_install(void)
{
    g_pump_install_calls++;
    return g_pump_install_rc;
}

/* fsys 桩 */
static int g_fs_mounted = 1;
static int g_fs_list_ret_override = -999;
static ZvcFsysListEntry g_fs_ents[8];
static int g_fs_ent_n;
static int g_fs_list_calls;
static int g_fs_no_tree;
static const char *g_fs_last_dir;
static uint32_t g_fs_last_cap;
static char g_fs_last_path[128];
static int g_fs_read_fail;
static const uint8_t *g_fs_file_data;
static uint32_t g_fs_file_len;
static const ZvcFsysApi g_fs_api;

const ZvcFsysApi *zvc_a7c_fsys_api(void) { return &g_fs_api; }
int zvc_fsys_mounted(const ZvcFsysApi *api) { (void)api; return g_fs_mounted; }
int zvc_fsys_list_dir(const ZvcFsysApi *api, const char *dir, const char *glob,
                      void *find_info, ZvcFsysListEntry *out, int max)
{
    (void)api; (void)glob; (void)find_info;
    g_fs_list_calls++;
    g_fs_last_dir = dir;
    if (g_fs_list_ret_override != -999)
        return g_fs_list_ret_override;
    if (!g_fs_no_tree) {
        const char *sub = 0;
        if (strcmp(dir, "B:/") == 0)
            sub = "7CM";
        else if (strcmp(dir, "B:/7CM") == 0)
            sub = "MODS";
        if (sub) {
            if (max <= 0)
                return 0;
            memset(&out[0], 0, sizeof(out[0]));
            snprintf(out[0].name, sizeof(out[0].name), "%s", sub);
            snprintf(out[0].short_name, sizeof(out[0].short_name), "%s", sub);
            out[0].attr = ZVC_FSYS_ATTR_DIR;
            return 1;
        }
    }
    int n = g_fs_ent_n < max ? g_fs_ent_n : max;
    for (int i = 0; i < n; i++)
        out[i] = g_fs_ents[i];
    return g_fs_ent_n;
}
int zvc_fsys_find_entry(const ZvcFsysApi *api, const char *dir, const char *name,
                        int want_dir, void *find_info)
{
    (void)api; (void)want_dir; (void)find_info;
    if (g_fs_list_ret_override != -999) {
        if (g_fs_list_ret_override < 0)
            return g_fs_list_ret_override;
        return g_fs_list_ret_override > 0 ? 1 : 0;
    }
    if (g_fs_no_tree)
        return 0;
    if (strcmp(dir, "B:/") == 0 && strcmp(name, "7CM") == 0)
        return 1;
    if (strcmp(dir, "B:/7CM") == 0 && strcmp(name, "MODS") == 0)
        return 1;
    return 0;
}
int zvc_fsys_read_file(const ZvcFsysApi *api, const char *path,
                       void *buf, uint32_t cap, uint32_t *out_len)
{
    (void)api;
    g_fs_last_cap = cap;
    snprintf(g_fs_last_path, sizeof(g_fs_last_path), "%s", path);
    if (g_fs_read_fail || !g_fs_file_data)
        return ZVC_FSYS_EIO;
    uint32_t n = g_fs_file_len < cap ? g_fs_file_len : cap;
    memcpy(buf, g_fs_file_data, n);
    if (out_len)
        *out_len = n;
    return ZVC_FSYS_OK;
}
int zvc_sd_pack_exists(const ZvcFsysApi *api, const char *dir, const char *name)
{
    (void)api; (void)dir; (void)name;
    return 0;
}
int zvc_sd_read_pack(const ZvcFsysApi *api, const char *dir, const char *name,
                     uint8_t *buf, uint32_t cap, uint32_t *out_len)
{
    (void)api; (void)dir; (void)name; (void)buf; (void)cap;
    if (out_len) *out_len = 0u;
    return ZVC_FSYS_ENOENT;
}
int zvc_sd_write_pack(const ZvcFsysApi *api, const char *dir, const char *name,
                      const uint8_t *bytes, uint32_t len)
{
    (void)api; (void)dir; (void)name; (void)bytes; (void)len;
    return ZVC_FSYS_EIO;
}
int zvc_sd_remove_pack(const ZvcFsysApi *api, const char *dir, const char *name)
{
    (void)api; (void)dir; (void)name;
    return ZVC_FSYS_ENOENT;
}

/* ---------------- 断言/工具 ---------------- */
#define CHECK(cond) do { \
    if (!(cond)) { \
        printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1; \
    } \
} while (0)

static uint8_t *load_file(const char *path, uint32_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) { printf("FAIL cannot open %s\n", path); return 0; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return 0; }
    uint8_t *b = (uint8_t *)malloc((size_t)sz + 1u);
    if (!b) { fclose(f); return 0; }
    size_t n = fread(b, 1u, (size_t)sz, f);
    fclose(f);
    if (n != (size_t)sz) { free(b); return 0; }
    *out_len = (uint32_t)sz;
    return b;
}

static int g_mod_seq;
static A7cUiModule g_mods[64];
static const char *g_mod_ids[64];
static char *dup_str(const char *s)
{
    size_t n = strlen(s) + 1u;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}
static const A7cUiModule *mk_mod(const char *id)
{
    int i = g_mod_seq++;
    g_mod_ids[i] = id;
    memset(&g_mods[i], 0, sizeof(g_mods[i]));
    g_mods[i].struct_size = (uint32_t)sizeof(A7cUiModule);
    g_mods[i].id = id;
    g_mods[i].title = 1u;
    g_mods[i].route = 0u;
    g_mods[i].kind = ZVC_UI_KIND_PAGE;
    g_mods[i].panel_budget = 2u;
    g_mods[i].label_budget = 2u;
    g_mods[i].order = (int16_t)i;
    return &g_mods[i];
}
/* ---------------- 装载器 fake ops ---------------- */
typedef struct {
    char id[16];
    uint32_t size;
    const uint8_t *data;
    uint32_t data_len;
    int read_fail;
    const A7cUiModule *mod;
    int entry_null;
    int32_t add_rc;
} FEnt;

typedef struct {
    FEnt ents[16];
    int ent_n;
    int list_rc; /* 0=正常; -1/-2 注入错误 */
    int list_calls, read_calls, map_tmp_calls, unmap_tmp_calls;
    int map_image_calls, unmap_image_calls, flush_calls, entry_calls;
    int owner_begin_calls, owner_end_calls, rollback_calls;
    int add_calls, remove_calls;
    int map_tmp_fail, map_image_fail;
    uint8_t tmp_buf[A7C_MOD_MAX_FILE + 64u];
    uint32_t tmp_size_seen;
    uint8_t *img_ptrs[32];
    uint32_t img_spans[32];
    uint32_t img_bases[32];
    int img_n;
    uint8_t *last_unmapped;
    uint32_t last_unmapped_span;
    const void *last_token;
    uint32_t last_budget;
    const void *rollback_token;
    const A7cUiModule *busy_mod;
    int busy_flag;
    FEnt *pending;
    int reenter_flag;
    uint32_t reenter_rc;
    int unload_in_entry;
    uint32_t unload_in_entry_rc;
    uint32_t entry_vaddr_seen;
    uint32_t base_seen;
    uint32_t abi_seen[16];
    int abi_n;
    /* v1 声明式原生钩子 / 命令模块回调观测 */
    int call_init_calls;
    int mod_hooks_calls, mod_hooks_remove_calls;
    int mod_cmds_calls, mod_cmds_remove_calls;
    int hook_fail, cmds_fail;
    uint32_t hook_magic_seen, hook_count_seen;
    uint32_t hook_base_seen, hook_span_seen;
    uint32_t cmds_count_seen, cmds_base_seen, cmds_span_seen;
    int add_seq, hooks_seq, init_seq, cmds_seq;
    int hooks_rm_seq, cmds_rm_seq, remove_seq;
    int seq;
} FakeCtx;

static FakeCtx fc;

static int32_t f_list(void *ctx, A7cModFileEnt *out, uint32_t max)
{
    FakeCtx *c = (FakeCtx *)ctx;
    c->list_calls++;
    if (c->list_rc) return c->list_rc;
    uint32_t n = (uint32_t)c->ent_n;
    if (n > max) n = max;
    for (uint32_t i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof(out[i]));
        snprintf(out[i].id, sizeof(out[i].id), "%s", c->ents[i].id);
        out[i].size = c->ents[i].size;
    }
    return c->ent_n;
}
static int32_t f_read(void *ctx, const char *id, uint8_t *buf, uint32_t cap)
{
    FakeCtx *c = (FakeCtx *)ctx;
    c->read_calls++;
    for (int i = 0; i < c->ent_n; i++) {
        if (strcmp(c->ents[i].id, id) == 0) {
            FEnt *e = &c->ents[i];
            c->pending = e;
            if (e->read_fail) return -1;
            if (e->data_len > cap) return -1;
            memcpy(buf, e->data, e->data_len);
            return (int32_t)e->data_len;
        }
    }
    return -1;
}
static uint8_t *f_map_tmp(void *ctx, uint32_t size)
{
    FakeCtx *c = (FakeCtx *)ctx;
    c->map_tmp_calls++;
    c->tmp_size_seen = size;
    if (c->map_tmp_fail) return 0;
    return c->tmp_buf;
}
static void f_unmap_tmp(void *ctx, uint8_t *p, uint32_t size)
{
    FakeCtx *c = (FakeCtx *)ctx;
    (void)p; (void)size;
    c->unmap_tmp_calls++;
}
static uint8_t *f_map_image(void *ctx, uint32_t span)
{
    FakeCtx *c = (FakeCtx *)ctx;
    c->map_image_calls++;
    if (c->map_image_fail) return 0;
    uint8_t *p = (uint8_t *)malloc(span);
    if (!p) return 0;
    memset(p, 0xCC, span);
    int i = c->img_n++;
    c->img_ptrs[i] = p;
    c->img_spans[i] = span;
    c->img_bases[i] = 0x10000000u + (uint32_t)i * 0x40000u;
    return p;
}
static void f_unmap_image(void *ctx, uint8_t *img, uint32_t span)
{
    FakeCtx *c = (FakeCtx *)ctx;
    c->unmap_image_calls++;
    c->last_unmapped = img;
    c->last_unmapped_span = span;
    free(img);
}
static uint32_t f_image_base(void *ctx, uint8_t *img)
{
    FakeCtx *c = (FakeCtx *)ctx;
    for (int i = 0; i < c->img_n; i++)
        if (c->img_ptrs[i] == img) return c->img_bases[i];
    return 0;
}
static void f_flush_image(void *ctx, uint8_t *img, uint32_t span)
{
    FakeCtx *c = (FakeCtx *)ctx;
    (void)img; (void)span;
    c->flush_calls++;
}
static const A7cUiModule *f_call_entry(void *ctx, uint8_t *img, uint32_t base,
                                       uint32_t entry_vaddr, uint32_t abi)
{
    FakeCtx *c = (FakeCtx *)ctx;
    (void)img;
    c->entry_calls++;
    c->base_seen = base;
    c->entry_vaddr_seen = entry_vaddr;
    if (c->abi_n < 16)
        c->abi_seen[c->abi_n++] = abi;
    if (c->reenter_flag) c->reenter_rc = a7c_ui_modules_ensure_loaded();
    if (c->unload_in_entry) c->unload_in_entry_rc = a7c_mod_unload("fx_a");
    if (!c->pending || c->pending->entry_null) return 0;
    return c->pending->mod;
}
static void f_owner_begin(void *ctx, const void *token, uint32_t budget)
{
    FakeCtx *c = (FakeCtx *)ctx;
    c->owner_begin_calls++;
    c->last_token = token;
    c->last_budget = budget;
}
static void f_owner_end(void *ctx) { ((FakeCtx *)ctx)->owner_end_calls++; }
static void f_owner_rollback(void *ctx, const void *token)
{
    FakeCtx *c = (FakeCtx *)ctx;
    c->rollback_calls++;
    c->rollback_token = token;
}
static int32_t f_mod_add(void *ctx, const void *token, const A7cUiModule *m,
                         uint32_t budget, const char *file_id)
{
    FakeCtx *c = (FakeCtx *)ctx;
    (void)token; (void)m; (void)budget; (void)file_id;
    c->add_calls++;
    c->add_seq = ++c->seq;
    return c->pending ? c->pending->add_rc : 0;
}
static int32_t f_call_init(void *ctx, uint8_t *img, uint32_t base,
                           uint32_t init_vaddr, uint32_t abi)
{
    FakeCtx *c = (FakeCtx *)ctx;
    (void)img; (void)base; (void)init_vaddr; (void)abi;
    c->call_init_calls++;
    c->init_seq = ++c->seq;
    return 0;
}
static int32_t f_mod_hooks(void *ctx, const void *token, const A7cUiModule *m,
                           const A7cNativeHookDef *def, uint32_t base,
                           uint32_t span)
{
    FakeCtx *c = (FakeCtx *)ctx;
    (void)token; (void)m;
    c->mod_hooks_calls++;
    c->hooks_seq = ++c->seq;
    if (def) {
        c->hook_magic_seen = def->magic;
        c->hook_count_seen = def->count;
    }
    c->hook_base_seen = base;
    c->hook_span_seen = span;
    return c->hook_fail ? -1 : 0;
}
static void f_mod_hooks_remove(void *ctx, const A7cUiModule *m)
{
    FakeCtx *c = (FakeCtx *)ctx;
    (void)m;
    c->mod_hooks_remove_calls++;
    c->hooks_rm_seq = ++c->seq;
}
static int32_t f_mod_cmds(void *ctx, const A7cUiModule *m, const A7cCmdDef *def,
                          uint32_t base, uint32_t span)
{
    FakeCtx *c = (FakeCtx *)ctx;
    (void)m;
    c->mod_cmds_calls++;
    c->cmds_seq = ++c->seq;
    if (def)
        c->cmds_count_seen = def->count;
    c->cmds_base_seen = base;
    c->cmds_span_seen = span;
    return c->cmds_fail ? -1 : 0;
}
static void f_mod_cmds_remove(void *ctx, const A7cUiModule *m)
{
    FakeCtx *c = (FakeCtx *)ctx;
    (void)m;
    c->mod_cmds_remove_calls++;
    c->cmds_rm_seq = ++c->seq;
}
static void f_mod_remove(void *ctx, const A7cUiModule *m)
{
    FakeCtx *c = (FakeCtx *)ctx;
    (void)m;
    c->remove_calls++;
    c->remove_seq = ++c->seq;
}
static int32_t f_mod_busy(void *ctx, const A7cUiModule *m)
{
    FakeCtx *c = (FakeCtx *)ctx;
    return c->busy_flag && c->busy_mod == m;
}

static A7cModOps make_ops(void)
{
    A7cModOps o;
    memset(&o, 0, sizeof(o));
    o.ctx = &fc;
    o.list_mods = f_list;
    o.read_mod = f_read;
    o.map_tmp = f_map_tmp;
    o.unmap_tmp = f_unmap_tmp;
    o.map_image = f_map_image;
    o.unmap_image = f_unmap_image;
    o.image_base = f_image_base;
    o.flush_image = f_flush_image;
    o.call_entry = f_call_entry;
    o.call_init = f_call_init;
    o.owner_begin = f_owner_begin;
    o.owner_end = f_owner_end;
    o.owner_rollback = f_owner_rollback;
    o.mod_add = f_mod_add;
    o.mod_hooks = f_mod_hooks;
    o.mod_hooks_remove = f_mod_hooks_remove;
    o.mod_cmds = f_mod_cmds;
    o.mod_cmds_remove = f_mod_cmds_remove;
    o.mod_remove = f_mod_remove;
    o.mod_busy = f_mod_busy;
    return o;
}

static void reset_loader_fake(void)
{
    static A7cModOps o;
    memset(&fc, 0, sizeof(fc));
    a7c_arena_reset();
    a7c_mod_loader_reset();
    o = make_ops();
    a7c_mod_loader_set_ops(&o);
}

static void add_ent(int i, const char *id, const uint8_t *data, uint32_t len,
                    const A7cUiModule *mod)
{
    FEnt *e = &fc.ents[i];
    memset(e, 0, sizeof(*e));
    snprintf(e->id, sizeof(e->id), "%s", id);
    e->size = len;
    e->data = data;
    e->data_len = len;
    e->mod = mod;
}
/* ---------------- parse / build_image ---------------- */
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int t_parse(int argc, char **argv)
{
    CHECK(argc >= 3);
    uint32_t expect = (uint32_t)strtoul(argv[1], 0, 0);
    uint32_t len = 0;
    uint8_t *buf = load_file(argv[2], &len);
    CHECK(buf != 0);
    A7cModPlan plan;
    uint32_t rc = a7c_mod_parse_file(buf, len, &plan);
    printf("parse rc=%u span=%u segs=%u relocs=%u entry=0x%x ram=%u abi=%u\n",
           (unsigned)rc, (unsigned)plan.span, (unsigned)plan.seg_count,
           (unsigned)plan.reloc_count, (unsigned)plan.entry_vaddr,
           (unsigned)plan.ram_budget, (unsigned)plan.host_abi);
    free(buf);
    CHECK(rc == expect);
    return 0;
}

static int t_build_image(int argc, char **argv)
{
    CHECK(argc >= 2);
    uint32_t len = 0;
    uint8_t *file = load_file(argv[1], &len);
    CHECK(file != 0);
    A7cModPlan plan;
    CHECK(a7c_mod_parse_file(file, len, &plan) == A7C_MOD_OK);
    CHECK(plan.span > 0 && plan.span <= A7C_MOD_MAX_SPAN);
    uint8_t *img = (uint8_t *)malloc(plan.span);
    CHECK(img != 0);
    /* 第一遍 base=0：验证段拷贝/bss 清零与重定位原始槽位 */
    memset(img, 0xAA, plan.span);
    a7c_mod_build_image(file, &plan, img, 0u);
    uint32_t tail_bytes = 0;
    for (uint32_t i = 0; i < plan.seg_count; i++) {
        const A7cModSeg *s = &plan.segs[i];
        CHECK(s->vaddr + s->memsz <= plan.span);
        for (uint32_t j = 0; j < s->filesz; j++)
            CHECK(img[s->vaddr + j] == file[plan.payload_off + s->offset + j]);
        for (uint32_t j = s->filesz; j < s->memsz; j++) {
            CHECK(img[s->vaddr + j] == 0u);
            tail_bytes++;
        }
    }
    CHECK(tail_bytes > 0); /* fx_a 含 bss */
    CHECK(plan.reloc_count > 0); /* fx_a 含 R_ARM_RELATIVE */
    uint32_t *origs = (uint32_t *)malloc(plan.reloc_count * sizeof(uint32_t));
    CHECK(origs != 0);
    for (uint32_t i = 0; i < plan.reloc_count; i++) {
        uint32_t ro = plan.reloc_off + i * 8u;
        uint32_t off = rd32(file + ro);
        CHECK(off % 4u == 0u);
        origs[i] = rd32(img + off);
    }
    /* 第二遍 base=0x10000000：槽位 = 原值 + base，其余字节不变 */
    memset(img, 0xAA, plan.span);
    a7c_mod_build_image(file, &plan, img, 0x10000000u);
    for (uint32_t i = 0; i < plan.reloc_count; i++) {
        uint32_t ro = plan.reloc_off + i * 8u;
        uint32_t off = rd32(file + ro);
        CHECK(rd32(img + off) == origs[i] + 0x10000000u);
    }
    free(origs);
    printf("build ok span=%u segs=%u relocs=%u tail=%u\n",
           (unsigned)plan.span, (unsigned)plan.seg_count,
           (unsigned)plan.reloc_count, (unsigned)tail_bytes);
    free(img);
    free(file);
    return 0;
}

/* ---------------- loader ---------------- */
static int t_loader_success(int argc, char **argv)
{
    CHECK(argc >= 3);
    uint32_t la = 0, lb = 0;
    uint8_t *da = load_file(argv[1], &la);
    uint8_t *db = load_file(argv[2], &lb);
    CHECK(da && db);
    const A7cUiModule *ma = mk_mod("fx_a");
    const A7cUiModule *mb = mk_mod("fx_b");
    reset_loader_fake();
    add_ent(0, "fx_a", da, la, ma);
    add_ent(1, "fx_b", db, lb, mb);
    fc.ent_n = 2;

    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(fc.list_calls == 1);
    CHECK(fc.map_tmp_calls == 1);
    CHECK(fc.unmap_tmp_calls == 1);
    CHECK(fc.tmp_size_seen == ((A7C_MOD_MAX_FILE + 0xfffu) & ~0xfffu));
    CHECK(fc.read_calls == 2);
    CHECK(fc.map_image_calls == 2);
    CHECK(fc.flush_calls == 2);
    CHECK(fc.entry_calls == 2);
    CHECK(fc.owner_begin_calls == 2);
    CHECK(fc.owner_end_calls == 2);
    CHECK(fc.add_calls == 2);
    CHECK(a7c_mod_loaded_count() == 2u);
    CHECK(a7c_mod_loaded_at(0) == ma);
    CHECK(a7c_mod_loaded_at(1) == mb);
    CHECK(a7c_mod_loaded_at(2) == 0);
    const A7cModDiag *d = a7c_mod_diag();
    CHECK(d->loaded == 2u);
    CHECK(d->image_span_total > 0u);
    CHECK(d->arena_quota_total == 4096u); /* fx_a 4096 + fx_b 0 */
    CHECK(d->rejects[A7C_MOD_FAIL_COUNT] == 0u);

    /* 目录未变时重复调用：只探测列表，不重扫/不重读 */
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(fc.list_calls == 2);
    CHECK(fc.map_tmp_calls == 1);
    CHECK(fc.read_calls == 2);

    uint32_t span_before = d->image_span_total;
    CHECK(a7c_mod_unload("fx_a") == 0u);
    CHECK(fc.remove_calls == 1);
    CHECK(fc.unmap_image_calls == 1);
    CHECK(d->loaded == 1u);
    CHECK(d->image_span_total < span_before);
    CHECK(d->arena_quota_total == 0u);
    CHECK(a7c_mod_loaded_count() == 1u);
    CHECK(a7c_mod_loaded_at(0) == mb);
    /* 幂等 */
    CHECK(a7c_mod_unload("fx_a") == 0u);
    CHECK(a7c_mod_unload("no_such") == 0u);
    CHECK(a7c_mod_unload("") == 1u);
    CHECK(a7c_mod_unload(0) == 1u);
    CHECK(fc.remove_calls == 1);
    /* 卸载后目录未变：只探测列表，不重读 */
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(fc.list_calls == 3);
    printf("loader_success ok\n");
    free(da);
    free(db);
    return 0;
}

static int t_loader_limits(int argc, char **argv)
{
    /* argv[1]=fx_a argv[2]=fx_big(span~90K) argv[3]=fx_ram(20K budget) */
    CHECK(argc >= 4);
    uint32_t la = 0, lbig = 0, lram = 0;
    uint8_t *da = load_file(argv[1], &la);
    uint8_t *dbig = load_file(argv[2], &lbig);
    uint8_t *dram = load_file(argv[3], &lram);
    CHECK(da && dbig && dram);

    /* 1) loaded 上限 8：10 个不同 id 复用同一有效文件 */
    reset_loader_fake();
    for (int i = 0; i < 10; i++) {
        char id[16];
        snprintf(id, sizeof(id), "m%d", i);
        add_ent(i, id, da, la, mk_mod(dup_str(id)));
    }
    fc.ent_n = 10;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(a7c_mod_loaded_count() == 8u);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_NOMEM] == 2u);
    CHECK(fc.rollback_calls == 0);
    CHECK(fc.map_image_calls == 8);
    CHECK(fc.unmap_image_calls == 0);

    /* 2) map_image 失败 → NOMEM 且不 unmap_image */
    reset_loader_fake();
    add_ent(0, "fx_a", da, la, mk_mod("fx_a"));
    fc.ent_n = 1;
    fc.map_image_fail = 1;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(a7c_mod_loaded_count() == 0u);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_NOMEM] == 1u);
    CHECK(fc.unmap_image_calls == 0);
    CHECK(fc.owner_begin_calls == 0);

    /* 3) span 总量 384K：fx_big 约 90K，5 个超限 */
    reset_loader_fake();
    for (int i = 0; i < 5; i++) {
        char id[16];
        snprintf(id, sizeof(id), "bg%d", i);
        add_ent(i, id, dbig, lbig, mk_mod(dup_str(id)));
    }
    fc.ent_n = 5;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_NOMEM] >= 1u);
    CHECK(a7c_mod_loaded_count() <= 4u && a7c_mod_loaded_count() >= 3u);
    CHECK(a7c_mod_diag()->image_span_total <= A7C_MOD_TOTAL_SPAN);

    /* 4) arena 总量 96K：20K × 5**
     * (0..4)；第 5 个因 100K>96K 拒 NOMEM */
    reset_loader_fake();
    for (int i = 0; i < 5; i++) {
        char id[16];
        snprintf(id, sizeof(id), "rm%d", i);
        add_ent(i, id, dram, lram, mk_mod(dup_str(id)));
    }
    fc.ent_n = 5;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(a7c_mod_loaded_count() == 4u);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_NOMEM] == 1u);
    CHECK(a7c_mod_diag()->arena_quota_total == 4u * 20480u);

    printf("loader_limits ok\n");
    free(da); free(dbig); free(dram);
    return 0;
}
static int t_loader_failures(int argc, char **argv)
{
    /* argv[1]=fx_a argv[2]=fx_b argv[3]=bad_header */
    CHECK(argc >= 4);
    uint32_t la = 0, lb = 0, lh = 0;
    uint8_t *da = load_file(argv[1], &la);
    uint8_t *db = load_file(argv[2], &lb);
    uint8_t *dh = load_file(argv[3], &lh);
    CHECK(da && db && dh);

    /* a) 无 ops → NOTMOUNT 且不冻结 */
    reset_loader_fake();
    a7c_mod_loader_set_ops(0);
    CHECK(a7c_ui_modules_ensure_loaded() == A7C_MOD_FAIL_NOTMOUNT);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_NOTMOUNT] == 1u);

    /* b) list -1 / -2 可重试并记录原因；空目录后列表未变跳过，热插拔新增则装载 */
    reset_loader_fake();
    fc.list_rc = -1;
    CHECK(a7c_ui_modules_ensure_loaded() == A7C_MOD_FAIL_NOTMOUNT);
    CHECK(fc.list_calls == 1);
    fc.list_rc = -2;
    CHECK(a7c_ui_modules_ensure_loaded() == A7C_MOD_FAIL_LIST);
    CHECK(fc.list_calls == 2);
    fc.list_rc = 0;
    fc.ent_n = 0;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(fc.list_calls == 3);
    CHECK(fc.map_tmp_calls == 0);
    CHECK(a7c_mod_loaded_count() == 0u);
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(fc.list_calls == 4); /* 目录未变：只探测列表 */
    CHECK(fc.read_calls == 0);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_NOTMOUNT] == 1u);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_LIST] == 1u);

    /* 空目录后热插入 fx_a：指纹变化，无需 reset 即加载 */
    add_ent(0, "fx_a", da, la, mk_mod("fx_a"));
    fc.ent_n = 1;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(fc.list_calls == 5);
    CHECK(fc.read_calls == 1);
    CHECK(a7c_mod_loaded_count() == 1u);
    /* 再热插入 fx_b：只读新模块，已加载的 fx_a 不重读 */
    add_ent(1, "fx_b", db, lb, mk_mod("fx_b"));
    fc.ent_n = 2;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(fc.list_calls == 6);
    CHECK(fc.read_calls == 2);
    CHECK(a7c_mod_loaded_count() == 2u);

    /* c) 大小越界（<=48 / >96K）：不 map_tmp、不读 */
    reset_loader_fake();
    fc.ent_n = 2;
    snprintf(fc.ents[0].id, sizeof(fc.ents[0].id), "t_small");
    fc.ents[0].size = 48u;
    snprintf(fc.ents[1].id, sizeof(fc.ents[1].id), "t_big");
    fc.ents[1].size = A7C_MOD_MAX_FILE + 1u;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(fc.map_tmp_calls == 0);
    CHECK(fc.read_calls == 0);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_TOOBIG] == 2u);
    CHECK(a7c_mod_loaded_count() == 0u);

    /* d) map_tmp 失败：NOMEM、无 unmap、不缓存指纹（下次查询重试并成功） */
    reset_loader_fake();
    add_ent(0, "fx_a", da, la, mk_mod("fx_a"));
    fc.ent_n = 1;
    fc.map_tmp_fail = 1;
    CHECK(a7c_ui_modules_ensure_loaded() == A7C_MOD_FAIL_NOMEM);
    CHECK(fc.map_tmp_calls == 1);
    CHECK(fc.unmap_tmp_calls == 0);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_NOMEM] == 1u);
    CHECK(a7c_mod_diag()->last_fail_reason == A7C_MOD_FAIL_NOMEM);
    CHECK(strcmp(a7c_mod_diag()->last_fail_name, "fx_a") == 0);
    CHECK(a7c_ui_modules_ensure_loaded() == A7C_MOD_FAIL_NOMEM);
    CHECK(fc.list_calls == 2);
    CHECK(fc.map_tmp_calls == 2);
    fc.map_tmp_fail = 0;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(fc.map_tmp_calls == 3);
    CHECK(a7c_mod_loaded_count() == 1u);

    /* e) 读失败继续下一个 */
    reset_loader_fake();
    const A7cUiModule *mb = mk_mod("fx_b");
    add_ent(0, "fx_a", da, la, mk_mod("fx_a"));
    fc.ents[0].read_fail = 1;
    add_ent(1, "fx_b", db, lb, mb);
    fc.ent_n = 2;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_READ] == 1u);
    CHECK(a7c_mod_loaded_count() == 1u);
    CHECK(a7c_mod_loaded_at(0) == mb);

    /* f) 容器头错误继续下一个 */
    reset_loader_fake();
    const A7cUiModule *ma = mk_mod("fx_a");
    add_ent(0, "hdr", dh, lh, mk_mod("hdr"));
    add_ent(1, "fx_a", da, la, ma);
    fc.ent_n = 2;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_HEADER] == 1u);
    CHECK(a7c_mod_loaded_count() == 1u);
    CHECK(a7c_mod_loaded_at(0) == ma);

    /* g) 入口返回 NULL → REJECTED + rollback + unmap_image */
    reset_loader_fake();
    add_ent(0, "fx_a", da, la, mk_mod("fx_a"));
    fc.ents[0].entry_null = 1;
    fc.ent_n = 1;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_REJECTED] == 1u);
    CHECK(fc.rollback_calls == 1);
    CHECK(fc.owner_end_calls == 1);
    CHECK(fc.unmap_image_calls == 1);
    CHECK(fc.add_calls == 0);
    CHECK(a7c_mod_loaded_count() == 0u);

    /* h) mod_add DUP / NOMEM → rollback + unmap_image，净余额 0 */
    reset_loader_fake();
    add_ent(0, "fx_a", da, la, mk_mod("fx_a"));
    fc.ents[0].add_rc = A7C_MOD_FAIL_DUP;
    fc.ent_n = 1;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_DUP] == 1u);
    CHECK(fc.rollback_calls == 1 && fc.unmap_image_calls == 1);
    CHECK(a7c_mod_diag()->image_span_total == 0u);
    CHECK(a7c_mod_diag()->arena_quota_total == 0u);

    reset_loader_fake();
    add_ent(0, "fx_a", da, la, mk_mod("fx_a"));
    fc.ents[0].add_rc = A7C_MOD_FAIL_NOMEM;
    fc.ent_n = 1;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_NOMEM] == 1u);
    CHECK(fc.rollback_calls == 1 && fc.unmap_image_calls == 1);
    CHECK(a7c_mod_loaded_count() == 0u);

    /* i) 卸载忙拦截 */
    reset_loader_fake();
    ma = mk_mod("fx_a");
    add_ent(0, "fx_a", da, la, ma);
    fc.ent_n = 1;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    fc.busy_mod = ma;
    fc.busy_flag = 1;
    CHECK(a7c_mod_unload("fx_a") == 1u);
    CHECK(fc.remove_calls == 0 && fc.unmap_image_calls == 0);
    CHECK(a7c_mod_loaded_count() == 1u);
    fc.busy_flag = 0;
    CHECK(a7c_mod_unload("fx_a") == 0u);
    CHECK(a7c_mod_loaded_count() == 0u);

    /* j) 扫描中重入 unload/ensure 均被拒且不重扫 */
    reset_loader_fake();
    add_ent(0, "fx_a", da, la, mk_mod("fx_a"));
    fc.ent_n = 1;
    fc.unload_in_entry = 1;
    fc.reenter_flag = 1;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(fc.unload_in_entry_rc == 1u);
    CHECK(fc.reenter_rc == 0u);
    CHECK(fc.list_calls == 1);
    CHECK(fc.read_calls == 1);
    CHECK(a7c_mod_loaded_count() == 1u);

    printf("loader_failures ok\n");
    free(da); free(db); free(dh);
    return 0;
}

/* ---------------- arena ---------------- */
static struct {
    int map_calls, unmap_calls, fail_map;
    uint32_t bases[8], sizes[8];
    uint32_t unmap_base, unmap_size;
} ac;

static uint32_t a_map(void *ctx, uint32_t size)
{
    (void)ctx;
    ac.map_calls++;
    if (ac.fail_map) return 0u;
    int i = ac.map_calls - 1;
    if (i < 8) { ac.bases[i] = 0x30000000u + (uint32_t)i * 0x10000u; ac.sizes[i] = size; }
    return 0x30000000u + (uint32_t)(i < 0 ? 0 : i) * 0x10000u;
}
static void a_unmap(void *ctx, uint32_t base, uint32_t size)
{
    (void)ctx;
    ac.unmap_calls++;
    ac.unmap_base = base;
    ac.unmap_size = size;
}
static void reset_arena_fake(void)
{
    static A7cArenaOps o;
    memset(&ac, 0, sizeof(ac));
    a7c_arena_reset();
    o.ctx = 0;
    o.map = a_map;
    o.unmap = a_unmap;
    a7c_arena_set_ops(&o);
}

static int t_arena(int argc, char **argv)
{
    (void)argc; (void)argv;
    reset_arena_fake();
    const A7cUiModule *mA = mk_mod("arena_a");
    const A7cUiModule *mB = mk_mod("arena_b");
    const A7cUiModule *mC = mk_mod("arena_c");

    /* 未注册分配 → NULL + 违规 */
    CHECK(a7c_arena_alloc_current(16u, 4u) == 0);
    CHECK(a7c_arena_violations() == 1u);

    /* 非法配额登记 */
    CHECK(a7c_arena_register(mA, A7C_MOD_MAX_ARENA_MOD + 1u) == -1);
    CHECK(a7c_arena_register(0, 4096u) == -1);
    CHECK(a7c_arena_register(mA, 4096u) == 0);
    CHECK(a7c_arena_register(mA, 4096u) == -1); /* 重复 */
    CHECK(a7c_arena_quota_total() == 4096u);
    CHECK(a7c_arena_resident_total() == 0u); /* 未分配不映射 */

    /* 非 enter 期分配 → 违规 */
    CHECK(a7c_arena_alloc_current(16u, 4u) == 0);
    CHECK(a7c_arena_violations() == 2u);

    /* enter 作用域：首次 mem_alloc 才映射 4K 配额 */
    a7c_arena_enter_begin(mA);
    void *p0 = a7c_arena_alloc_current(100u, 4u);
    CHECK(p0 != 0);
    CHECK(ac.map_calls == 1);
    CHECK(ac.sizes[0] == 4096u);
    CHECK((uintptr_t)p0 == 0x30000000u);
    CHECK(a7c_arena_used_current() == 100u);
    CHECK(a7c_arena_resident_total() == 4096u);
    CHECK(a7c_arena_used_peak_total() == 100u);

    /* 对齐 */
    void *p1 = a7c_arena_alloc_current(30u, 64u);
    CHECK(p1 != 0);
    CHECK(((uintptr_t)p1 - 0x30000000u) % 64u == 0u);
    CHECK((uintptr_t)p1 == 0x30000000u + 128u);
    CHECK(a7c_arena_used_current() == 158u);
    CHECK(ac.map_calls == 1);

    /* 非法对齐非法/越界/超配额 */
    uint32_t v = a7c_arena_violations();
    CHECK(a7c_arena_alloc_current(16u, 3u) == 0);
    CHECK(a7c_arena_alloc_current(16u, 512u) == 0);
    CHECK(a7c_arena_alloc_current(0u, 4u) == 0);
    CHECK(a7c_arena_alloc_current(4096u, 4u) == 0);
    CHECK(a7c_arena_violations() == v + 4u);
    CHECK(a7c_arena_used_current() == 158u);

    /* 作用域结束：end 后禁止分配；leave 水位归零但映射保留 */
    a7c_arena_enter_end(mA);
    CHECK(a7c_arena_alloc_current(16u, 4u) == 0);
    a7c_arena_leave(mA);
    CHECK(a7c_arena_used_current() == 0u);
    CHECK(a7c_arena_resident_total() == 4096u);
    CHECK(ac.unmap_calls == 0);
    CHECK(a7c_arena_quota_total() == 4096u);

    /* 配额向上 4K 对齐，跨模作用域隔离 */
    CHECK(a7c_arena_register(mB, 1u) == 0);
    CHECK(a7c_arena_quota_total() == 4096u + 4096u);
    a7c_arena_enter_begin(mB);
    void *pb = a7c_arena_alloc_current(16u, 4u);
    CHECK(pb != 0);
    CHECK(ac.map_calls == 2);
    CHECK(ac.sizes[1] == 4096u);
    CHECK(a7c_arena_used_current() == 16u);
    /* 嵌套不允许：在 A 作用域内切 B 时违规? 仅校验 A end/leave */
    a7c_arena_enter_end(mB);
    a7c_arena_leave(mB);

    /* 映射失败 */
    CHECK(a7c_arena_register(mC, 4096u) == 0);
    a7c_arena_enter_begin(mC);
    ac.fail_map = 1;
    v = a7c_arena_violations();
    CHECK(a7c_arena_alloc_current(16u, 4u) == 0);
    CHECK(a7c_arena_violations() == v + 1u);
    ac.fail_map = 0;
    a7c_arena_enter_end(mC);
    a7c_arena_leave(mC);

    /* 总量 96K：24K × 4 可登记，第 5 个失败 */
    reset_arena_fake();
    const A7cUiModule *ms[6];
    for (int i = 0; i < 5; i++) {
        char id[16];
        snprintf(id, sizeof(id), "q%d", i);
        ms[i] = mk_mod(dup_str(id));
    }
    CHECK(a7c_arena_register(ms[0], 24576u) == 0);
    CHECK(a7c_arena_register(ms[1], 24576u) == 0);
    CHECK(a7c_arena_register(ms[2], 24576u) == 0);
    CHECK(a7c_arena_register(ms[3], 24576u) == 0);
    CHECK(a7c_arena_register(ms[4], 1u) == -1);
    CHECK(a7c_arena_quota_total() == 98304u);

    /* 卸载解除映射并移除登记 */
    a7c_arena_enter_begin(ms[0]);
    CHECK(a7c_arena_alloc_current(32u, 4u) != 0);
    a7c_arena_enter_end(ms[0]);
    a7c_arena_leave(ms[0]);
    a7c_arena_unregister(ms[0]);
    CHECK(ac.unmap_calls == 1);
    CHECK(ac.unmap_size == 24576u);
    CHECK(a7c_arena_resident_total() == 0u);
    CHECK(a7c_arena_quota_total() == 98304u - 24576u);
    a7c_arena_unregister(ms[0]); /* 幂等 */
    CHECK(ac.unmap_calls == 1);

    printf("arena ok violations=%u\n", (unsigned)a7c_arena_violations());
    return 0;
}
/* ---------------- services: 标题 ---------------- */
static char g_t_cn[64][8];

static int t_titles(int argc, char **argv)
{
    (void)argc; (void)argv;
    CHECK(a7c_ui_title_register(0) == A7C_UI_TITLE_FAIL);
    uint32_t id = a7c_ui_title_register("cn0");
    CHECK(id == (uint32_t)ZVC_TXT_COUNT);
    CHECK(a7c_ui_title_register("cn0") == id); /* 去重 */
    uint32_t id1 = a7c_ui_title_register("cn1");
    CHECK(id1 == id + 1u);
    CHECK(a7c_ui_title_valid(id) == 1);
    CHECK(a7c_ui_title_valid(id1) == 1);
    CHECK(a7c_ui_title_valid(id1 + 1u) == 0);
    CHECK(a7c_ui_title_valid(0u) == 1);
    CHECK(strcmp(a7c_ui_text(id), "cn0") == 0);
    CHECK(strcmp(a7c_ui_text(7u), "S7") == 0); /* 静态文案 */
    CHECK(strcmp(a7c_ui_text(id1 + 1u), "") == 0);

    /* 上限 A7C_TITLE_MAX + owner 回滚 */
    const void *tok = (const void *)0x1110;
    dev_owner_begin(0, tok, 0);
    for (uint32_t i = 0; i < A7C_TITLE_MAX - 2u; i++) {
        snprintf(g_t_cn[i], sizeof(g_t_cn[i]), "c%u", (unsigned)i);
        CHECK(a7c_ui_title_register(g_t_cn[i]) != A7C_UI_TITLE_FAIL);
    }
    CHECK(a7c_ui_title_register("over") == A7C_UI_TITLE_FAIL);
    dev_owner_end(0);
    CHECK(a7c_ui_title_valid(id) == 1); /* 他人 owner 不受影响 */
    dev_owner_rollback(0, tok);
    CHECK(a7c_ui_title_valid((uint32_t)ZVC_TXT_COUNT + 2u) == 0);
    CHECK(a7c_ui_title_valid((uint32_t)ZVC_TXT_COUNT + (A7C_TITLE_MAX - 1u)) == 0);
    CHECK(a7c_ui_title_valid(id1) == 1);

    /* retarget + 卸载移除 */
    const A7cUiModule *m = mk_mod("ttl_m");
    const void *tok2 = (const void *)0x2220;
    dev_owner_begin(0, tok2, 0);
    uint32_t idm = a7c_ui_title_register("mcn");
    CHECK(idm == (uint32_t)ZVC_TXT_COUNT + 2u); /* 复用首个空闲槽，id1 等既有 ID 不位移 */
    CHECK(a7c_ui_title_valid(id1) == 1);
    dev_owner_end(0);
    CHECK(dev_mod_add(0, tok2, m, 0, "ttl_m") == 0);
    dev_owner_rollback(0, tok2); /* 已 retarget 到 m，不再归 tok2 */
    CHECK(a7c_ui_title_valid(idm) == 1);
    dev_mod_remove(0, m);
    CHECK(a7c_ui_title_valid(idm) == 0);
    CHECK(a7c_ui_title_valid(id1) == 1);
    dev_mod_remove(0, 0);
    printf("titles ok\n");
    return 0;
}

/* ---------------- services: 钩子 ---------------- */
static int g_cb_order[16];
static uint32_t g_cb_args[16];
static int g_cb_n;
static int32_t g_cb_ret[16];
static uint32_t g_owner_title;

#define DEF_HOOK_CB(n) \
    static int32_t hook_cb##n(uint32_t a, uint32_t b, uint32_t c, uint32_t arg) \
    { \
        (void)a; (void)b; (void)c; \
        g_cb_order[g_cb_n] = n; \
        g_cb_args[g_cb_n] = arg; \
        g_cb_n++; \
        return g_cb_ret[n]; \
    }
DEF_HOOK_CB(0)
DEF_HOOK_CB(1)
DEF_HOOK_CB(2)
DEF_HOOK_CB(3)
DEF_HOOK_CB(4)
DEF_HOOK_CB(5)
DEF_HOOK_CB(6)
DEF_HOOK_CB(7)
DEF_HOOK_CB(8)
DEF_HOOK_CB(9)
DEF_HOOK_CB(10)
DEF_HOOK_CB(11)
DEF_HOOK_CB(12)
DEF_HOOK_CB(13)
DEF_HOOK_CB(14)
DEF_HOOK_CB(15)

static int32_t hook_owner_cb(uint32_t a, uint32_t b, uint32_t c, uint32_t arg)
{
    (void)a; (void)b; (void)c; (void)arg;
    g_cb_order[g_cb_n] = 9;
    g_cb_args[g_cb_n] = 0u;
    g_cb_n++;
    g_owner_title = a7c_ui_title_register("hcn");
    return 0;
}

static void cb_reset(void)
{
    g_cb_n = 0;
    memset(g_cb_order, 0, sizeof(g_cb_order));
    memset(g_cb_args, 0, sizeof(g_cb_args));
    memset(g_cb_ret, 0, sizeof(g_cb_ret));
}

static int t_hooks(int argc, char **argv)
{
    (void)argc; (void)argv;
    cb_reset();
    CHECK(a7c_ui_hook_add(A7C_HOOK_EVT_PUSH, 0, 0u) == -1);
    CHECK(a7c_ui_hook_add(0u, (void *)hook_cb0, 0u) == -1);
    CHECK(a7c_ui_hook_add(9u, (void *)hook_cb0, 0u) == -1);
    const A7cUiModule *hm = mk_mod("hook_mod");
    a7c_ui_owner_enter(hm);
    {
        int32_t out = 0;
        CHECK(a7c_ui_hook_add(A7C_HOOK_VIEW_ACTION, (void *)hook_cb0, 3u) == 0);
        g_cb_ret[0] = 5;
        a7c_ui_services_set_current(hm);
        CHECK(a7c_ui_hooks_view_call(A7C_HOOK_VIEW_ACTION, 1u, 2u, 3u, &out) == 1);
        CHECK(out == 5 && g_cb_n == 1 && g_cb_args[0] == 3u);
        /* 无活跃模块时 VIEW 钩子不广播 */
        a7c_ui_services_set_current(0);
        out = 0;
        CHECK(a7c_ui_hooks_view_call(A7C_HOOK_VIEW_ACTION, 1u, 2u, 3u, &out) == 0);
        CHECK(a7c_ui_hook_del(A7C_HOOK_VIEW_ACTION, (void *)hook_cb0) == 0);
        g_cb_ret[0] = 0;
        cb_reset();
    }

    /* 安装失败拒绝注册 */
    g_evt_install_rc = -1;
    CHECK(a7c_ui_hook_add(A7C_HOOK_EVT_PUSH, (void *)hook_cb0, 5u) == -1);
    CHECK(g_evt_install_calls == 1);
    g_evt_install_rc = 0;
    CHECK(a7c_ui_hook_add(A7C_HOOK_EVT_PUSH, (void *)hook_cb0, 5u) == 0);
    CHECK(g_evt_install_calls == 2);
    /* 同 kind+fn 更新 arg，不重复安装 */
    CHECK(a7c_ui_hook_add(A7C_HOOK_EVT_PUSH, (void *)hook_cb0, 6u) == 0);
    CHECK(g_evt_install_calls == 2);
    CHECK(a7c_ui_hook_add(A7C_HOOK_EVT_PUSH, (void *)hook_cb1, 11u) == 0);
    CHECK(a7c_ui_hook_add(A7C_HOOK_EVT_PUSH, (void *)hook_cb2, 22u) == 0);
    g_cb_ret[1] = 7;
    CHECK(a7c_ui_hooks_evt_dispatch(0xAAu, 0xBBu, 0xCCu) == 7);
    CHECK(g_cb_n == 2);
    CHECK(g_cb_order[0] == 0 && g_cb_args[0] == 6u);
    CHECK(g_cb_order[1] == 1 && g_cb_args[1] == 11u);

    /* owner 保护 + 分发期间 owner 上下文 */
    cb_reset();
    const void *tokA = (const void *)0xA1u;
    const void *tokB = (const void *)0xB2u;
    dev_owner_begin(0, tokA, 0);
    CHECK(a7c_ui_hook_add(A7C_HOOK_EVT_PUSH, (void *)hook_owner_cb, 33u) == 0);
    CHECK(a7c_ui_hook_add(A7C_HOOK_FRAME_PUMP, (void *)hook_cb3, 44u) == 0);
    dev_owner_end(0);
    CHECK(g_pump_install_calls == 1);
    dev_owner_begin(0, tokB, 0);
    CHECK(a7c_ui_hook_del(A7C_HOOK_EVT_PUSH, (void *)hook_owner_cb) == -1);
    dev_owner_end(0);
    g_owner_title = A7C_UI_TITLE_FAIL;
    CHECK(a7c_ui_hooks_evt_dispatch(0u, 0u, 0u) == 0);
    CHECK(g_cb_n == 4 && g_cb_order[3] == 9);
    CHECK(g_owner_title != A7C_UI_TITLE_FAIL);
    CHECK(a7c_ui_title_valid(g_owner_title) == 1);
    /* 回滚 tokenA：删其标题与 pump 钩子 */
    dev_owner_rollback(0, tokA);
    CHECK(a7c_ui_title_valid(g_owner_title) == 0);
    cb_reset();
    a7c_ui_hooks_pump_dispatch();
    CHECK(g_cb_n == 0);

    /* pump 分发忽略返回值 */
    const void *tokC = (const void *)0xC3u;
    dev_owner_begin(0, tokC, 0);
    CHECK(a7c_ui_hook_add(A7C_HOOK_FRAME_PUMP, (void *)hook_cb3, 44u) == 0);
    CHECK(a7c_ui_hook_del(A7C_HOOK_FRAME_PUMP, (void *)hook_cb3) == 0);
    CHECK(a7c_ui_hook_add(A7C_HOOK_FRAME_PUMP, (void *)hook_cb3, 44u) == 0);
    CHECK(a7c_ui_hook_add(A7C_HOOK_FRAME_PUMP, (void *)hook_cb4, 55u) == 0);
    dev_owner_end(0);
    cb_reset();
    g_cb_ret[3] = 9;
    a7c_ui_hooks_pump_dispatch();
    CHECK(g_cb_n == 2);
    CHECK(g_cb_order[0] == 3 && g_cb_args[0] == 44u);
    CHECK(g_cb_order[1] == 4 && g_cb_args[1] == 55u);

    /* 无 owner 上下文拒绝删除；错误 owner 拒绝；正确 owner 可删 */
    a7c_ui_owner_leave();
    CHECK(a7c_ui_hook_del(A7C_HOOK_EVT_PUSH, (void *)hook_cb2) == -1);
    a7c_ui_owner_enter(hm);
    CHECK(a7c_ui_hook_del(A7C_HOOK_EVT_PUSH, (void *)hook_cb2) == 0);
    CHECK(a7c_ui_hook_del(A7C_HOOK_EVT_PUSH, (void *)hook_cb2) == -1);
    CHECK(a7c_ui_hook_del(A7C_HOOK_EVT_PUSH, 0) == -1);

    /* 上限 A7C_HOOK_MAX：先清掉 pump 两个节点，剩 evt cb0/cb1 */
    dev_owner_begin(0, tokC, 0);
    CHECK(a7c_ui_hook_del(A7C_HOOK_FRAME_PUMP, (void *)hook_cb3) == 0);
    CHECK(a7c_ui_hook_del(A7C_HOOK_FRAME_PUMP, (void *)hook_cb4) == 0);
    dev_owner_end(0);
    CHECK(g_hook_count == 2);
    {
        void *fns[14] = {(void *)hook_cb2, (void *)hook_cb3, (void *)hook_cb4,
                         (void *)hook_cb5, (void *)hook_cb6, (void *)hook_cb7,
                         (void *)hook_cb8, (void *)hook_cb9, (void *)hook_cb10,
                         (void *)hook_cb11, (void *)hook_cb12,
                         (void *)hook_cb13, (void *)hook_cb14,
                         (void *)hook_cb15};
        for (int i = 0; i < 14; i++)
            CHECK(a7c_ui_hook_add(A7C_HOOK_EVT_PUSH, fns[i], (uint32_t)i) == 0);
    }
    CHECK(g_hook_count == A7C_HOOK_MAX);
    CHECK(a7c_ui_hook_add(A7C_HOOK_EVT_PUSH, (void *)hook_owner_cb, 7u) == -1);
    CHECK(g_hook_count == A7C_HOOK_MAX);
    printf("hooks ok\n");
    return 0;
}

/* ---------------- touch hook / 触摸事件分发 ---------------- */
static int g_touch_cb_n;
static uint32_t g_touch_cb_arg;
static ZvcUiTouchEvent g_touch_last;
static int32_t g_touch_cb_ret;

static int32_t touch_cb0(const ZvcUiTouchEvent *ev, uint32_t arg)
{
    g_touch_cb_n++;
    g_touch_cb_arg = arg;
    if (ev)
        g_touch_last = *ev;
    return g_touch_cb_ret;
}

static int32_t touch_cb1(const ZvcUiTouchEvent *ev, uint32_t arg)
{
    (void)ev;
    (void)arg;
    g_touch_cb_n += 10;
    return 0;
}

static int t_touch(int argc, char **argv)
{
    (void)argc; (void)argv;
    g_touch_cb_n = 0;
    g_touch_cb_ret = 0;
    memset(&g_touch_last, 0, sizeof(g_touch_last));
    const A7cUiModule *mod_a = mk_mod("touch_a");
    const A7cUiModule *mod_b = mk_mod("touch_b");
    CHECK(!a7c_ui_hooks_touch_active());
    g_pump_install_calls = 0;
    a7c_ui_owner_enter(mod_a);
    CHECK(a7c_ui_hook_add(A7C_HOOK_TOUCH, (void *)touch_cb0, 77u) == 0);
    CHECK(g_pump_install_calls == 1);
    CHECK(a7c_ui_hooks_touch_active());

    ZvcUiTouchEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.phase = ZVC_UI_TOUCH_DOWN;
    ev.x = 100; ev.y = 200; ev.sx = 100; ev.sy = 200;
    a7c_ui_services_set_current(mod_a);
    CHECK(a7c_ui_hooks_touch_dispatch(&ev) == 0);
    CHECK(g_touch_cb_n == 1 && g_touch_cb_arg == 77u);
    CHECK(g_touch_last.phase == ZVC_UI_TOUCH_DOWN &&
          g_touch_last.x == 100 && g_touch_last.y == 200);

    /* 返回 1 消费：后续节点不再收到 */
    CHECK(a7c_ui_hook_add(A7C_HOOK_TOUCH, (void *)touch_cb1, 88u) == 0);
    g_touch_cb_ret = 1;
    ev.phase = ZVC_UI_TOUCH_UP;
    ev.flags = ZVC_UI_TOUCH_FLAG_MOVED;
    CHECK(a7c_ui_hooks_touch_dispatch(&ev) == 1);
    CHECK(g_touch_cb_n == 2 && (g_touch_last.flags & ZVC_UI_TOUCH_FLAG_MOVED));
    g_touch_cb_ret = 0;
    g_touch_cb_n = 0;
    CHECK(a7c_ui_hooks_touch_dispatch(&ev) == 0);
    CHECK(g_touch_cb_n == 11);

    /* 只向当前活跃模块的 owner 节点分发 */
    CHECK(a7c_ui_hook_del(A7C_HOOK_TOUCH, (void *)touch_cb0) == 0);
    CHECK(a7c_ui_hook_del(A7C_HOOK_TOUCH, (void *)touch_cb1) == 0);
    a7c_ui_owner_leave();
    const void *tok = (const void *)0xA5A5u;
    dev_owner_begin(0, tok, 0);
    CHECK(a7c_ui_hook_add(A7C_HOOK_TOUCH, (void *)touch_cb1, 99u) == 0);
    dev_owner_end(0);
    a7c_ui_services_set_current(mod_a);
    g_touch_cb_n = 0;
    CHECK(a7c_ui_hooks_touch_dispatch(&ev) == 0);
    CHECK(g_touch_cb_n == 0); /* owner 不匹配，被过滤 */
    a7c_ui_services_set_current(mod_b);
    CHECK(a7c_ui_hooks_touch_dispatch(&ev) == 0);
    CHECK(g_touch_cb_n == 0);
    /* 无活跃模块时不广播到其它 owner 节点 */
    a7c_ui_services_set_current(0);
    CHECK(a7c_ui_hooks_touch_dispatch(&ev) == 0);
    CHECK(g_touch_cb_n == 0);
    /* 匹配 owner 时正常分发 */
    a7c_ui_services_set_current((const A7cUiModule *)tok);
    CHECK(a7c_ui_hooks_touch_dispatch(&ev) == 0);
    CHECK(g_touch_cb_n == 10);
    /* 归零并清理 */
    dev_owner_begin(0, tok, 0);
    CHECK(a7c_ui_hook_del(A7C_HOOK_TOUCH, (void *)touch_cb1) == 0);
    dev_owner_end(0);
    a7c_ui_services_set_current(0);
    CHECK(!a7c_ui_hooks_touch_active());
    printf("touch ok\n");
    return 0;
}
/* ---------------- services: UI 池分槽 ---------------- */
static A7cUiModule g_big[4];

static const A7cUiModule *mk_big(const char *id)
{
    static int i;
    A7cUiModule *m = &g_big[i++ & 3];
    memset(m, 0, sizeof(*m));
    m->struct_size = sizeof(*m);
    m->id = id;
    m->title = 1;
    m->kind = ZVC_UI_KIND_PAGE;
    m->panel_budget = ZVC_UI_MAX_PANELS;
    m->label_budget = ZVC_UI_MAX_LABELS;
    return m;
}

static int t_pool(int argc, char **argv)
{
    (void)argc; (void)argv;
    const A7cUiModule *m1 = mk_mod("pool_1");
    const A7cUiModule *m2 = mk_mod("pool_2");
    CHECK(a7c_ui_pool_get(0, 16u) == 0);
    CHECK(a7c_ui_pool_get(m1, 0u) == 0);
    /* mk_mod 预算 2/2 => ZVC_UI_BYTES(2,2)=3072 */
    CHECK(a7c_ui_pool_get(m1, 3073u) == 0);
    CHECK(g_pool_alloc_calls == 0);
    void *p = a7c_ui_pool_get(m1, 100u);
    CHECK(p != 0 && g_pool_alloc_calls == 1);
    CHECK(a7c_ui_pool_get(m1, 50u) == p);
    CHECK(g_pool_alloc_calls == 1);
    CHECK(a7c_ui_pool_get(m1, 200u) == 0); /* 已分槽不扩容 */
    CHECK(a7c_ui_pool_get(m2, 100u) != 0);
    CHECK(g_pool_alloc_calls == 2);
    a7c_ui_pool_release(m1);
    void *p2 = a7c_ui_pool_get(m1, 200u);
    CHECK(p2 != 0 && g_pool_alloc_calls == 3);
    a7c_ui_pool_release(0);
    a7c_ui_pool_release(m1);
    a7c_ui_pool_release(m2);
    CHECK(g_pool_total == 0u);

    /* 全局上限：模块预算 48P+96L + 核心命令页预留 5P+14L = 53P+110L */
    const uint32_t pool_cap =
        ZVC_UI_BYTES(ZVC_UI_MAX_PANELS, ZVC_UI_MAX_LABELS);
    const A7cUiModule *b0 = mk_big("big_0");
    const A7cUiModule *b1 = mk_big("big_1");
    const A7cUiModule *b2 = mk_big("big_2");
    const A7cUiModule *b3 = mk_big("big_3");
    CHECK(a7c_ui_pool_get(b0, 40500u) != 0);
    CHECK(a7c_ui_pool_get(b1, 40500u) != 0);
    CHECK(a7c_ui_pool_get(b2, 40500u) != 0);
    CHECK(g_pool_total == 121500u);
    uint32_t calls = g_pool_alloc_calls;
    CHECK(a7c_ui_pool_get(b3, pool_cap - 121500u + 1u) == 0);
    CHECK(g_pool_alloc_calls == calls);
    a7c_ui_pool_release(b2);
    CHECK(a7c_ui_pool_get(b3, 2000u) != 0);
    a7c_ui_pool_release(b0);
    a7c_ui_pool_release(b1);
    a7c_ui_pool_release(b3);
    CHECK(g_pool_total == 0u);

    /* owner 槽上限：16 模块 + 1 核心命令页伪 owner */
    const A7cUiModule *slots[A7C_UI_MAX_MODULES + 1u];
    for (int i = 0; i < (int)(A7C_UI_MAX_MODULES + 1u); i++) {
        char *id = (char *)calloc(1, 16);
        snprintf(id, 16, "slot_%d", i);
        slots[i] = mk_mod(id);
        CHECK(a7c_ui_pool_get(slots[i], 16u) != 0);
    }
    const A7cUiModule *over = mk_mod("slot_over");
    CHECK(a7c_ui_pool_get(over, 16u) == 0);
    /* 原生分配失败不记账 */
    a7c_ui_pool_release(slots[3]);
    g_pool_alloc_fail = 1;
    calls = g_pool_alloc_calls;
    CHECK(a7c_ui_pool_get(over, 16u) == 0);
    CHECK(g_pool_alloc_calls == calls + 1u);
    g_pool_alloc_fail = 0;
    CHECK(a7c_ui_pool_get(over, 16u) != 0);
    printf("pool ok\n");
    return 0;
}

/* ---------------- services: 宿主表与作用域 ---------------- */
static int t_host_enter(int argc, char **argv)
{
    (void)argc; (void)argv;
    const A7cUiHost *h = a7c_ui_host();
    CHECK(h != 0 && h == a7c_ui_host());
    CHECK(h->struct_size == (uint32_t)sizeof(A7cUiHost));
    CHECK(h->abi == A7C_UI_HOST_ABI);
    CHECK(h->text == a7c_ui_text);
    CHECK(h->title_register == a7c_ui_title_register);
    CHECK(h->hook_add == a7c_ui_hook_add);
    CHECK(h->hook_del == a7c_ui_hook_del);
    CHECK(h->label_attr == zvc_ui_label_attr);
    CHECK(h->libobj_addr(0x10u) == 0x12340010u);
    CHECK(h->fbits(7u) == 7u);
    CHECK(h->view(0) == 0x20u);
    CHECK(h->layer_new(0, "x", 0) == 1);
    CHECK(h->launch(0, 0) == 0);

    /* 方案 46：业务服务组 v2-v4 废弃（字段保留为 NULL），
     * view_base / reopen_menu_tab7 作为通用 UI 能力保留。 */
    CHECK(h->view_base == a7c_ui_view_base);
    CHECK(h->lv_reload_bundle == 0);
    CHECK(h->lv_get == 0);
    CHECK(h->lv_set == 0);
    CHECK(h->lv_get_slot == 0);
    CHECK(h->lv_set_slot == 0);
    CHECK(h->pack_list == 0);
    CHECK(h->pack_import_list == 0);
    CHECK(h->pack_activate == 0);
    CHECK(h->pack_import_one == 0);
    CHECK(h->pack_delete == 0);
    CHECK(h->lv_state_base == 0);
    CHECK(h->pack_load_state == 0);
    CHECK(h->pack_save_state == 0);
    CHECK(h->pack_sync_state == 0);
    /* v7 通用服务注册表：FS v2 + SD/KMOD/MEM */
    CHECK(h->service_get == a7c_ui_service_get);
    CHECK(h->service_get(A7C_UI_SVC_FS, 2u) != 0);
    CHECK(h->service_get(0x9999u, 1u) == 0);
    zvc_ui_binding.view_base = 0x16529000u;
    CHECK(h->view_base() == 0x16529000u);
    /* 核心 reopen_menu_tab7 作为通用 UI 能力保留 */
    CHECK(h->reopen_menu_tab7 == a7c_ui_reopen_menu_tab7);
    CHECK(h->reopen_menu_tab7() == 0 && g_reopen_calls == 1);

    reset_arena_fake();
    const A7cUiModule *m = mk_mod("host_m");
    CHECK(a7c_arena_register(m, 4096u) == 0);
    CHECK(h->mem_alloc(16u, 4u) == 0);
    uint32_t v = a7c_arena_violations();
    a7c_ui_enter_begin(m);
    void *p = h->mem_alloc(64u, 8u);
    CHECK(p != 0);
    CHECK(h->mem_used() == 64u);
    CHECK(a7c_ui_mem_used() == 64u);
    void *p2 = a7c_ui_mem_alloc(32u, 4u);
    CHECK(p2 != 0 && a7c_ui_mem_used() == 96u);
    uint32_t tid = h->title_register("hcn");
    CHECK(tid != A7C_UI_TITLE_FAIL);
    CHECK(dev_mod_busy(0, m) == 1);
    a7c_ui_enter_end();
    CHECK(h->mem_alloc(16u, 4u) == 0);
    CHECK(a7c_arena_violations() == v + 1u);
    CHECK(h->mem_used() == 0u);
    CHECK(dev_mod_busy(0, m) == 0);
    /* 离开作用域后水位清零而映射保留 */
    a7c_ui_leave_scope(m);
    CHECK(a7c_arena_resident_total() == 4096u);
    a7c_arena_unregister(m);
    CHECK(a7c_arena_resident_total() == 0u);

    a7c_ui_services_set_current(m);
    CHECK(dev_mod_busy(0, m) == 1);
    CHECK(dev_mod_busy(0, 0) == 0);
    a7c_ui_services_set_current(0);
    a7c_ui_services_set_busy(1);
    CHECK(dev_mod_busy(0, m) == 1);
    a7c_ui_services_set_busy(0);
    CHECK(dev_mod_busy(0, m) == 0);

    /* 归属 m 的标题随卸载移除 */
    CHECK(dev_mod_add(0, 0, m, 4096u, "host_m") == 0);
    CHECK(a7c_ui_title_valid(tid) == 1);
    dev_mod_remove(0, m);
    CHECK(a7c_ui_title_valid(tid) == 0);
    CHECK(a7c_arena_resident_total() == 0u);

    a7c_ui_owner_enter(m);
    CHECK(dev_mod_busy(0, m) == 1);
    a7c_ui_owner_leave();
    CHECK(dev_mod_busy(0, m) == 0);
    printf("host_enter ok\n");
    return 0;
}
/* ---------------- core route rule ---------------- */
static int t_route_rule(int argc, char **argv)
{
    (void)argc; (void)argv;
    /* 非 0 armed 路由进入的非 hub PAGE → 合成 MENU 关闭宿主视图 */
    CHECK(zvc_ui_route_needs_host_close(ZVC_UI_KIND_PAGE, 1u, 0) == 1);
    CHECK(zvc_ui_route_needs_host_close(ZVC_UI_KIND_PAGE, 2u, 0) == 1);
    /* hub 自身（armed=2 路由）不触发 */
    CHECK(zvc_ui_route_needs_host_close(ZVC_UI_KIND_PAGE, 2u, 1) == 0);
    /* hub 进入子模块 route=0 不触发 */
    CHECK(zvc_ui_route_needs_host_close(ZVC_UI_KIND_PAGE, 0u, 0) == 0);
    CHECK(zvc_ui_route_needs_host_close(ZVC_UI_KIND_PAGE, 0u, 1) == 0);
    /* HUD 形态由 launch 既有规则处理，不走本规则 */
    CHECK(zvc_ui_route_needs_host_close(ZVC_UI_KIND_HUD, 1u, 0) == 0);
    CHECK(zvc_ui_route_needs_host_close(ZVC_UI_KIND_HUD, 0u, 0) == 0);
    printf("route_rule ok\n");
    return 0;
}

/* ---------------- v1 声明式原生钩子管理器 ---------------- */
#define NH_MEM_BASE 0x20000000u
#define NH_MEM_SIZE 0x10000u
static uint8_t g_nh_mem[NH_MEM_SIZE] __attribute__((aligned(4096)));
static uint8_t g_nh_stub[4096] __attribute__((aligned(4096)));
static const void *g_nh_cur_owner;
static int g_nh_protect_calls;
static int g_nh_flush_calls;
static int g_nh_write16_calls;
static int g_nh_fail_write16_at = -1;

static uint8_t *nh_xlat(uint32_t va, uint32_t len)
{
    if (va >= NH_MEM_BASE && va - NH_MEM_BASE <= NH_MEM_SIZE &&
        len <= NH_MEM_SIZE - (va - NH_MEM_BASE))
        return g_nh_mem + (va - NH_MEM_BASE);
    uint32_t sb = (uint32_t)(uintptr_t)g_nh_stub;
    if (va >= sb && va - sb <= 4096u && len <= 4096u - (va - sb))
        return g_nh_stub + (va - sb);
    return 0;
}
static int32_t nh_base(void *ctx, uint32_t kind, uint32_t *out)
{
    (void)ctx;
    if (!out)
        return -1;
    if (kind == A7C_NHOOK_BASE_ABS) { *out = 0u; return 0; }
    if (kind == A7C_NHOOK_BASE_LIBOBJ) { *out = NH_MEM_BASE; return 0; }
    if (kind == A7C_NHOOK_BASE_VIEW) { *out = NH_MEM_BASE + 0x4000u; return 0; }
    return -1;
}
static int32_t nh_read(void *ctx, uint32_t va, void *buf, uint32_t len)
{
    (void)ctx;
    uint8_t *p = nh_xlat(va, len);
    if (!p)
        return -1;
    uint8_t *d = (uint8_t *)buf;
    for (uint32_t i = 0; i < len; i++)
        d[i] = p[i];
    return 0;
}
static int32_t nh_write16(void *ctx, uint32_t va, uint16_t v)
{
    (void)ctx;
    g_nh_write16_calls++;
    if (g_nh_fail_write16_at >= 0 && g_nh_write16_calls == g_nh_fail_write16_at)
        return -1;
    uint8_t *p = nh_xlat(va, 2);
    if (!p)
        return -1;
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    return 0;
}
static int32_t nh_write32(void *ctx, uint32_t va, uint32_t v)
{
    (void)ctx;
    uint8_t *p = nh_xlat(va, 4);
    if (!p)
        return -1;
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
    return 0;
}
static uint16_t g_nh_page_prot[32];
static int32_t nh_protect(void *ctx, uint32_t va, uint32_t len, uint32_t prot)
{
    (void)ctx;
    g_nh_protect_calls++;
    for (uint32_t off = 0u; off < len; off += 0x1000u)
        g_nh_page_prot[((va + off) >> 12) & 31u] = (uint16_t)prot;
    return 0;
}
static int32_t nh_prot_query(void *ctx, uint32_t va, uint32_t *prot)
{
    (void)ctx;
    if (!prot)
        return -1;
    uint16_t p = g_nh_page_prot[(va >> 12) & 31u];
    *prot = p ? (uint32_t)p : 5u;
    return 0;
}
static void nh_flush(void *ctx, uint32_t start, uint32_t end)
{
    (void)ctx; (void)start; (void)end;
    g_nh_flush_calls++;
}
static void *nh_alloc_stub(void *ctx, uint32_t bytes)
{
    (void)ctx; (void)bytes;
    return g_nh_stub;
}
static const void *nh_owner_get(void *ctx)
{
    (void)ctx;
    return g_nh_cur_owner;
}
static void nh_mem_put(uint32_t va, const uint8_t *p, uint32_t len)
{
    uint8_t *d = nh_xlat(va, len);
    if (d)
        for (uint32_t i = 0; i < len; i++)
            d[i] = p[i];
}
static int nh_mem_is(uint32_t va, const uint8_t *p, uint32_t len)
{
    uint8_t *d = nh_xlat(va, len);
    if (!d)
        return 0;
    for (uint32_t i = 0; i < len; i++)
        if (d[i] != p[i])
            return 0;
    return 1;
}
static void nh_def_one(A7cNativeHookDef *def, uint32_t base_kind, uint32_t off,
                       uint32_t orig_len, uint32_t handler, uint32_t mode,
                       const uint8_t *orig)
{
    memset(def, 0, sizeof(*def));
    def->magic = A7C_NHOOK_MAGIC;
    def->version = A7C_NHOOK_VERSION;
    def->count = 1u;
    def->hooks[0].base_kind = base_kind;
    def->hooks[0].offset = off;
    def->hooks[0].orig_len = orig_len;
    def->hooks[0].handler = handler;
    def->hooks[0].arg = 0x1234u;
    def->hooks[0].mode = mode;
    if (orig)
        for (uint32_t i = 0; i < orig_len && i < 16u; i++)
            def->hooks[0].orig[i] = orig[i];
}

static int t_native_hooks(int argc, char **argv)
{
    (void)argc; (void)argv;
    const A7cUiModule *owner = mk_mod("nh_owner");
    const A7cUiModule *owner2 = mk_mod("nh_owner2");
    const A7cUiModule *owner3 = mk_mod("nh_owner3");
    A7cNativeHookOps ops;
    memset(&ops, 0, sizeof(ops));
    ops.base_addr = nh_base;
    ops.mem_read = nh_read;
    ops.mem_write16 = nh_write16;
    ops.mem_write32 = nh_write32;
    ops.mem_protect = nh_protect;
    ops.cacheflush = nh_flush;
    ops.alloc_stub = nh_alloc_stub;
    ops.current_owner = nh_owner_get;
    ops.mem_prot_query = nh_prot_query;
    a7c_native_hooks_reset();
    a7c_native_hooks_set_ops(&ops);
    memset(g_nh_mem, 0, sizeof(g_nh_mem));
    memset(g_nh_stub, 0, sizeof(g_nh_stub));
    memset(g_nh_page_prot, 0, sizeof(g_nh_page_prot));
    g_nh_cur_owner = 0;
    g_nh_protect_calls = g_nh_flush_calls = g_nh_write16_calls = 0;
    g_nh_fail_write16_at = -1;

    const uint32_t BASE = NH_MEM_BASE;
    const uint32_t SPAN = NH_MEM_SIZE;
    const uint32_t HANDLER = BASE + 0x9001u;
    uint8_t orig1[12] = {0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc};
    uint8_t orig2[8] = {0xa1,0xa2,0xa3,0xa4,0xa5,0xa6,0xa7,0xa8};
    uint8_t orig4[12] = {0x41,0x42,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x4a,0x4b,0x4c};
    uint8_t orig5[8] = {0x51,0x52,0x53,0x54,0x55,0x56,0x57,0x58};
    uint32_t t1 = BASE + 0x1000u;
    uint32_t t2 = BASE + 0x1400u;
    uint32_t t3 = BASE + 0x1800u;
    uint32_t t4 = BASE + 0x4000u + 0x202u; /* mod4 == 2 */
    uint32_t t5 = BASE + 0x8000u;           /* ABS */
    nh_mem_put(t1, orig1, 12u);
    nh_mem_put(t2, orig2, 8u);
    nh_mem_put(t4, orig4, 12u);
    nh_mem_put(t5, orig5, 8u);

    /* 核心保留站点与模块钩子冲突。 */
    CHECK(a7c_native_hooks_reserve(A7C_NHOOK_BASE_LIBOBJ, 0x3000u, 8u) ==
          A7C_NHOOK_OK);
    A7cNativeHookDef def;
    nh_def_one(&def, A7C_NHOOK_BASE_LIBOBJ, 0x3000u, 8u, HANDLER,
               A7C_NHOOK_MODE_REPLACE, orig2);
    CHECK(a7c_native_hooks_install(owner, &def, BASE, SPAN) ==
          A7C_NHOOK_ERR_CONFLICT);
    CHECK(a7c_native_hooks_diag()->rejects == 1u);

    /* REPLACE：4 字节对齐站点 → ldr.w pc,[pc,#0] + literal。 */
    nh_def_one(&def, A7C_NHOOK_BASE_LIBOBJ, 0x1000u, 12u, HANDLER,
               A7C_NHOOK_MODE_REPLACE, orig1);
    CHECK(a7c_native_hooks_install(owner, &def, BASE, SPAN) == A7C_NHOOK_OK);
    const uint8_t exp1[8] = {0xDF,0xF8,0x00,0xF0,0x01,0x90,0x00,0x20};
    CHECK(nh_mem_is(t1, exp1, 8u));
    CHECK(nh_mem_is(t1 + 8u, orig1 + 8u, 4u));
    CHECK(a7c_native_hooks_diag()->installed == 1u);
    CHECK(a7c_native_hooks_diag()->modules == 1u);
    CHECK(g_nh_protect_calls > 0 && g_nh_flush_calls > 0);
    /* 已安装钩子与核心保留站点反向冲突。 */
    CHECK(a7c_native_hooks_reserve(A7C_NHOOK_BASE_LIBOBJ, 0x1000u, 12u) ==
          A7C_NHOOK_ERR_CONFLICT);

    /* 回放桩内容：原 12 字节 + ldr.w pc,[pc,#0] + (target+12)|1。 */
    g_nh_cur_owner = owner;
    const A7cUiService *svc = a7c_ui_service_get(A7C_UI_SVC_HOOK, 1u);
    CHECK(svc != 0 && svc->version >= 1u && svc->size >= A7C_UI_SVC_SIZE);
    const A7cUiHookSvcVt *hvt = (const A7cUiHookSvcVt *)svc->vt;
    CHECK(hvt != 0);
    uint32_t stub1 = hvt->replay(0u);
    CHECK(stub1 == ((uint32_t)(uintptr_t)g_nh_stub | 1u));
    uint8_t exp_stub[20];
    for (uint32_t i = 0; i < 12u; i++)
        exp_stub[i] = orig1[i];
    exp_stub[12] = 0xDF; exp_stub[13] = 0xF8;
    exp_stub[14] = 0x00; exp_stub[15] = 0xF0;
    uint32_t back1 = (t1 + 12u) | 1u;
    exp_stub[16] = (uint8_t)back1; exp_stub[17] = (uint8_t)(back1 >> 8);
    exp_stub[18] = (uint8_t)(back1 >> 16); exp_stub[19] = (uint8_t)(back1 >> 24);
    CHECK(nh_mem_is(stub1 & ~1u, exp_stub, 20u));
    CHECK(hvt->state(0u) == 1);
    CHECK(hvt->state(9u) == A7C_NHOOK_ERR_ARG);
    CHECK(hvt->replay(9u) == 0u);
    CHECK(hvt->enable(9u, 1u) == A7C_NHOOK_ERR_ARG);

    /* 跨模块区间冲突。 */
    CHECK(a7c_native_hooks_install(owner2, &def, BASE, SPAN) ==
          A7C_NHOOK_ERR_CONFLICT);

    /* 原字节门禁失败。 */
    nh_def_one(&def, A7C_NHOOK_BASE_LIBOBJ, 0x1400u, 8u, HANDLER,
               A7C_NHOOK_MODE_REPLACE, orig1);
    CHECK(a7c_native_hooks_install(owner2, &def, BASE, SPAN) ==
          A7C_NHOOK_ERR_ORIG);

    /* 两 hook 整表安装：第二条门禁失败 → 第一条不落盘。 */
    memset(&def, 0, sizeof(def));
    def.magic = A7C_NHOOK_MAGIC;
    def.version = A7C_NHOOK_VERSION;
    def.count = 2u;
    def.hooks[0].base_kind = A7C_NHOOK_BASE_LIBOBJ;
    def.hooks[0].offset = 0x1400u;
    def.hooks[0].orig_len = 8u;
    def.hooks[0].handler = HANDLER;
    def.hooks[0].mode = A7C_NHOOK_MODE_REPLACE;
    for (uint32_t i = 0; i < 8u; i++)
        def.hooks[0].orig[i] = orig2[i];
    def.hooks[1].base_kind = A7C_NHOOK_BASE_LIBOBJ;
    def.hooks[1].offset = 0x1800u;
    def.hooks[1].orig_len = 8u;
    def.hooks[1].handler = HANDLER;
    def.hooks[1].mode = A7C_NHOOK_MODE_REPLACE;
    /* t3 内存全 0，orig 非 0 → 门禁失败 */
    for (uint32_t i = 0; i < 8u; i++)
        def.hooks[1].orig[i] = orig2[i];
    CHECK(a7c_native_hooks_install(owner2, &def, BASE, SPAN) ==
          A7C_NHOOK_ERR_ORIG);
    CHECK(nh_mem_is(t2, orig2, 8u));
    CHECK(a7c_native_hooks_diag()->installed == 1u);

    /* 2 mod 4 站点：nop; ldr.w pc,[pc,#0]; literal（需 orig_len>=12）。 */
    nh_def_one(&def, A7C_NHOOK_BASE_VIEW, 0x202u, 12u, HANDLER,
               A7C_NHOOK_MODE_REPLACE, orig4);
    CHECK(a7c_native_hooks_install(owner2, &def, BASE, SPAN) == A7C_NHOOK_OK);
    const uint8_t exp4[10] = {0x00,0xBF,0xDF,0xF8,0x00,0xF0,0x01,0x90,0x00,0x20};
    CHECK(nh_mem_is(t4, exp4, 10u));
    CHECK(nh_mem_is(t4 + 10u, orig4 + 10u, 2u));
    g_nh_cur_owner = owner2;
    uint32_t stub2 = hvt->replay(0u);
    CHECK(stub2 == stub1 + 32u);
    CHECK(nh_mem_is(stub2 & ~1u, orig4, 12u));

    /* WORD_PATCH：首 32 位字替换为 handler，其余 orig_len 字节不变；
     * 数据页原保护位（RW=3）在写后必须恢复为 3 而非硬编码 R-X。 */
    g_nh_page_prot[(t5 >> 12) & 31u] = 3u;
    nh_def_one(&def, A7C_NHOOK_BASE_ABS, t5, 8u, 0xAABBCCDDu,
               A7C_NHOOK_MODE_WORD_PATCH, orig5);
    CHECK(a7c_native_hooks_install(owner3, &def, BASE, SPAN) == A7C_NHOOK_OK);
    CHECK(g_nh_page_prot[(t5 >> 12) & 31u] == 3u);
    const uint8_t exp5[8] = {0xDD,0xCC,0xBB,0xAA,0x55,0x56,0x57,0x58};
    CHECK(nh_mem_is(t5, exp5, 8u));
    g_nh_cur_owner = owner3;
    CHECK(hvt->replay(0u) == 0u);
    CHECK(hvt->state(0u) == 1);
    CHECK(hvt->enable(0u, 0u) == A7C_NHOOK_OK);
    CHECK(nh_mem_is(t5, orig5, 8u));
    CHECK(hvt->state(0u) == 0);
    CHECK(hvt->replay(0u) == 0u);
    CHECK(hvt->enable(0u, 1u) == A7C_NHOOK_OK);
    CHECK(nh_mem_is(t5, exp5, 8u));
    CHECK(a7c_native_hooks_diag()->enable_ops == 2u);
    /* 运行期停用/重启用对 REPLACE 同样生效。 */
    g_nh_cur_owner = owner;
    CHECK(hvt->enable(0u, 0u) == A7C_NHOOK_OK);
    CHECK(nh_mem_is(t1, orig1, 12u));
    CHECK(hvt->state(0u) == 0);
    CHECK(hvt->replay(0u) == 0u);
    CHECK(hvt->enable(0u, 1u) == A7C_NHOOK_OK);
    CHECK(nh_mem_is(t1, exp1, 8u));

    /* 卸载前目标被外部改写：拒绝覆盖并记 uninstall_skipped。 */
    g_nh_mem[0x1000] ^= 0xFFu;
    uint8_t foreign = g_nh_mem[0x1000];
    a7c_native_hooks_uninstall(owner);
    CHECK(g_nh_mem[0x1000] == foreign);
    CHECK(a7c_native_hooks_diag()->uninstall_skipped == 1u);
    a7c_native_hooks_uninstall(owner2);
    CHECK(nh_mem_is(t4, orig4, 12u));
    a7c_native_hooks_uninstall(owner3);
    CHECK(nh_mem_is(t5, orig5, 8u));
    CHECK(a7c_native_hooks_diag()->installed == 0u);
    CHECK(a7c_native_hooks_diag()->modules == 0u);

    /* 写失败回滚：第二条补丁写失败时第一条必须恢复原字节（含当前半写条目）。 */
    nh_mem_put(t2, orig2, 8u);
    nh_mem_put(t3, orig2, 8u);
    memset(&def, 0, sizeof(def));
    def.magic = A7C_NHOOK_MAGIC;
    def.version = A7C_NHOOK_VERSION;
    def.count = 2u;
    for (uint32_t k = 0; k < 2u; k++) {
        def.hooks[k].base_kind = A7C_NHOOK_BASE_LIBOBJ;
        def.hooks[k].offset = k == 0 ? 0x1400u : 0x1800u;
        def.hooks[k].orig_len = 8u;
        def.hooks[k].handler = HANDLER;
        def.hooks[k].mode = A7C_NHOOK_MODE_REPLACE;
        for (uint32_t i = 0; i < 8u; i++)
            def.hooks[k].orig[i] = orig2[i];
    }
    g_nh_fail_write16_at = g_nh_write16_calls + 8 + 8 + 4 + 1;
    CHECK(a7c_native_hooks_install(owner, &def, BASE, SPAN) ==
          A7C_NHOOK_ERR_WRITE);
    g_nh_fail_write16_at = -1;
    CHECK(nh_mem_is(t2, orig2, 8u));
    CHECK(nh_mem_is(t3, orig2, 8u));
    CHECK(a7c_native_hooks_diag()->installed == 0u);
    printf("native_hooks ok\n");
    return 0;
}

/* ---------------- v1 命令型模块核心命令页 ---------------- */
static uint32_t g_cp_toggle;
static uint32_t g_cp_cycle;
static uint32_t g_cp_actions;
static int g_cp_set_cycle_calls;
static int g_cp_set_toggle_calls;
static uint32_t cp_get_toggle(uint32_t id) { (void)id; return g_cp_toggle; }
static int32_t cp_set_toggle(uint32_t id, uint32_t v)
{ (void)id; g_cp_set_toggle_calls++; g_cp_toggle = v ? 1u : 0u; return 0; }
static uint32_t cp_get_cycle(uint32_t id) { (void)id; return g_cp_cycle; }
static int32_t cp_set_cycle(uint32_t id, uint32_t v)
{ (void)id; g_cp_set_cycle_calls++; g_cp_cycle = v; return (int32_t)v; }
static int32_t cp_set_action(uint32_t id, uint32_t v)
{ (void)id; if (v) g_cp_actions++; return 0; }

static uint32_t cp_min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
static uint32_t cp_max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }

static int t_cmd_page(int argc, char **argv)
{
    (void)argc; (void)argv;
    static A7cCmdDef def;
    static uint32_t opts[2] = {10u, 11u};
    memset(&def, 0, sizeof(def));
    def.count = 3u;
    def.items[0].title = 1u;
    def.items[0].id = 0x21u;
    def.items[0].type = A7C_CMD_TOGGLE;
    def.items[0].order = 30;
    def.items[0].get = cp_get_toggle;
    def.items[0].set = cp_set_toggle;
    def.items[1].title = 2u;
    def.items[1].id = 0x22u;
    def.items[1].type = A7C_CMD_CYCLE;
    def.items[1].order = 10;
    def.items[1].get = cp_get_cycle;
    def.items[1].set = cp_set_cycle;
    def.items[1].option_titles = opts;
    def.items[1].option_count = 2u;
    def.items[2].title = 3u;
    def.items[2].id = 0x23u;
    def.items[2].type = A7C_CMD_ACTION;
    def.items[2].order = 20;
    def.items[2].set = cp_set_action;

    const A7cUiModule *owner = mk_mod("cmd_owner");
    /* mk_mod 返回全局数组内的 const 指针；host 测试需改 kind */
    A7cUiModule *mut = (A7cUiModule *)(uintptr_t)owner;
    mut->kind = ZVC_UI_KIND_CMD;
    mut->panel_budget = 0u;
    mut->label_budget = 0u;

    uint32_t addrs[7];
    addrs[0] = (uint32_t)(uintptr_t)&def;
    addrs[1] = (uint32_t)(uintptr_t)opts;
    addrs[2] = (uint32_t)(uintptr_t)cp_get_toggle;
    addrs[3] = (uint32_t)(uintptr_t)cp_set_toggle;
    addrs[4] = (uint32_t)(uintptr_t)cp_get_cycle;
    addrs[5] = (uint32_t)(uintptr_t)cp_set_cycle;
    addrs[6] = (uint32_t)(uintptr_t)cp_set_action;
    uint32_t mn = addrs[0], mx = addrs[0];
    for (int i = 1; i < 7; i++) {
        mn = cp_min_u32(mn, addrs[i]);
        mx = cp_max_u32(mx, addrs[i]);
    }
    uint32_t base = mn & ~0xFFFu;
    uint32_t span = (mx - base) + 0x1000u;

    /* 非 CMD 模块 / 非法定义注册被拒。 */
    const A7cUiModule *page_mod = mk_mod("cmd_page_mod");
    CHECK(a7c_ui_cmd_register(page_mod, &def, base, span) ==
          (int32_t)A7C_MOD_FAIL_CMD);
    A7cCmdDef bad = def;
    bad.items[1].option_titles = 0;
    CHECK(a7c_ui_cmd_register(owner, &bad, base, span) ==
          (int32_t)A7C_MOD_FAIL_CMD);
    CHECK(a7c_ui_cmd_register(owner, &def, base, span) == 0);
    CHECK(a7c_ui_cmd_count(owner) == 3u);
    CHECK(a7c_ui_cmd_activate(owner) == 0);

    const A7cUiModule *pm = a7c_ui_cmd_page_module();
    CHECK(pm != 0 && pm->struct_size == (uint32_t)sizeof(A7cUiModule));
    ZvcUi ui;
    memset(&ui, 0, sizeof(ui));
    ui.mod = pm;
    g_cp_toggle = 0u;
    g_cp_cycle = 0u;
    g_cp_actions = 0u;
    g_cp_set_cycle_calls = 0;
    g_cp_set_toggle_calls = 0;
    g_label_log_n = 0;
    /* 模拟核心 owner/current 上下文（cmd_enter 内注册 TOUCH 钩子归属 pm）。 */
    a7c_ui_owner_enter(pm);
    a7c_ui_services_set_current(pm);
    CHECK(pm->enter(&ui, 0u) == 1);
    pm->draw(&ui);
    /* 排序后：cycle(10) / action(20) / toggle(30)；值栏应含 "S10"（cycle 选项0）
     * 与 "S29"/"S30"（开/关文本 ID，由 stub 输出 "S<id>"）。 */
    char expect_on[16], expect_off[16], expect_opt[16];
    snprintf(expect_on, sizeof(expect_on), "S%u", (unsigned)ZVC_TXT_LCD_ON);
    snprintf(expect_off, sizeof(expect_off), "S%u", (unsigned)ZVC_TXT_LCD_OFF);
    snprintf(expect_opt, sizeof(expect_opt), "S10");
    int saw_off = 0, saw_opt = 0, saw_title = 0;
    for (int i = 0; i < g_label_log_n; i++) {
        if (strcmp(g_label_log[i], expect_off) == 0) saw_off = 1;
        if (strcmp(g_label_log[i], expect_opt) == 0) saw_opt = 1;
        if (strcmp(g_label_log[i], "S1") == 0) saw_title = 1;
    }
    CHECK(saw_off && saw_opt && saw_title);

    /* 排序后 index0=cycle(order10)：RIGHT/LEFT 循环，OK 确认当前值。 */
    CHECK(pm->action(&ui, ZVC_UI_KEY_RIGHT) == 1);
    CHECK(g_cp_cycle == 1u);
    CHECK(g_cp_set_cycle_calls == 1);
    CHECK(pm->action(&ui, ZVC_UI_KEY_LEFT) == 1);
    CHECK(g_cp_cycle == 0u);
    CHECK(pm->action(&ui, ZVC_UI_KEY_OK) == 1);
    CHECK(g_cp_set_cycle_calls == 3);
    /* DOWN 选中 action（index1）：OK 触发 set(id,1)。 */
    CHECK(pm->action(&ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(pm->action(&ui, ZVC_UI_KEY_OK) == 1);
    CHECK(g_cp_actions == 1u);
    /* DOWN 选中 toggle（index2）：OK/LEFT/RIGHT 切换。 */
    CHECK(pm->action(&ui, ZVC_UI_KEY_DOWN) == 1);
    CHECK(pm->action(&ui, ZVC_UI_KEY_OK) == 1);
    CHECK(g_cp_toggle == 1u);
    CHECK(g_cp_set_toggle_calls == 1);
    g_label_log_n = 0;
    pm->draw(&ui);
    int saw_on = 0;
    for (int i = 0; i < g_label_log_n; i++)
        if (strcmp(g_label_log[i], expect_on) == 0) saw_on = 1;
    CHECK(saw_on);
    CHECK(pm->action(&ui, ZVC_UI_KEY_LEFT) == 1);
    CHECK(g_cp_toggle == 0u);
    CHECK(g_cp_set_toggle_calls == 2);
    /* 触摸：点按第 3 行（toggle, index 2）→ 选中并触发 OK 切换。 */
    ZvcUiTouchEvent tev;
    memset(&tev, 0, sizeof(tev));
    g_cp_toggle = 0u;
    g_cp_set_toggle_calls = 0;
    tev.phase = ZVC_UI_TOUCH_DOWN;
    tev.x = 100; tev.y = (int16_t)(64 + 2 * 52 + 24);
    tev.sx = tev.x; tev.sy = tev.y;
    CHECK(a7c_ui_hooks_touch_dispatch(&tev) == 1);
    tev.phase = ZVC_UI_TOUCH_UP;
    CHECK(a7c_ui_hooks_touch_dispatch(&tev) == 1);
    CHECK(g_cp_toggle == 1u && g_cp_set_toggle_calls == 1);
    /* 滑动手势不触发点击（MOVED 标志） */
    tev.phase = ZVC_UI_TOUCH_DOWN;
    tev.x = 100; tev.y = (int16_t)(64 + 24);
    tev.sx = tev.x; tev.sy = tev.y; tev.flags = 0u;
    CHECK(a7c_ui_hooks_touch_dispatch(&tev) == 1);
    tev.phase = ZVC_UI_TOUCH_UP;
    tev.y = (int16_t)(tev.sy - 40);
    tev.flags = ZVC_UI_TOUCH_FLAG_MOVED;
    CHECK(a7c_ui_hooks_touch_dispatch(&tev) == 1);
    CHECK(g_cp_toggle == 1u && g_cp_set_toggle_calls == 1);
    CHECK(pm->leave(&ui) == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    /* leave 后目标清空；重新激活并移除定义。 */
    CHECK(a7c_ui_cmd_activate(owner) == 0);
    CHECK(pm->leave(&ui) == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7);
    a7c_ui_services_set_current(0);
    a7c_ui_owner_leave();
    a7c_ui_cmd_remove(owner);
    CHECK(a7c_ui_cmd_count(owner) == 0u);
    CHECK(a7c_ui_cmd_activate(owner) != 0);
    printf("cmd_page ok\n");
    return 0;
}

/* ---------------- 装载器 v1 hooks/cmds 集成 ---------------- */
static int t_loader_native(int argc, char **argv)
{
    CHECK(argc >= 2);
    uint32_t len = 0;
    uint8_t *data = load_file(argv[1], &len);
    CHECK(data != 0);
    const A7cUiModule *m = mk_mod("fx_native");

    reset_loader_fake();
    add_ent(0, "fx_native", data, len, m);
    fc.ent_n = 1;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(a7c_mod_loaded_count() == 1u);
    CHECK(fc.add_calls == 1 && fc.mod_hooks_calls == 1 && fc.mod_cmds_calls == 1);
    CHECK(fc.add_seq < fc.hooks_seq && fc.hooks_seq < fc.cmds_seq);
    CHECK(fc.hook_magic_seen == A7C_NHOOK_MAGIC);
    CHECK(fc.hook_count_seen == 2u);
    CHECK(fc.cmds_count_seen == 3u);
    CHECK(fc.hook_base_seen == fc.base_seen && fc.hook_span_seen > 0u);
    CHECK(fc.cmds_base_seen == fc.base_seen && fc.cmds_span_seen > 0u);
    /* 卸载：先撤销 hooks/cmds，再 mod_remove，再解映射。 */
    CHECK(a7c_mod_unload("fx_native") == 0u);
    CHECK(fc.mod_hooks_remove_calls == 1 && fc.mod_cmds_remove_calls == 1);
    CHECK(fc.remove_calls == 1);
    CHECK(fc.hooks_rm_seq < fc.cmds_rm_seq && fc.cmds_rm_seq < fc.remove_seq);
    CHECK(fc.unmap_image_calls == 1);

    /* hooks 安装失败：回滚注册并弃载。 */
    reset_loader_fake();
    add_ent(0, "fx_native", data, len, mk_mod("fx_native"));
    fc.ent_n = 1;
    fc.hook_fail = 1;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(a7c_mod_loaded_count() == 0u);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_HOOK] == 1u);
    CHECK(fc.mod_hooks_calls == 1 && fc.mod_cmds_calls == 0);
    CHECK(fc.mod_hooks_remove_calls == 1 && fc.mod_cmds_remove_calls == 1);
    CHECK(fc.remove_calls == 1 && fc.unmap_image_calls == 1);

    /* cmds 注册失败：同样弃载。 */
    reset_loader_fake();
    add_ent(0, "fx_native", data, len, mk_mod("fx_native"));
    fc.ent_n = 1;
    fc.cmds_fail = 1;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(a7c_mod_loaded_count() == 0u);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_CMD] == 1u);
    CHECK(fc.mod_hooks_calls == 1 && fc.mod_cmds_calls == 1);
    CHECK(fc.remove_calls == 1 && fc.unmap_image_calls == 1);
    printf("loader_native ok\n");
    free(data);
    return 0;
}

/* ---------------- v6 wifi 快照/命令服务 ---------------- */
static char g_wifi_files[4][16384];
static int g_wifi_file_ok[4]; /* 0=status 1=scan 2=job 3=profiles */
static int g_wifi_pid_alive = -1;
static char g_wifi_last_frame[256];
static int g_wifi_post_calls;
static int g_wifi_post_ret = 0;
static char g_wifi_post_reply[128];

static int wifi_test_read(const char *path, char *buf, uint32_t cap)
{
    int idx = -1;
    if (strcmp(path, "/tmp/wifi_shell/state/status") == 0)
        idx = 0;
    else if (strcmp(path, "/tmp/wifi_shell/state/scan") == 0)
        idx = 1;
    else if (strcmp(path, "/tmp/wifi_shell/state/job") == 0)
        idx = 2;
    else if (strcmp(path, "/tmp/wifi_shell/profiles.conf") == 0)
        idx = 3;
    if (idx < 0 || !g_wifi_file_ok[idx])
        return -1;
    size_t n = strlen(g_wifi_files[idx]);
    if (n >= cap)
        n = cap - 1u;
    memcpy(buf, g_wifi_files[idx], n);
    buf[n] = 0;
    return (int)n;
}

static int wifi_test_alive(int pid)
{
    (void)pid;
    return g_wifi_pid_alive;
}

static int wifi_test_post(const char *frame, uint32_t len, char *reply,
                          uint32_t rcap)
{
    g_wifi_post_calls++;
    if (len < sizeof(g_wifi_last_frame)) {
        memcpy(g_wifi_last_frame, frame, len);
        g_wifi_last_frame[len] = 0;
    }
    if (g_wifi_post_ret < 0)
        return g_wifi_post_ret;
    size_t n = strlen(g_wifi_post_reply);
    if (n >= rcap)
        n = rcap - 1u;
    memcpy(reply, g_wifi_post_reply, n);
    reply[n] = 0;
    return g_wifi_post_ret ? g_wifi_post_ret : (int)n;
}

static int t_wifi(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    a7c_wifi_test_read_file = wifi_test_read;
    a7c_wifi_test_pid_alive = wifi_test_alive;
    a7c_wifi_test_post = wifi_test_post;

    /* status 快照解析（含 job 覆盖） */
    snprintf(g_wifi_files[0], sizeof(g_wifi_files[0]),
             "{\"schema\":1,\"seq\":42,\"updated_ms\":100,"
             "\"daemon\":{\"running\":true,\"pid\":1234,\"port\":7778},"
             "\"wifi\":{\"present\":true,\"driver\":\"bcmdhd\","
             "\"operstate\":\"up\",\"wpa_state\":\"COMPLETED\","
             "\"ssid\":\"catkin\",\"bssid\":\"d6:6e:b1:51:09:01\","
             "\"freq\":5745,\"signal\":-47,\"ip\":\"192.168.23.209\","
             "\"prefix\":24,\"gw\":\"192.168.23.203\",\"connected\":true,"
             "\"stale_ip\":false},"
             "\"job\":{\"name\":\"scan\",\"state\":\"done\",\"error\":\"\","
             "\"seq\":41}}");
    snprintf(g_wifi_files[2], sizeof(g_wifi_files[2]),
             "{\"schema\":1,\"seq\":43,\"name\":\"connect\","
             "\"state\":\"error\",\"error\":\"external_supplicant\","
             "\"message\":\"x\",\"updated_ms\":101}");
    g_wifi_file_ok[0] = 1;
    g_wifi_file_ok[2] = 1;
    g_wifi_pid_alive = 1;
    A7cWifiSnap sn;
    memset(&sn, 0xAA, sizeof sn);
    CHECK(a7c_ui_wifi_host_status(&sn) == 0);
    CHECK(sn.schema == 1u && sn.seq == 42u);
    CHECK(sn.flags == (A7C_WIFI_FLAG_ONLINE | A7C_WIFI_FLAG_PRESENT |
                       A7C_WIFI_FLAG_CONNECTED));
    CHECK(sn.freq == 5745 && sn.signal == -47 && sn.prefix == 24);
    CHECK(strcmp(sn.ssid, "catkin") == 0);
    CHECK(strcmp(sn.ip, "192.168.23.209") == 0);
    CHECK(strcmp(sn.wpa_state, "COMPLETED") == 0);
    CHECK(strcmp(sn.job_name, "connect") == 0);
    CHECK(strcmp(sn.job_state, "error") == 0);
    CHECK(strcmp(sn.job_error, "external_supplicant") == 0);
    CHECK(sn.job_seq == 43u);
    g_wifi_pid_alive = 0;
    CHECK(a7c_ui_wifi_host_status(&sn) == 0);
    CHECK((sn.flags & A7C_WIFI_FLAG_ONLINE) == 0u);
    g_wifi_file_ok[0] = 0;
    CHECK(a7c_ui_wifi_host_status(&sn) == -1);
    CHECK(sn.schema == 0u && sn.seq == 0u);
    CHECK(a7c_ui_wifi_host_status(0) == A7C_WIFI_ERR_ARG);

    /* scan 快照解析（转义/多 AP/上限截断） */
    snprintf(g_wifi_files[1], sizeof(g_wifi_files[1]),
             "{\"schema\":1,\"seq\":17,\"state\":\"done\",\"updated_ms\":9,"
             "\"results\":["
             "{\"bssid\":\"d6:6e:b1:51:09:01\",\"freq\":5745,"
             "\"signal\":-47,\"flags\":\"[WPA2-PSK-CCMP][ESS]\","
             "\"ssid\":\"catkin\"},"
             "{\"bssid\":\"aa:bb:cc:dd:ee:ff\",\"freq\":2412,"
             "\"signal\":-71,\"flags\":\"[ESS]\",\"ssid\":\"open \\\"x\\\"\"}"
             "]}");
    g_wifi_file_ok[1] = 1;
    A7cWifiScan sc;
    CHECK(a7c_ui_wifi_host_scan(&sc) == 0);
    CHECK(sc.schema == 1u && sc.seq == 17u && sc.state == 1u);
    CHECK(sc.count == 2u);
    CHECK(strcmp(sc.items[0].ssid, "catkin") == 0);
    CHECK(sc.items[0].freq == 5745 && sc.items[0].signal == -47);
    CHECK((sc.items[0].flags & A7C_WIFI_SCAN_SECURED) != 0u);
    CHECK(strcmp(sc.items[1].ssid, "open \"x\"") == 0);
    CHECK((sc.items[1].flags & A7C_WIFI_SCAN_SECURED) == 0u);
    g_wifi_file_ok[1] = 0;
    CHECK(a7c_ui_wifi_host_scan(&sc) == -1);
    CHECK(sc.schema == 0u && sc.count == 0u);
    CHECK(a7c_ui_wifi_host_scan(0) == A7C_WIFI_ERR_ARG);

    /* profiles.conf（hex 编码 ssid） */
    snprintf(g_wifi_files[3], sizeof(g_wifi_files[3]),
             "ssid_hex=6361746b696e psk_hex=3331343135393236 key_mgmt=WPA-PSK\n"
             "ssid_hex=6f70656e psk_hex= key_mgmt=NONE\n"
             "garbage line\n");
    g_wifi_file_ok[3] = 1;
    A7cWifiProfiles pf;
    CHECK(a7c_ui_wifi_host_profiles(&pf) == 0);
    CHECK(pf.count == 2u);
    CHECK(strcmp(pf.items[0].ssid, "catkin") == 0 && pf.items[0].has_psk == 1u);
    CHECK(strcmp(pf.items[0].key_mgmt, "WPA-PSK") == 0);
    CHECK(strcmp(pf.items[1].ssid, "open") == 0 && pf.items[1].has_psk == 0u);
    CHECK(strcmp(pf.items[1].key_mgmt, "NONE") == 0);
    g_wifi_file_ok[3] = 0;
    CHECK(a7c_ui_wifi_host_profiles(&pf) == 0 && pf.count == 0u);
    CHECK(a7c_ui_wifi_host_profiles(0) == A7C_WIFI_ERR_ARG);

    /* wifi_cmd：校验 + WIFI 帧格式 + 回复解析 */
    g_wifi_post_calls = 0;
    g_wifi_last_frame[0] = 0;
    g_wifi_post_ret = 0;
    snprintf(g_wifi_post_reply, sizeof(g_wifi_post_reply),
             "{\"ok\":true,\"job\":\"scan\"}");
    CHECK(a7c_ui_wifi_host_cmd("scan") == A7C_WIFI_OK);
    CHECK(g_wifi_post_calls == 1);
    CHECK(strcmp(g_wifi_last_frame, "WIFI 12\nscan --async") == 0);
    CHECK(a7c_ui_wifi_host_cmd("connect catkin") == A7C_WIFI_OK);
    CHECK(strcmp(g_wifi_last_frame, "WIFI 22\nconnect catkin --async") == 0);
    CHECK(a7c_ui_wifi_host_cmd("disconnect") == A7C_WIFI_OK);
    CHECK(a7c_ui_wifi_host_cmd("connect a\\ b") == A7C_WIFI_OK);
    CHECK(a7c_ui_wifi_host_cmd("down") == A7C_WIFI_OK);
    CHECK(a7c_ui_wifi_host_cmd("up") == A7C_WIFI_OK);
    CHECK(a7c_ui_wifi_host_cmd("scan\nRUN 1") == A7C_WIFI_ERR_ARG);
    CHECK(a7c_ui_wifi_host_cmd("connect") == A7C_WIFI_ERR_ARG);
    CHECK(a7c_ui_wifi_host_cmd("connect -x") == A7C_WIFI_ERR_ARG);
    CHECK(a7c_ui_wifi_host_cmd("profiles use catkin") == A7C_WIFI_ERR_ARG);
    CHECK(a7c_ui_wifi_host_cmd(0) == A7C_WIFI_ERR_ARG);
    snprintf(g_wifi_post_reply, sizeof(g_wifi_post_reply),
             "{\"ok\":false,\"error\":\"enqueue_failed\"}");
    CHECK(a7c_ui_wifi_host_cmd("scan") == A7C_WIFI_ERR_REJECT);
    g_wifi_post_ret = -1;
    CHECK(a7c_ui_wifi_host_cmd("scan") == A7C_WIFI_ERR_DAEMON);
    g_wifi_post_ret = 0;

    a7c_wifi_test_read_file = 0;
    a7c_wifi_test_pid_alive = 0;
    a7c_wifi_test_post = 0;
    printf("wifi ok\n");
    return 0;
}

/* ---------------- services: 设备胶水 ---------------- */
static void fs_ent_set(int i, const char *name, const char *short_name,
                       uint64_t size, uint32_t attr)
{
    memset(&g_fs_ents[i], 0, sizeof(g_fs_ents[i]));
    snprintf(g_fs_ents[i].name, sizeof(g_fs_ents[i].name), "%s", name);
    snprintf(g_fs_ents[i].short_name, sizeof(g_fs_ents[i].short_name), "%s",
             short_name);
    g_fs_ents[i].size = size;
    g_fs_ents[i].attr = attr;
}

static int t_dev(int argc, char **argv)
{
    CHECK(argc >= 2);
    a7c_ui_services_init();
    a7c_ui_services_init(); /* 幂等 */

    /* --- dev_list_mods --- */
    A7cModFileEnt out[4];
    memset(out, 0, sizeof(out));
    g_fs_mounted = 0;
    CHECK(dev_list_mods(0, out, 4u) == -1);
    g_fs_mounted = 1;
    g_fs_list_ret_override = -5;
    CHECK(dev_list_mods(0, out, 4u) == -2);
    g_fs_list_ret_override = -999;
    g_fs_no_tree = 1;
    CHECK(dev_list_mods(0, out, 4u) == 0);
    g_fs_no_tree = 0;
    memset(g_fs_ents, 0, sizeof(g_fs_ents));
    fs_ent_set(0, "dir.7CM", "", 10u, ZVC_FSYS_ATTR_DIR);
    fs_ent_set(1, "b_ui.7CM", "", 100u, 0u);
    fs_ent_set(2, "a_ui.7CM", "", 50u, 0u);
    fs_ent_set(3, "notmod.bin", "", 70u, 0u);
    fs_ent_set(4, "longname.7CM", "SHRT.7CM", 0x100000001ULL, 0u);
    fs_ent_set(5, ".7CM", "", 10u, 0u);
    g_fs_ent_n = 6;
    int32_t n = dev_list_mods(0, out, 4u);
    CHECK(n == 3);
    CHECK(strcmp(g_fs_last_dir, A7C_MOD_DIR) == 0);
    CHECK(strcmp(out[0].id, "SHRT") == 0 && out[0].size == 0xFFFFFFFFu);
    CHECK(strcmp(out[1].id, "a_ui") == 0 && out[1].size == 50u);
    CHECK(strcmp(out[2].id, "b_ui") == 0 && out[2].size == 100u);
    CHECK(dev_list_mods(0, out, 1u) == 1);
    CHECK(strcmp(out[0].id, "SHRT") == 0);
    CHECK(dev_list_mods(0, out, 0u) == 0);

    /* --- dev_read_mod --- */
    uint8_t rb[64];
    CHECK(dev_read_mod(0, 0, rb, 64u) == -1);
    CHECK(dev_read_mod(0, "fx_a", 0, 64u) == -1);
    CHECK(dev_read_mod(0, "fx_a", rb, 0u) == -1);
    g_fs_read_fail = 1;
    CHECK(dev_read_mod(0, "fx_a", rb, 64u) == -1);
    g_fs_read_fail = 0;
    g_fs_file_data = (const uint8_t *)"abc";
    g_fs_file_len = 3u;
    CHECK(dev_read_mod(0, "fx_a", rb, 64u) == 3);
    CHECK(strcmp(g_fs_last_path, "B:/7CM/MODS/fx_a.7CM") == 0);
    CHECK(g_fs_last_cap == 64u);
    CHECK(memcmp(rb, "abc", 3) == 0);

    /* --- 地址/映射/入口（主机分支） --- */
    CHECK(dev_map_tmp(0, 4096u) == 0);
    CHECK(dev_map_image(0, 4096u) == 0);
    CHECK(dev_arena_map(0, 4096u) == 0u);
    uint8_t dummy[8];
    CHECK(dev_image_base(0, dummy) == (uint32_t)(uintptr_t)dummy);
    CHECK(dev_call_entry(0, 0, 0x1000u, 0u, 7u) == 0);
    dev_unmap_tmp(0, 0, 0);
    dev_unmap_image(0, 0, 0);
    dev_arena_unmap(0, 0, 0);
    dev_flush_image(0, 0, 0);

    /* --- owner/rollback --- */
    const void *tok = (const void *)0xAA00;
    dev_owner_begin(0, tok, 4096u);
    uint32_t tid = a7c_ui_title_register("dcn");
    CHECK(tid != A7C_UI_TITLE_FAIL);
    CHECK(a7c_ui_hook_add(A7C_HOOK_EVT_PUSH, (void *)hook_cb0, 1u) == 0);
    dev_owner_end(0);
    dev_owner_rollback(0, tok);
    CHECK(a7c_ui_title_valid(tid) == 0);
    cb_reset();
    CHECK(a7c_ui_hooks_evt_dispatch(1u, 2u, 3u) == 0);
    CHECK(g_cb_n == 0);

    /* --- mod_add retarget / busy / remove --- */
    const A7cUiModule *m2 = mk_mod("dev_m2");
    dev_owner_begin(0, tok, 0);
    uint32_t tid2 = a7c_ui_title_register("d2cn");
    CHECK(tid2 != A7C_UI_TITLE_FAIL);
    CHECK(a7c_ui_hook_add(A7C_HOOK_EVT_PUSH, (void *)hook_cb1, 2u) == 0);
    dev_owner_end(0);
    g_reg_add_calls = 0;
    g_reg_remove_calls = 0;
    g_reg_add_rc = 0;
    g_reg_last = 0;
    CHECK(dev_mod_add(0, tok, m2, 4096u, "dev_m2") == 0);
    CHECK(g_reg_add_calls == 1 && g_reg_last == m2);
    CHECK(a7c_arena_quota_total() == 4096u);
    dev_owner_rollback(0, tok); /* 已 retarget，不应删除 */
    CHECK(a7c_ui_title_valid(tid2) == 1);
    cb_reset();
    CHECK(a7c_ui_hooks_evt_dispatch(0u, 0u, 0u) == 0);
    CHECK(g_cb_n == 1 && g_cb_args[0] == 2u);
    a7c_ui_services_set_current(m2);
    CHECK(dev_mod_busy(0, m2) == 1);
    a7c_ui_services_set_current(0);
    a7c_ui_owner_enter(m2);
    CHECK(dev_mod_busy(0, m2) == 1);
    a7c_ui_owner_leave();
    a7c_ui_services_set_busy(1);
    CHECK(dev_mod_busy(0, m2) == 1);
    a7c_ui_services_set_busy(0);
    CHECK(dev_mod_busy(0, m2) == 0);
    CHECK(dev_mod_busy(0, 0) == 0);
    dev_mod_remove(0, m2);
    CHECK(a7c_ui_title_valid(tid2) == 0);
    CHECK(a7c_arena_quota_total() == 0u);
    CHECK(g_reg_remove_calls == 1);
    cb_reset();
    CHECK(a7c_ui_hooks_evt_dispatch(0u, 0u, 0u) == 0);
    CHECK(g_cb_n == 0);

    /* --- mod_add 失败路径 --- */
    const A7cUiModule *m3 = mk_mod("dev_m3");
    g_reg_add_calls = 0;
    g_reg_remove_calls = 0;
    g_reg_add_rc = A7C_MOD_FAIL_DUP;
    CHECK(dev_mod_add(0, 0, m3, 4096u, "dev_m3") == A7C_MOD_FAIL_DUP);
    CHECK(g_reg_add_calls == 1 && g_reg_remove_calls == 0);
    CHECK(a7c_arena_quota_total() == 0u);
    g_reg_add_rc = 0;
    CHECK(a7c_arena_register(m3, 4096u) == 0);
    g_reg_add_calls = 0;
    g_reg_remove_calls = 0;
    CHECK(dev_mod_add(0, 0, m3, 4096u, "dev_m3") == A7C_MOD_FAIL_NOMEM);
    CHECK(g_reg_add_calls == 1 && g_reg_remove_calls == 1);
    CHECK(a7c_arena_quota_total() == 4096u);
    a7c_arena_unregister(m3);
    CHECK(a7c_arena_quota_total() == 0u);

    /* --- services_init 后的设备装载路径 --- */
    uint32_t la = 0;
    uint8_t *da = load_file(argv[1], &la);
    CHECK(da != 0);
    a7c_mod_loader_reset();
    g_fs_list_ret_override = -999;
    g_fs_ent_n = 0;
    g_fs_mounted = 0;
    CHECK(a7c_ui_modules_ensure_loaded() == A7C_MOD_FAIL_NOTMOUNT);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_NOTMOUNT] == 1u);
    g_fs_mounted = 1;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    int calls = g_fs_list_calls;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(g_fs_list_calls == calls + 1); /* 目录未变：父目录走 find_entry，仅模块列表 1 次 list_dir */
    CHECK(a7c_mod_loaded_count() == 0u);

    a7c_mod_loader_reset();
    fs_ent_set(0, "small.7CM", "", 48u, 0u);
    g_fs_ent_n = 1;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_TOOBIG] == 1u);
    CHECK(strcmp(a7c_mod_diag()->last_fail_name, "small") == 0);

    a7c_mod_loader_reset();
    fs_ent_set(0, "fx_a.7CM", "", la, 0u);
    g_fs_ent_n = 1;
    g_fs_file_data = da;
    g_fs_file_len = la;
    CHECK(a7c_ui_modules_ensure_loaded() == A7C_MOD_FAIL_NOMEM);
    CHECK(a7c_mod_diag()->rejects[A7C_MOD_FAIL_NOMEM] == 1u);
    CHECK(strcmp(a7c_mod_diag()->last_fail_name, "fx_a") == 0);
    free(da);
    printf("dev ok\n");
    return 0;
}

/* ---------------- v7：Host 兼容视图与通用服务 ---------------- */
static int t_host_views(int argc, char **argv)
{
    (void)argc; (void)argv;
    const A7cUiHost *v7 = a7c_ui_host_view(7u);
    CHECK(v7 == a7c_ui_host());
    CHECK(v7->abi == 7u);
    const A7cUiHost *v6 = a7c_ui_host_view(6u);
    CHECK(v6 != 0 && v6 != v7);
    CHECK(v6->struct_size == 200u && v6->abi == 6u);
    CHECK(memcmp((const uint8_t *)v6 + 8u, (const uint8_t *)v7 + 8u,
                 176u) == 0);
    const A7cUiHost *v5 = a7c_ui_host_view(5u);
    CHECK(v5 != 0 && v5 != v6);
    CHECK(v5->struct_size == 184u && v5->abi == 5u);
    CHECK(memcmp((const uint8_t *)v5 + 8u, (const uint8_t *)v7 + 8u,
                 176u) == 0);
    CHECK(a7c_ui_host_view(4u) == 0);
    CHECK(a7c_ui_host_view(8u) == 0);
    /* 幂等：再次构建不改变内容 */
    CHECK(a7c_ui_host_view(6u) == v6 && a7c_ui_host_view(5u) == v5);
    printf("host_views ok\n");
    return 0;
}

static int t_loader_abi(int argc, char **argv)
{
    CHECK(argc >= 3);
    uint32_t la = 0, lb = 0;
    uint8_t *da = load_file(argv[1], &la);
    uint8_t *db = load_file(argv[2], &lb);
    CHECK(da && db);
    const A7cUiModule *ma = mk_mod("fx_abi6");
    const A7cUiModule *mb = mk_mod("fx_abi7");
    reset_loader_fake();
    add_ent(0, "fx_abi6", da, la, ma);
    add_ent(1, "fx_abi7", db, lb, mb);
    fc.ent_n = 2;
    CHECK(a7c_ui_modules_ensure_loaded() == 0u);
    CHECK(fc.entry_calls == 2);
    CHECK(fc.abi_n == 2);
    CHECK(fc.abi_seen[0] == 6u && fc.abi_seen[1] == 7u);
    CHECK(a7c_mod_loaded_count() == 2u);
    free(da);
    free(db);
    printf("loader_abi ok\n");
    return 0;
}

static const char *g_svc_last_path;
static uint32_t g_svc_fs_calls;
static int32_t t_svc_fs_stat_cb(const char *path, A7cUiFsStat *out)
{
    g_svc_fs_calls++;
    g_svc_last_path = path;
    out->size = 321u;
    out->is_dir = 0u;
    out->mtime = 77u;
    return A7C_UI_FS_OK;
}
static int32_t t_svc_fs_list_cb(const char *path, A7cUiFsEnt *out,
                                uint32_t cap, uint32_t *count)
{
    g_svc_fs_calls++;
    g_svc_last_path = path;
    if (cap >= 2u) {
        out[0].name[0] = 'a'; out[0].name[1] = 0; out[0].size = 10u;
        out[1].name[0] = 'b'; out[1].name[1] = 0; out[1].is_dir = 1u;
        *count = 2u;
    } else {
        *count = cap;
    }
    return A7C_UI_FS_OK;
}
static int32_t t_svc_fs_read_cb(const char *path, uint32_t off, void *buf,
                                uint32_t cap, uint32_t *out_len)
{
    g_svc_fs_calls++;
    g_svc_last_path = path;
    (void)off;
    char *d = (char *)buf;
    d[0] = 'O'; d[1] = 'K';
    if (cap >= 2u)
        *out_len = 2u;
    else
        *out_len = cap;
    return A7C_UI_FS_OK;
}
static uint32_t g_svc_uptime = 1234u;
static uint32_t g_svc_wall = 999u;
static uint32_t t_svc_uptime_cb(void) { return g_svc_uptime; }
static uint32_t t_svc_wall_cb(void) { return g_svc_wall; }
static char g_svc_log[128];
static uint32_t g_svc_log_level;
static int g_svc_log_calls;
static void t_svc_log_cb(uint32_t level, const char *msg)
{
    g_svc_log_calls++;
    g_svc_log_level = level;
    snprintf(g_svc_log, sizeof(g_svc_log), "%s", msg ? msg : "");
}
static uint32_t g_svc_ipc_send_len;
static uint32_t g_svc_ipc_send_chan;
static int32_t g_svc_ipc_send_ret;
static int32_t t_svc_ipc_send_cb(uint32_t chan, const void *req, uint32_t len)
{
    g_svc_ipc_send_chan = chan;
    g_svc_ipc_send_len = len;
    (void)req;
    return g_svc_ipc_send_ret;
}
static int32_t g_svc_ipc_poll_ret;
static int32_t t_svc_ipc_poll_cb(uint32_t chan, void *reply, uint32_t cap,
                                 uint32_t *out_len)
{
    (void)chan;
    if (g_svc_ipc_poll_ret > 0) {
        const char *s = "REPLY";
        uint32_t n = 5u;
        if (n > cap)
            n = cap;
        memcpy(reply, s, n);
        *out_len = g_svc_ipc_poll_ret == 2 ? cap + 1u : n;
    }
    return g_svc_ipc_poll_ret;
}
static uint32_t g_svc_ipc_flags, g_svc_ipc_seq;
static int32_t t_svc_ipc_status_cb(uint32_t chan, uint32_t *flags,
                                   uint32_t *seq)
{
    (void)chan;
    *flags = g_svc_ipc_flags;
    *seq = g_svc_ipc_seq;
    return A7C_UI_IPC_OK;
}
static int32_t g_svc_touch_ret;
static A7cUiTouchRaw g_svc_touch_val;
static int g_svc_touch_calls;
static int32_t t_svc_touch_poll_cb(A7cUiTouchRaw *out)
{
    g_svc_touch_calls++;
    *out = g_svc_touch_val;
    return g_svc_touch_ret;
}

static uint32_t g_net_port, g_net_len;
static int32_t g_net_fd;
static int g_net_calls;
static int32_t t_net_listen_cb(uint32_t port)
{
    g_net_calls++;
    g_net_port = port;
    return 7;
}
static int32_t t_net_accept_cb(int32_t lfd)
{
    g_net_calls++;
    g_net_fd = lfd;
    return 8;
}
static int32_t t_net_recv_cb(int32_t cfd, void *buf, uint32_t cap)
{
    g_net_calls++;
    g_net_fd = cfd;
    if (cap > 2u)
        cap = 2u;
    ((char *)buf)[0] = 'O';
    ((char *)buf)[1] = 'K';
    return (int32_t)cap;
}
static int32_t t_net_send_cb(int32_t cfd, const void *buf, uint32_t len)
{
    (void)buf;
    g_net_calls++;
    g_net_fd = cfd;
    g_net_len = len;
    return 1;
}
static int32_t t_net_close_cb(int32_t fd)
{
    g_net_calls++;
    g_net_fd = fd;
    return 0;
}
static int32_t t_net_local_ip_cb(char *buf, uint32_t cap)
{
    g_net_calls++;
    const char *ip = "192.168.1.5";
    uint32_t i = 0u;
    while (ip[i] && i + 1u < cap) {
        buf[i] = ip[i];
        i++;
    }
    buf[i] = 0;
    return 1;
}
static int32_t t_net_status_cb(int32_t fd, uint32_t *flags)
{
    g_net_calls++;
    g_net_fd = fd;
    *flags = 5u;
    return 0;
}

static int g_mem_base_calls;
static int32_t t_mem_base_cb(const char *name, uint32_t *base)
{
    g_mem_base_calls++;
    if (!name || !base || strcmp(name, "libInfraDlnaControl.so") != 0)
        return -1;
    *base = 0x12345000u;
    return 0;
}

static int t_services(int argc, char **argv)
{
    (void)argc; (void)argv;
    /* 注册表：版本与未知 ID */
    const A7cUiService *svc = a7c_ui_service_get(A7C_UI_SVC_FS, 1u);
    CHECK(svc != 0 && svc->id == A7C_UI_SVC_FS && svc->version == 2u);
    CHECK(svc->reserved == 0u && svc->vt != 0);
    CHECK(svc->size == (uint32_t)sizeof(A7cUiService));
    CHECK(a7c_ui_service_get(A7C_UI_SVC_FS, 2u) == svc);
    CHECK(a7c_ui_service_get(A7C_UI_SVC_FS, 3u) == 0);
    CHECK(a7c_ui_service_get(A7C_UI_SVC_FS, 0u) == svc);
    CHECK(a7c_ui_service_get(0x9999u, 1u) == 0);
    CHECK(a7c_ui_service_get(A7C_UI_SVC_TIME, 1u) != 0);
    CHECK(a7c_ui_service_get(A7C_UI_SVC_IPC, 1u) != 0);
    CHECK(a7c_ui_service_get(A7C_UI_SVC_LOG, 1u) != 0);
    CHECK(a7c_ui_service_get(A7C_UI_SVC_SD, 1u) != 0);
    CHECK(a7c_ui_service_get(A7C_UI_SVC_KMOD, 1u) != 0);
    CHECK(a7c_ui_service_get(A7C_UI_SVC_MEM, 1u) != 0);
    const A7cUiService *msvc = a7c_ui_service_get(A7C_UI_SVC_MEM, 2u);
    CHECK(msvc != 0 && msvc->id == A7C_UI_SVC_MEM && msvc->version == 2u);
    CHECK(msvc->size == (uint32_t)sizeof(A7cUiService) && msvc->reserved == 0u);
    CHECK(msvc->vt != 0);
    CHECK(a7c_ui_service_get(A7C_UI_SVC_MEM, 3u) == 0);
    const A7cUiMemVt *mvt = (const A7cUiMemVt *)msvc->vt;
    uint32_t mbase = 99u;
    CHECK(mvt->module_base != 0);
    CHECK(mvt->module_base(0, &mbase) == -1);
    CHECK(mvt->module_base("x", 0) == -1);
    CHECK(mvt->module_base("x", &mbase) == -1);
    a7c_ui_svc_test_mem_base = t_mem_base_cb;
    CHECK(mvt->module_base("libInfraDlnaControl.so", &mbase) == 0);
    CHECK(mbase == 0x12345000u && g_mem_base_calls == 1);
    CHECK(mvt->module_base("other.so", &mbase) == -1);
    a7c_ui_svc_test_mem_base = 0;
    const A7cUiService *tsvc = a7c_ui_service_get(A7C_UI_SVC_TOUCH, 1u);
    CHECK(tsvc != 0 && tsvc->id == A7C_UI_SVC_TOUCH && tsvc->version == 1u);
    CHECK(tsvc->size == (uint32_t)sizeof(A7cUiService) && tsvc->reserved == 0u);
    CHECK(tsvc->vt != 0);

    /* --- FS 沙箱/限额 --- */
    const A7cUiFsVt *fs = (const A7cUiFsVt *)svc->vt;
    a7c_ui_svc_test_fs_stat = t_svc_fs_stat_cb;
    a7c_ui_svc_test_fs_list = t_svc_fs_list_cb;
    a7c_ui_svc_test_fs_read = t_svc_fs_read_cb;
    g_svc_fs_calls = 0;
    A7cUiFsStat st;
    CHECK(fs->stat(0, &st) == A7C_UI_FS_ERR_ARG);
    CHECK(fs->stat("/tmp/wifi_shell/state/status", 0) == A7C_UI_FS_ERR_ARG);
    CHECK(fs->stat("tmp/wifi_shell/state/status", &st) == A7C_UI_FS_ERR_DENIED);
    CHECK(fs->stat("/etc/passwd", &st) == A7C_UI_FS_ERR_DENIED);
    CHECK(fs->stat("/tmp/wifi_shell/../x", &st) == A7C_UI_FS_ERR_DENIED);
    CHECK(fs->stat("/tmp/wifi_shell/./x", &st) == A7C_UI_FS_ERR_DENIED);
    CHECK(fs->stat("/tmp/wifi_shell//x", &st) == A7C_UI_FS_ERR_DENIED);
    CHECK(fs->stat("/tmp/wifi_shell/x/", &st) == A7C_UI_FS_ERR_DENIED);
    CHECK(fs->stat("/tmp/wifi_shell_evil/x", &st) == A7C_UI_FS_ERR_DENIED);
    CHECK(g_svc_fs_calls == 0);
    CHECK(fs->stat("/tmp/wifi_shell/state/status", &st) == A7C_UI_FS_OK);
    CHECK(g_svc_fs_calls == 1 && st.size == 321u && st.mtime == 77u);
    CHECK(strcmp(g_svc_last_path, "/tmp/wifi_shell/state/status") == 0);
    CHECK(fs->stat("/tmp/wifi_shell", &st) == A7C_UI_FS_OK);
    CHECK(strcmp(g_svc_last_path, "/tmp/wifi_shell") == 0);

    A7cUiFsEnt ents[32];
    uint32_t cnt = 99u;
    CHECK(fs->list("/tmp/wifi_shell/state", ents, 0u, &cnt) == A7C_UI_FS_ERR_ARG);
    CHECK(fs->list("/tmp/wifi_shell/state", ents, 33u, &cnt) == A7C_UI_FS_ERR_ARG);
    CHECK(fs->list("/tmp/wifi_shell/state", 0, 4u, &cnt) == A7C_UI_FS_ERR_ARG);
    CHECK(fs->list("/tmp/wifi_shell/state", ents, 4u, 0) == A7C_UI_FS_ERR_ARG);
    g_svc_fs_calls = 0;
    CHECK(fs->list("/tmp/wifi_shell/state", ents, 4u, &cnt) == A7C_UI_FS_OK);
    CHECK(g_svc_fs_calls == 1 && cnt == 2u);
    CHECK(strcmp(ents[0].name, "a") == 0 && ents[0].size == 10u);
    CHECK(ents[1].is_dir == 1u && ents[1].reserved == 0u);

    uint8_t rb[64];
    uint32_t rlen = 0u;
    CHECK(fs->read("/tmp/wifi_shell/state/scan", 0u, 0, 64u, &rlen) == A7C_UI_FS_ERR_ARG);
    CHECK(fs->read(0, 0u, rb, 64u, &rlen) == A7C_UI_FS_ERR_ARG);
    CHECK(fs->read("/tmp/wifi_shell/state/scan", 0u, rb, 0u, &rlen) == A7C_UI_FS_ERR_ARG);
    CHECK(fs->read("/tmp/wifi_shell/state/scan", 0u, rb, 4097u, &rlen) == A7C_UI_FS_ERR_ARG);
    CHECK(fs->read("/tmp/wifi_shell/state/scan", 0u, rb, 64u, 0) == A7C_UI_FS_ERR_ARG);
    g_svc_fs_calls = 0;
    CHECK(fs->read("/tmp/wifi_shell/state/scan", 0u, rb, 64u, &rlen) == A7C_UI_FS_OK);
    CHECK(g_svc_fs_calls == 1 && rlen == 2u && rb[0] == 'O' && rb[1] == 'K');
    CHECK(fs->read("/etc/x", 0u, rb, 64u, &rlen) == A7C_UI_FS_ERR_DENIED);
    CHECK(g_svc_fs_calls == 1);

    /* 缺注入回调：返回 IO 而非崩溃 */
    a7c_ui_svc_test_fs_stat = 0;
    CHECK(fs->stat("/tmp/wifi_shell/state/status", &st) == A7C_UI_FS_ERR_IO);
    a7c_ui_svc_test_fs_list = 0;
    a7c_ui_svc_test_fs_read = 0;

    /* --- TIME --- */
    const A7cUiTimeVt *tm = (const A7cUiTimeVt *)a7c_ui_service_get(A7C_UI_SVC_TIME, 1u)->vt;
    a7c_ui_svc_test_uptime_ms = t_svc_uptime_cb;
    a7c_ui_svc_test_wall_s = t_svc_wall_cb;
    CHECK(tm->uptime_ms() == 1234u);
    CHECK(tm->wall_epoch_s() == 999u);
    a7c_ui_svc_test_uptime_ms = 0;
    a7c_ui_svc_test_wall_s = 0;
    CHECK(tm->uptime_ms() == 0u && tm->wall_epoch_s() == 0u);

    /* --- LOG --- */
    const A7cUiLogVt *lg = (const A7cUiLogVt *)a7c_ui_service_get(A7C_UI_SVC_LOG, 1u)->vt;
    a7c_ui_svc_test_log = t_svc_log_cb;
    lg->write(3u, "hello");
    CHECK(g_svc_log_calls == 1 && g_svc_log_level == 3u);
    CHECK(strcmp(g_svc_log, "hello") == 0);
    char big[200];
    memset(big, 'x', sizeof(big) - 1u);
    big[sizeof(big) - 1u] = 0;
    lg->write(1u, big);
    CHECK(strlen(g_svc_log) == A7C_UI_LOG_MAX_MSG - 1u);
    lg->write(1u, 0);
    CHECK(g_svc_log_calls == 2);
    a7c_ui_svc_test_log = 0;

    /* --- IPC --- */
    const A7cUiIpcVt *ipc = (const A7cUiIpcVt *)a7c_ui_service_get(A7C_UI_SVC_IPC, 1u)->vt;
    char req[4] = "cmd";
    char rpl[16];
    uint32_t plen = 0u;
    CHECK(ipc->send(0u, req, 3u) == A7C_UI_IPC_ERR_ARG);
    CHECK(ipc->send(99u, req, 3u) == A7C_UI_IPC_ERR_ARG);
    CHECK(ipc->send(A7C_UI_IPC_CH_WIFI, 0, 3u) == A7C_UI_IPC_ERR_ARG);
    CHECK(ipc->send(A7C_UI_IPC_CH_WIFI, req, 0u) == A7C_UI_IPC_ERR_ARG);
    CHECK(ipc->send(A7C_UI_IPC_CH_WIFI, req, A7C_UI_IPC_MAX_REQ + 1u) == A7C_UI_IPC_ERR_TOOBIG);
    a7c_ui_svc_test_ipc_send = t_svc_ipc_send_cb;
    g_svc_ipc_send_ret = A7C_UI_IPC_OK;
    CHECK(ipc->send(A7C_UI_IPC_CH_WIFI, req, 3u) == A7C_UI_IPC_OK);
    CHECK(g_svc_ipc_send_chan == A7C_UI_IPC_CH_WIFI);
    CHECK(g_svc_ipc_send_len == 3u);
    g_svc_ipc_send_ret = A7C_UI_IPC_ERR_BUSY;
    CHECK(ipc->send(A7C_UI_IPC_CH_WIFI, req, 3u) == A7C_UI_IPC_ERR_BUSY);
    a7c_ui_svc_test_ipc_send = 0;
    CHECK(ipc->send(A7C_UI_IPC_CH_WIFI, req, 3u) == A7C_UI_IPC_ERR_DOWN);

    a7c_ui_svc_test_ipc_poll = t_svc_ipc_poll_cb;
    CHECK(ipc->poll(0u, rpl, sizeof(rpl), &plen) == A7C_UI_IPC_ERR_ARG);
    CHECK(ipc->poll(A7C_UI_IPC_CH_WIFI, 0, sizeof(rpl), &plen) == A7C_UI_IPC_ERR_ARG);
    CHECK(ipc->poll(A7C_UI_IPC_CH_WIFI, rpl, 0u, &plen) == A7C_UI_IPC_ERR_ARG);
    CHECK(ipc->poll(A7C_UI_IPC_CH_WIFI, rpl, sizeof(rpl), 0) == A7C_UI_IPC_ERR_ARG);
    g_svc_ipc_poll_ret = 0;
    CHECK(ipc->poll(A7C_UI_IPC_CH_WIFI, rpl, sizeof(rpl), &plen) == 0);
    g_svc_ipc_poll_ret = 1;
    CHECK(ipc->poll(A7C_UI_IPC_CH_WIFI, rpl, sizeof(rpl), &plen) == 1);
    CHECK(plen == 5u && memcmp(rpl, "REPLY", 5u) == 0);
    g_svc_ipc_poll_ret = 2;
    CHECK(ipc->poll(A7C_UI_IPC_CH_WIFI, rpl, sizeof(rpl), &plen) == A7C_UI_IPC_ERR_TOOBIG);
    g_svc_ipc_poll_ret = A7C_UI_IPC_ERR_DOWN;
    CHECK(ipc->poll(A7C_UI_IPC_CH_WIFI, rpl, sizeof(rpl), &plen) == A7C_UI_IPC_ERR_DOWN);
    a7c_ui_svc_test_ipc_poll = 0;

    a7c_ui_svc_test_ipc_status = t_svc_ipc_status_cb;
    uint32_t flags = 0u, seq = 0u;
    CHECK(ipc->status(0u, &flags, &seq) == A7C_UI_IPC_ERR_ARG);
    CHECK(ipc->status(A7C_UI_IPC_CH_WIFI, 0, &seq) == A7C_UI_IPC_ERR_ARG);
    CHECK(ipc->status(A7C_UI_IPC_CH_WIFI, &flags, 0) == A7C_UI_IPC_ERR_ARG);
    g_svc_ipc_flags = 3u;
    g_svc_ipc_seq = 7u;
    CHECK(ipc->status(A7C_UI_IPC_CH_WIFI, &flags, &seq) == A7C_UI_IPC_OK);
    CHECK(flags == 3u && seq == 7u);
    a7c_ui_svc_test_ipc_status = 0;
    CHECK(ipc->status(A7C_UI_IPC_CH_WIFI, &flags, &seq) == A7C_UI_IPC_ERR_DOWN);

    /* --- TOUCH（原始状态透传 + 缺注入降级） --- */
    const A7cUiTouchVt *touch = (const A7cUiTouchVt *)tsvc->vt;
    A7cUiTouchRaw raw;
    CHECK(touch->poll(0) == A7C_UI_TOUCH_ERR_ARG);
    CHECK(touch->poll(&raw) == A7C_UI_TOUCH_ERR_UNAVAIL);
    CHECK(raw.x == -1 && raw.y == -1 && raw.down == 0u);
    a7c_ui_svc_test_touch_poll = t_svc_touch_poll_cb;
    g_svc_touch_ret = A7C_UI_TOUCH_OK;
    g_svc_touch_val.x = 321; g_svc_touch_val.y = 123;
    g_svc_touch_val.down = 1u; g_svc_touch_val.reserved = 9u;
    g_svc_touch_calls = 0;
    CHECK(touch->poll(&raw) == A7C_UI_TOUCH_OK);
    CHECK(g_svc_touch_calls == 1 && raw.x == 321 && raw.y == 123 &&
          raw.down == 1u && raw.reserved == 9u);
    g_svc_touch_ret = A7C_UI_TOUCH_ERR_UNAVAIL;
    CHECK(touch->poll(&raw) == A7C_UI_TOUCH_ERR_UNAVAIL);
    a7c_ui_svc_test_touch_poll = 0;

    /* --- NET（参数校验 + 注入转发 + 缺注入降级） --- */
    const A7cUiService *nsvc = a7c_ui_service_get(A7C_UI_SVC_NET, 1u);
    CHECK(nsvc != 0 && nsvc->id == A7C_UI_SVC_NET && nsvc->version == 1u);
    CHECK(nsvc->size == (uint32_t)sizeof(A7cUiService) && nsvc->reserved == 0u);
    CHECK(nsvc->vt != 0);
    const A7cUiNetVt *net = (const A7cUiNetVt *)nsvc->vt;
    char nbuf[32];
    uint32_t nflags = 99u;
    CHECK(net->listen_tcp(0u) == A7C_UI_NET_ERR_ARG);
    CHECK(net->listen_tcp(65536u) == A7C_UI_NET_ERR_ARG);
    CHECK(net->accept(-1) == A7C_UI_NET_ERR_ARG);
    CHECK(net->recv(0, nbuf, 0u) == A7C_UI_NET_ERR_ARG);
    CHECK(net->recv(0, 0, 4u) == A7C_UI_NET_ERR_ARG);
    CHECK(net->send(0, nbuf, 0u) == A7C_UI_NET_ERR_ARG);
    CHECK(net->send(0, 0, 4u) == A7C_UI_NET_ERR_ARG);
    CHECK(net->close_fd(-1) == A7C_UI_NET_ERR_ARG);
    CHECK(net->local_ip(nbuf, 8u) == A7C_UI_NET_ERR_ARG);
    CHECK(net->local_ip(0, 32u) == A7C_UI_NET_ERR_ARG);
    CHECK(net->status(0, 0) == A7C_UI_NET_ERR_ARG);
    CHECK(net->status(0, &nflags) == A7C_UI_NET_ERR_IO && nflags == 0u);
    CHECK(net->listen_tcp(7790u) == A7C_UI_NET_ERR_IO);
    CHECK(net->accept(3) == A7C_UI_NET_ERR_IO);
    CHECK(net->recv(3, nbuf, 4u) == A7C_UI_NET_ERR_IO);
    CHECK(net->send(3, "a", 1u) == A7C_UI_NET_ERR_IO);
    CHECK(net->close_fd(3) == A7C_UI_NET_ERR_IO);
    CHECK(net->local_ip(nbuf, sizeof(nbuf)) == 0 && nbuf[0] == 0);
    a7c_ui_svc_test_net_listen = t_net_listen_cb;
    CHECK(net->listen_tcp(7790u) == 7 && g_net_port == 7790u);
    a7c_ui_svc_test_net_accept = t_net_accept_cb;
    CHECK(net->accept(7) == 8 && g_net_fd == 7);
    a7c_ui_svc_test_net_recv = t_net_recv_cb;
    memcpy(nbuf, "xxxx", 4u);
    CHECK(net->recv(16, nbuf, 4u) == 2 && nbuf[0] == 'O' && nbuf[1] == 'K');
    CHECK(g_net_fd == 16);
    a7c_ui_svc_test_net_send = t_net_send_cb;
    CHECK(net->send(16, "abc", 3u) == 1 && g_net_len == 3u && g_net_fd == 16);
    a7c_ui_svc_test_net_close = t_net_close_cb;
    CHECK(net->close_fd(16) == 0 && g_net_fd == 16);
    a7c_ui_svc_test_net_local_ip = t_net_local_ip_cb;
    CHECK(net->local_ip(nbuf, sizeof(nbuf)) == 1 &&
          strcmp(nbuf, "192.168.1.5") == 0);
    a7c_ui_svc_test_net_status = t_net_status_cb;
    nflags = 0u;
    CHECK(net->status(16, &nflags) == 0 && nflags == 5u && g_net_fd == 16);
    a7c_ui_svc_test_net_listen = 0;
    a7c_ui_svc_test_net_accept = 0;
    a7c_ui_svc_test_net_recv = 0;
    a7c_ui_svc_test_net_send = 0;
    a7c_ui_svc_test_net_close = 0;
    a7c_ui_svc_test_net_local_ip = 0;
    a7c_ui_svc_test_net_status = 0;
    CHECK(g_net_calls == 7);
    printf("services ok\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: ui_mod_host_test <case> [args]\n");
        return 2;
    }
    const char *c = argv[1];
    if (strcmp(c, "parse") == 0)
        return t_parse(argc - 1, argv + 1);
    if (strcmp(c, "build_image") == 0)
        return t_build_image(argc - 1, argv + 1);
    if (strcmp(c, "loader_success") == 0)
        return t_loader_success(argc - 1, argv + 1);
    if (strcmp(c, "loader_limits") == 0)
        return t_loader_limits(argc - 1, argv + 1);
    if (strcmp(c, "loader_failures") == 0)
        return t_loader_failures(argc - 1, argv + 1);
    if (strcmp(c, "arena") == 0)
        return t_arena(argc - 1, argv + 1);
    if (strcmp(c, "titles") == 0)
        return t_titles(argc - 1, argv + 1);
    if (strcmp(c, "hooks") == 0)
        return t_hooks(argc - 1, argv + 1);
    if (strcmp(c, "touch") == 0)
        return t_touch(argc - 1, argv + 1);
    if (strcmp(c, "pool") == 0)
        return t_pool(argc - 1, argv + 1);
    if (strcmp(c, "host_enter") == 0)
        return t_host_enter(argc - 1, argv + 1);
    if (strcmp(c, "route_rule") == 0)
        return t_route_rule(argc - 1, argv + 1);
    if (strcmp(c, "wifi") == 0)
        return t_wifi(argc - 1, argv + 1);
    if (strcmp(c, "dev") == 0)
        return t_dev(argc - 1, argv + 1);
    if (strcmp(c, "host_views") == 0)
        return t_host_views(argc - 1, argv + 1);
    if (strcmp(c, "loader_abi") == 0)
        return t_loader_abi(argc - 1, argv + 1);
    if (strcmp(c, "services") == 0)
        return t_services(argc - 1, argv + 1);
    if (strcmp(c, "native_hooks") == 0)
        return t_native_hooks(argc - 1, argv + 1);
    if (strcmp(c, "cmd_page") == 0)
        return t_cmd_page(argc - 1, argv + 1);
    if (strcmp(c, "loader_native") == 0)
        return t_loader_native(argc - 1, argv + 1);
    printf("unknown case: %s\n", c);
    return 2;
}
