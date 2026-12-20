/* Fsys 封装实现（见 zvc_fsys.h）：枚举 / 读 / 写。 */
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

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int s_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static int s_eq_ci(const char *a, const char *b)
{
    for (;;) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'a' && ca <= 'z')
            ca = (unsigned char)(ca - 'a' + 'A');
        if (cb >= 'a' && cb <= 'z')
            cb = (unsigned char)(cb - 'a' + 'A');
        if (ca != cb)
            return 0;
        if (!ca)
            return 1;
    }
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

/* 32 位目标上 exFAT 的显示名指针落在 DTA 外的堆上（实测 0x09xxxxxx）。
 * 只接受这个用户态区间，避免把垃圾值当指针解引用。 */
#define DTA_NAME_PTR_LO 0x04000000u
#define DTA_NAME_PTR_HI 0x18000000u

/* 从 DTA 取显示名：+0x00 是名字指针，以 NUL 结尾才采用；否则回退 +0x4a2 的 8.3 名。
 *   - FAT 卷（A:）与主机桩：指针落在 DTA 内，按 DTA 偏移读；
 *   - exFAT 卷（B:）：指针在 DTA 外，命中 DTA_NAME_PTR_LO..HI 才按绝对地址读，
 *     且必须立刻复制走（下一次 FindNext 会复用同一块堆缓冲）。
 * 64 位主机没有设备堆布局，DTA 外指针一律不解引用（回环测试给的是假指针）。 */
static void dta_name(char *dst, int cap, const uint8_t *dta)
{
    uintptr_t base = (uintptr_t)dta;
    uint32_t ptr = le32(dta + ZVC_FSYS_DTA_NAME_PTR);
    int ok = 0;

    if (cap <= 0) {
        return;
    }
    dst[0] = '\0';
    if ((uintptr_t)ptr >= base && (uintptr_t)ptr < base + ZVC_FSYS_DTA_BYTES) {
        uint32_t off = (uint32_t)((uintptr_t)ptr - base);
        int i = 0;
        while (off + (uint32_t)i < ZVC_FSYS_DTA_BYTES &&
               dta[off + i] && i < cap - 1) {
            dst[i] = (char)dta[off + i];
            i++;
        }
        if (off + (uint32_t)i < ZVC_FSYS_DTA_BYTES &&
            dta[off + i] == 0u && i > 0) {
            ok = 1;
        }
        dst[i] = '\0';
    }
#if UINTPTR_MAX <= 0xFFFFFFFFu
    else if (ptr >= DTA_NAME_PTR_LO && ptr < DTA_NAME_PTR_HI) {
        const char *p = (const char *)(uintptr_t)ptr;
        int i = 0;
        while (i < cap - 1 && p[i]) {
            uint8_t c = (uint8_t)p[i];
            if (c < 0x20u || c == 0x7Fu) {
                break;
            }
            dst[i] = (char)c;
            i++;
        }
        if (i > 0 && i < cap - 1 && p[i] == '\0') {
            ok = 1;
        }
        dst[i] = '\0';
    }
#endif
    if (!ok) {
        int i = 0;
        while (i < ZVC_FSYS_NAME_MAX - 1 && i < cap - 1 &&
               dta[ZVC_FSYS_DTA_S83 + i]) {
            dst[i] = (char)dta[ZVC_FSYS_DTA_S83 + i];
            i++;
        }
        dst[i] = '\0';
    }
}

int zvc_fsys_list(const ZvcFsysApi *api, const char *pattern, void *find_info,
                  ZvcFsysListEntry *out, int max)
{
    int count = 0;
    int guard = 0;

    if (!api || !api->find_first || !api->find_next ||
        !pattern || !pattern[0] || !find_info) {
        return ZVC_FSYS_EARG;
    }
    if (max < 0) {
        max = 0;
    }
    b_zero(find_info, ZVC_FSYS_FIND_INFO_BYTES);
    if (api->find_first(pattern, ZVC_FSYS_ATTR_ANY, find_info) != 0) {
        return 0;
    }

    for (;;) {
        const uint8_t *dta = (const uint8_t *)find_info;
        uint32_t attr = dta[ZVC_FSYS_DTA_ATTR];
        char nm[ZVC_FSYS_LNAME_MAX];

        dta_name(nm, (int)sizeof(nm), dta);
        if (nm[0] && !s_eq(nm, ".") && !s_eq(nm, "..") &&
            !(attr & ZVC_FSYS_ATTR_VOLUME)) {
            if (out && count < max) {
                int i = 0;
                b_copy(out[count].name, nm, (uint32_t)sizeof(nm));
                while (i < ZVC_FSYS_NAME_MAX - 1 && i < 13 &&
                       dta[ZVC_FSYS_DTA_S83 + i]) {
                    out[count].short_name[i] = (char)dta[ZVC_FSYS_DTA_S83 + i];
                    i++;
                }
                out[count].short_name[i] = '\0';
                out[count].size =
                    ((uint64_t)le32(dta + ZVC_FSYS_DTA_SIZE_HI) << 32) |
                    (uint64_t)le32(dta + ZVC_FSYS_DTA_SIZE_LO);
                out[count].attr = attr;
            }
            count++;
        }

        if (++guard >= ZVC_FSYS_LIST_LIMIT) {
            break;
        }
        if (api->find_next(find_info) != 0) {
            break;
        }
    }
    return count;
}

int zvc_fsys_list_dir(const ZvcFsysApi *api, const char *dir, const char *glob,
                      void *find_info, ZvcFsysListEntry *out, int max)
{
    char pattern[ZVC_FSYS_PATH_MAX];
    int p;

    if (!dir || !dir[0]) {
        return ZVC_FSYS_EARG;
    }
    p = c_len(dir);
    if (p <= 0 || p >= (int)sizeof(pattern)) {
        return ZVC_FSYS_EARG;
    }
    b_copy(pattern, dir, (uint32_t)p);
    if (pattern[p - 1] != '/') {
        p = s_append(pattern, p, (int)sizeof(pattern), "/");
    }
    if (p >= 0) {
        p = s_append(pattern, p, (int)sizeof(pattern),
                     (glob && glob[0]) ? glob : "*");
    }
    if (p < 0) {
        return ZVC_FSYS_EARG;
    }
    return zvc_fsys_list(api, pattern, find_info, out, max);
}

int zvc_fsys_find_entry(const ZvcFsysApi *api, const char *dir, const char *name,
                        int want_dir, void *find_info)
{
    char pattern[ZVC_FSYS_PATH_MAX];
    int p;
    int guard = 0;

    if (!api || !api->find_first || !api->find_next || !dir || !dir[0] ||
        !name || !name[0] || !find_info) {
        return ZVC_FSYS_EARG;
    }
    p = c_len(dir);
    if (p <= 0 || p >= (int)sizeof(pattern)) {
        return ZVC_FSYS_EARG;
    }
    b_copy(pattern, dir, (uint32_t)p);
    if (pattern[p - 1] != '/') {
        p = s_append(pattern, p, (int)sizeof(pattern), "/");
    }
    if (p >= 0) {
        p = s_append(pattern, p, (int)sizeof(pattern), "*");
    }
    if (p < 0) {
        return ZVC_FSYS_EARG;
    }
    b_zero(find_info, ZVC_FSYS_FIND_INFO_BYTES);
    if (api->find_first(pattern, ZVC_FSYS_ATTR_ANY, find_info) != 0) {
        return 0;
    }
    for (;;) {
        const uint8_t *dta = (const uint8_t *)find_info;
        uint32_t attr = dta[ZVC_FSYS_DTA_ATTR];
        if (!want_dir || (attr & ZVC_FSYS_ATTR_DIR)) {
            char nm[ZVC_FSYS_LNAME_MAX];
            char sn[ZVC_FSYS_NAME_MAX];
            int i = 0;
            dta_name(nm, (int)sizeof(nm), dta);
            while (i < ZVC_FSYS_NAME_MAX - 1 && i < 13 &&
                   dta[ZVC_FSYS_DTA_S83 + i]) {
                sn[i] = (char)dta[ZVC_FSYS_DTA_S83 + i];
                i++;
            }
            sn[i] = '\0';
            if (s_eq_ci(nm, name) || s_eq_ci(sn, name)) {
                return 1;
            }
        }
        if (++guard >= ZVC_FSYS_LIST_LIMIT) {
            break;
        }
        if (api->find_next(find_info) != 0) {
            break;
        }
    }
    return 0;
}

int zvc_fsys_write_file(const ZvcFsysApi *api, const char *path,
                        const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t h = 0;
    uint32_t off = 0;
    int ret = ZVC_FSYS_OK;

    if (!api || !api->open || !api->write || !api->close ||
        !path || !path[0] || (!data && len > 0u)) {
        return ZVC_FSYS_EARG;
    }
    if (api->open(path, &h, ZVC_FSYS_OPEN_CREATE) != 0) {
        return ZVC_FSYS_EIO;
    }

    while (off < len) {
        uint32_t want = len - off;
        int32_t w;
        if (want > ZVC_FSYS_WRITE_CHUNK) {
            want = ZVC_FSYS_WRITE_CHUNK;
        }
        /* 实机（2026-12-13）：返回写入字节数，不是 0/非 0；短写按失败处理 */
        w = api->write((int)h, p + off, (int32_t)want);
        if (w < 0 || w != (int32_t)want) {
            ret = ZVC_FSYS_EIO;
            break;
        }
        off += want;
    }
    if (ret == ZVC_FSYS_OK && api->flush) {
        if (api->flush((int)h) < 0) {
            ret = ZVC_FSYS_EIO;
        }
    }
    (void)api->close((int)h);
    return ret;
}

int zvc_fsys_copy_file(const ZvcFsysApi *api, const char *path,
                       uint8_t *buf, uint32_t buf_cap,
                       ZvcFsysSink sink, void *ctx, uint32_t *out_len)
{
    uint32_t h = 0;
    uint32_t off = 0;
    int ret = ZVC_FSYS_OK;

    if (out_len) {
        *out_len = 0u;
    }
    if (!api || !api->open || !api->read || !api->close ||
        !path || !path[0] || !buf || buf_cap == 0u || !sink) {
        return ZVC_FSYS_EARG;
    }
    if (api->open(path, &h, 0) != 0) {
        return ZVC_FSYS_ENOENT;
    }

    for (;;) {
        int n = api->read((int)h, buf, (int32_t)buf_cap);
        if (n < 0) {
            ret = ZVC_FSYS_EIO;
            break;
        }
        if (n == 0) {
            break;
        }
        if (sink(buf, (uint32_t)n, ctx) != 0) {
            off += (uint32_t)n;   /* 已交给 sink，只是它要求中止 */
            ret = ZVC_FSYS_EIO;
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

int zvc_fsys_remove(const ZvcFsysApi *api, const char *path)
{
    if (!api || !api->remove || !path || !path[0]) {
        return ZVC_FSYS_EARG;
    }
    return (api->remove(path) == 0) ? ZVC_FSYS_OK : ZVC_FSYS_EIO;
}

#if defined(__arm__) || defined(__thumb__)
/* A7C FW 2.02 libInfraFsys.so 固定地址（2026-12-13 实机探针验证，Thumb +1）。 */
static const ZvcFsysApi g_a7c_fsys = {
    (uint32_t (*)(void))(uintptr_t)0x06300A0Du,                        /* GetMountDrives */
    (int (*)(const char *, uint32_t *, int))(uintptr_t)0x0630657Du,    /* Open */
    (int (*)(int, void *, int32_t))(uintptr_t)0x06301089u,             /* Read */
    (int (*)(int))(uintptr_t)0x06300FC1u,                             /* Close */
    (int (*)(const char *, uint32_t, void *))(uintptr_t)0x06301E89u,   /* FindFirst */
    (int (*)(void *))(uintptr_t)0x06302075u,                           /* FindNext */
    (int (*)(int, const void *, int32_t))(uintptr_t)0x063012A5u,       /* Write */
    (int (*)(int))(uintptr_t)0x06301D39u,                             /* Flush */
    (int (*)(const char *))(uintptr_t)0x063021DDu,                    /* Remove */
};

const ZvcFsysApi *zvc_a7c_fsys_api(void)
{
    return &g_a7c_fsys;
}
#else
const ZvcFsysApi *zvc_a7c_fsys_api(void)
{
    return 0;
}
#endif
