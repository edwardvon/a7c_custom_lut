/* 自绘菜单控件原语核心实现（Thumb PIC，无 libc/软浮点）。
 * 地址常量逐项取自 lut_view.c 的 MG_* 与 lcd_hud.c 的 FN_*（两者一致）。
 */
#include "zvc_ui_widget.h"
#include "ui_internal.h"
#include "../zvc_platform.h"

#define LIBOBJ         (zvc_ui_binding.libobj_base)
#define FN_WS_INST     (LIBOBJ + 0x617025u)
#define FN_WS_TOUCH_POS   (LIBOBJ + 0x61730Du) /* WidgetSystem::getMousePosInFramebuffer */
#define FN_WS_TOUCH_STATE (LIBOBJ + 0x617339u) /* WidgetSystem::getMouseState */
#define FN_ID_GEN      (LIBOBJ + 0x63CBFDu)
#define FN_LAYER_NEW   (LIBOBJ + 0x61723Du)
#define FN_LAYER_ACT   (LIBOBJ + 0x615423u)
#define FN_LAYER_CLR   (LIBOBJ + 0x61544Du)
#define FN_LAYER_TOP   (LIBOBJ + 0x627629u)
#define FN_W_LAYER     (LIBOBJ + 0x613801u)
#define FN_W_POS       (LIBOBJ + 0x613751u)
#define FN_PANEL_CT    (LIBOBJ + 0x164271u)
#define FN_PANEL_SZ    (LIBOBJ + 0x1646B3u)
#define FN_PANEL_COL   (LIBOBJ + 0x1641A9u)
#define FN_LABEL_CT    (LIBOBJ + 0x1159E1u)
#define FN_LABEL_SZ    (LIBOBJ + 0x116021u)
#define FN_LABEL_TXT   (LIBOBJ + 0x11556Fu)
#define FN_LABEL_FNT   (LIBOBJ + 0x11564Fu)
#define FN_LABEL_HA    (LIBOBJ + 0x1155DDu)
#define FN_OP_NEW      (LIBOBJ + 0x108C41u) /* Thumb PLT: operator new(u32) */

const uint32_t zvc_ui_label_attr[ZVC_UI_ATTR_COUNT] = {
    0x02076000u, 0x0207A00Fu, 0x0207A000u,
    0x02066025u, 0x02076002u, 0xFFFFFFFFu
};

uint32_t zvc_ui_libobj_base(void)
{
    return LIBOBJ;
}

uint32_t zvc_ui_libobj_addr(uint32_t off)
{
    uint32_t base = LIBOBJ;
    return base ? (base + off) : 0u;
}

/* 触摸屏原始状态轮询（A7C 固件 39119_07.2025061901 / FW 2.02 libObj 导出）：
 * getMousePosInFramebuffer(sys,0,&x,&y) 返回 640×480 逻辑坐标，32767 表示无效；
 * getMouseState(sys,0,0) 返回 5 表示接触中。模块不直接调用，统一经 TOUCH 服务。 */
int32_t zvc_ui_touch_raw_poll(int16_t *x, int16_t *y, uint32_t *down)
{
    if (!x || !y || !down)
        return A7C_UI_TOUCH_ERR_ARG;
    *x = -1;
    *y = -1;
    *down = 0u;
#if defined(__arm__)
    if (!LIBOBJ)
        return A7C_UI_TOUCH_ERR_UNAVAIL;
    uint32_t sys = ((uint32_t (*)(void))FN_WS_INST)();
    if (!sys)
        return A7C_UI_TOUCH_ERR_UNAVAIL;
    int16_t px = 0, py = 0;
    ((void (*)(uint32_t, uint32_t, int16_t *, int16_t *))FN_WS_TOUCH_POS)(
        sys, 0u, &px, &py);
    int32_t st = ((int32_t (*)(uint32_t, uint32_t, uint32_t))
                      FN_WS_TOUCH_STATE)(sys, 0u, 0u);
    if (px == 32767 || py == 32767 ||
        px < 0 || px >= (int16_t)A7C_UI_TOUCH_MAX_X ||
        py < 0 || py >= (int16_t)A7C_UI_TOUCH_MAX_Y)
        return A7C_UI_TOUCH_OK; /* 无有效坐标：x/y=-1, down=0 */
    *x = px;
    *y = py;
    *down = (st == 5) ? 1u : 0u;
    return A7C_UI_TOUCH_OK;
#else
    return A7C_UI_TOUCH_ERR_UNAVAIL;
#endif
}

uint32_t zvc_ui_fbits(uint32_t v)
{
    if (!v)
        return 0u;
    uint32_t k = 0u, t = v;
    while (t > 1u) {
        t >>= 1;
        k++;
    }
    uint32_t exp = 127u + k;
    uint32_t mant = (k <= 23u) ? ((v << (23u - k)) & 0x7FFFFFu)
                               : ((v >> (k - 23u)) & 0x7FFFFFu);
    return (exp << 23) | mant;
}

typedef union {
    uint32_t u;
    float f;
} ZvcUiF;

static float zvc_ui_f_from_bits(uint32_t bits)
{
    ZvcUiF v;
    v.u = bits;
    return v.f;
}

/* ---------------- 图层 ---------------- */
int zvc_ui_layer_new(ZvcUiLayer *ly, const char *name, int clear_flag)
{
    if (!ly || !LIBOBJ)
        return 0;
    uint32_t sys = ((uint32_t (*)(void))FN_WS_INST)();
    if (!sys)
        return 0;
    uint32_t id = ((uint32_t (*)(const char *))FN_ID_GEN)(name);
    uint32_t layer = ((uint32_t (*)(uint32_t, uint32_t *))FN_LAYER_NEW)(sys, &id);
    if (!layer)
        return 0;
    ly->id = id;
    ly->layer = layer;
    ((void (*)(uint32_t, int32_t))FN_LAYER_CLR)(layer, clear_flag);
    return 1;
}

void zvc_ui_layer_top(uint32_t layer)
{
    ((void (*)(uint32_t))FN_LAYER_TOP)(layer);
}

void zvc_ui_layer_active(uint32_t layer, int on)
{
    ((void (*)(uint32_t, int32_t))FN_LAYER_ACT)(layer, on);
}

void zvc_ui_layer_show(uint32_t layer)
{
    zvc_ui_layer_top(layer);
    zvc_ui_layer_active(layer, 1);
}

void zvc_ui_layer_hide(uint32_t layer)
{
    zvc_ui_layer_active(layer, 0);
}

/* ---------------- 控件池 ---------------- */
void *zvc_ui_pool_alloc(uint32_t bytes)
{
    void *mem = ((void *(*)(uint32_t))FN_OP_NEW)(bytes);
    if (!mem)
        return 0;
    uint8_t *z = (uint8_t *)mem;
    for (uint32_t i = 0; i < bytes; i++)
        z[i] = 0;
    return mem;
}

/* ---------------- GEN_Panel ---------------- */
void zvc_ui_panel_color(void *p, ZvcUiColor c)
{
    ZvcUiColor col = c;
    ((void (*)(void *, const ZvcUiColor *))FN_PANEL_COL)(p, &col);
}

void zvc_ui_panel_rect(void *p, float x, float y, float w, float h)
{
    float pos[2] = { x, y };
    ((void (*)(void *, const float *))FN_W_POS)(p, pos);
    ((void (*)(void *, float, float))FN_PANEL_SZ)(p, w, h);
}

void zvc_ui_panel_rect_i(void *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    zvc_ui_panel_rect(p,
                      zvc_ui_f_from_bits(zvc_ui_fbits(x)),
                      zvc_ui_f_from_bits(zvc_ui_fbits(y)),
                      zvc_ui_f_from_bits(zvc_ui_fbits(w)),
                      zvc_ui_f_from_bits(zvc_ui_fbits(h)));
}

void zvc_ui_panel_init(const ZvcUiLayer *ly, void *p,
                       float x, float y, float w, float h, ZvcUiColor c)
{
    ((void (*)(void *))FN_PANEL_CT)(p);
    uint32_t id = ly->id;
    ((void (*)(void *, uint32_t *))FN_W_LAYER)(p, &id);
    float pos[2] = { x, y };
    ((void (*)(void *, const float *))FN_W_POS)(p, pos);
    ((void (*)(void *, float, float))FN_PANEL_SZ)(p, w, h);
    zvc_ui_panel_color(p, c);
}

void zvc_ui_panel_init_i(const ZvcUiLayer *ly, void *p,
                         uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                         ZvcUiColor c)
{
    zvc_ui_panel_init(ly, p,
                      zvc_ui_f_from_bits(zvc_ui_fbits(x)),
                      zvc_ui_f_from_bits(zvc_ui_fbits(y)),
                      zvc_ui_f_from_bits(zvc_ui_fbits(w)),
                      zvc_ui_f_from_bits(zvc_ui_fbits(h)),
                      c);
}

/* ---------------- GEN_Label ---------------- */
void zvc_ui_label_font(void *p, uint32_t font_attr)
{
    ((void (*)(void *, uint32_t))FN_LABEL_FNT)(p, font_attr);
}

static int label_init_common(const ZvcUiLayer *ly, void *p,
                             float x, float y, float w, float h,
                             uint32_t ha, const char *text,
                             const uint32_t *attr)
{
    if (!attr)
        attr = zvc_ui_label_attr;
    uint8_t *b = (uint8_t *)p;
    ((void (*)(void *))FN_LABEL_CT)(p);
    uint32_t *dst = (uint32_t *)(b + 0x2B4u);
    for (uint32_t k = 0; k < ZVC_UI_ATTR_COUNT; k++)
        dst[k] = attr[k];
    ((void (*)(void *, uint32_t))FN_LABEL_FNT)(p, attr[0]);
    if (!*(uint32_t *)(b + 0x1F4u))
        return 0;
    uint32_t id = ly->id;
    ((void (*)(void *, uint32_t *))FN_W_LAYER)(p, &id);
    float pos[2] = { x, y };
    ((void (*)(void *, const float *))FN_W_POS)(p, pos);
    ((void (*)(void *, float, float))FN_LABEL_SZ)(p, w, h);
    ((void (*)(void *, uint32_t))FN_LABEL_HA)(p, ha);
    ((void (*)(void *, const char *))FN_LABEL_TXT)(p, text);
    return 1;
}

int zvc_ui_label_init(const ZvcUiLayer *ly, void *p,
                      float x, float y, float w, float h,
                      uint32_t ha, const char *text, const uint32_t *attr)
{
    return label_init_common(ly, p, x, y, w, h, ha, text, attr);
}

int zvc_ui_label_init_i(const ZvcUiLayer *ly, void *p,
                        uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        uint32_t ha, const char *text, const uint32_t *attr)
{
    return label_init_common(ly, p,
                             zvc_ui_f_from_bits(zvc_ui_fbits(x)),
                             zvc_ui_f_from_bits(zvc_ui_fbits(y)),
                             zvc_ui_f_from_bits(zvc_ui_fbits(w)),
                             zvc_ui_f_from_bits(zvc_ui_fbits(h)),
                             ha, text, attr);
}

void zvc_ui_label_rect_i(void *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    float pos[2] = {
        zvc_ui_f_from_bits(zvc_ui_fbits(x)),
        zvc_ui_f_from_bits(zvc_ui_fbits(y))
    };
    ((void (*)(void *, const float *))FN_W_POS)(p, pos);
    ((void (*)(void *, float, float))FN_LABEL_SZ)(
        p,
        zvc_ui_f_from_bits(zvc_ui_fbits(w)),
        zvc_ui_f_from_bits(zvc_ui_fbits(h)));
}

void zvc_ui_label_text(void *p, const char *text)
{
    ((void (*)(void *, const char *))FN_LABEL_TXT)(p, text);
}
