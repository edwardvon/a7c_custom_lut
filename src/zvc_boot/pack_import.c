/* A7C 离线包导入引擎实现（对应 pack_import.h，蓝本 sd_update.c 导入内核）。
 * 只依赖 pack_store/look_bundle，不触碰 UI、LvState 与内核模块。
 */
#include <stdint.h>

#include "pack_import.h"

/* ---- 通用目录源 ---- */

typedef struct {
    int (*visit)(void *, const char *, uint32_t);
    void *v;
} DirVisit;

static long open_dir(const char *path)
{
    return pack_call(5, (intptr_t)path, ZVC_O_DIRECTORY | O_NOFOLLOW, 0, 0, 0);
}

static int has_bin_suffix(const char *entry, uint32_t n)
{
    if (n <= 4)
        return 0;
    const char *e = entry + n - 4;
    return e[0] == '.' &&
           (e[1] == 'b' || e[1] == 'B') &&
           (e[2] == 'i' || e[2] == 'I') &&
           (e[3] == 'n' || e[3] == 'N');
}

static int dir_visit_entry(long dir, const char *entry, void *arg)
{
    (void)dir;
    DirVisit *dv = arg;
    uint32_t n = zvc_name_length(entry);
    if (!has_bin_suffix(entry, n) || n - 4u >= ZVC_PACK_NAME_BYTES)
        return 0;
    char name[ZVC_PACK_NAME_BYTES];
    zvc_copy(name, entry, n - 4u);
    name[n - 4u] = 0;
    if (!zvc_pack_name_valid(name))
        return 0;
    return dv->visit(dv->v, name, 0);
}

static int dir_source_list(void *ctx, int (*visit)(void *, const char *, uint32_t),
                           void *v)
{
    ZvcImportDirCtx *c = ctx;
    long dir = open_dir(c->dir);
    if (dir < 0)
        return (int)dir;
    DirVisit dv = {visit, v};
    int rc = zvc_walk_dir(dir, 0, dir_visit_entry, &dv);
    CALL(6, dir, 0, 0);
    return rc;
}

static int dir_source_read(void *ctx, const char *name, uint8_t *buf,
                           uint32_t limit)
{
    ZvcImportDirCtx *c = ctx;
    if (!zvc_pack_name_valid(name) || limit < BUNDLE_MAX)
        return -22;
    long dir = open_dir(c->dir);
    if (dir < 0)
        return (int)dir;
    char file[ZVC_PACK_FILE_BYTES];
    uint32_t n = zvc_name_length(name);
    zvc_copy(file, name, n);
    zvc_copy(file + n, ".bin", 5);
    long fd = zvc_open_relative(dir, file);
    CALL(6, dir, 0, 0);
    if (fd < 0)
        return (int)fd;
    return zvc_read_all(fd, buf, limit);
}

void zvc_import_dir_source(ZvcImportDirCtx *ctx, const char *dir,
                           ZvcImportSource *out)
{
    uint32_t n = 0;
    if (dir) {
        while (dir[n] && n + 1u < sizeof(ctx->dir)) {
            ctx->dir[n] = dir[n];
            ++n;
        }
    }
    ctx->dir[n] = 0;
    out->ctx = ctx;
    out->list = dir_source_list;
    out->read = dir_source_read;
}

/* ---- 扫描 ---- */

typedef struct {
    const ZvcImportSource *src;
    ZvcImportWorkspace *ws;
    ZvcImportItem *items;
    uint32_t cap;
    uint32_t count;
    int err;
} ScanCtx;

static int scan_visit(void *v, const char *name, uint32_t size)
{
    (void)size;
    ScanCtx *s = v;
    if (s->err)
        return s->err;
    if (!zvc_pack_name_valid(name))
        return 0;
    for (uint32_t i = 0; i < s->count; i++)
        if (!zvc_pack_compare(name, s->items[i].name))
            return 0;
    int n = s->src->read(s->src->ctx, name, s->ws->probe, BUNDLE_MAX);
    if (n <= 0)
        return 0;
    ZvcBundleMeta meta;
    if (zvc_parse_bundle_meta(s->ws->probe, n, &meta))
        return 0;
    if (s->count >= s->cap) {
        s->err = -28;
        return -28;
    }
    uint32_t pos = s->count;
    while (pos && zvc_pack_compare(name, s->items[pos - 1u].name) < 0)
        --pos;
    for (uint32_t i = s->count; i > pos; --i) {
        ZvcImportItem *dst = &s->items[i];
        const ZvcImportItem *srcp = &s->items[i - 1u];
        for (uint32_t k = 0; k < sizeof(dst->name); k++)
            dst->name[k] = srcp->name[k];
        dst->size = srcp->size;
        dst->digest = srcp->digest;
        dst->fingerprint = srcp->fingerprint;
    }
    ZvcImportItem *it = &s->items[pos];
    zvc_copy(it->name, name, zvc_name_length(name) + 1u);
    it->size = meta.bytes;
    it->digest = meta.digest;
    it->fingerprint = zvc_bundle_fingerprint(s->ws->probe);
    s->count++;
    return 0;
}

int zvc_import_scan(const ZvcImportSource *src, ZvcImportWorkspace *ws,
                    ZvcImportItem *items, uint32_t cap, uint32_t *out_count)
{
    if (out_count)
        *out_count = 0;
    if (!src || !src->list || !src->read || !ws || !out_count ||
        (cap && !items))
        return -22;
    ScanCtx s = {src, ws, items, cap, 0, 0};
    int rc = src->list(src->ctx, scan_visit, &s);
    *out_count = s.count;
    return rc;
}

/* ---- 导入/激活/回滚 ---- */

static int same_name(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static int restore_active(const ZvcImportSink *sink,
                          const char *active_before)
{
    if (!sink->set_active)
        return 0;
    return sink->set_active(sink->ctx, active_before);
}

static int restore_stored(const ZvcImportSink *sink, const char *name,
                          const uint8_t *prior, int prior_size)
{
    int rc;
    if (prior_size == -2)
        rc = sink->delete_stored ? sink->delete_stored(sink->ctx, name) : -38;
    else
        rc = sink->write_stored ? sink->write_stored(sink->ctx, name, prior,
                                                     (uint32_t)prior_size)
                                : -38;
    if (!rc && sink->sync_store)
        rc = sink->sync_store(sink->ctx);
    return rc;
}

int zvc_import_one(const ZvcImportSource *src, const ZvcImportSink *sink,
                   ZvcImportWorkspace *ws, const char *name, int make_active)
{
    if (!src || !src->read || !sink || !ws || !zvc_pack_name_valid(name))
        return -22;

    int size = src->read(src->ctx, name, ws->current, BUNDLE_MAX);
    if (size < 0)
        return size;
    ZvcBundleMeta meta;
    int rc = zvc_parse_bundle_meta(ws->current, size, &meta);
    if (rc)
        return rc;

    int prior_size = sink->read_stored
                         ? sink->read_stored(sink->ctx, name, ws->prior,
                                             BUNDLE_MAX)
                         : -2;
    if (prior_size < 0 && prior_size != -2)
        return prior_size;
    ZvcBundleMeta prior_meta;
    int new_pack = prior_size == -2 ||
                   zvc_parse_bundle_meta(ws->prior, prior_size, &prior_meta) != 0;
    if (new_pack) {
        int count = sink->stored_count ? sink->stored_count(sink->ctx) : 0;
        if (count < 0)
            return count;
        if ((uint32_t)count >= ZVC_PACK_LIMIT)
            return ZVC_IMPORT_FULL;
    }

    rc = sink->write_stored
             ? sink->write_stored(sink->ctx, name, ws->current, (uint32_t)size)
             : -38;
    if (rc)
        return rc;
    if (sink->sync_store) {
        rc = sink->sync_store(sink->ctx);
        if (rc) {
            int undo = restore_stored(sink, name, ws->prior, prior_size);
            return undo ? ZVC_IMPORT_IO : rc;
        }
    }

    char active_before[ZVC_PACK_NAME_BYTES];
    active_before[0] = 0;
    if (sink->get_active) {
        if (sink->get_active(sink->ctx, active_before) < 0)
            active_before[0] = 0;
    }
    int should_activate = make_active || !active_before[0] ||
                          same_name(name, active_before);
    if (!should_activate)
        return 0;

    rc = 0;
    if (sink->set_active)
        rc = sink->set_active(sink->ctx, name);
    if (!rc && sink->activate)
        rc = sink->activate(sink->ctx, name);
    if (!rc)
        return 0;

    int failed = restore_active(sink, active_before);
    failed |= restore_stored(sink, name, ws->prior, prior_size) != 0;
    return failed ? ZVC_IMPORT_IO : rc;
}

int zvc_import_batch(const ZvcImportSource *src, const ZvcImportSink *sink,
                     ZvcImportWorkspace *ws, const uint32_t *indices,
                     uint32_t count, int make_active, uint32_t *out_done)
{
    if (out_done)
        *out_done = 0;
    if (!src || !sink || !ws || (count && !indices))
        return -22;
    if (!count)
        return 0;
    ZvcImportItem items[ZVC_IMPORT_ITEMS];
    uint32_t scanned = 0;
    int rc = zvc_import_scan(src, ws, items, ZVC_IMPORT_ITEMS, &scanned);
    if (rc)
        return rc;
    uint32_t done = 0;
    for (uint32_t k = 0; k < count; k++) {
        if (indices[k] >= scanned) {
            rc = -22;
            break;
        }
        rc = zvc_import_one(src, sink, ws, items[indices[k]].name, make_active);
        if (rc)
            break;
        done++;
    }
    if (out_done)
        *out_done = done;
    return rc;
}

int zvc_import_activate_stored(const ZvcImportSink *sink,
                               ZvcImportWorkspace *ws, const char *name)
{
    if (!sink || !sink->read_stored || !ws || !zvc_pack_name_valid(name))
        return -22;
    int size = sink->read_stored(sink->ctx, name, ws->current, BUNDLE_MAX);
    if (size < 0)
        return size;
    ZvcBundleMeta meta;
    int rc = zvc_parse_bundle_meta(ws->current, size, &meta);
    if (rc)
        return rc;

    char active_before[ZVC_PACK_NAME_BYTES];
    active_before[0] = 0;
    if (sink->get_active) {
        if (sink->get_active(sink->ctx, active_before) < 0)
            active_before[0] = 0;
    }
    rc = 0;
    if (sink->set_active)
        rc = sink->set_active(sink->ctx, name);
    if (!rc && sink->activate)
        rc = sink->activate(sink->ctx, name);
    if (!rc)
        return 0;
    int failed = restore_active(sink, active_before);
    return failed ? ZVC_IMPORT_IO : rc;
}

/* ---- 默认持久化 sink（/setting/a7c/packs） ---- */

typedef struct {
    ZvcImportPackSink *ps;
    uint32_t count;
} CountArg;

static int count_visit(long dir, const char *name, void *arg)
{
    CountArg *ca = arg;
    uint32_t len = zvc_name_length(name);
    if (len <= 4u)
        return 0;
    const char *ext = name + len - 4u;
    if (ext[0] != '.' || (ext[1] | 0x20) != 'b' ||
        (ext[2] | 0x20) != 'i' || (ext[3] | 0x20) != 'n')
        return 0;
    char base[ZVC_PACK_NAME_BYTES];
    for (uint32_t i = 0; i < len - 4u; i++)
        base[i] = name[i];
    base[len - 4u] = 0;
    if (!zvc_pack_name_valid(base))
        return 0;
    int n = zvc_read_pack(dir, base, ca->ps->ws->probe);
    if (n > 0 && !zvc_validate_pack(ca->ps->ws->probe, n))
        ca->count++;
    return 0;
}

static int pack_sink_stored_count(void *ctx)
{
    ZvcImportPackSink *ps = ctx;
    CountArg ca = {ps, 0};
    int rc = zvc_walk_packs(count_visit, &ca);
    if (rc)
        return rc;
    return (int)ca.count;
}

static int pack_sink_read_stored(void *ctx, const char *name, uint8_t *buf,
                                 uint32_t limit)
{
    (void)ctx;
    if (limit < BUNDLE_MAX)
        return -22;
    long dir = open_dir(ZVC_PACK_DIR);
    if (dir < 0)
        return (int)dir;
    int n = zvc_read_pack(dir, name, buf);
    CALL(6, dir, 0, 0);
    return n;
}

static int pack_sink_write_stored(void *ctx, const char *name,
                                  const uint8_t *bytes, uint32_t size)
{
    (void)ctx;
    return zvc_write_pack(name, bytes, size);
}

static int pack_sink_delete_stored(void *ctx, const char *name)
{
    (void)ctx;
    int rc = zvc_delete_pack(name);
    if (!rc)
        rc = zvc_sync_directory(ZVC_PACK_DIR);
    return rc;
}

static int pack_sink_sync_store(void *ctx)
{
    (void)ctx;
    return zvc_sync_directory(ZVC_PACK_DIR);
}

static int pack_sink_get_active(void *ctx, char *name)
{
    (void)ctx;
    return zvc_active_name(name);
}

static int pack_sink_set_active(void *ctx, const char *name)
{
    (void)ctx;
    if (name && name[0])
        return zvc_write_active_name(name);
    int rc = zvc_clear_active_name();
    if (!rc)
        rc = zvc_sync_directory(ZVC_DATA_DIR);
    return rc;
}

static int pack_sink_activate(void *ctx, const char *name)
{
    ZvcImportPackSink *ps = ctx;
    return ps->activate ? ps->activate(ps->activate_ctx, name) : 0;
}

void zvc_import_pack_sink_init(ZvcImportSink *sink, ZvcImportPackSink *ctx,
                               ZvcImportWorkspace *ws,
                               int (*activate)(void *ctx, const char *name),
                               void *activate_ctx)
{
    ctx->ws = ws;
    ctx->activate = activate;
    ctx->activate_ctx = activate_ctx;
    sink->ctx = ctx;
    sink->stored_count = pack_sink_stored_count;
    sink->read_stored = pack_sink_read_stored;
    sink->write_stored = pack_sink_write_stored;
    sink->delete_stored = pack_sink_delete_stored;
    sink->sync_store = pack_sink_sync_store;
    sink->get_active = pack_sink_get_active;
    sink->set_active = pack_sink_set_active;
    sink->activate = pack_sink_activate;
}
