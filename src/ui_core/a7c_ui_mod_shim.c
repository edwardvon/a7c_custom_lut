/* 动态模块 SDK shim（仅 -DA7C_UI_DYNAMIC 构建时编译进 .7CM）。
 *
 * 对模块源码保持与静态直连完全相同的 zvc_ui_* / zvc_sd_lang_text /
 * a7c_ui_* 符号，内部全部转发到 a7c_mod_entry 保存的宿主函数表。
 * 模块不得跨加载周期缓存宿主指针（docs/40-UI与菜单/42 §4.2）。
 */
#include "a7c_ui_mod.h"
#include "zvc_ui_widget.h"
#include "../zvc_lang.h"

#ifndef A7C_UI_MOD_SYMBOL
#error "A7C_UI_MOD_SYMBOL must be defined to zvc_mod_<id>"
#endif

extern const A7cUiModule A7C_UI_MOD_SYMBOL;

static const A7cUiHost *g_host;

/* 与静态核心 zvc_ui_widget.c 相同的默认属性表副本；经 Host 传入时用宿主表。 */
const uint32_t zvc_ui_label_attr[ZVC_UI_ATTR_COUNT] = {
    0x02076000u, 0x0207A00Fu, 0x0207A000u,
    0x02066025u, 0x02076002u, 0xFFFFFFFFu
};

#define SHIM_REQ_ABI A7C_UI_MOD_REQUIRED_ABI
#define SHIM_REQ_SIZE A7C_UI_ABI_VIEW_SIZE(SHIM_REQ_ABI)

__attribute__((visibility("default")))
const A7cUiModule *a7c_mod_entry(const A7cUiHost *host, uint32_t host_abi)
{
    if (!host || host_abi < SHIM_REQ_ABI || host_abi > A7C_UI_HOST_ABI ||
        host->abi < SHIM_REQ_ABI || host->abi > A7C_UI_HOST_ABI ||
        host->struct_size < SHIM_REQ_SIZE)
        return 0;
    g_host = host;
    return &A7C_UI_MOD_SYMBOL;
}

uint32_t zvc_ui_libobj_base(void)
{
    return g_host ? g_host->libobj_base() : 0u;
}

uint32_t zvc_ui_libobj_addr(uint32_t off)
{
    return g_host ? g_host->libobj_addr(off) : 0u;
}

int zvc_ui_layer_new(ZvcUiLayer *ly, const char *name, int clear_flag)
{
    return g_host ? g_host->layer_new(ly, name, clear_flag) : 0;
}

void zvc_ui_layer_top(uint32_t layer)
{
    if (g_host)
        g_host->layer_top(layer);
}

void zvc_ui_layer_active(uint32_t layer, int on)
{
    if (g_host)
        g_host->layer_active(layer, on);
}

void zvc_ui_layer_show(uint32_t layer)
{
    if (g_host)
        g_host->layer_show(layer);
}

void zvc_ui_layer_hide(uint32_t layer)
{
    if (g_host)
        g_host->layer_hide(layer);
}

void *zvc_ui_pool_alloc(uint32_t bytes)
{
    return g_host ? g_host->pool_alloc(bytes) : 0;
}

uint32_t zvc_ui_fbits(uint32_t v)
{
    return g_host ? g_host->fbits(v) : 0u;
}

void zvc_ui_panel_color(void *p, ZvcUiColor c)
{
    if (g_host)
        g_host->panel_color(p, c);
}

void zvc_ui_panel_rect_i(void *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    if (g_host)
        g_host->panel_rect_i(p, x, y, w, h);
}

void zvc_ui_panel_rect(void *p, float x, float y, float w, float h)
{
    if (g_host)
        g_host->panel_rect(p, x, y, w, h);
}

void zvc_ui_panel_init(const ZvcUiLayer *ly, void *p,
                       float x, float y, float w, float h, ZvcUiColor c)
{
    if (g_host)
        g_host->panel_init(ly, p, x, y, w, h, c);
}

void zvc_ui_panel_init_i(const ZvcUiLayer *ly, void *p,
                         uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                         ZvcUiColor c)
{
    if (g_host)
        g_host->panel_init_i(ly, p, x, y, w, h, c);
}

void zvc_ui_label_font(void *p, uint32_t font_attr)
{
    if (g_host)
        g_host->label_font(p, font_attr);
}

static const uint32_t *shim_attr(const uint32_t *attr)
{
    if (!g_host)
        return attr;
    if (!attr || attr == zvc_ui_label_attr)
        return g_host->label_attr ? g_host->label_attr : attr;
    return attr;
}

int zvc_ui_label_init(const ZvcUiLayer *ly, void *p,
                      float x, float y, float w, float h,
                      uint32_t ha, const char *text, const uint32_t *attr)
{
    return g_host ? g_host->label_init(ly, p, x, y, w, h, ha, text, shim_attr(attr)) : 0;
}

int zvc_ui_label_init_i(const ZvcUiLayer *ly, void *p,
                        uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        uint32_t ha, const char *text, const uint32_t *attr)
{
    return g_host ? g_host->label_init_i(ly, p, x, y, w, h, ha, text, shim_attr(attr)) : 0;
}

void zvc_ui_label_text(void *p, const char *text)
{
    if (g_host)
        g_host->label_text(p, text);
}

uint32_t zvc_ui_view(const ZvcUi *ui)
{
    return g_host ? g_host->view(ui) : 0u;
}

void *zvc_ui_pool(ZvcUi *ui, uint32_t bytes)
{
    return g_host ? g_host->pool(ui, bytes) : 0;
}

int32_t zvc_ui_launch(ZvcUi *ui, const A7cUiModule *mod)
{
    return g_host ? g_host->launch(ui, mod) : 0;
}

const char *zvc_sd_lang_text(uint32_t id)
{
    return g_host ? g_host->text(id) : "";
}

const char *a7c_ui_text(uint32_t id)
{
    return zvc_sd_lang_text(id);
}

uint32_t a7c_ui_title_register(const char *cn, const char *tw, const char *en)
{
    return g_host ? g_host->title_register(cn, tw, en) : A7C_UI_TITLE_FAIL;
}

int32_t a7c_ui_hook_add(uint32_t kind, void *fn, uint32_t arg)
{
    return g_host ? g_host->hook_add(kind, fn, arg) : 0;
}

int32_t a7c_ui_hook_del(uint32_t kind, void *fn)
{
    return g_host ? g_host->hook_del(kind, fn) : 0;
}

uint32_t a7c_ui_view_base(void)
{
    return g_host && g_host->view_base ? g_host->view_base() : 0u;
}

int32_t a7c_ui_lv_reload_bundle(void)
{
    return g_host && g_host->lv_reload_bundle ? g_host->lv_reload_bundle() : -1;
}

uint32_t a7c_ui_lv_get(uint32_t field)
{
    return g_host && g_host->lv_get ? g_host->lv_get(field) : 0u;
}

int32_t a7c_ui_lv_set(uint32_t field, uint32_t value)
{
    return g_host && g_host->lv_set ? g_host->lv_set(field, value) : -1;
}

int32_t a7c_ui_lv_get_slot(uint32_t slot, A7cLutSlot *out)
{
    return g_host && g_host->lv_get_slot ? g_host->lv_get_slot(slot, out) : -1;
}

int32_t a7c_ui_lv_set_slot(uint32_t slot, const A7cLutSlot *in)
{
    return g_host && g_host->lv_set_slot ? g_host->lv_set_slot(slot, in) : -1;
}

int32_t a7c_ui_pack_list(A7cPackInfo *out, uint32_t cap, char *active,
                         uint32_t active_cap)
{
    return g_host && g_host->pack_list
               ? g_host->pack_list(out, cap, active, active_cap) : -1;
}

int32_t a7c_ui_pack_import_list(A7cPackInfo *out, uint32_t cap,
                                uint32_t *out_count)
{
    return g_host && g_host->pack_import_list
               ? g_host->pack_import_list(out, cap, out_count) : -1;
}

int32_t a7c_ui_pack_activate(const char *name)
{
    return g_host && g_host->pack_activate
               ? g_host->pack_activate(name) : -1;
}

int32_t a7c_ui_pack_import_one(const char *name)
{
    return g_host && g_host->pack_import_one
               ? g_host->pack_import_one(name) : -1;
}

int32_t a7c_ui_pack_delete(const char *name, int32_t *out_fallback)
{
    return g_host && g_host->pack_delete
               ? g_host->pack_delete(name, out_fallback) : -1;
}

void *a7c_ui_mem_alloc(uint32_t bytes, uint32_t align)
{
    return g_host && g_host->mem_alloc ? g_host->mem_alloc(bytes, align) : 0;
}

uint32_t a7c_ui_mem_used(void)
{
    return g_host && g_host->mem_used ? g_host->mem_used() : 0u;
}

int32_t a7c_ui_pack_load_state(void)
{
    return g_host && g_host->pack_load_state ? g_host->pack_load_state() : -1;
}

int32_t a7c_ui_pack_save_state(uint32_t sel)
{
    return g_host && g_host->pack_save_state ? g_host->pack_save_state(sel) : -1;
}

int32_t a7c_ui_pack_sync_state(void)
{
    return g_host && g_host->pack_sync_state ? g_host->pack_sync_state() : -1;
}

int32_t a7c_ui_reopen_menu_tab7(void)
{
    return g_host && g_host->reopen_menu_tab7
               ? g_host->reopen_menu_tab7() : -1;
}

uint32_t a7c_ui_lv_state_base(void)
{
    return g_host && g_host->lv_state_base ? g_host->lv_state_base() : 0u;
}

const A7cUiService *a7c_ui_service_get(uint32_t id, uint32_t min_version)
{
    /* v6 兼容视图（abi=6, 200 B）的 184 偏移是遗留 wifi 指针而非 service_get，
     * 必须同时判定 abi>=7 与 v7 视图大小。 */
    if (!g_host || g_host->abi < A7C_UI_HOST_ABI ||
        g_host->struct_size < A7C_UI_HOST_V7_SIZE || !g_host->service_get)
        return 0;
    return g_host->service_get(id, min_version);
}
