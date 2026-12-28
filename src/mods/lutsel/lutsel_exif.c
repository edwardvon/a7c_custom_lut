/* 直出 JPG 元数据注入（XMP）。
 *
 * 仅在本进程内改 libmpr.so 数据（不写 flash、不改文件）：把 literal pool 中
 * P4 模板串指针（+0x453694）改指向本模块常驻缓冲 g_xmp_desc；
 * InitMemberParam 每次拍照按 strlen 拼模板并自动补空格，段长/XMP 文本总长
 * 不变，xmp:Rating 保留。所有定位先做原指针/原字节门禁，不符只跳过元数据
 * 功能，不影响 LUTSEL 面板与 FL4；重启自动恢复原厂。
 */
#include "lutsel_internal.h"

typedef uint8_t u8;
typedef uint32_t u32;
typedef int32_t i32;

#define MPR_XMP_P4_POOL_OFF 0x453694u
#define MPR_XMP_P4_STOCK_PTR 0x00a236a2u
#define MPR_XMP_P4_OFF 0x00a236a2u
#define XMP_BUF_SZ 1024u

static char g_xmp_desc[XMP_BUF_SZ];
static u8 g_xmp_ok;
static u8 g_inited;

/* ---------------- 文本工具（不依赖 libc） ---------------- */
static u32 str_len(const char *s)
{
    u32 n = 0;
    while (s && s[n])
        n++;
    return n;
}

typedef struct {
    char *buf;
    u32 cap;
    u32 pos;
} StrW;

static void sw_ch(StrW *w, char c)
{
    if (w->pos + 1u < w->cap)
        w->buf[w->pos++] = c;
}

static void sw_str(StrW *w, const char *s)
{
    while (s && *s)
        sw_ch(w, *s++);
}

static void sw_uint(StrW *w, u32 v)
{
    char t[12];
    u32 n = 0;
    if (v == 0u) {
        sw_ch(w, '0');
        return;
    }
    while (v && n < sizeof(t)) {
        t[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n)
        sw_ch(w, t[--n]);
}

static void sw_int(StrW *w, i32 v)
{
    if (v < 0) {
        sw_ch(w, '-');
        sw_uint(w, (u32)(-v));
    } else {
        sw_uint(w, (u32)v);
    }
}

static void sw_xml_esc(StrW *w, const char *s, u32 max_src)
{
    for (u32 i = 0; s && s[i] && i < max_src; i++) {
        u8 c = (u8)s[i];
        if (c < 0x20u || c == 0x7fu)
            continue;
        switch (c) {
        case '&': sw_str(w, "&amp;"); break;
        case '<': sw_str(w, "&lt;"); break;
        case '>': sw_str(w, "&gt;"); break;
        case '\'': sw_str(w, "&apos;"); break;
        case '"': sw_str(w, "&quot;"); break;
        default: sw_ch(w, (char)c); break;
        }
    }
}

static const char *path_base(const char *p)
{
    const char *base = p ? p : "";
    for (const char *q = base; *q; q++)
        if (*q == '/' || *q == '\\')
            base = q + 1;
    return base;
}

static i32 clamp_sharp(i32 v)
{
    if (v < -5 || v > 5)
        return 0;
    return v;
}

static void format_adjust(char *out, u32 cap, const ZvcLookAdjust *a)
{
    StrW w = { out, cap, 0u };
    if (!a) {
        sw_str(&w, "C0 S0 H0 Sh0 F0 St10");
    } else {
        sw_str(&w, "C");
        sw_int(&w, a->contrast);
        sw_str(&w, " S");
        sw_int(&w, a->saturation);
        sw_str(&w, " H");
        sw_int(&w, a->highlights);
        sw_str(&w, " Sh");
        sw_int(&w, a->shadows);
        sw_str(&w, " F");
        sw_int(&w, a->fade);
        sw_str(&w, " St");
        sw_uint(&w, a->strength10);
    }
    if (cap)
        out[w.pos < cap ? w.pos : cap - 1u] = 0;
}

/* ---------------- XMP 开标签（替换 libmpr P4 模板） ---------------- */
static void build_xmp(u32 sel, const ZvcLookAdjust *adj, i32 sharpness)
{
    StrW w = { g_xmp_desc, XMP_BUF_SZ, 0u };
    u32 valid = (sel > 0u && sel < g_sel.num_slots && sel < NUM_SLOTS) ? 1u : 0u;
    char adj_s[48];
    format_adjust(adj_s, (u32)sizeof(adj_s), valid ? adj : 0);
    const char *id = "";
    const char *name = "";
    if (valid) {
        if (g_sel_meta.idstr[sel][0])
            id = g_sel_meta.idstr[sel];
        else if (sel < BUNDLE_SLOTS)
            id = g_sel_meta.code[sel];
        name = g_sel.names[sel];
    }

    sw_str(&w, " <rdf:Description rdf:about=''");
    sw_str(&w, " xmlns:xmp='http://ns.adobe.com/xap/1.0/'");
    sw_str(&w, " xmlns:a7clut='urn:a7clut'");
    sw_str(&w, " a7clut:Applied='");
    sw_ch(&w, valid ? '1' : '0');
    sw_str(&w, "' a7clut:Slot='");
    sw_uint(&w, valid ? sel : 0u);
    sw_str(&w, "' a7clut:LookId='");
    sw_xml_esc(&w, id, 31u);
    sw_str(&w, "' a7clut:Look='");
    sw_xml_esc(&w, name, 31u);
    sw_str(&w, "' a7clut:Pack='");
    sw_xml_esc(&w, path_base(g_sel_path), 56u);
    sw_str(&w, "' a7clut:Adjust='");
    sw_str(&w, adj_s);
    sw_str(&w, "' a7clut:Sharpness='");
    sw_int(&w, clamp_sharp(sharpness));
    sw_str(&w, "'>\n");
    g_xmp_desc[w.pos < XMP_BUF_SZ ? w.pos : XMP_BUF_SZ - 1u] = 0;
    /* 极端值导致截断时退回最小合法模板，避免生成坏 XMP。 */
    {
        u32 n = str_len(g_xmp_desc);
        if (n < 4u || g_xmp_desc[n - 3u] != '\'' ||
            g_xmp_desc[n - 2u] != '>' || g_xmp_desc[n - 1u] != '\n') {
            StrW f = { g_xmp_desc, XMP_BUF_SZ, 0u };
            sw_str(&f, " <rdf:Description rdf:about=''");
            sw_str(&f, " xmlns:xmp='http://ns.adobe.com/xap/1.0/'");
            sw_str(&f, " xmlns:a7clut='urn:a7clut'");
            sw_str(&f, " a7clut:Applied='"); sw_ch(&f, valid ? '1' : '0');
            sw_str(&f, "' a7clut:Slot='"); sw_uint(&f, valid ? sel : 0u);
            sw_str(&f, "'>\n");
            g_xmp_desc[f.pos < XMP_BUF_SZ ? f.pos : XMP_BUF_SZ - 1u] = 0;
        }
    }
}

/* ---------------- 初始化：门禁 + 写 libmpr P4 模板指针 ---------------- */
int lutsel_exif_init(void)
{
    if (g_inited)
        return g_xmp_ok ? 0 : -1;
    g_inited = 1u;
    g_xmp_ok = 0u;
    const A7cUiService *s = a7c_ui_service_get(A7C_UI_SVC_MEM, 2u);
    if (!s || s->version < 2u || s->size < A7C_UI_SVC_SIZE || !s->vt)
        return -1;
    const A7cUiMemVt *mem = (const A7cUiMemVt *)s->vt;
    if (!mem->read || !mem->write || !mem->module_base)
        return -1;
    u32 base = 0u;
    if (mem->module_base("libmpr.so", &base) != 0 || base == 0u)
        return -1;

    /* 先写好 Off 模板，再切 P4 指针，保证切换瞬间也合法。 */
    build_xmp(0u, 0, 127);
    u32 p4 = 0u;
    u8 head[24];
    if (mem->read(base + MPR_XMP_P4_POOL_OFF, &p4, 4u) != 0 ||
        p4 != MPR_XMP_P4_STOCK_PTR ||
        mem->read(base + MPR_XMP_P4_OFF, head, (u32)sizeof(head)) != 0 ||
        head[0] != ' ' || head[1] != '<' || head[2] != 'r')
        return -1;
    u32 np = (u32)(uintptr_t)g_xmp_desc;
    if (mem->write(base + MPR_XMP_P4_POOL_OFF, &np, 4u) != 0)
        return -1;
    u32 rb = 0u;
    if (mem->read(base + MPR_XMP_P4_POOL_OFF, &rb, 4u) != 0 || rb != np) {
        (void)mem->write(base + MPR_XMP_P4_POOL_OFF, &p4, 4u);
        return -1;
    }
    g_xmp_ok = 1u;
    return 0;
}

void lutsel_exif_sync(u32 sel, const ZvcLookAdjust *adj, i32 sharpness)
{
    if (!g_xmp_ok)
        return;
    if (sel >= g_sel.num_slots || sel >= NUM_SLOTS)
        sel = 0u;
    build_xmp(sel, adj, sharpness);
}
