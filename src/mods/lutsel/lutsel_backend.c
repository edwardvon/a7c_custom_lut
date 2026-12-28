/* LUTSEL 通用服务后端：look.conf 契约、活动包读取、FL4 装载/catalog、面板注入、
 * a7c.cfg 微调持久化。全部经 v7 通用服务（FS v2 / SD / KMOD / MEM）。 */
#include <stddef.h>
#include "lutsel_internal.h"
#include "lutsel_plan.h"
#include "../../zvc_cfg.h"

typedef uint8_t u8;
typedef uint32_t u32;
typedef int32_t i32;

#define LUTSEL_MASK_ROUTES 0x0Fu /* 与 zvc_boot.c 的 ZVC_MASK_ROUTES 一致 */

static const A7cUiFsV2Vt *g_fs;
static const A7cUiSdVt *g_sd;
static const A7cUiKmodVt *g_kmod;
static const A7cUiMemVt *g_mem;

LvState g_sel = {
    .magic = LUT_MAGIC,
    .version = LUT_VERSION,
    .active = 0u,
    .num_slots = 1u,
};
char g_sel_code[NUM_SLOTS][5];
ZvcBundleMeta g_sel_meta;
char g_sel_path[96];

/* FL4 初始目录提交后封存，后续切包必须走 HOT 协议；LUTSEL 记录上次成功提交的
 * 摘要作为 HOT_BEGIN 的旧摘要（KMOD 控制通道无法回读摘要）。 */
static uint32_t g_fl4_digest;
static uint8_t g_fl4_sealed;
/* 重载失败回滚用：更新 FL4 catalog 前暂存原模块状态，保证 UI 元数据与内核一致。 */
static LvState s_sel_bak;
static ZvcBundleMeta s_meta_bak;
static char s_code_bak[NUM_SLOTS][5];
static char s_path_bak[96];
static ZvcBundleMeta s_cand_meta;

static void zb(void *p, u32 n)
{
    u8 *d = (u8 *)p;
    for (u32 i = 0; i < n; i++)
        d[i] = 0;
}

static void zc(void *d, const void *s, u32 n)
{
    u8 *a = (u8 *)d;
    const u8 *b = (const u8 *)s;
    for (u32 i = 0; i < n; i++)
        a[i] = b[i];
}

static void copy_str_bounded(char *dst, u32 cap, const char *src)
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

static void backup_state(void)
{
    zc(&s_sel_bak, &g_sel, (u32)sizeof(g_sel));
    zc(&s_meta_bak, &g_sel_meta, (u32)sizeof(g_sel_meta));
    zc(s_code_bak, g_sel_code, (u32)sizeof(g_sel_code));
    zc(s_path_bak, g_sel_path, (u32)sizeof(g_sel_path));
}

static void restore_state(void)
{
    zc(&g_sel, &s_sel_bak, (u32)sizeof(g_sel));
    zc(&g_sel_meta, &s_meta_bak, (u32)sizeof(g_sel_meta));
    zc(g_sel_code, s_code_bak, (u32)sizeof(g_sel_code));
    zc(g_sel_path, s_path_bak, (u32)sizeof(g_sel_path));
}

static u32 zlen(const char *s)
{
    u32 n = 0;
    while (s && s[n])
        n++;
    return n;
}

static int zeq(const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

int lutsel_services_ready(void)
{
    if (g_fs && g_sd && g_kmod && g_mem)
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
    s = a7c_ui_service_get(A7C_UI_SVC_KMOD, 1u);
    if (!s || s->version < 1u || s->size < A7C_UI_SVC_SIZE || !s->vt)
        return -1;
    g_kmod = (const A7cUiKmodVt *)s->vt;
    s = a7c_ui_service_get(A7C_UI_SVC_MEM, 1u);
    if (!s || s->version < 1u || s->size < A7C_UI_SVC_SIZE || !s->vt)
        return -1;
    g_mem = (const A7cUiMemVt *)s->vt;
    return 0;
}

int lutsel_kmod_ctrl(uint32_t fd, uint32_t a, uint32_t b)
{
    if (lutsel_services_ready() != 0 || !g_kmod || !g_kmod->ctrl)
        return -1;
    return g_kmod->ctrl(fd, a, b);
}

/* ---------------- 短码表（与 pack_store.c 同一规则） ---------------- */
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

/* ---------------- FS / SD 读取 ---------------- */
static int fs_read_file(const char *path, u8 *buf, u32 cap, u32 *out_len)
{
    u32 off = 0u;
    if (out_len)
        *out_len = 0u;
    if (!g_fs || !g_fs->read)
        return A7C_UI_FS_ERR_IO;
    while (off < cap) {
        u32 want = cap - off;
        u32 got = 0u;
        if (want > A7C_UI_FS_MAX_READ)
            want = A7C_UI_FS_MAX_READ;
        i32 rc = g_fs->read(path, off, buf + off, want, &got);
        if (rc != A7C_UI_FS_OK)
            return rc;
        off += got;
        if (got == 0u)
            break;
    }
    if (out_len)
        *out_len = off;
    return A7C_UI_FS_OK;
}

static int path_is_sd(const char *path)
{
    return path && path[0] == 'B' && path[1] == ':' && path[2] == '/';
}

static int read_bundle_path(const char *path, u8 *buf, u32 cap, u32 *out_len)
{
    *out_len = 0u;
    if (path_is_sd(path)) {
        if (!g_sd->mounted || !g_sd->mounted())
            return A7C_UI_SD_ERR_NOTMOUNT;
        if (!g_sd->read)
            return A7C_UI_SD_ERR_ARG;
        return g_sd->read(path, 0u, buf, cap, out_len);
    }
    return fs_read_file(path, buf, cap, out_len);
}

/* look.conf 读取：0=有效路径；-2=文件存在但为空（显式原厂关闭，不回退单包）；
 * -1=缺失/不可读/路径非法（按方案回退单包 a7c_looks.bin）。 */
static int read_look_conf(char *out, u32 cap)
{
    u8 raw[160];
    u32 n = 0u;
    out[0] = 0;
    if (fs_read_file(LUTSEL_LOOK_CONF, raw, sizeof(raw), &n) != A7C_UI_FS_OK)
        return -1;
    while (n > 0u && (raw[n - 1u] == '\n' || raw[n - 1u] == '\r' ||
                      raw[n - 1u] == ' ' || raw[n - 1u] == '\t'))
        --n;
    u32 s = 0u;
    while (s < n && (raw[s] == ' ' || raw[s] == '\t'))
        ++s;
    n -= s;
    if (n == 0u)
        return -2;
    if (n >= cap || n > 80u)
        return -1;
    if (n == 80u && cap <= 80u)
        return -1;
    for (u32 i = 0; i < n; i++) {
        unsigned char c = raw[s + i];
        if (c < 0x20u || c == 0x7fu)
            return -1;
        out[i] = (char)c;
    }
    out[n] = 0;
    if (!(path_is_sd(out) || out[0] == '/'))
        return -1;
    return 0;
}

static void state_from_meta(LvState *st, const ZvcBundleMeta *meta)
{
    u32 cnt = meta->count;
    if (cnt > ZVC_VISIBLE_LOOKS)
        cnt = ZVC_VISIBLE_LOOKS;
    st->magic = LUT_MAGIC;
    st->version = LUT_VERSION;
    st->active = 1u;
    st->num_slots = cnt + 1u;
    st->saved_sel = 0u;
    st->preview_sel = 0u;
    st->confirmed = 0u;
    st->focus_row = 0u;
    st->vis_dirty = 1u;
    st->last_error = 0u;
    st->last_name_row = 0xFFFFFFFFu;
    st->rows_patched = 0u;
    st->look_id[0] = 0u;
    g_sel_code[0][0] = 0;
    for (u32 i = 0; i < NUM_SLOTS; i++) {
        st->sharpness[i] = 127;
        st->saved_sharpness[i] = 127;
        if (i >= 1u && i <= cnt) {
            for (u32 j = 0; j < LV_NAME_SZ; j++)
                st->names[i][j] = meta->name[i][j];
            st->names[i][LV_NAME_SZ - 1u] = 0;
            st->look_id[i] = meta->id[i];
            for (u32 j = 0; j < 5u; j++)
                g_sel_code[i][j] = meta->code[i][j];
            st->adjust[i] = meta->adjust[i];
            st->saved_adjust[i] = meta->adjust[i];
        } else if (i > cnt) {
            st->names[i][0] = 0;
            st->look_id[i] = 0u;
            g_sel_code[i][0] = 0;
            st->adjust[i] = meta->adjust[0];
            st->saved_adjust[i] = meta->adjust[0];
        } else {
            st->names[i][0] = 0;
            g_sel_code[i][0] = 0;
            st->adjust[i].strength10 = 10u;
            st->saved_adjust[i].strength10 = 10u;
        }
    }
}

/* ---------------- FL4：加载 ko + 灌 catalog ---------------- */
static u32 looks_digest(const u8 *looks, u32 cnt, u32 esz)
{
    u8 buf[12u + 4u * ZVC_VISIBLE_LOOKS];
    zc(buf, looks + 8u, 12u);
    for (u32 i = 0; i < cnt; i++)
        zc(buf + 12u + 4u * i, looks + 20u + i * esz + esz - 4u, 4u);
    return zvc_crc32(buf, 12u + 4u * cnt);
}

static u32 packed_adjust_for(u32 sel, const ZvcLookAdjust *adj)
{
    ZvcLookAdjust t = { 0, 0, 0, 0, 0u, 10u };
    if (sel != 0u && adj && zvc_adjust_valid(*adj))
        t = *adj;
    return zvc_pack_adjust(t);
}

static void apply_mask(int v2)
{
    u32 mask = LUTSEL_MASK_ROUTES;
    if (v2) {
        mask |= ZVC_MASK_TRIGROUP;
        /* /setting/a7c/a7c.notri 存在则关闭三组修正 */
        A7cUiFsStat st;
        if (g_fs && g_fs->stat &&
            g_fs->stat("/setting/a7c/a7c.notri", &st) == A7C_UI_FS_OK)
            mask = LUTSEL_MASK_ROUTES;
    }
    (void)lutsel_kmod_ctrl(ZVC_FD_MASK, 0u, mask);
}

static int catalog_send_loads(const u8 *looks, u32 cnt, u32 esz, int v2)
{
    static u8 pkt[sizeof(ZvcLookSlotPacket24)];
    u32 plen = v2 ? (u32)sizeof(ZvcLookSlotPacket24)
                  : (u32)sizeof(ZvcLookSlotPacket);
    for (u32 i = 0; i < cnt; i++) {
        const u8 *e = looks + 20u + i * esz;
        u32 ecrc = zvc_crc32(e, esz - 4u);
        u32 etail = e[esz - 4u] | e[esz - 3u] << 8 |
                    e[esz - 2u] << 16 | e[esz - 1u] << 24;
        if (ecrc != etail)
            return -5;
        zb(pkt, plen);
        pkt[0] = (u8)i;
        pkt[4] = (u8)((e[100] & 1u) ? 1u : 0u);
        zc(pkt + 8, e + 112u, 18u);
        zc(pkt + 26, e + 132u, 16u);
        zc(pkt + 44, e + 148u, 384u);
        zc(pkt + 428, e + 532u, 1620u);
        if (v2)
            zc(pkt + 2048u, e + 2152u, 48u);
        if (lutsel_kmod_ctrl(ZVC_FD_LOAD, (u32)(uintptr_t)pkt, plen) != 0)
            return -5;
    }
    return 0;
}

/* 灌入 catalog 并按恢复后的选中槽/微调原子发布。
 * 初始目录未封存走初始协议；已封存走 HOT 协议（旧摘要 = 上次成功提交摘要）。 */
static int feed_catalog(const u8 *looks, u32 n, u32 sel,
                        const ZvcLookAdjust *sel_adj)
{
    if (n < 24u)
        return -1;
    for (int i = 0; i < 8; i++)
        if (looks[i] != (u8)"ZVLOOK01"[i])
            return -2;
    u32 ver = looks[8] | looks[9] << 8 | looks[10] << 16 | looks[11] << 24;
    u32 cnt = looks[12] | looks[13] << 8 | looks[14] << 16 | looks[15] << 24;
    u32 esz = looks[16] | looks[17] << 8 | looks[18] << 16 | looks[19] << 24;
    int v2 = (ver == 2u && esz == BUNDLE_ENTRY_V2);
    if (!((ver == 1u && esz == BUNDLE_ENTRY) || v2) ||
        cnt == 0u || cnt > ZVC_VISIBLE_LOOKS ||
        n != 20u + cnt * esz + 4u)
        return -2;
    u32 crc = zvc_crc32(looks, n - 4u);
    u32 tail = looks[n - 4u] | looks[n - 3u] << 8 |
               looks[n - 2u] << 16 | looks[n - 1u] << 24;
    if (crc != tail)
        return -2;
    u32 digest = looks_digest(looks, cnt, esz);
    if (lutsel_kmod_ctrl(ZVC_FD_CATALOG, digest, ZVC_CATALOG_MATCH) == 0) {
        g_fl4_sealed = 1u;
        g_fl4_digest = digest;
        apply_mask(v2);
        return 0;
    }
    if (sel > cnt)
        sel = 0u;
    if (g_fl4_sealed) {
        if (lutsel_kmod_ctrl(ZVC_FD_CATALOG, g_fl4_digest,
                             ZVC_CATALOG_HOT_BEGIN + cnt) != 0)
            return -5;
        if (catalog_send_loads(looks, cnt, esz, v2) != 0)
            goto abort_hot;
        if (lutsel_kmod_ctrl(ZVC_FD_CATALOG,
                             packed_adjust_for(sel, sel_adj),
                             ZVC_CATALOG_HOT_SELECT + sel) != 0)
            goto abort_hot;
        if (lutsel_kmod_ctrl(ZVC_FD_CATALOG, digest,
                             ZVC_CATALOG_HOT_COMMIT) != 0)
            goto abort_hot;
        g_fl4_digest = digest;
        apply_mask(v2);
        lutsel_exif_sync(sel, sel ? &g_sel.adjust[sel] : 0,
                         (int32_t)g_sel.sharpness[sel]);
        return 0;
    abort_hot:
        (void)lutsel_kmod_ctrl(ZVC_FD_CATALOG, 0u, ZVC_CATALOG_HOT_ABORT);
        return -5;
    }
    if (lutsel_kmod_ctrl(ZVC_FD_CATALOG, 0u, cnt) != 0)
        return -5;
    if (catalog_send_loads(looks, cnt, esz, v2) != 0)
        goto abort_init;
    if (lutsel_kmod_ctrl(ZVC_FD_CATALOG, digest, ZVC_CATALOG_COMMIT) != 0)
        goto abort_init;
    g_fl4_sealed = 1u;
    g_fl4_digest = digest;
    apply_mask(v2);
    return 0;
abort_init:
    (void)lutsel_kmod_ctrl(ZVC_FD_CATALOG, 0u, ZVC_CATALOG_ABORT);
    return -5;
}

int lutsel_init_fl4(const uint8_t *bundle, uint32_t len, uint32_t sel,
                    const ZvcLookAdjust *sel_adj)
{
    if (lutsel_services_ready() != 0)
        return -1;
    if (g_kmod->loaded && !g_kmod->loaded("zvc_fl4")) {
        if (!g_kmod->load_file || g_kmod->load_file(LUTSEL_KO_SD) != 0)
            return -1;
        g_fl4_sealed = 0u;
        g_fl4_digest = 0u;
    }
    if (!bundle || !len)
        return 0;
    return feed_catalog(bundle, len, sel, sel_adj);
}

/* ---------------- viewUnified2 面板站点注入（原 boot 职责，迁入 LUTSEL） ---------------- */
int lutsel_init_panel(void)
{
    if (lutsel_services_ready() != 0)
        return -1;
    if (!g_mem->read || !g_mem->write)
        return -1;
    u32 vbase = a7c_ui_view_base();
    if (vbase != LUTSEL_VIEW_BASE_EXPECT)
        return -1;
    /* 门禁：全部站点必须仍是原厂字节（任何非原厂 = 已注入或镜像不符，跳过不叠钩子）。 */
    u8 win[24];
    for (u32 i = 0; i < LUTSEL_SITE_COUNT; i++) {
        const LutselSite *s = &lutsel_sites[i];
        if (s->orig_len > sizeof(win))
            return -1;
        if (g_mem->read(vbase + s->off, win, s->orig_len) != 0)
            return -1;
        for (u32 k = 0; k < s->orig_len; k++)
            if (win[k] != s->stock[k])
                return 1; /* 已注入/非原厂：保持原状 */
    }
    u32 written = 0u;
    for (u32 i = 0; i < LUTSEL_SITE_COUNT; i++) {
        const LutselSite *s = &lutsel_sites[i];
        if (g_mem->write(vbase + s->off, s->patch, 8u) != 0)
            break;
        written++;
    }
    if (written != LUTSEL_SITE_COUNT) {
        for (u32 i = written; i > 0u; i--) {
            const LutselSite *s = &lutsel_sites[i - 1u];
            (void)g_mem->write(vbase + s->off, s->stock, s->orig_len);
        }
        return -1;
    }
    return 0;
}

/* ---------------- a7c.cfg 微调持久化（selector 私有） ---------------- */
int lutsel_cfg_load(void)
{
    ZvcConfigState cfg;
    u32 n = 0u;
    if (lutsel_services_ready() != 0)
        return -1;
    if (fs_read_file(LUTSEL_CFG_PATH, (u8 *)&cfg, (u32)sizeof(cfg), &n) !=
        A7C_UI_FS_OK)
        return -1;
    if (n != (u32)sizeof(cfg) || !zvc_cfg_valid(&cfg))
        return -1;
    u32 slots = g_sel.num_slots;
    if (slots > NUM_SLOTS)
        slots = NUM_SLOTS;
    if (slots == 0u)
        slots = 1u;
    u32 sel = 0u;
    (void)zvc_cfg_apply(&cfg, g_sel.look_id, slots, g_sel.adjust,
                        g_sel.sharpness, &sel);
    for (u32 i = 0; i < NUM_SLOTS; i++) {
        g_sel.saved_adjust[i] = g_sel.adjust[i];
        g_sel.saved_sharpness[i] = g_sel.sharpness[i];
    }
    g_sel.saved_sel = (sel < g_sel.num_slots) ? sel : 0u;
    g_sel.preview_sel = g_sel.saved_sel;
    g_sel.confirmed = 0u;
    return 0;
}

int lutsel_cfg_save(uint32_t sel)
{
    ZvcConfigState cfg;
    u32 n = g_sel.num_slots;
    if (lutsel_services_ready() != 0)
        return -1;
    if (n > NUM_SLOTS)
        n = NUM_SLOTS;
    if (n == 0u)
        n = 1u;
    if (sel >= NUM_SLOTS)
        sel = 0u;
    zvc_cfg_encode(&cfg, g_sel.look_id, g_sel.adjust, g_sel.sharpness, n, sel);
    if (!g_fs->replace)
        return -1;
    return g_fs->replace(LUTSEL_CFG_PATH, LUTSEL_CFG_TMP, &cfg,
                         (u32)sizeof(cfg));
}

/* ---------------- 旧版 look_adj.bin / pack_sel.bin 一次性迁移 ----------------
 * 旧存储按 recipe_crc/包指纹索引，新 a7c.cfg 按 look_id 索引；仅在 a7c.cfg
 * 缺失/非法时把当前活动包对应的记录迁入内存并保存为 a7c.cfg。旧文件保留不动。 */
typedef struct {
    u32 recipe_crc;
    ZvcLookAdjust adjust;
    int8_t sharpness;
    u8 pad;
} LegacyAdjRec;
typedef struct {
    u32 magic, version, count, next;
    LegacyAdjRec rec[256];
    u32 crc32;
} LegacyAdjStore;
typedef struct {
    u32 magic, version, fingerprint, sel, crc32;
} LegacyPackSel;
#define LEGACY_ADJ_MAGIC 0x4A41565Au
#define LEGACY_SEL_MAGIC 0x4153565Au
#define LEGACY_SHARP_NATIVE 127
_Static_assert(sizeof(LegacyAdjRec) == 12u, "legacy adj record");
_Static_assert(sizeof(LegacyAdjStore) == 3092u, "legacy adj store");
_Static_assert(sizeof(LegacyPackSel) == 20u, "legacy pack sel");

static int legacy_sharp_valid(int v)
{
    return (v >= -9 && v <= 9) || v == LEGACY_SHARP_NATIVE;
}

static int legacy_migrate_cfg(const u8 *bundle, u32 len)
{
    if (!bundle || len < 24u || lutsel_services_ready() != 0)
        return -1;
    if (!g_mem->workspace_alloc || !g_mem->workspace_free)
        return -1;
    u8 *mem = (u8 *)g_mem->workspace_alloc(4096u);
    if (!mem)
        return -1;
    u32 n = 0u;
    int migrated = 0;
    if (fs_read_file(LUTSEL_LEGACY_ADJ, mem, (u32)sizeof(LegacyAdjStore), &n) ==
            A7C_UI_FS_OK &&
        n == (u32)sizeof(LegacyAdjStore)) {
        const LegacyAdjStore *st = (const LegacyAdjStore *)mem;
        if (st->magic == LEGACY_ADJ_MAGIC && st->version == 1u &&
            st->count <= 256u && st->next < 256u &&
            st->crc32 == zvc_crc32(st, (u32)sizeof(*st) - 4u)) {
            u32 slots = g_sel.num_slots;
            if (slots > NUM_SLOTS)
                slots = NUM_SLOTS;
            for (u32 i = 1u; i < slots && i <= g_sel_meta.count; i++) {
                u32 need = g_sel_meta.recipe_crc[i];
                if (!need)
                    continue;
                for (u32 j = 0u; j < st->count; j++) {
                    const LegacyAdjRec *r = &st->rec[j];
                    if (r->recipe_crc != need)
                        continue;
                    if (!zvc_adjust_valid(r->adjust) ||
                        !legacy_sharp_valid(r->sharpness))
                        break;
                    g_sel.adjust[i] = r->adjust;
                    g_sel.saved_adjust[i] = r->adjust;
                    g_sel.sharpness[i] = r->sharpness;
                    g_sel.saved_sharpness[i] = r->sharpness;
                    migrated++;
                    break;
                }
            }
        }
    }
    n = 0u;
    if (fs_read_file(LUTSEL_LEGACY_SEL, mem, (u32)sizeof(LegacyPackSel), &n) ==
            A7C_UI_FS_OK &&
        n == (u32)sizeof(LegacyPackSel)) {
        const LegacyPackSel *ps = (const LegacyPackSel *)mem;
        if (ps->magic == LEGACY_SEL_MAGIC && ps->version == 1u &&
            ps->crc32 == zvc_crc32(ps, (u32)sizeof(*ps) - 4u) &&
            ps->fingerprint == zvc_bundle_fingerprint(bundle) &&
            ps->sel < g_sel.num_slots) {
            g_sel.saved_sel = ps->sel;
            g_sel.preview_sel = ps->sel;
            migrated++;
        }
    }
    g_mem->workspace_free(mem, 4096u);
    return migrated > 0 ? 0 : -1;
}

static void clear_active_state(void)
{
    /* 原厂关闭态：active=0，选择器钩子全部空转；若 FL4 已在运行，先关到
     * 槽 0 让取景/成像恢复原厂，再清模块状态。 */
    g_sel.active = 0u;
    g_sel.num_slots = 1u;
    g_sel.names[0][0] = 0;
    g_sel_path[0] = 0;
    {
        ZvcLookAdjust t = { 0, 0, 0, 0, 0u, 10u };
        if (lutsel_kmod_ctrl(ZVC_FD_APPLY, zvc_pack_adjust(t), 0u) == 0)
            lutsel_exif_sync(0u, 0, 127);
    }
}

/* ---------------- 活动包加载（init/enter/重载时读 look.conf） ---------------- */
int lutsel_reload_active(void)
{
    if (lutsel_services_ready() != 0)
        return -1;
    if (!g_mem->workspace_alloc || !g_mem->workspace_free)
        return -1;
    u8 *buf = (u8 *)g_mem->workspace_alloc(BUNDLE_MAX);
    if (!buf)
        return -1;
    char path[96];
    u32 len = 0u;
    int rc;
    int conf_rc = read_look_conf(path, sizeof(path));
    if (conf_rc == -2) {
        /* 显式空 look.conf：原厂关闭，不回退 a7c_looks.bin。 */
        clear_active_state();
        g_mem->workspace_free(buf, BUNDLE_MAX);
        return 0;
    }
    if (conf_rc == 0) {
        rc = read_bundle_path(path, buf, BUNDLE_MAX, &len);
        if (rc != 0 || len < 24u) {
            /* look.conf 指向的包不可读/非法：按契约回退单包 */
            path[0] = 0;
            len = 0u;
        }
    } else {
        path[0] = 0;
    }
    if (!path[0]) {
        if (read_bundle_path(LUTSEL_LEGACY_LOOKS, buf, BUNDLE_MAX, &len) == 0)
            copy_str_bounded(path, (u32)sizeof(path), LUTSEL_LEGACY_LOOKS);
        else
            len = 0u;
    }
    int parsed = (len >= 24u &&
                  zvc_parse_bundle_meta(buf, (int)len, &s_cand_meta) == 0);
    if (!parsed && path[0]) {
        /* look.conf 指向的包损坏/非法：回退 SD 单包 a7c_looks.bin */
        path[0] = 0;
        if (read_bundle_path(LUTSEL_LEGACY_LOOKS, buf, BUNDLE_MAX, &len) == 0)
            copy_str_bounded(path, (u32)sizeof(path), LUTSEL_LEGACY_LOOKS);
        else
            len = 0u;
        parsed = (len >= 24u &&
                  zvc_parse_bundle_meta(buf, (int)len, &s_cand_meta) == 0);
    }
    if (parsed) {
        backup_state();
        zc(&g_sel_meta, &s_cand_meta, (u32)sizeof(g_sel_meta));
        copy_str_bounded(g_sel_path, (u32)sizeof(g_sel_path), path);
        state_from_meta(&g_sel, &g_sel_meta);
        int migrated = 0;
        if (lutsel_cfg_load() != 0)
            migrated = (legacy_migrate_cfg(buf, len) == 0);
        u32 sel = g_sel.saved_sel;
        if (sel >= g_sel.num_slots || sel >= NUM_SLOTS)
            sel = 0u;
        rc = lutsel_init_fl4(buf, len, sel,
                             sel ? &g_sel.adjust[sel] : 0);
        if (rc != 0) {
            /* catalog 未成功切换：恢复旧状态，避免 UI 与 FL4 不一致。 */
            restore_state();
            g_mem->workspace_free(buf, BUNDLE_MAX);
            return rc;
        }
        if (migrated)
            (void)lutsel_cfg_save(g_sel.saved_sel);
        g_mem->workspace_free(buf, BUNDLE_MAX);
        return 0;
    }
    clear_active_state();
    g_mem->workspace_free(buf, BUNDLE_MAX);
    return -2;
}
