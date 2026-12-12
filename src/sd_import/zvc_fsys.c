/* Fsys 只读封装实现（见 zvc_fsys.h）。 */
#include "zvc_fsys.h"

#define READ_CHUNK 4096u

static int c_len(const char *s)
{
    int n = 0;
    while (s[n]) {
        n++;
    }
    return n;
}

static void b_zero(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0; i < n; i++) {
        b[i] = 0u;
    }
}

static void b_copy(void *d, const void *s, uint32_t n)
{
    uint8_t *pd = (uint8_t *)d;
    const uint8_t *ps = (const uint8_t *)s;
    for (uint32_t i = 0; i < n; i++) {
        pd[i] = ps[i];
    }
}

static int s_append(char *dst, int pos, int cap, const char *s)
{
    while (*s) {
        if (pos >= cap - 1) {
            return -1;
        }
        dst[pos++] = *s++;
    }
    dst[pos] = '\0';
    return pos;
}

/* 固定 4 位十进制 */
static int s_append_u4(char *dst, int pos, int cap, unsigned v)
{
    if (v > 9999u || pos + 4 >= cap) {
        return -1;
    }
    dst[pos++] = (char)('0' + (v / 1000u) % 10u);
    dst[pos++] = (char)('0' + (v / 100u) % 10u);
    dst[pos++] = (char)('0' + (v / 10u) % 10u);
    dst[pos++] = (char)('0' + v % 10u);
    dst[pos] = '\0';
    return pos;
}

int zvc_fsys_mounted(const ZvcFsysApi *api)
{
    if (!api || !api->get_mounts) {
        return 0;
    }
    return (api->get_mounts() & ZVC_FSYS_DRIVE_B_BIT) ? 1 : 0;
}

int zvc_fsys_exists(const ZvcFsysApi *api, const char *path)
{
    uint32_t h = 0;
    if (!api || !api->open || !api->close || !path || !path[0]) {
        return ZVC_FSYS_EARG;
    }
    if (api->open(path, &h, 0) != 0) {
        return 0;
    }
    (void)api->close((int)h);
    return 1;
}

int zvc_fsys_read_file(const ZvcFsysApi *api, const char *path,
                       void *buf, uint32_t cap, uint32_t *out_len)
{
    uint32_t h = 0;
    uint32_t off = 0;
    int ret = ZVC_FSYS_OK;

    if (out_len) {
        *out_len = 0u;
    }
    if (!api || !api->open || !api->read || !api->close ||
        !path || !path[0] || !buf || cap == 0u) {
        return ZVC_FSYS_EARG;
    }
    if (api->open(path, &h, 0) != 0) {
        return ZVC_FSYS_ENOENT;
    }

    for (;;) {
        int n;
        if (off >= cap) {
            /* 缓冲已满，再探 1 字节判断是否被截断 */
            uint8_t probe = 0u;
            n = api->read((int)h, &probe, 1);
            if (n > 0) {
                ret = ZVC_FSYS_EFULL;
            } else if (n < 0) {
                ret = ZVC_FSYS_EIO;
            }
            break;
        }
        uint32_t want = cap - off;
        if (want > READ_CHUNK) {
            want = READ_CHUNK;
        }
        n = api->read((int)h, (uint8_t *)buf + off, (int32_t)want);
        if (n < 0) {
            ret = ZVC_FSYS_EIO;
            break;
        }
        if (n == 0) {
            break;
        }
        off += (uint32_t)n;
    }

    (void)api->close((int)h);
    if (out_len) {
        *out_len = off;
    }
    return ret;
}

int zvc_fsys_find_probe(const ZvcFsysApi *api, const char *pattern, void *find_info)
{
    if (!api || !api->find_first || !pattern || !find_info) {
        return ZVC_FSYS_EARG;
    }
    b_zero(find_info, ZVC_FSYS_FIND_INFO_BYTES);
    return (api->find_first(pattern, ZVC_FSYS_ATTR_ANY, find_info) == 0) ? 1 : 0;
}

int zvc_fsys_scan_fixed(const ZvcFsysApi *api, const char *dir,
                        const char *prefix, const char *ext,
                        unsigned first, unsigned last,
                        ZvcFsysEntry *out, int max)
{
    int count = 0;

    if (!api || !api->open || !api->close || !dir || !dir[0] ||
        !prefix || !prefix[0] || !ext || !ext[0] ||
        first < 1u || last < first || last > 9999u) {
        return ZVC_FSYS_EARG;
    }
    if (max < 0) {
        max = 0;
    }

    for (unsigned i = first; i <= last; i++) {
        char path[ZVC_FSYS_PATH_MAX];
        int p = c_len(dir);
        if (p <= 0 || p >= (int)sizeof(path)) {
            return ZVC_FSYS_EARG;
        }
        b_copy(path, dir, (uint32_t)p);
        p = s_append(path, p, (int)sizeof(path), "/");
        p = (p < 0) ? p : s_append(path, p, (int)sizeof(path), prefix);
        p = (p < 0) ? p : s_append_u4(path, p, (int)sizeof(path), i);
        p = (p < 0) ? p : s_append(path, p, (int)sizeof(path), ".");
        p = (p < 0) ? p : s_append(path, p, (int)sizeof(path), ext);
        if (p < 0) {
            return ZVC_FSYS_EARG;
        }

        if (zvc_fsys_exists(api, path) == 1) {
            if (out && count < max) {
                int q = 0;
                q = s_append(out[count].name, q, (int)sizeof(out[count].name), prefix);
                q = (q < 0) ? q : s_append_u4(out[count].name, q,
                                             (int)sizeof(out[count].name), i);
                q = (q < 0) ? q : s_append(out[count].name, q,
                                          (int)sizeof(out[count].name), ".");
                q = (q < 0) ? q : s_append(out[count].name, q,
                                          (int)sizeof(out[count].name), ext);
                out[count].size = 0u;
            }
            count++;
        }
    }
    return count;
}
