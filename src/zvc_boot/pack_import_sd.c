#include <stdint.h>
#include "pack_import_sd.h"

static uint32_t sd_strlen(const char *s)
{
    uint32_t n = 0;
    while (s && s[n])
        n++;
    return n;
}

static int sd_has_bin_suffix(const char *s, uint32_t n)
{
    if (n < 4u)
        return 0;
    char a = s[n - 4u];
    char b = s[n - 3u];
    char c = s[n - 2u];
    char d = s[n - 1u];
    if (a != '.')
        return 0;
    if (b >= 'A' && b <= 'Z')
        b = (char)(b - 'A' + 'a');
    if (c >= 'A' && c <= 'Z')
        c = (char)(c - 'A' + 'a');
    if (d >= 'A' && d <= 'Z')
        d = (char)(d - 'A' + 'a');
    return b == 'b' && c == 'i' && d == 'n';
}

static int sd_append(char *dst, uint32_t cap, uint32_t *pos, const char *s)
{
    uint32_t n = sd_strlen(s);
    if (*pos + n >= cap)
        return 0;
    for (uint32_t i = 0; i < n; ++i)
        dst[*pos + i] = s[i];
    *pos += n;
    dst[*pos] = 0;
    return 1;
}

static int sd_source_list(void *ctx, int (*visit)(void *v, const char *name,
                                                  uint32_t size), void *v)
{
    ZvcImportSdCtx *c = (ZvcImportSdCtx *)ctx;
    if (!c || !c->api || !visit || !c->dir[0])
        return -22;
    if (!zvc_fsys_mounted(c->api))
        return 0;
    int n = zvc_fsys_list_dir(c->api, c->dir, "*", c->find_info, c->entries,
                              (int)ZVC_IMPORT_SD_ENTRIES);
    if (n <= 0)
        return 0;
    if (n > (int)ZVC_IMPORT_SD_ENTRIES)
        n = (int)ZVC_IMPORT_SD_ENTRIES;
    for (int i = 0; i < n; ++i) {
        ZvcFsysListEntry *e = &c->entries[i];
        if (e->attr & (ZVC_FSYS_ATTR_DIR | ZVC_FSYS_ATTR_VOLUME))
            continue;
        uint32_t len = sd_strlen(e->name);
        if (!sd_has_bin_suffix(e->name, len))
            continue;
        uint32_t stem = len - 4u;
        if (stem == 0 || stem >= ZVC_PACK_NAME_BYTES)
            continue;
        char name[ZVC_PACK_NAME_BYTES];
        for (uint32_t k = 0; k < stem; ++k)
            name[k] = e->name[k];
        name[stem] = 0;
        if (!zvc_pack_name_valid(name))
            continue;
        int rc = visit(v, name, (uint32_t)(e->size > 0xffffffffull ? 0xffffffffull
                                                                  : e->size));
        if (rc)
            return rc;
    }
    return 0;
}

static int sd_source_read(void *ctx, const char *name, uint8_t *buf, uint32_t limit)
{
    ZvcImportSdCtx *c = (ZvcImportSdCtx *)ctx;
    if (!c || !c->api || !name || !buf || limit < BUNDLE_MAX ||
        !zvc_pack_name_valid(name))
        return -22;
    if (!zvc_fsys_mounted(c->api))
        return ZVC_IMPORT_IO;
    char path[ZVC_FSYS_PATH_MAX];
    uint32_t pos = 0;
    if (!sd_append(path, sizeof(path), &pos, c->dir))
        return -22;
    if (pos > 0 && path[pos - 1u] != '/' && path[pos - 1u] != '\\') {
        if (!sd_append(path, sizeof(path), &pos, "/"))
            return -22;
    }
    if (!sd_append(path, sizeof(path), &pos, name))
        return -22;
    uint32_t base = pos;
    if (!sd_append(path, sizeof(path), &pos, ".bin"))
        return -22;
    uint32_t len = 0;
    int rc = zvc_fsys_read_file(c->api, path, buf, limit, &len);
    if (rc == ZVC_FSYS_ENOENT && base + 4u < sizeof(path)) {
        pos = base;
        len = 0;
        if (sd_append(path, sizeof(path), &pos, ".BIN"))
            rc = zvc_fsys_read_file(c->api, path, buf, limit, &len);
    }
    if (rc == ZVC_FSYS_OK && len > 0)
        return (int)len;
    if (rc == ZVC_FSYS_EFULL)
        return -27;
    return ZVC_IMPORT_IO;
}

void zvc_import_sd_source(ZvcImportSdCtx *ctx, const ZvcFsysApi *api,
                          const char *dir, ZvcImportSource *out)
{
    if (!ctx || !out)
        return;
    for (uint32_t i = 0; i < sizeof(*ctx); ++i)
        ((uint8_t *)ctx)[i] = 0;
    ctx->api = api;
    const char *src = dir && dir[0] ? dir : ZVC_IMPORT_SD_DIR;
    uint32_t n = sd_strlen(src);
    if (n >= sizeof(ctx->dir))
        n = sizeof(ctx->dir) - 1u;
    for (uint32_t i = 0; i < n; ++i)
        ctx->dir[i] = src[i];
    ctx->dir[n] = 0;
    out->ctx = ctx;
    out->list = sd_source_list;
    out->read = sd_source_read;
}

static int pair_list(void *ctx, int (*visit)(void *v, const char *name, uint32_t size),
                     void *v)
{
    ZvcImportPairCtx *c = (ZvcImportPairCtx *)ctx;
    if (!c || !visit)
        return -22;
    /* 任一源不可用（未挂载/目录不存在）按空处理，不影响另一个源；
     * 只有扫描触达上限（-28）或参数错误才向上传递。 */
    int rc = c->first.list ? c->first.list(c->first.ctx, visit, v) : 0;
    if (rc == -28 || rc == -22)
        return rc;
    int rc2 = c->second.list ? c->second.list(c->second.ctx, visit, v) : 0;
    if (rc2 == -28 || rc2 == -22)
        return rc2;
    return 0;
}

static int pair_read(void *ctx, const char *name, uint8_t *buf, uint32_t limit)
{
    ZvcImportPairCtx *c = (ZvcImportPairCtx *)ctx;
    if (!c || !name || !buf)
        return -22;
    int rc = c->first.read ? c->first.read(c->first.ctx, name, buf, limit) : -22;
    if (rc > 0)
        return rc;
    int rc2 = c->second.read ? c->second.read(c->second.ctx, name, buf, limit) : -22;
    if (rc2 > 0)
        return rc2;
    return rc2 != 0 ? rc2 : rc;
}

void zvc_import_pair_source(ZvcImportPairCtx *ctx,
                            const ZvcImportSource *first,
                            const ZvcImportSource *second,
                            ZvcImportSource *out)
{
    if (!ctx || !first || !second || !out)
        return;
    ctx->first = *first;
    ctx->second = *second;
    out->ctx = ctx;
    out->list = pair_list;
    out->read = pair_read;
}

/* ---- 方案 A：SD 包库直接操作（a7c_ui_biz 调用） ---- */

static int sd_pack_path(const ZvcFsysApi *api, const char *dir, const char *name,
                        char *path, uint32_t cap, int upper)
{
    if (!api || !name || !path || cap < ZVC_FSYS_PATH_MAX ||
        !zvc_pack_name_valid(name))
        return -22;
    const char *d = dir && dir[0] ? dir : ZVC_IMPORT_SD_DIR;
    uint32_t pos = 0;
    if (!sd_append(path, cap, &pos, d))
        return -22;
    if (pos > 0 && path[pos - 1u] != '/' && path[pos - 1u] != '\\') {
        if (!sd_append(path, cap, &pos, "/"))
            return -22;
    }
    if (!sd_append(path, cap, &pos, name))
        return -22;
    if (!sd_append(path, cap, &pos, upper ? ".BIN" : ".bin"))
        return -22;
    return 0;
}

int zvc_sd_pack_exists(const ZvcFsysApi *api, const char *dir, const char *name)
{
    if (!api)
        return -22;
    if (!zvc_fsys_mounted(api))
        return 0;
    char path[ZVC_FSYS_PATH_MAX];
    if (sd_pack_path(api, dir, name, path, sizeof(path), 0))
        return -22;
    int ex = zvc_fsys_exists(api, path);
    if (ex == 1)
        return 1;
    if (sd_pack_path(api, dir, name, path, sizeof(path), 1))
        return -22;
    ex = zvc_fsys_exists(api, path);
    if (ex == 1)
        return 1;
    return ex < 0 ? ZVC_FSYS_EIO : 0;
}

int zvc_sd_read_pack(const ZvcFsysApi *api, const char *dir, const char *name,
                     uint8_t *buf, uint32_t cap, uint32_t *out_len)
{
    if (out_len)
        *out_len = 0;
    if (!api || !buf || !out_len || cap < BUNDLE_MAX)
        return -22;
    if (!zvc_fsys_mounted(api))
        return ZVC_FSYS_EIO;
    char path[ZVC_FSYS_PATH_MAX];
    if (sd_pack_path(api, dir, name, path, sizeof(path), 0))
        return -22;
    uint32_t len = 0;
    int rc = zvc_fsys_read_file(api, path, buf, cap, &len);
    if (rc == ZVC_FSYS_ENOENT) {
        if (sd_pack_path(api, dir, name, path, sizeof(path), 1))
            return -22;
        len = 0;
        rc = zvc_fsys_read_file(api, path, buf, cap, &len);
    }
    if (rc == ZVC_FSYS_OK) {
        *out_len = len;
        return len ? 0 : ZVC_FSYS_ENOENT;
    }
    if (rc == ZVC_FSYS_EFULL)
        return ZVC_FSYS_EFULL;
    if (rc == ZVC_FSYS_ENOENT)
        return ZVC_FSYS_ENOENT;
    return ZVC_FSYS_EIO;
}

int zvc_sd_write_pack(const ZvcFsysApi *api, const char *dir, const char *name,
                      const uint8_t *bytes, uint32_t len)
{
    if (!api || !bytes || !len)
        return -22;
    if (!zvc_fsys_mounted(api))
        return ZVC_FSYS_EIO;
    char path[ZVC_FSYS_PATH_MAX];
    if (sd_pack_path(api, dir, name, path, sizeof(path), 0))
        return -22;
    return zvc_fsys_write_file(api, path, bytes, len);
}

int zvc_sd_remove_pack(const ZvcFsysApi *api, const char *dir, const char *name)
{
    if (!api)
        return -22;
    if (!zvc_fsys_mounted(api))
        return ZVC_FSYS_EIO;
    char path[ZVC_FSYS_PATH_MAX];
    if (sd_pack_path(api, dir, name, path, sizeof(path), 0))
        return -22;
    int ex = zvc_fsys_exists(api, path);
    if (ex != 1) {
        if (sd_pack_path(api, dir, name, path, sizeof(path), 1))
            return -22;
        ex = zvc_fsys_exists(api, path);
        if (ex != 1)
            return ex < 0 ? ZVC_FSYS_EIO : ZVC_FSYS_ENOENT;
    }
    return zvc_fsys_remove(api, path);
}


