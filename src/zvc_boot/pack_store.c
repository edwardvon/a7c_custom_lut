/* A7C 多包存储实现（移植自 ZV-E10 v0.4.1 pack_store.c）。
 * 系统调用走 pack_call（ARM 为 svc 0，主机离线测试用 ZVC_PACK_HOST 注入）。
 */
#include <stdint.h>

#include "pack_store.h"
#include "../zvc_cfg.h"

#define ZVC_ADJ_MAGIC 0x4A41565Au /* "ZVAJ" */
#define ZVC_SEL_MAGIC 0x4153565Au /* "ZVSA" */
#define ZVC_ADJ_VERSION 1u
#define ZVC_SEL_VERSION 1u

typedef struct {
    uint32_t recipe_crc;
    ZvcLookAdjust adjust;
    int8_t sharpness;
    uint8_t pad;
} ZvcAdjRecord;
_Static_assert(sizeof(ZvcAdjRecord) == 12, "adj record ABI");

typedef struct {
    uint32_t magic, version, count, next;
    ZvcAdjRecord rec[ZVC_ADJ_MAX];
    uint32_t crc32;
} ZvcAdjStore;

typedef struct {
    uint32_t magic, version, fingerprint, sel, crc32;
} ZvcPackSel;

static char current_name[ZVC_PACK_NAME_BYTES];
static int current_name_loaded;
static uint8_t g_bundle_scratch[BUNDLE_MAX];

static int same_name(const char *a, const char *b)
{
    while (*a && *a == *b) {
        ++a;
        ++b;
    }
    return *a == *b;
}

static char code_upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static int code_eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (code_upper(*a) != code_upper(*b))
            return 0;
        ++a;
        ++b;
    }
    return *a == 0 && *b == 0;
}

static int code_starts_ci(const char *s, const char *prefix)
{
    while (*prefix) {
        if (code_upper(*s) != code_upper(*prefix))
            return 0;
        ++s;
        ++prefix;
    }
    return 1;
}

/* 与 ZV-E10 v0.4.1 lut_badge.c 相同的 NUL 分隔 key/code 表与品牌前缀表。 */
static const char k_code_exact[] =
    "zv1m2-st\0ST\0" "zv1m2-pt\0PT\0" "zv1m2-nt\0NT\0"
    "zv1m2-vv\0VV\0" "zv1m2-vv2\0VV2\0" "zv1m2-fl\0FL\0"
    "sony-fl2\0FL2\0" "sony-fl3\0FL3\0" "zv1m2-in\0IN\0" "zv1m2-sh\0SH\0"
    "fuji-provia\0PRV\0" "fuji-velvia\0VLV\0" "fuji-astia\0AST\0"
    "fuji-cc\0CC\0" "fuji-nc\0NC\0" "fuji-nn\0NN\0"
    "fuji-reala\0RLA\0" "fuji-pnhi\0PNH\0" "fuji-pnstd\0PNS\0"
    "fuji-eterna\0ETR\0" "fuji-ebb\0EBB\0" "fuji-acros\0ACR\0"
    "kodak-portra-160\0P160\0" "kodak-portra-400\0P400\0" "kodak-portra-800\0P800\0"
    "kodak-gold-200\0G200\0" "kodak-ektar-100\0E100\0" "kodak-ultramax-400\0U400\0"
    "kodak-colorplus-200\0C200\0" "kodak-ektachrome-e100\0EKT\0" "kodak-2383\0" "2383\0"
    "kodak-trix-400\0TX4\0" "kodak-tmax-100\0TM1\0" "kodak-tmax-400\0TM4\0"
    "kodak-tmax-p3200\0" "3200\0" "kodak-double-x\0XX\0" "cinestill-800t\0" "800T\0"
    "leica-m9-standard\0M9\0" "leica-m9-embedded\0M9E\0"
    "leica-m10r-standard\0M10R\0" "leica-m8-standard\0M8\0"
    "leica-dlux7-standard\0STD\0" "leica-dlux7-natural\0NAT\0"
    "leica-dlux7-portrait\0PRT\0" "leica-dlux7-vivid\0VVD\0"
    "leica-dlux7-scenery\0SCN\0" "leica-dlux7-mono\0BW\0"
    "leica-dlux7-mono-hc\0HC\0" "leica-dlux7-mono-hc-plus\0HC+\0"
    "ricoh-gr-pos\0POS\0" "ricoh-gr-neg\0NEG\0"
    "ricoh-gr-standard\0STD\0" "ricoh-gr-vivid\0VVD\0"
    "ricoh-gr-mono\0BW\0" "ricoh-gr-soft-mono\0SBW\0"
    "\0";

static const char k_code_prefixes[] =
    "zv1m2-\0sony-\0fuji-\0kodak-\0ricoh-gr-\0ricoh-\0"
    "leica-\0cinestill-\0agfa-\0ilford-\0nikon-\0canon-\0\0";

void zvc_make_look_code(const char *look_id, char out[5])
{
    out[0] = 'L'; out[1] = 'U'; out[2] = 'T'; out[3] = 0; out[4] = 0;
    if (!look_id || !look_id[0])
        return;
    for (const char *p = k_code_exact; *p; ) {
        const char *key = p;
        while (*p) ++p;
        ++p;
        const char *val = p;
        while (*p) ++p;
        ++p;
        if (code_eq_ci(look_id, key)) {
            unsigned j = 0;
            while (j < 4u && val[j]) { out[j] = val[j]; ++j; }
            out[j] = 0;
            return;
        }
    }
    const char *s = look_id;
    for (const char *p = k_code_prefixes; *p; ) {
        const char *pref = p;
        unsigned len = 0;
        while (*p) { ++p; ++len; }
        ++p;
        if (code_starts_ci(s, pref)) {
            s += len;
            break;
        }
    }
    char buf[5] = {0, 0, 0, 0, 0};
    unsigned n = 0;
    for (const char *p = s; *p && n < 4u; ++p) {
        char c = code_upper(*p);
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+')
            buf[n++] = c;
    }
    if (n >= 2u)
        for (unsigned i = 0; i < 5u; ++i)
            out[i] = buf[i];
}

uint32_t zvc_name_length(const char *s)
{
    uint32_t n = 0;
    while (s[n] && n < ZVC_PACK_NAME_BYTES - 1u)
        ++n;
    return n;
}

static uint32_t u32_len(const char *s)
{
    uint32_t n = 0;
    while (s[n])
        ++n;
    return n;
}

/* UTF-8 校验 + 文件名字符约束（禁止控制字符、斜杠、. / ..、前导点）。 */
static int utf8_valid(const uint8_t *s, uint32_t n)
{
    for (uint32_t i = 0; i < n;) {
        uint8_t c = s[i];
        if (c < 0x20 || c == 0x7f)
            return 0;
        if (c < 0x80) {
            ++i;
            continue;
        }
        uint32_t k = c >= 0xc2 && c <= 0xdf ? 2 :
                     c >= 0xe0 && c <= 0xef ? 3 :
                     c >= 0xf0 && c <= 0xf4 ? 4 : 0;
        if (!k || i + k > n)
            return 0;
        for (uint32_t j = 1; j < k; j++)
            if ((s[i + j] & 0xc0u) != 0x80u)
                return 0;
        if ((c == 0xe0 && s[i + 1] < 0xa0) ||
            (c == 0xed && s[i + 1] >= 0xa0) ||
            (c == 0xf0 && s[i + 1] < 0x90) ||
            (c == 0xf4 && s[i + 1] >= 0x90))
            return 0;
        i += k;
    }
    return 1;
}

int zvc_pack_name_valid(const char *name)
{
    if (!name || !*name || name[0] == '.' ||
        same_name(name, ".."))
        return 0;
    uint32_t n = u32_len(name);
    if (!n || n > ZVC_PACK_NAME_BYTES - 5u)
        return 0;
    for (uint32_t i = 0; i < n; i++)
        if (name[i] == '/' || name[i] == '\\')
            return 0;
    return utf8_valid((const uint8_t *)name, n);
}

/* 自然排序：数字段按数值比较，其余按字节比较（稳定、可离线单测）。 */
int zvc_pack_compare(const char *a, const char *b)
{
    while (*a && *b) {
        int da = *a >= '0' && *a <= '9';
        int db = *b >= '0' && *b <= '9';
        if (da && db) {
            while (*a == '0' && a[1] >= '0' && a[1] <= '9')
                ++a;
            while (*b == '0' && b[1] >= '0' && b[1] <= '9')
                ++b;
            const char *sa = a, *sb = b;
            while (*sa >= '0' && *sa <= '9')
                ++sa;
            while (*sb >= '0' && *sb <= '9')
                ++sb;
            uint32_t la = (uint32_t)(sa - a), lb = (uint32_t)(sb - b);
            if (la != lb)
                return la < lb ? -1 : 1;
            for (uint32_t i = 0; i < la; i++) {
                if (a[i] != b[i])
                    return (uint8_t)a[i] < (uint8_t)b[i] ? -1 : 1;
            }
            a = sa;
            b = sb;
            continue;
        }
        if ((uint8_t)*a != (uint8_t)*b)
            return (uint8_t)*a < (uint8_t)*b ? -1 : 1;
        ++a;
        ++b;
    }
    if (*a)
        return 1;
    if (*b)
        return -1;
    return 0;
}

int zvc_read_all(long fd, uint8_t *buf, uint32_t limit)
{
    if (fd < 0)
        return (int)fd;
    uint32_t total = 0;
    int rc = 0;
    while (total < limit) {
        long n = pack_call(3, fd, (intptr_t)(buf + total), (intptr_t)(limit - total), 0, 0);
        if (n < 0) {
            rc = (int)n;
            break;
        }
        if (!n)
            break;
        total += (uint32_t)n;
    }
    if (fd > 2)
        CALL(6, fd, 0, 0);
    return rc ? rc : (int)total;
}

int zvc_read_file(const char *path, uint8_t *buf, uint32_t limit)
{
    long fd = pack_call(5, (intptr_t)path, ZVC_O_READ, 0, 0, 0);
    if (fd < 0)
        return (int)fd;
    return zvc_read_all(fd, buf, limit);
}

static void join_path(char *out, uint32_t cap, const char *dir, const char *name)
{
    uint32_t n = 0;
    while (dir[n] && n + 1 < cap) {
        out[n] = dir[n];
        ++n;
    }
    if (n && out[n - 1] != '/' && n + 1 < cap)
        out[n++] = '/';
    while (*name && n + 1 < cap)
        out[n++] = *name++;
    out[n] = 0;
}

static int ensure_dir(const char *path)
{
    int rc = (int)CALL(39, path, 0700, 0);
    return rc == -17 ? 0 : rc;
}

static int ensure_parent(const char *path)
{
    char p[ZVC_PACK_PATH_BYTES];
    uint32_t n = 0;
    while (path[n] && n + 1 < sizeof(p)) {
        p[n] = path[n];
        if (p[n] == '/' && n > 1) {
            p[n] = 0;
            int rc = ensure_dir(p);
            if (rc)
                return rc;
            p[n] = '/';
        }
        ++n;
    }
    return 0;
}

int zvc_sync_directory(const char *path)
{
    long fd = pack_call(5, (intptr_t)path, ZVC_O_DIRECTORY | O_NOFOLLOW, 0, 0, 0);
    if (fd < 0)
        return (int)fd;
    int rc = (int)CALL(118, fd, 0, 0);
    long sync = CALL(373, fd, 0, 0);
    if (!rc && sync && sync != -38)
        rc = (int)sync;
    CALL(6, fd, 0, 0);
    return rc;
}

int zvc_replace_file(const char *path, const char *tmp, const void *bytes,
                     uint32_t size)
{
    int rc = ensure_parent(path);
    if (rc)
        return rc;
    long fd = pack_call(5, (intptr_t)tmp, ZVC_O_WRITE, 0600, 0, 0);
    if (fd < 0)
        return (int)fd;
    const uint8_t *p = bytes;
    uint32_t done = 0;
    while (done < size) {
        long n = pack_call(4, fd, (intptr_t)(p + done), (intptr_t)(size - done), 0, 0);
        if (n <= 0) {
            rc = n < 0 ? (int)n : -5;
            break;
        }
        done += (uint32_t)n;
    }
    if (!rc)
        rc = (int)CALL(118, fd, 0, 0);
    CALL(6, fd, 0, 0);
    if (rc) {
        CALL(10, tmp, 0, 0);
        return rc;
    }
    rc = (int)CALL(38, tmp, path, 0);
    if (rc) {
        CALL(10, tmp, 0, 0);
        return rc;
    }
    char dir[ZVC_PACK_PATH_BYTES];
    uint32_t dn = 0;
    for (uint32_t i = 0; path[i] && i + 1 < sizeof(dir); i++) {
        dir[i] = path[i];
        if (path[i] == '/')
            dn = i;
    }
    dir[dn ? dn : 0] = 0;
    if (!dir[0])
        dir[0] = '/', dir[1] = 0;
    rc = zvc_sync_directory(dir);
    return rc;
}

int zvc_walk_dir(long dir, const char *skip,
                 int (*visit)(long, const char *, void *), void *arg)
{
    uint8_t buf[1024];
    for (;;) {
        long n = CALL(217, dir, buf, sizeof(buf));
        if (n < 0)
            return (int)n;
        if (!n)
            return 0;
        long off = 0;
        while (off + 19 <= n) {
            uint16_t reclen = (uint16_t)(buf[off + 16] | (buf[off + 17] << 8));
            if (reclen < 20 || off + reclen > n)
                return -5;
            const char *name = (const char *)(buf + off + 19);
            if (!same_name(name, ".") && !same_name(name, "..") &&
                !(skip && same_name(name, skip))) {
                int rc = visit(dir, name, arg);
                if (rc)
                    return rc;
            }
            off += reclen;
        }
    }
}

long zvc_open_relative(long dir, const char *name)
{
    return pack_call(322, dir, (intptr_t)name, ZVC_O_READ, 0, 0);
}

int zvc_read_pack(long dir, const char *name, uint8_t *buf)
{
    char file[ZVC_PACK_FILE_BYTES];
    uint32_t n = zvc_name_length(name);
    if (!zvc_pack_name_valid(name))
        return -22;
    zvc_copy(file, name, n);
    zvc_copy(file + n, ".bin", 5);
    long fd = zvc_open_relative(dir, file);
    if (fd < 0)
        return (int)fd;
    return zvc_read_all(fd, buf, BUNDLE_MAX);
}

int zvc_walk_packs(int (*visit)(long, const char *, void *), void *arg)
{
    ensure_parent(ZVC_PACK_DIR "/x");
    long dir = pack_call(5, (intptr_t)ZVC_PACK_DIR, ZVC_O_DIRECTORY | O_NOFOLLOW, 0, 0, 0);
    if (dir < 0)
        return dir == -2 ? 0 : (int)dir;
    int rc = zvc_walk_dir(dir, 0, visit, arg);
    CALL(6, dir, 0, 0);
    return rc;
}

int zvc_write_pack(const char *name, const void *bytes, uint32_t size)
{
    if (!zvc_pack_name_valid(name) || size < BUNDLE_HEADER + 4u ||
        size > BUNDLE_MAX)
        return -22;
    ensure_parent(ZVC_PACK_DIR "/x");
    char path[ZVC_PACK_PATH_BYTES], tmp[ZVC_PACK_PATH_BYTES], file[ZVC_PACK_FILE_BYTES];
    uint32_t n = zvc_name_length(name);
    zvc_copy(file, name, n);
    zvc_copy(file + n, ".bin", 5);
    join_path(path, sizeof(path), ZVC_PACK_DIR, file);
    zvc_copy(file + n, ".tmp", 5);
    join_path(tmp, sizeof(tmp), ZVC_PACK_DIR, file);
    int rc = zvc_replace_file(path, tmp, bytes, size);
    if (!rc)
        rc = zvc_sync_directory(ZVC_PACK_DIR);
    return rc;
}

int zvc_delete_pack(const char *name)
{
    if (!zvc_pack_name_valid(name))
        return -22;
    char path[ZVC_PACK_PATH_BYTES], file[ZVC_PACK_FILE_BYTES];
    uint32_t n = zvc_name_length(name);
    zvc_copy(file, name, n);
    zvc_copy(file + n, ".bin", 5);
    join_path(path, sizeof(path), ZVC_PACK_DIR, file);
    int rc = (int)CALL(10, path, 0, 0);
    return rc == -2 ? 0 : rc;
}

int zvc_validate_pack(const uint8_t *bytes, int size)
{
    if (!bytes || size < 0)
        return -22;
    ZvcBundleMeta meta;
    return zvc_parse_bundle_meta(bytes, size, &meta);
}

int zvc_prepare_pack(void)
{
    uint8_t *scratch = g_bundle_scratch;
    int rc = ensure_dir(ZVC_DATA_DIR);
    if (rc)
        return rc;
    rc = ensure_dir(ZVC_PACK_DIR);
    if (rc)
        return rc;
    char active[ZVC_PACK_NAME_BYTES];
    zvc_active_name(active);
    if (active[0]) {
        long dir = pack_call(5, (intptr_t)ZVC_PACK_DIR, ZVC_O_DIRECTORY | O_NOFOLLOW, 0, 0, 0);
        int ok = 0;
        if (dir >= 0) {
            ok = zvc_read_pack(dir, active, scratch) > 0;
            CALL(6, dir, 0, 0);
        }
        if (ok)
            return 0;
    }
    int size = zvc_read_file(ZVC_LOOK_PATH, scratch, BUNDLE_MAX);
    if (size == -2)
        return 0;
    if (size < (int)(BUNDLE_HEADER + 4u))
        return size < 0 ? size : 0;
    if (zvc_validate_pack(scratch, size))
        return 0;
    rc = zvc_write_pack("Default", scratch, (uint32_t)size);
    if (!rc)
        rc = zvc_write_active_name("Default");
    return rc;
}

int zvc_active_name(char *name)
{
    uint8_t raw[ZVC_PACK_NAME_BYTES];
    name[0] = 0;
    int n = zvc_read_file(ZVC_ACTIVE_PATH, raw, sizeof(raw) - 1u);
    if (n < 0)
        return 0;
    while (n > 0 && (raw[n - 1] == '\n' || raw[n - 1] == '\r' ||
                     raw[n - 1] == ' ' || raw[n - 1] == '\t'))
        --n;
    raw[n] = 0;
    if (!zvc_pack_name_valid((const char *)raw))
        return 0;
    zvc_copy(name, raw, (uint32_t)n + 1u);
    return n;
}

int zvc_write_active_name(const char *name)
{
    if (!zvc_pack_name_valid(name))
        return -22;
    uint32_t n = zvc_name_length(name);
    return zvc_replace_file(ZVC_ACTIVE_PATH, ZVC_ACTIVE_PATH ".tmp", name, n);
}

int zvc_clear_active_name(void)
{
    int rc = (int)CALL(10, ZVC_ACTIVE_PATH, 0, 0);
    return rc == -2 ? 0 : rc;
}

const char *zvc_current_pack_label(void)
{
    if (!current_name_loaded) {
        zvc_active_name(current_name);
        current_name_loaded = 1;
    }
    return current_name;
}

void zvc_view_from_meta(ZvcPackView *view, const ZvcBundleMeta *meta,
                        uint32_t fingerprint)
{
    zvc_zero(view, sizeof(*view));
    view->num_slots = meta->count + 1u;
    view->pack_fingerprint = fingerprint;
    for (uint32_t i = 0; i < BUNDLE_SLOTS; i++) {
        view->look_id[i] = meta->id[i];
        view->look_crc[i] = meta->recipe_crc[i];
        view->adjust[i] = meta->adjust[i];
        view->saved_adjust[i] = meta->adjust[i];
        view->sharpness[i] = ZVC_SHARPNESS_NATIVE;
        view->saved_sharpness[i] = ZVC_SHARPNESS_NATIVE;
    }
}

/* 只读打开活动包文件（调用方负责 close）；无活动包或名称非法/打不开返回负值。 */
long zvc_open_active_pack(void)
{
    char active[ZVC_PACK_NAME_BYTES];
    if (zvc_active_name(active) <= 0)
        return -2;
    char file[ZVC_PACK_FILE_BYTES];
    uint32_t n = zvc_name_length(active);
    zvc_copy(file, active, n);
    zvc_copy(file + n, ".bin", 5);
    long dir = pack_call(5, (intptr_t)ZVC_PACK_DIR, ZVC_O_DIRECTORY | O_NOFOLLOW, 0, 0, 0);
    if (dir < 0)
        return dir;
    long fd = zvc_open_relative(dir, file);
    CALL(6, dir, 0, 0);
    return fd;
}

/* 读活动包并解析为 meta/view；成功返回包字节数 (>0)，失败返回负错误。 */
int zvc_load_active_pack(ZvcPackView *view, ZvcBundleMeta *meta)
{
    char active[ZVC_PACK_NAME_BYTES];
    if (!view || !meta)
        return -22;
    if (zvc_active_name(active) <= 0)
        return -2;
    long dir = pack_call(5, (intptr_t)ZVC_PACK_DIR, ZVC_O_DIRECTORY | O_NOFOLLOW, 0, 0, 0);
    if (dir < 0)
        return (int)dir;
    int size = zvc_read_pack(dir, active, g_bundle_scratch);
    CALL(6, dir, 0, 0);
    if (size <= 0)
        return size ? size : -5;
    int rc = zvc_parse_bundle_meta(g_bundle_scratch, size, meta);
    if (rc)
        return rc;
    uint32_t fp = zvc_bundle_fingerprint(g_bundle_scratch);
    zvc_view_from_meta(view, meta, fp);
    return size;
}

static void adj_zero(ZvcAdjStore *s)
{
    zvc_zero(s, sizeof(*s));
    s->magic = ZVC_ADJ_MAGIC;
    s->version = ZVC_ADJ_VERSION;
}

static void adj_seal(ZvcAdjStore *s)
{
    s->magic = ZVC_ADJ_MAGIC;
    s->version = ZVC_ADJ_VERSION;
    s->crc32 = zvc_crc32(s, (uint32_t)(sizeof(*s) - sizeof(uint32_t)));
}

static int adj_load(ZvcAdjStore *s)
{
    int n = zvc_read_file(ZVC_ADJ_PATH, (uint8_t *)s, sizeof(*s));
    if (n < 0)
        return n;
    if (n != (int)sizeof(*s) || s->magic != ZVC_ADJ_MAGIC ||
        s->version != ZVC_ADJ_VERSION || s->count > ZVC_ADJ_MAX ||
        s->next >= ZVC_ADJ_MAX ||
        s->crc32 != zvc_crc32(s, (uint32_t)(sizeof(*s) - sizeof(uint32_t))))
        return -22;
    return 0;
}

static int adj_save(ZvcAdjStore *s)
{
    adj_seal(s);
    return zvc_replace_file(ZVC_ADJ_PATH, ZVC_ADJ_TMP, s, sizeof(*s));
}

static int adj_find(const ZvcAdjStore *s, uint32_t crc)
{
    for (uint32_t i = 0; i < s->count; i++)
        if (s->rec[i].recipe_crc == crc)
            return (int)i;
    return -1;
}

static void adj_put(ZvcAdjStore *s, uint32_t crc, ZvcLookAdjust a, int8_t sharp)
{
    if (!crc)
        return;
    int idx = adj_find(s, crc);
    if (idx < 0) {
        if (s->count < ZVC_ADJ_MAX) {
            idx = (int)s->count++;
            s->next = s->count % ZVC_ADJ_MAX;
        } else {
            idx = (int)s->next;
            s->next = (s->next + 1u) % ZVC_ADJ_MAX;
        }
    }
    s->rec[idx].recipe_crc = crc;
    s->rec[idx].adjust = a;
    s->rec[idx].sharpness = sharp;
    s->rec[idx].pad = 0;
}

int zvc_restore_adjustments(ZvcPackView *view, uint32_t legacy_matches, int touch)
{
    (void)touch;
    for (uint32_t i = 0; i < view->num_slots && i < BUNDLE_SLOTS; i++) {
        view->saved_adjust[i] = view->adjust[i];
        view->saved_sharpness[i] = view->sharpness[i];
    }
    ZvcAdjStore store;
    int rc = adj_load(&store);
    if (rc)
        return rc == -2 ? 0 : rc;
    int matched = 0;
    for (uint32_t i = 1; i < view->num_slots && i < BUNDLE_SLOTS; i++) {
        if (legacy_matches & (1u << i))
            continue;
        int idx = adj_find(&store, view->look_crc[i]);
        if (idx < 0)
            continue;
        const ZvcAdjRecord *r = &store.rec[idx];
        if (!zvc_adjust_valid(r->adjust) || !zvc_sharpness_valid(r->sharpness))
            continue;
        view->adjust[i] = r->adjust;
        view->sharpness[i] = r->sharpness;
        view->saved_adjust[i] = r->adjust;
        view->saved_sharpness[i] = r->sharpness;
        matched++;
    }
    return matched;
}

static int sel_load(ZvcPackSel *sel)
{
    int n = zvc_read_file(ZVC_SEL_PATH, (uint8_t *)sel, sizeof(*sel));
    if (n < 0)
        return n;
    if (n != (int)sizeof(*sel) || sel->magic != ZVC_SEL_MAGIC ||
        sel->version != ZVC_SEL_VERSION ||
        sel->crc32 != zvc_crc32(sel, (uint32_t)(sizeof(*sel) - sizeof(uint32_t))))
        return -22;
    return 0;
}

static int sel_save(uint32_t fingerprint, uint32_t selected)
{
    ZvcPackSel s = {ZVC_SEL_MAGIC, ZVC_SEL_VERSION, fingerprint, selected, 0};
    s.crc32 = zvc_crc32(&s, (uint32_t)(sizeof(s) - sizeof(uint32_t)));
    return zvc_replace_file(ZVC_SEL_PATH, ZVC_SEL_TMP, &s, sizeof(s));
}

int zvc_remember_adjustments(const ZvcPackView *view, uint32_t selected)
{
    ZvcAdjStore store;
    if (adj_load(&store))
        adj_zero(&store);
    for (uint32_t i = 1; i < view->num_slots && i < BUNDLE_SLOTS; i++) {
        if (!view->look_crc[i] || !zvc_adjust_valid(view->adjust[i]) ||
            !zvc_sharpness_valid(view->sharpness[i]))
            continue;
        adj_put(&store, view->look_crc[i], view->adjust[i], view->sharpness[i]);
    }
    int rc = adj_save(&store);
    if (!rc && view->pack_fingerprint)
        rc = sel_save(view->pack_fingerprint, selected);
    return rc;
}

int zvc_recall_pack_selection(const ZvcPackView *view)
{
    ZvcPackSel sel;
    if (sel_load(&sel))
        return 0;
    if (sel.fingerprint != view->pack_fingerprint || sel.sel >= view->num_slots)
        return 0;
    return (int)sel.sel;
}

int zvc_remember_pack_selection(const ZvcPackView *view)
{
    if (!view->pack_fingerprint)
        return -22;
    return sel_save(view->pack_fingerprint, view->saved_sel);
}

int zvc_remember_pack_switch(const ZvcPackView *old, const ZvcPackView *now)
{
    if (!old || !now || !old->pack_fingerprint ||
        old->pack_fingerprint == now->pack_fingerprint)
        return 0;
    ZvcAdjStore store;
    if (adj_load(&store))
        adj_zero(&store);
    for (uint32_t i = 1; i < old->num_slots && i < BUNDLE_SLOTS; i++) {
        if (!old->look_crc[i] || !zvc_adjust_valid(old->saved_adjust[i]) ||
            !zvc_sharpness_valid(old->saved_sharpness[i]))
            continue;
        adj_put(&store, old->look_crc[i], old->saved_adjust[i],
                old->saved_sharpness[i]);
    }
    int rc = adj_save(&store);
    if (!rc)
        rc = sel_save(old->pack_fingerprint, old->saved_sel);
    return rc;
}

/* 旧 A7C zvc.cfg v1 迁移：仅当 look_adj.bin 不存在时执行一次。 */
int zvc_migrate_legacy_cfg(ZvcPackView *view)
{
    ZvcAdjStore store;
    if (!adj_load(&store))
        return 0;
    ZvcConfigState cfg;
    int n = zvc_read_file(ZVC_CFG_PATH, (uint8_t *)&cfg, sizeof(cfg));
    if (n < 0)
        return n;
    if (n != (int)sizeof(cfg) || !zvc_cfg_valid(&cfg))
        return -22;
    adj_zero(&store);
    int matched = 0;
    for (uint32_t j = 0; j < cfg.count && j < ZVC_CFG_SLOTS; j++) {
        int slot = -1;
        if (cfg.looks[j].id != 0) {
            for (uint32_t i = 1; i < view->num_slots && i < BUNDLE_SLOTS; i++)
                if (view->look_id[i] == cfg.looks[j].id) {
                    slot = (int)i;
                    break;
                }
        } else if (j < view->num_slots) {
            slot = (int)j;
        }
        if (slot <= 0 || !zvc_adjust_valid(cfg.looks[j].adjust))
            continue;
        int8_t sharp = cfg.sharpness[j];
        if (!zvc_sharpness_valid(sharp))
            sharp = ZVC_SHARPNESS_NATIVE;
        adj_put(&store, view->look_crc[slot], cfg.looks[j].adjust, sharp);
        view->adjust[slot] = cfg.looks[j].adjust;
        view->saved_adjust[slot] = cfg.looks[j].adjust;
        view->sharpness[slot] = sharp;
        view->saved_sharpness[slot] = sharp;
        matched++;
    }
    if (matched && view->pack_fingerprint)
        sel_save(view->pack_fingerprint, cfg.sel_slot < view->num_slots ? cfg.sel_slot : 0);
    if (matched)
        adj_save(&store);
    zvc_zero(&cfg, sizeof(cfg));
    return matched;
}
