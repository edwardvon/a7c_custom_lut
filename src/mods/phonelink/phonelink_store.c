/* LUTMGR 包库与管理操作（经 v7 通用 FS/SD/MEM 服务）。
 *
 * 存储布局（docs/40-UI与菜单/46 §3.3、§4）：
 *   B:/7CM/LUTS/<name>.bin        SD 包库
 *   /setting/a7c/packs/<name>.bin 机身缓存
 *   /setting/a7c/import/<name>.bin 收件箱（Wi-Fi/USB 暂存）
 *   /setting/a7c/look.conf        唯一对外契约：单行活动 look 包设备路径
 * 本文件不接触 FL4、不共享运行期状态。
 */
#include <stddef.h>
#include "phonelink_internal.h"
#include "look_bundle.h"

typedef uint8_t u8;
typedef uint32_t u32;
typedef int32_t i32;

#define MGR_FS_OK 0
#define MGR_IMPORT_FULL (-122)
#define MGR_IMPORT_IO   (-117)

#define MGR_DIR_PACKS "/setting/a7c/packs"
#define MGR_DIR_IMPORT "/setting/a7c/import"
#define MGR_CONF_PATH "/setting/a7c/look.conf"
#define MGR_CONF_TMP "/setting/a7c/look.conf.tmp"
#define MGR_SD_DIR "B:/7CM/LUTS"

static const A7cUiFsV2Vt *g_fs;
static const A7cUiSdVt *g_sd;
static const A7cUiMemVt *g_mem;
static A7cPackInfo g_scan[A7C_PACK_LIMIT];
static ZvcBundleMeta g_meta;

static int mgr_services(void)
{
    if (g_fs && g_sd && g_mem)
        return 0;
    const A7cUiService *s;
    s = a7c_ui_service_get(A7C_UI_SVC_FS, 2u);
    if (!s || s->version < 2u || s->size < A7C_UI_SVC_SIZE || !s->vt)
        return -1;
    g_fs = (const A7cUiFsV2Vt *)s->vt;
    s = a7c_ui_service_get(A7C_UI_SVC_SD, 1u);
    if (!s || s->version < 1u || s->size < A7C_UI_SVC_SIZE || !s->vt)
        return -1;
    g_sd = (const A7cUiSdVt *)s->vt;
    s = a7c_ui_service_get(A7C_UI_SVC_MEM, 1u);
    if (!s || s->version < 1u || s->size < A7C_UI_SVC_SIZE || !s->vt)
        return -1;
    g_mem = (const A7cUiMemVt *)s->vt;
    return 0;
}

static void zbd(void *p, u32 n)
{
    u8 *d = (u8 *)p;
    for (u32 i = 0; i < n; i++)
        d[i] = 0;
}

static void zcp(void *d, const void *s, u32 n)
{
    u8 *a = (u8 *)d;
    const u8 *b = (const u8 *)s;
    for (u32 i = 0; i < n; i++)
        a[i] = b[i];
}

static u32 slen(const char *s)
{
    u32 n = 0;
    while (s && s[n])
        n++;
    return n;
}

static int seq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static char upc(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static int eqci(const char *a, const char *b)
{
    while (*a && *b) {
        if (upc(*a) != upc(*b))
            return 0;
        ++a;
        ++b;
    }
    return *a == 0 && *b == 0;
}

static int stci(const char *s, const char *p)
{
    while (*p) {
        if (upc(*s) != upc(*p))
            return 0;
        ++s;
        ++p;
    }
    return 1;
}

/* 短码表（与 pack_store.c 同一规则；parse_bundle_meta 需要）。 */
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
        if (eqci(look_id, key)) {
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
        if (stci(s, pref)) {
            s += len;
            break;
        }
    }
    char buf[5] = {0, 0, 0, 0, 0};
    unsigned n = 0;
    for (const char *p = s; *p && n < 4u; ++p) {
        char c = upc(*p);
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '+')
            buf[n++] = c;
    }
    if (n >= 2u)
        for (unsigned i = 0; i < 5u; ++i)
            out[i] = buf[i];
}

/* ---------------- 名称/路径工具 ---------------- */
static int name_ok(const char *name)
{
    if (!name || !*name || name[0] == '.')
        return 0;
    u32 n = slen(name);
    if (!n || n > 56u) /* 保证 look.conf 路径（<=80 B）与沙箱上限 */
        return 0;
    for (u32 i = 0; i < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20u || c == 0x7fu || c == '/' || c == '\\')
            return 0;
    }
    return 1;
}

static int name_cmp(const char *a, const char *b)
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
            u32 la = (u32)(sa - a), lb = (u32)(sb - b);
            if (la != lb)
                return la < lb ? -1 : 1;
            for (u32 i = 0; i < la; i++)
                if (a[i] != b[i])
                    return (u8)a[i] < (u8)b[i] ? -1 : 1;
            a = sa;
            b = sb;
            continue;
        }
        if ((u8)*a != (u8)*b)
            return (u8)*a < (u8)*b ? -1 : 1;
        ++a;
        ++b;
    }
    if (*a)
        return 1;
    if (*b)
        return -1;
    return 0;
}

static int append(char *dst, u32 cap, u32 *pos, const char *s)
{
    u32 n = slen(s);
    if (*pos + n >= cap)
        return 0;
    for (u32 i = 0; i < n; i++)
        dst[*pos + i] = s[i];
    *pos += n;
    dst[*pos] = 0;
    return 1;
}

static int path_join2(char *dst, u32 cap, const char *dir, const char *a,
                      const char *b, const char *ext)
{
    u32 p = 0u;
    dst[0] = 0;
    if (!append(dst, cap, &p, dir) || !append(dst, cap, &p, "/") ||
        !append(dst, cap, &p, a))
        return -1;
    if (b && !append(dst, cap, &p, b))
        return -1;
    if (ext && !append(dst, cap, &p, ext))
        return -1;
    return 0;
}

static int sd_read_file(const char *path, u8 *buf, u32 cap, u32 *out_len);
static int has_bin_ext(const char *nm);
static int stem_of(const char *nm, char *out, u32 cap);

static void path_copy(char *dst, u32 cap, const char *src)
{
    u32 i = 0u;
    if (!dst || !cap)
        return;
    if (src) {
        while (src[i] && i + 1u < cap) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = 0;
}

static int sd_path(const char *name, char *out, u32 cap)
{
    return path_join2(out, cap, MGR_SD_DIR, name, ".bin", 0);
}

static int sd_entry_path(const char *entry_name, char *out, u32 cap)
{
    return path_join2(out, cap, MGR_SD_DIR, entry_name, 0, 0);
}

/* 按目录实际项名解析 SD 包路径（Fsys 大小写敏感，8.3 名常为大写 .BIN）。 */
static int sd_resolve_entry(const char *name, char *out, u32 cap)
{
    if (!g_sd->mounted || !g_sd->mounted() || !g_sd->list || !out || !cap)
        return -1;
    static A7cUiSdEnt ents[A7C_UI_SD_MAX_LIST];
    u32 n = 0u;
    if (g_sd->list(MGR_SD_DIR, ents, A7C_UI_SD_MAX_LIST, &n) != A7C_UI_SD_OK)
        return -1;
    if (n > A7C_UI_SD_MAX_LIST)
        n = A7C_UI_SD_MAX_LIST;
    for (u32 i = 0; i < n; i++) {
        if (ents[i].is_dir || !has_bin_ext(ents[i].name))
            continue;
        char stem[96];
        if (stem_of(ents[i].name, stem, sizeof(stem)) != 0)
            continue;
        if (!seq(stem, name))
            continue;
        if (sd_entry_path(ents[i].name, out, cap) == 0)
            return 0;
    }
    return -1;
}

static int sd_read_by_name(const char *name, u8 *dst, u32 cap, u32 *out_len,
                           char *out_path, u32 out_path_cap)
{
    char path[192];
    if (out_path && out_path_cap)
        out_path[0] = 0;
    if (sd_resolve_entry(name, path, sizeof(path)) == 0 &&
        sd_read_file(path, dst, cap, out_len) == 0 && *out_len > 0u) {
        path_copy(out_path, out_path_cap, path);
        return 0;
    }
    if (sd_path(name, path, sizeof(path)) == 0 &&
        sd_read_file(path, dst, cap, out_len) == 0 && *out_len > 0u) {
        path_copy(out_path, out_path_cap, path);
        return 0;
    }
    if (path_join2(path, sizeof(path), MGR_SD_DIR, name, ".BIN", 0) == 0 &&
        sd_read_file(path, dst, cap, out_len) == 0 && *out_len > 0u) {
        path_copy(out_path, out_path_cap, path);
        return 0;
    }
    return -1;
}

static int cache_path(const char *name, char *out, u32 cap)
{
    return path_join2(out, cap, MGR_DIR_PACKS, name, ".bin", 0);
}

static int inbox_path(const char *name, char *out, u32 cap)
{
    return path_join2(out, cap, MGR_DIR_IMPORT, name, ".bin", 0);
}

static int has_bin_ext(const char *nm)
{
    u32 n = slen(nm);
    if (n <= 4u || n >= A7C_UI_SD_MAX_NAME)
        return 0;
    return nm[n - 4u] == '.' && upc(nm[n - 3u]) == 'B' &&
           upc(nm[n - 2u]) == 'I' && upc(nm[n - 1u]) == 'N';
}

static int stem_of(const char *nm, char *out, u32 cap)
{
    u32 n = slen(nm);
    if (n <= 4u)
        return -1;
    u32 s = n - 4u;
    if (s >= cap)
        return -1;
    for (u32 i = 0; i < s; i++)
        out[i] = nm[i];
    out[s] = 0;
    return name_ok(out) ? 0 : -1;
}

/* ---------------- 文件原语 ---------------- */
static int fs_read_file(const char *path, u8 *buf, u32 cap, u32 *out_len)
{
    u32 off = 0u;
    if (out_len)
        *out_len = 0u;
    while (off < cap) {
        u32 want = cap - off;
        u32 got = 0u;
        if (want > A7C_UI_FS_MAX_READ)
            want = A7C_UI_FS_MAX_READ;
        i32 rc = g_fs->read(path, off, buf + off, want, &got);
        if (rc != MGR_FS_OK)
            return rc;
        off += got;
        if (got == 0u)
            break;
    }
    if (out_len)
        *out_len = off;
    return MGR_FS_OK;
}

static int fs_exists(const char *path, u32 *size)
{
    A7cUiFsStat st;
    if (size)
        *size = 0u;
    if (!g_fs->stat)
        return 0;
    if (g_fs->stat(path, &st) != MGR_FS_OK)
        return 0;
    if (st.is_dir)
        return 0;
    if (size)
        *size = st.size;
    return 1;
}

static int sd_read_file(const char *path, u8 *buf, u32 cap, u32 *out_len)
{
    if (!g_sd->mounted || !g_sd->mounted())
        return A7C_UI_SD_ERR_NOTMOUNT;
    if (!g_sd->read)
        return A7C_UI_SD_ERR_ARG;
    return g_sd->read(path, 0u, buf, cap, out_len);
}

/* 读取指定名称的包：SD 优先，其次缓存，再次收件箱。source: 1 SD / 2 缓存 / 3 收件箱。
 * 成功时 src_path 返回实际命中的设备路径（供 look.conf 写入真实大小写路径）。 */
static int read_pack(const char *name, u8 *dst, u32 cap, u32 *out_len,
                     int *source, char *src_path, u32 src_path_cap,
                     int inbox_first)
{
    char path[192];
    *out_len = 0u;
    if (source)
        *source = 0;
    if (src_path && src_path_cap)
        src_path[0] = 0;
    if (sd_read_by_name(name, dst, cap, out_len, path, sizeof(path)) == 0) {
        if (source)
            *source = 1;
        path_copy(src_path, src_path_cap, path);
        return 0;
    }
    if (inbox_first && inbox_path(name, path, sizeof(path)) == 0 &&
        fs_read_file(path, dst, cap, out_len) == MGR_FS_OK && *out_len > 0u) {
        if (source)
            *source = 3;
        path_copy(src_path, src_path_cap, path);
        return 0;
    }
    if (cache_path(name, path, sizeof(path)) == 0 &&
        fs_read_file(path, dst, cap, out_len) == MGR_FS_OK && *out_len > 0u) {
        if (source)
            *source = 2;
        path_copy(src_path, src_path_cap, path);
        return 0;
    }
    if (!inbox_first && inbox_path(name, path, sizeof(path)) == 0 &&
        fs_read_file(path, dst, cap, out_len) == MGR_FS_OK && *out_len > 0u) {
        if (source)
            *source = 3;
        path_copy(src_path, src_path_cap, path);
        return 0;
    }
    return -1;
}

/* ---------------- look.conf 契约 ---------------- */
static int conf_read_path(char *out, u32 cap)
{
    u8 raw[160];
    u32 n = 0u;
    out[0] = 0;
    if (fs_read_file(MGR_CONF_PATH, raw, sizeof(raw), &n) != MGR_FS_OK ||
        n == 0u)
        return -1;
    while (n > 0u && (raw[n - 1u] == '\n' || raw[n - 1u] == '\r' ||
                      raw[n - 1u] == ' ' || raw[n - 1u] == '\t'))
        --n;
    u32 s = 0u;
    while (s < n && (raw[s] == ' ' || raw[s] == '\t'))
        ++s;
    n -= s;
    if (n == 0u || n >= cap || n > 80u)
        return -1;
    for (u32 i = 0; i < n; i++) {
        unsigned char c = raw[s + i];
        if (c < 0x20u || c == 0x7fu)
            return -1;
        out[i] = (char)c;
    }
    out[n] = 0;
    return 0;
}

static int conf_write_path(const char *path)
{
    char line[96];
    u32 n = 0u;
    if (path && path[0]) {
        u32 l = slen(path);
        if (l == 0u || l > 80u)
            return -1;
        for (u32 i = 0; i < l; i++)
            line[i] = path[i];
        line[l] = '\n';
        n = l + 1u;
    }
    if (!g_fs->replace)
        return -1;
    return g_fs->replace(MGR_CONF_PATH, MGR_CONF_TMP, line, n);
}

static void basename_noext(const char *path, char *out, u32 cap)
{
    out[0] = 0;
    if (!path || !path[0])
        return;
    u32 n = slen(path);
    u32 s = 0u;
    for (u32 i = 0; i < n; i++)
        if (path[i] == '/')
            s = i + 1u;
    u32 e = n;
    if (e >= s + 4u && path[e - 4u] == '.' &&
        upc(path[e - 3u]) == 'B' && upc(path[e - 2u]) == 'I' &&
        upc(path[e - 1u]) == 'N')
        e -= 4u;
    u32 l = e - s;
    if (l >= cap)
        l = cap - 1u;
    for (u32 i = 0; i < l; i++)
        out[i] = path[s + i];
    out[l] = 0;
}

/* ---------------- 列表 ---------------- */
static int info_insert(A7cPackInfo *out, u32 *count, u32 cap, const char *name,
                       u32 size, u32 looks)
{
    if (!name_ok(name))
        return -1;
    for (u32 i = 0; i < *count; i++)
        if (seq(name, out[i].name))
            return 0;
    if (*count >= cap)
        return -1;
    u32 pos = *count;
    while (pos > 0u && name_cmp(name, out[pos - 1u].name) < 0)
        --pos;
    for (u32 i = *count; i > pos; i--)
        out[i] = out[i - 1u];
    A7cPackInfo *it = &out[pos];
    zbd(it, (u32)sizeof(*it));
    u32 n = slen(name);
    if (n >= A7C_PACK_NAME_BYTES)
        n = A7C_PACK_NAME_BYTES - 1u;
    for (u32 i = 0; i < n; i++)
        it->name[i] = name[i];
    it->name[n] = 0;
    it->size = size;
    it->looks = looks;
    it->flags = 0u;
    (*count)++;
    return 1;
}

static int parse_meta_name(const uint8_t *bytes, u32 len, uint32_t *looks_out)
{
    if (zvc_parse_bundle_meta(bytes, (int)len, &g_meta) != 0)
        return -1;
    if (looks_out)
        *looks_out = g_meta.count;
    return 0;
}

int32_t mgr_list_packs(A7cPackInfo *out, uint32_t cap, char *active,
                       uint32_t active_cap)
{
    if ((!out && cap) || !active)
        return -22;
    if (mgr_services() != 0)
        return -1;
    if (cap > A7C_PACK_LIMIT)
        cap = A7C_PACK_LIMIT;
    u32 count = 0u;
    char act_path[96];
    char act_name[64]; /* name_ok 上限 56 字符，活动名不能被截断 */
    if (conf_read_path(act_path, sizeof(act_path)) == 0)
        basename_noext(act_path, act_name, sizeof(act_name));
    else
        act_name[0] = 0;

    if (!g_mem->workspace_alloc || !g_mem->workspace_free)
        return -12;
    u8 *ws = (u8 *)g_mem->workspace_alloc(BUNDLE_MAX);
    if (!ws)
        return -12;

    /* 1) SD 包库 */
    if (g_sd->mounted && g_sd->mounted() && g_sd->list) {
        static A7cUiSdEnt ents[A7C_UI_SD_MAX_LIST];
        u32 n = 0u;
        if (g_sd->list(MGR_SD_DIR, ents, A7C_UI_SD_MAX_LIST, &n) ==
            A7C_UI_SD_OK) {
            for (u32 i = 0; i < n; i++) {
                if (ents[i].is_dir || !has_bin_ext(ents[i].name))
                    continue;
                char stem[96];
                if (stem_of(ents[i].name, stem, sizeof(stem)) != 0)
                    continue;
                char path[192];
                u32 len = 0u, looks = 0u;
                if (sd_entry_path(ents[i].name, path, sizeof(path)) != 0)
                    continue;
                if (sd_read_file(path, ws, BUNDLE_MAX, &len) != 0)
                    continue;
                if (parse_meta_name(ws, len, &looks) != 0)
                    continue;
                info_insert(out, &count, cap, stem, len, looks);
            }
        }
    }
    /* 2) 机身缓存（与 SD 重名时 SD 优先） */
    if (g_fs->list) {
        static A7cUiFsEnt fents[A7C_UI_FS_MAX_LIST];
        u32 n = 0u;
        if (g_fs->list(MGR_DIR_PACKS, fents, A7C_UI_FS_MAX_LIST, &n) ==
            MGR_FS_OK) {
            for (u32 i = 0; i < n; i++) {
                if (fents[i].is_dir || !has_bin_ext(fents[i].name))
                    continue;
                char stem[96];
                if (stem_of(fents[i].name, stem, sizeof(stem)) != 0)
                    continue;
                char path[192];
                u32 len = 0u, looks = 0u;
                if (path_join2(path, sizeof(path), MGR_DIR_PACKS,
                               fents[i].name, 0, 0) != 0)
                    continue;
                if (fs_read_file(path, ws, BUNDLE_MAX, &len) != MGR_FS_OK)
                    continue;
                if (parse_meta_name(ws, len, &looks) != 0)
                    continue;
                info_insert(out, &count, cap, stem, len, looks);
            }
        }
    }
    g_mem->workspace_free(ws, BUNDLE_MAX);

    for (u32 i = 0; i < count; i++)
        if (act_name[0] && seq(out[i].name, act_name))
            out[i].flags |= 1u;
    if (active && active_cap) {
        u32 l = slen(act_name);
        if (l >= active_cap)
            l = active_cap - 1u;
        for (u32 i = 0; i < l; i++)
            active[i] = act_name[i];
        active[l] = 0;
    }
    return (int32_t)count;
}

int32_t mgr_list_imports(A7cPackInfo *out, uint32_t cap, uint32_t *out_count)
{
    if (!out_count || (!out && cap))
        return -22;
    *out_count = 0u;
    if (mgr_services() != 0)
        return -1;
    if (cap > A7C_PACK_LIMIT)
        cap = A7C_PACK_LIMIT;
    u32 count = 0u;
    int full = 0;
    if (g_sd->mounted && g_sd->mounted() && g_sd->list) {
        static A7cUiSdEnt ents[A7C_UI_SD_MAX_LIST];
        u32 n = 0u;
        if (g_sd->list(MGR_SD_DIR, ents, A7C_UI_SD_MAX_LIST, &n) ==
            A7C_UI_SD_OK) {
            for (u32 i = 0; i < n; i++) {
                if (ents[i].is_dir || !has_bin_ext(ents[i].name))
                    continue;
                char stem[96];
                if (stem_of(ents[i].name, stem, sizeof(stem)) != 0)
                    continue;
                if (info_insert(out, &count, cap, stem, ents[i].size, 0u) < 0)
                    full = 1;
            }
        }
    }
    if (g_fs->list) {
        static A7cUiFsEnt fents[A7C_UI_FS_MAX_LIST];
        u32 n = 0u;
        if (g_fs->list(MGR_DIR_IMPORT, fents, A7C_UI_FS_MAX_LIST, &n) ==
            MGR_FS_OK) {
            for (u32 i = 0; i < n; i++) {
                if (fents[i].is_dir || !has_bin_ext(fents[i].name))
                    continue;
                char stem[96];
                if (stem_of(fents[i].name, stem, sizeof(stem)) != 0)
                    continue;
                if (info_insert(out, &count, cap, stem, fents[i].size, 0u) < 0)
                    full = 1;
            }
        }
    }
    *out_count = count;
    return full ? -28 : (int32_t)count;
}

/* ---------------- 切换/导入/删除 ---------------- */
int32_t mgr_activate(const char *name)
{
    if (!name_ok(name))
        return -22;
    if (mgr_services() != 0)
        return -1;
    if (!g_mem->workspace_alloc || !g_mem->workspace_free)
        return -12;
    u8 *ws = (u8 *)g_mem->workspace_alloc(BUNDLE_MAX);
    if (!ws)
        return -12;
    u32 len = 0u;
    int source = 0;
    char src_path[192];
    int rc = read_pack(name, ws, BUNDLE_MAX, &len, &source,
                       src_path, sizeof(src_path), 0);
    if (rc != 0 || parse_meta_name(ws, len, 0) != 0) {
        g_mem->workspace_free(ws, BUNDLE_MAX);
        return -1;
    }
    char path[192];
    if (source == 1) {
        if (src_path[0])
            path_copy(path, (u32)sizeof(path), src_path);
        else if (sd_path(name, path, sizeof(path)) != 0) {
            g_mem->workspace_free(ws, BUNDLE_MAX);
            return -1;
        }
    } else if (source == 2) {
        if (src_path[0])
            path_copy(path, (u32)sizeof(path), src_path);
        else if (cache_path(name, path, sizeof(path)) != 0) {
            g_mem->workspace_free(ws, BUNDLE_MAX);
            return -1;
        }
    } else {
        /* 收件箱条目：先落缓存再切换 */
        if (cache_path(name, path, sizeof(path)) != 0 ||
            !g_fs->replace) {
            g_mem->workspace_free(ws, BUNDLE_MAX);
            return -1;
        }
        char tmp[192];
        if (path_join2(tmp, sizeof(tmp), MGR_DIR_PACKS, name, ".tmp", 0) != 0 ||
            g_fs->replace(path, tmp, ws, len) != MGR_FS_OK) {
            g_mem->workspace_free(ws, BUNDLE_MAX);
            return MGR_IMPORT_IO;
        }
    }
    g_mem->workspace_free(ws, BUNDLE_MAX);
    if (conf_write_path(path) != MGR_FS_OK)
        return MGR_IMPORT_IO;
    if (source == 3) {
        char ipath[192];
        if (inbox_path(name, ipath, sizeof(ipath)) == 0)
            (void)g_fs->remove(ipath);
    }
    return 0;
}

int32_t mgr_import_one(const char *name)
{
    if (!name_ok(name))
        return -22;
    if (mgr_services() != 0)
        return -1;
    if (!g_mem->workspace_alloc || !g_mem->workspace_free || !g_fs->replace)
        return -12;
    /* 工作区：current + prior 两个包缓冲 */
    u8 *ws = (u8 *)g_mem->workspace_alloc(2u * BUNDLE_MAX);
    if (!ws)
        return -12;
    u8 *cur = ws;
    u8 *prior = ws + BUNDLE_MAX;
    u32 len = 0u;
    int source = 0;
    char src_path[192];
    /* 导入来源优先 SD，其次收件箱（即使缓存已有同名旧包），最后缓存。 */
    if (read_pack(name, cur, BUNDLE_MAX, &len, &source,
                  src_path, sizeof(src_path), 1) != 0 ||
        parse_meta_name(cur, len, 0) != 0) {
        g_mem->workspace_free(ws, 2u * BUNDLE_MAX);
        return -1;
    }
    /* 18 包上限：新名字且已满则拒绝 */
    char cpath[192];
    if (cache_path(name, cpath, sizeof(cpath)) != 0) {
        g_mem->workspace_free(ws, 2u * BUNDLE_MAX);
        return -1;
    }
    u32 psize = 0u;
    int had_cache = fs_exists(cpath, &psize);
    u32 prior_len = 0u;
    if (had_cache) {
        if (fs_read_file(cpath, prior, BUNDLE_MAX, &prior_len) != MGR_FS_OK ||
            prior_len != psize) {
            /* 旧缓存无法完整备份：拒绝覆盖，避免失败回滚写坏旧文件。 */
            g_mem->workspace_free(ws, 2u * BUNDLE_MAX);
            return MGR_IMPORT_IO;
        }
    }

    char active[256];
    int32_t np = mgr_list_packs(g_scan, A7C_PACK_LIMIT, active, sizeof(active));
    if (np < 0)
        np = 0;
    int found = 0;
    for (int32_t i = 0; i < np; i++) {
        if (seq(g_scan[i].name, name)) {
            found = 1;
            break;
        }
    }
    if (!found && np >= (int32_t)A7C_PACK_LIMIT) {
        g_mem->workspace_free(ws, 2u * BUNDLE_MAX);
        return MGR_IMPORT_FULL;
    }
    /* 写入机身缓存（原子替换）；失败不改旧文件 */
    char ctmp[192];
    if (path_join2(ctmp, sizeof(ctmp), MGR_DIR_PACKS, name, ".tmp", 0) != 0 ||
        g_fs->replace(cpath, ctmp, cur, len) != MGR_FS_OK) {
        g_mem->workspace_free(ws, 2u * BUNDLE_MAX);
        return MGR_IMPORT_IO;
    }
    /* 更新 look.conf：SD 来源指向 SD 路径，其余指向缓存路径 */
    char target[192];
    if (source == 1) {
        if (src_path[0])
            path_copy(target, (u32)sizeof(target), src_path);
        else if (sd_path(name, target, sizeof(target)) != 0)
            target[0] = 0;
    } else if (cache_path(name, target, sizeof(target)) != 0) {
        target[0] = 0;
    }
    if (!target[0] || conf_write_path(target) != MGR_FS_OK) {
        /* 回滚缓存 */
        if (had_cache)
            (void)g_fs->replace(cpath, ctmp, prior, prior_len);
        else
            (void)g_fs->remove(cpath);
        g_mem->workspace_free(ws, 2u * BUNDLE_MAX);
        return MGR_IMPORT_IO;
    }
    if (source == 3) {
        char ipath[192];
        if (inbox_path(name, ipath, sizeof(ipath)) == 0)
            (void)g_fs->remove(ipath);
    }
    g_mem->workspace_free(ws, 2u * BUNDLE_MAX);
    return 0;
}

/* ---------------- Web 管理复用入口 ---------------- */
const A7cUiFsV2Vt *mgr_fs_vt(void)
{
    return mgr_services() == 0 ? g_fs : 0;
}

const A7cUiSdVt *mgr_sd_vt(void)
{
    return mgr_services() == 0 ? g_sd : 0;
}

const A7cUiMemVt *mgr_mem_vt(void)
{
    return mgr_services() == 0 ? g_mem : 0;
}

int32_t mgr_name_check(const char *name)
{
    return name_ok(name) ? 0 : -22;
}

int32_t mgr_active_name(char *out, uint32_t cap)
{
    if (!out || !cap)
        return -22;
    out[0] = 0;
    if (mgr_services() != 0)
        return -1;
    char path[96];
    if (conf_read_path(path, sizeof(path)) != 0)
        return 0;
    basename_noext(path, out, cap);
    return 0;
}

int32_t mgr_delete(const char *name, int32_t *out_fallback)
{
    if (out_fallback)
        *out_fallback = 0;
    if (!name_ok(name))
        return -22;
    if (mgr_services() != 0)
        return -1;
    char act_path[96];
    char act_name[64]; /* name_ok 上限 56 字符，活动名不能被截断 */
    if (conf_read_path(act_path, sizeof(act_path)) == 0)
        basename_noext(act_path, act_name, sizeof(act_name));
    else
        act_name[0] = 0;
    int was_active = seq(act_name, name);

    char path[192];
    int removed_sd = 0;
    if (g_sd->mounted && g_sd->mounted() && g_sd->remove) {
        if (sd_resolve_entry(name, path, sizeof(path)) == 0) {
            i32 rc = g_sd->remove(path);
            if (rc == A7C_UI_SD_OK) {
                removed_sd = 1;
            } else if (rc != A7C_UI_SD_ERR_NOTFOUND) {
                return MGR_IMPORT_IO;
            }
        }
        if (!removed_sd) {
            const char *exts[2] = { ".bin", ".BIN" };
            for (u32 k = 0; k < 2u && !removed_sd; k++) {
                if (path_join2(path, sizeof(path), MGR_SD_DIR, name,
                               exts[k], 0) != 0)
                    continue;
                i32 rc = g_sd->remove(path);
                if (rc == A7C_UI_SD_OK)
                    removed_sd = 1;
                else if (rc != A7C_UI_SD_ERR_NOTFOUND)
                    return MGR_IMPORT_IO;
            }
        }
    }
    if (cache_path(name, path, sizeof(path)) == 0 && g_fs->remove) {
        i32 rc = g_fs->remove(path);
        if (rc != A7C_UI_FS_OK && rc != A7C_UI_FS_ERR_NOTFOUND)
            return MGR_IMPORT_IO;
    }
    if (!was_active)
        return 0;
    /* 活动包被删：回落到列表首个剩余包；无剩余包时写空 look.conf，
     * LUTSEL 将空文件识别为显式原厂关闭（不回退 a7c_looks.bin）。 */
    char active[256];
    int32_t n = mgr_list_packs(g_scan, A7C_PACK_LIMIT, active, sizeof(active));
    int rc2 = 0;
    if (n > 0 && g_scan[0].name[0]) {
        rc2 = mgr_activate(g_scan[0].name);
    } else {
        rc2 = conf_write_path("") == MGR_FS_OK ? 0 : -1;
    }
    if (out_fallback)
        *out_fallback = rc2 ? -1 : 1;
    return 0;
}
