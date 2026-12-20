/* 自绘菜单控件原语核心（S0）。
 *
 * 本文件是 libObj 原生 UI 接口（WidgetSystem / Layer / GEN_Panel / GEN_Label /
 * operator new）地址常量与控件封装的唯一出处；功能模块只通过这里的原语
 * 创建图层、申请控件池、初始化控件、写颜色/位置/文本，禁止再复制
 * `LIBOBJ + 0x...` 地址常量。设计见 docs/40-UI与菜单/40，视觉 token 依据 docs/40-UI与菜单/38。
 *
 * 硬性约束（违反会导致真机死机或构建门禁失败）：
 *   1. 控件属性写入（panel_color / panel_init / panel_rect / label_init /
 *      label_text 等）只能在 enter/action 上下文调用；render 站点禁止改控件。
 *   2. 坐标/字号只接受 float 实参，且调用处必须使用 float 字面量或整数经
 *      zvc_ui_fbits() 位型转换；禁止运行期浮点运算（会引入 __aeabi_* 软浮点
 *      helper 并触发 preload 重定位门禁）。
 *   3. 控件池由本核心通过 libObj operator new 分配并清零，不从静态 .bss 分配。
 *   4. 图层 clear_flag：1=铺全屏底（菜单页），0=不铺底（HUD 叠加层）。
 */
#pragma once

#include <stdint.h>
#include "zvc_ui_theme.h"

/* libObj 运行期基址（取自 zvc_ui_binding.libobj_base，未绑定时为 0）。 */
uint32_t zvc_ui_libobj_base(void);
/* 先校验非 0 再返回 base+off；未绑定时返回 0。 */
uint32_t zvc_ui_libobj_addr(uint32_t off);

/* GEN_Label 水平对齐属性值（原厂常量）。 */
#define ZVC_UI_HA_LEFT   0x02066025u
#define ZVC_UI_HA_CENTER 0x02066026u
#define ZVC_UI_HA_RIGHT  0x02066027u

/* GEN_Label 默认属性表（6 项，S0 沿用现网已验证取值）。
 * 传入 zvc_ui_label_init* 的 attr 允许模块覆盖；NULL 时使用本默认表。 */
#define ZVC_UI_ATTR_COUNT 6u
extern const uint32_t zvc_ui_label_attr[ZVC_UI_ATTR_COUNT];

/* 控件池槽位字节数（模块预算 = 面板数*SLOT + 标签数*SLOT）。 */
#define ZVC_UI_PANEL_SLOT 0x200u
#define ZVC_UI_LABEL_SLOT 0x400u

/* 设计 token（颜色/画布/栅格）统一见 zvc_ui_theme.h（已由本头包含）。 */

/* ---------------- 图层 ---------------- */
typedef struct {
    uint32_t id;    /* ID_GEN 生成的图层 ID，控件 W_LAYER 使用 */
    uint32_t layer; /* LAYER_NEW 返回的图层句柄，图层显隐/置顶使用 */
} ZvcUiLayer;

/* 创建图层并清屏。成功返回 1，失败返回 0（失败时不修改 *ly 的有效性约定）。
 * clear_flag: 1=铺全屏底，0=不铺底。 */
int zvc_ui_layer_new(ZvcUiLayer *ly, const char *name, int clear_flag);
void zvc_ui_layer_top(uint32_t layer);
void zvc_ui_layer_active(uint32_t layer, int on);
/* 置顶并激活（显示）；仅取消激活（隐藏）。 */
void zvc_ui_layer_show(uint32_t layer);
void zvc_ui_layer_hide(uint32_t layer);

/* ---------------- 控件池 ---------------- */
/* 从 libObj operator new 分配 bytes 字节并清零；失败返回 NULL。 */
void *zvc_ui_pool_alloc(uint32_t bytes);

/* 非负整数 -> IEEE754 float 位型（纯整数运算，避免软浮点 helper）。 */
uint32_t zvc_ui_fbits(uint32_t v);

/* ---------------- GEN_Panel ---------------- */
void zvc_ui_panel_color(void *p, ZvcUiColor c);
/* 整数坐标版本（内部经 zvc_ui_fbits 转位型，不产生浮点运算）。 */
void zvc_ui_panel_rect_i(void *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void zvc_ui_panel_rect(void *p, float x, float y, float w, float h);
/* 构造 Panel：CT -> W_LAYER -> 位置/尺寸 -> 颜色。 */
void zvc_ui_panel_init(const ZvcUiLayer *ly, void *p,
                       float x, float y, float w, float h, ZvcUiColor c);
void zvc_ui_panel_init_i(const ZvcUiLayer *ly, void *p,
                         uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                         ZvcUiColor c);

/* ---------------- GEN_Label ---------------- */
/* 写属性表/字体（属性写入类，只允许 action/enter 上下文）。 */
void zvc_ui_label_font(void *p, uint32_t font_attr);
/* 构造 Label：CT -> 写 attr[6] -> LABEL_FNT -> 校验文本子控件 ->
 * W_LAYER -> 位置/尺寸 -> 对齐 -> 文本。attr 为 NULL 时用默认属性表。
 * 返回 1=成功，0=文本子控件为空/构造失败。 */
int zvc_ui_label_init(const ZvcUiLayer *ly, void *p,
                      float x, float y, float w, float h,
                      uint32_t ha, const char *text, const uint32_t *attr);
int zvc_ui_label_init_i(const ZvcUiLayer *ly, void *p,
                        uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                        uint32_t ha, const char *text, const uint32_t *attr);
/* 热更新已有 Label 的位置/尺寸（与 panel_rect_i 对称；不改对齐/字体/文本）。 */
void zvc_ui_label_rect_i(void *p, uint32_t x, uint32_t y, uint32_t w, uint32_t h);
void zvc_ui_label_text(void *p, const char *text);
