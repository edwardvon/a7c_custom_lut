/* 主机离线测试桥接层：把 pack_store/pack_import 内部接口导出成简单 C ABI，
 * 由 Python ctypes 驱动，避免在 Python 侧重实现结构体布局。
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define API __declspec(dllexport)

#include "pack_import.h"
#include "pack_import_sd.h"

/* ---- 全局测试状态 ---- */

static ZvcImportWorkspace g_ws;
static ZvcImportItem g_items[ZVC_IMPORT_ITEMS];
static ZvcImportDirCtx g_dir_ctx;
static ZvcImportSource g_src;
static ZvcPackView g_view;
static ZvcPackView g_old;
static uint32_t g_fp;

static ZvcImportPackSink g_pack_sink_ctx;
static ZvcImportSink g_default_sink;

static int g_act_calls;
static int g_act_fail;
static char g_act_last[ZVC_PACK_NAME_BYTES];

static void copy_str(char *dst, const char *src, uint32_t cap)
{
    uint32_t i = 0;
    if (cap) {
        while (src && src[i] && i + 1u < cap) {
            dst[i] = src[i];
            ++i;
        }
        dst[i] = 0;
    }
}

static int test_activate(void *ctx, const char *name)
{
    (void)ctx;
    g_act_calls++;
    copy_str(g_act_last, name, sizeof(g_act_last));
    return g_act_fail ? -5 : 0;
}

static void ensure_sink(void)
{
    zvc_import_pack_sink_init(&g_default_sink, &g_pack_sink_ctx, &g_ws,
                              test_activate, 0);
}

API void th_set_root(const char *root)
{
    extern void zvc_host_set_root(const char *root);
    zvc_host_set_root(root);
}

/* ---- 基础校验/名称/排序 ---- */

API int th_validate(const uint8_t *bytes, int size)
{
    return zvc_validate_pack(bytes, size);
}

API int th_name_valid(const char *name)
{
    return zvc_pack_name_valid(name);
}

API int th_compare(const char *a, const char *b)
{
    return zvc_pack_compare(a, b);
}

/* ---- 包文件访问 ---- */

API int th_read_pack(const char *name, uint8_t *buf, uint32_t limit)
{
    (void)limit;
    long dir = pack_call(5, (intptr_t)ZVC_PACK_DIR,
                         ZVC_O_DIRECTORY | O_NOFOLLOW, 0, 0, 0);
    if (dir < 0)
        return (int)dir;
    int n = zvc_read_pack(dir, name, buf);
    CALL(6, dir, 0, 0);
    return n;
}

API int th_write_pack(const char *name, const uint8_t *bytes, uint32_t size)
{
    return zvc_write_pack(name, bytes, size);
}

API int th_delete_pack(const char *name)
{
    return zvc_delete_pack(name);
}

API int th_active_name(char *out)
{
    if (out)
        out[0] = 0;
    return zvc_active_name(out);
}

API int th_write_active_name(const char *name)
{
    return zvc_write_active_name(name);
}

API int th_clear_active_name(void)
{
    return zvc_clear_active_name();
}

API int th_prepare_pack(void)
{
    return zvc_prepare_pack();
}

/* ---- 包视图/调整记忆 ---- */

API int th_view_load(const uint8_t *bytes, int size)
{
    ZvcBundleMeta meta;
    int rc = zvc_parse_bundle_meta(bytes, size, &meta);
    if (rc)
        return rc;
    g_fp = zvc_bundle_fingerprint(bytes);
    zvc_view_from_meta(&g_view, &meta, g_fp);
    return 0;
}

API void th_view_stash(void)
{
    g_old = g_view;
}

API uint32_t th_view_fingerprint(void)
{
    return g_fp;
}

API uint32_t th_view_slots(void)
{
    return g_view.num_slots;
}

API uint32_t th_view_look_id(int slot)
{
    return slot >= 0 && slot < (int)BUNDLE_SLOTS ? g_view.look_id[slot] : 0;
}

API uint32_t th_view_look_crc(int slot)
{
    return slot >= 0 && slot < (int)BUNDLE_SLOTS ? g_view.look_crc[slot] : 0;
}

API void th_view_set_adjust(int slot, int contrast, int saturation,
                            int highlights, int shadows, int fade,
                            int strength10, int sharpness)
{
    if (slot <= 0 || slot >= (int)BUNDLE_SLOTS)
        return;
    g_view.adjust[slot].contrast = (int8_t)contrast;
    g_view.adjust[slot].saturation = (int8_t)saturation;
    g_view.adjust[slot].highlights = (int8_t)highlights;
    g_view.adjust[slot].shadows = (int8_t)shadows;
    g_view.adjust[slot].fade = (int8_t)fade;
    g_view.adjust[slot].strength10 = (int8_t)strength10;
    g_view.sharpness[slot] = (int8_t)sharpness;
}

API void th_view_get_adjust(int slot, int *out7)
{
    if (!out7 || slot < 0 || slot >= (int)BUNDLE_SLOTS) {
        if (out7)
            for (int i = 0; i < 7; i++)
                out7[i] = 0;
        return;
    }
    out7[0] = g_view.adjust[slot].contrast;
    out7[1] = g_view.adjust[slot].saturation;
    out7[2] = g_view.adjust[slot].highlights;
    out7[3] = g_view.adjust[slot].shadows;
    out7[4] = g_view.adjust[slot].fade;
    out7[5] = g_view.adjust[slot].strength10;
    out7[6] = g_view.sharpness[slot];
}

API void th_view_set_saved_adjust(int slot, int contrast, int saturation,
                                  int highlights, int shadows, int fade,
                                  int strength10, int sharpness)
{
    if (slot <= 0 || slot >= (int)BUNDLE_SLOTS)
        return;
    g_view.saved_adjust[slot].contrast = (int8_t)contrast;
    g_view.saved_adjust[slot].saturation = (int8_t)saturation;
    g_view.saved_adjust[slot].highlights = (int8_t)highlights;
    g_view.saved_adjust[slot].shadows = (int8_t)shadows;
    g_view.saved_adjust[slot].fade = (int8_t)fade;
    g_view.saved_adjust[slot].strength10 = (int8_t)strength10;
    g_view.saved_sharpness[slot] = (int8_t)sharpness;
}

API void th_view_set_saved_sel(int sel)
{
    g_view.saved_sel = (uint32_t)sel;
}

API int th_view_remember(int selected)
{
    return zvc_remember_adjustments(&g_view, (uint32_t)selected);
}

API int th_view_restore(uint32_t legacy_matches, int touch)
{
    return zvc_restore_adjustments(&g_view, legacy_matches, touch);
}

API int th_view_recall(void)
{
    return zvc_recall_pack_selection(&g_view);
}

API int th_view_remember_selection(void)
{
    return zvc_remember_pack_selection(&g_view);
}

API int th_view_switch_remember(void)
{
    return zvc_remember_pack_switch(&g_old, &g_view);
}

API int th_view_migrate(void)
{
    return zvc_migrate_legacy_cfg(&g_view);
}

/* ---- 导入引擎（默认持久化 sink） ---- */

API void th_import_reset_activation(void)
{
    g_act_calls = 0;
    g_act_fail = 0;
    g_act_last[0] = 0;
}

API void th_import_set_activate_fail(int fail)
{
    g_act_fail = fail;
}

API int th_import_activate_calls(void)
{
    return g_act_calls;
}

API const char *th_import_activated_last(void)
{
    return g_act_last;
}

API int th_import_scan(const char *dir, uint32_t cap, uint32_t *out_count,
                       char *out_names, uint32_t names_cap)
{
    if (out_count)
        *out_count = 0;
    if (out_names && names_cap)
        out_names[0] = 0;
    if (cap > ZVC_IMPORT_ITEMS)
        cap = ZVC_IMPORT_ITEMS;
    zvc_import_dir_source(&g_dir_ctx, dir, &g_src);
    uint32_t count = 0;
    int rc = zvc_import_scan(&g_src, &g_ws, g_items, cap, &count);
    if (out_count)
        *out_count = count;
    if (out_names && names_cap && rc == 0) {
        uint32_t pos = 0;
        for (uint32_t i = 0; i < count; i++) {
            uint32_t n = zvc_name_length(g_items[i].name);
            if (i && pos + 1u < names_cap)
                out_names[pos++] = '\n';
            for (uint32_t k = 0; k < n && pos + 1u < names_cap; k++)
                out_names[pos++] = g_items[i].name[k];
        }
        out_names[pos] = 0;
    }
    return rc;
}

API int th_scan_item(int idx, uint32_t *out_size, uint32_t *out_digest,
                     uint32_t *out_fp)
{
    if (idx < 0 || idx >= (int)ZVC_IMPORT_ITEMS)
        return -22;
    if (out_size)
        *out_size = g_items[idx].size;
    if (out_digest)
        *out_digest = g_items[idx].digest;
    if (out_fp)
        *out_fp = g_items[idx].fingerprint;
    return 0;
}

API int th_import_one(const char *dir, const char *name, int make_active)
{
    ensure_sink();
    zvc_import_dir_source(&g_dir_ctx, dir, &g_src);
    return zvc_import_one(&g_src, &g_default_sink, &g_ws, name, make_active);
}

API int th_import_batch(const char *dir, const uint32_t *indices,
                        uint32_t count, int make_active, uint32_t *out_done)
{
    if (out_done)
        *out_done = 0;
    ensure_sink();
    zvc_import_dir_source(&g_dir_ctx, dir, &g_src);
    return zvc_import_batch(&g_src, &g_default_sink, &g_ws, indices, count,
                            make_active, out_done);
}

API int th_activate_stored(const char *name)
{
    ensure_sink();
    return zvc_import_activate_stored(&g_default_sink, &g_ws, name);
}

/* ---- 带故障注入的 sink（验证回滚与 -117） ---- */

typedef struct {
    ZvcImportSink inner;
    int activates;
    int fail_activate;
    int writes;
    int write_fail_at;
    int deletes;
    int delete_fail_at;
    int set_actives;
    int set_active_fail_at;
} FaultSink;

static int fs_stored_count(void *ctx)
{
    FaultSink *f = ctx;
    return f->inner.stored_count(f->inner.ctx);
}

static int fs_read_stored(void *ctx, const char *name, uint8_t *buf,
                          uint32_t limit)
{
    FaultSink *f = ctx;
    return f->inner.read_stored(f->inner.ctx, name, buf, limit);
}

static int fs_write_stored(void *ctx, const char *name, const uint8_t *bytes,
                           uint32_t size)
{
    FaultSink *f = ctx;
    f->writes++;
    if (f->write_fail_at > 0 && f->writes == f->write_fail_at)
        return -5;
    return f->inner.write_stored(f->inner.ctx, name, bytes, size);
}

static int fs_delete_stored(void *ctx, const char *name)
{
    FaultSink *f = ctx;
    f->deletes++;
    if (f->delete_fail_at > 0 && f->deletes == f->delete_fail_at)
        return -5;
    return f->inner.delete_stored(f->inner.ctx, name);
}

static int fs_sync_store(void *ctx)
{
    FaultSink *f = ctx;
    return f->inner.sync_store(f->inner.ctx);
}

static int fs_get_active(void *ctx, char *name)
{
    FaultSink *f = ctx;
    return f->inner.get_active(f->inner.ctx, name);
}

static int fs_set_active(void *ctx, const char *name)
{
    FaultSink *f = ctx;
    f->set_actives++;
    if (f->set_active_fail_at > 0 && f->set_actives == f->set_active_fail_at)
        return -5;
    return f->inner.set_active(f->inner.ctx, name);
}

static int fs_activate(void *ctx, const char *name)
{
    FaultSink *f = ctx;
    f->activates++;
    if (f->fail_activate)
        return -5;
    return f->inner.activate(f->inner.ctx, name);
}

API int th_fault_import_one(const char *dir, const char *name, int make_active,
                            int fail_activate, int write_fail_at,
                            int delete_fail_at, int set_active_fail_at)
{
    ensure_sink();
    FaultSink f;
    memset(&f, 0, sizeof(f));
    f.inner = g_default_sink;
    f.fail_activate = fail_activate != 0;
    f.write_fail_at = write_fail_at;
    f.delete_fail_at = delete_fail_at;
    f.set_active_fail_at = set_active_fail_at;

    ZvcImportSink sink;
    sink.ctx = &f;
    sink.stored_count = fs_stored_count;
    sink.read_stored = fs_read_stored;
    sink.write_stored = fs_write_stored;
    sink.delete_stored = fs_delete_stored;
    sink.sync_store = fs_sync_store;
    sink.get_active = fs_get_active;
    sink.set_active = fs_set_active;
    sink.activate = fs_activate;

    zvc_import_dir_source(&g_dir_ctx, dir, &g_src);
    return zvc_import_one(&g_src, &sink, &g_ws, name, make_active);
}

/* ---- SD 原始扫描源（伪 Fsys，内存文件表 + 8.3 名 DTA） ---- */

#define SD_FAKE_MAX 40

typedef struct {
    char name[ZVC_FSYS_NAME_MAX];
    uint8_t *data;
    uint32_t size;
    uint32_t attr;
    uint32_t off;
} SdFakeFile;

static SdFakeFile g_sd_files[SD_FAKE_MAX];
static int g_sd_n;
static uint32_t g_sd_mounts = ZVC_FSYS_DRIVE_B_BIT;
static char g_sd_dir[ZVC_FSYS_PATH_MAX] = ZVC_IMPORT_SD_DIR;
static int g_sd_idx;
static char g_sd_last_open[ZVC_FSYS_PATH_MAX];
static int g_sd_opens;
static ZvcImportSdCtx g_sd_ctx;
static ZvcImportDirCtx g_sd_dirctx;
static ZvcImportPairCtx g_sd_pair;
static ZvcImportSource g_sd_src;
static ZvcImportSource g_sd_dirsrc;
static ZvcImportSource g_sd_pairsrc;

static int sd_build_full(const SdFakeFile *f, char *out, uint32_t cap)
{
    uint32_t p = 0;
    const char *d = g_sd_dir;
    while (d[p] && p + 1u < cap) {
        out[p] = d[p];
        ++p;
    }
    if (!p || p + 1u >= cap)
        return -1;
    if (out[p - 1u] != '/' && out[p - 1u] != '\\') {
        if (p + 1u >= cap)
            return -1;
        out[p++] = '/';
    }
    for (uint32_t i = 0; f->name[i] && p + 1u < cap; ++i)
        out[p++] = f->name[i];
    out[p] = 0;
    return 0;
}

static uint32_t sd_fake_mounts(void)
{
    return g_sd_mounts;
}

static int sd_fake_open(const char *path, uint32_t *out_h, int flags)
{
    (void)flags;
    if (!path)
        return -1;
    copy_str(g_sd_last_open, path, sizeof(g_sd_last_open));
    g_sd_opens++;
    for (int i = 0; i < g_sd_n; ++i) {
        char full[ZVC_FSYS_PATH_MAX];
        if (g_sd_files[i].attr & ZVC_FSYS_ATTR_DIR)
            continue;
        if (sd_build_full(&g_sd_files[i], full, sizeof(full)))
            continue;
        if (strcmp(full, path) == 0) {
            g_sd_files[i].off = 0;
            if (out_h)
                *out_h = (uint32_t)(i + 1);
            return 0;
        }
    }
    return -1;
}

static int sd_fake_read(int h, void *buf, int32_t len)
{
    if (h < 1 || h > g_sd_n || !buf || len <= 0)
        return -1;
    SdFakeFile *f = &g_sd_files[h - 1];
    if (f->off >= f->size)
        return 0;
    uint32_t left = f->size - f->off;
    uint32_t want = (uint32_t)len < left ? (uint32_t)len : left;
    for (uint32_t i = 0; i < want; ++i)
        ((uint8_t *)buf)[i] = f->data[f->off + i];
    f->off += want;
    return (int)want;
}

static int sd_fake_close(int h)
{
    (void)h;
    return 0;
}

static int sd_fake_write(int h, const void *buf, int32_t len)
{
    (void)h;
    (void)buf;
    (void)len;
    return -1;
}

static int sd_fake_flush(int h)
{
    (void)h;
    return -1;
}

static int sd_fake_remove(const char *path)
{
    (void)path;
    return -1;
}

static void sd_fill_dta(void *dta, const SdFakeFile *f)
{
    uint8_t *d = (uint8_t *)dta;
    for (uint32_t i = 0; i < ZVC_FSYS_FIND_INFO_BYTES; ++i)
        d[i] = 0;
    uint32_t lo = (uint32_t)(f->size & 0xffffffffu);
    uint32_t hi = (uint32_t)((uint64_t)f->size >> 32);
    for (uint32_t i = 0; i < 4u; ++i) {
        d[ZVC_FSYS_DTA_SIZE_LO + i] = (uint8_t)((lo >> (8u * i)) & 0xffu);
        d[ZVC_FSYS_DTA_SIZE_HI + i] = (uint8_t)((hi >> (8u * i)) & 0xffu);
    }
    d[ZVC_FSYS_DTA_ATTR] = (uint8_t)f->attr;
    for (int i = 0; f->name[i] && i < (int)ZVC_FSYS_NAME_MAX - 1; ++i)
        d[ZVC_FSYS_DTA_S83 + i] = (uint8_t)f->name[i];
}

static int sd_fake_find_first(const char *pattern, uint32_t attr_mask, void *dta)
{
    (void)attr_mask;
    if (!pattern || !dta)
        return -1;
    char prefix[ZVC_FSYS_PATH_MAX];
    uint32_t p = 0;
    const char *d = g_sd_dir;
    while (d[p] && p + 2u < sizeof(prefix)) {
        prefix[p] = d[p];
        ++p;
    }
    if (!p || p + 2u >= sizeof(prefix))
        return -1;
    if (prefix[p - 1u] != '/' && prefix[p - 1u] != '\\')
        prefix[p++] = '/';
    prefix[p] = 0;
    for (uint32_t i = 0; prefix[i]; ++i)
        if (pattern[i] != prefix[i])
            return -1;
    g_sd_idx = 0;
    if (g_sd_n <= 0)
        return -1;
    sd_fill_dta(dta, &g_sd_files[0]);
    return 0;
}

static int sd_fake_find_next(void *dta)
{
    if (!dta)
        return -1;
    g_sd_idx++;
    if (g_sd_idx >= g_sd_n)
        return -1;
    sd_fill_dta(dta, &g_sd_files[g_sd_idx]);
    return 0;
}

static const ZvcFsysApi g_sd_fake_api = {
    sd_fake_mounts,     sd_fake_open,       sd_fake_read,
    sd_fake_close,      sd_fake_find_first, sd_fake_find_next,
    sd_fake_write,      sd_fake_flush,      sd_fake_remove,
};

static void sd_write_names(uint32_t count, char *out_names, uint32_t names_cap)
{
    if (!out_names || !names_cap)
        return;
    uint32_t pos = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t n = zvc_name_length(g_items[i].name);
        if (i && pos + 1u < names_cap)
            out_names[pos++] = '\n';
        for (uint32_t k = 0; k < n && pos + 1u < names_cap; k++)
            out_names[pos++] = g_items[i].name[k];
    }
    out_names[pos] = 0;
}

API void th_sd_reset(void)
{
    for (int i = 0; i < g_sd_n; ++i) {
        free(g_sd_files[i].data);
        g_sd_files[i].data = 0;
    }
    g_sd_n = 0;
    g_sd_mounts = ZVC_FSYS_DRIVE_B_BIT;
    copy_str(g_sd_dir, ZVC_IMPORT_SD_DIR, sizeof(g_sd_dir));
    g_sd_idx = 0;
    g_sd_last_open[0] = 0;
    g_sd_opens = 0;
}

API void th_sd_set_mounted(int on)
{
    g_sd_mounts = on ? ZVC_FSYS_DRIVE_B_BIT : 0u;
}

API int th_sd_add(const char *name, const uint8_t *data, uint32_t size,
                  uint32_t attr)
{
    if (!name || g_sd_n >= SD_FAKE_MAX)
        return -1;
    SdFakeFile *f = &g_sd_files[g_sd_n];
    f->name[0] = 0;
    f->data = 0;
    f->size = size;
    f->attr = attr;
    f->off = 0;
    copy_str(f->name, name, sizeof(f->name));
    if (size && data) {
        f->data = (uint8_t *)malloc(size);
        if (!f->data)
            return -1;
        for (uint32_t i = 0; i < size; ++i)
            f->data[i] = data[i];
    }
    return g_sd_n++;
}

API const char *th_sd_last_open(void)
{
    return g_sd_last_open;
}

API int th_sd_opens(void)
{
    return g_sd_opens;
}

API int th_sd_scan(uint32_t cap, uint32_t *out_count, char *out_names,
                   uint32_t names_cap)
{
    if (out_count)
        *out_count = 0;
    if (out_names && names_cap)
        out_names[0] = 0;
    if (cap > ZVC_IMPORT_ITEMS)
        cap = ZVC_IMPORT_ITEMS;
    zvc_import_sd_source(&g_sd_ctx, &g_sd_fake_api, ZVC_IMPORT_SD_DIR, &g_sd_src);
    uint32_t count = 0;
    int rc = zvc_import_scan(&g_sd_src, &g_ws, g_items, cap, &count);
    if (out_count)
        *out_count = count;
    if (rc == 0)
        sd_write_names(count, out_names, names_cap);
    return rc;
}

API int th_sd_pair_scan(const char *dir, uint32_t cap, uint32_t *out_count,
                        char *out_names, uint32_t names_cap)
{
    if (out_count)
        *out_count = 0;
    if (out_names && names_cap)
        out_names[0] = 0;
    if (cap > ZVC_IMPORT_ITEMS)
        cap = ZVC_IMPORT_ITEMS;
    zvc_import_sd_source(&g_sd_ctx, &g_sd_fake_api, ZVC_IMPORT_SD_DIR, &g_sd_src);
    zvc_import_dir_source(&g_sd_dirctx, dir, &g_sd_dirsrc);
    zvc_import_pair_source(&g_sd_pair, &g_sd_src, &g_sd_dirsrc, &g_sd_pairsrc);
    uint32_t count = 0;
    int rc = zvc_import_scan(&g_sd_pairsrc, &g_ws, g_items, cap, &count);
    if (out_count)
        *out_count = count;
    if (rc == 0)
        sd_write_names(count, out_names, names_cap);
    return rc;
}

API int th_sd_import_one(const char *name, int make_active)
{
    ensure_sink();
    zvc_import_sd_source(&g_sd_ctx, &g_sd_fake_api, ZVC_IMPORT_SD_DIR, &g_sd_src);
    return zvc_import_one(&g_sd_src, &g_default_sink, &g_ws, name, make_active);
}

API int th_sd_pair_import_one(const char *dir, const char *name,
                              int make_active)
{
    ensure_sink();
    zvc_import_sd_source(&g_sd_ctx, &g_sd_fake_api, ZVC_IMPORT_SD_DIR, &g_sd_src);
    zvc_import_dir_source(&g_sd_dirctx, dir, &g_sd_dirsrc);
    zvc_import_pair_source(&g_sd_pair, &g_sd_src, &g_sd_dirsrc, &g_sd_pairsrc);
    return zvc_import_one(&g_sd_pairsrc, &g_default_sink, &g_ws, name,
                          make_active);
}
