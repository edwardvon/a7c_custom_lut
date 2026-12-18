/* 自绘 UI 设计 token（docs/40-UI与菜单/38 §2）：核心统一定义，模块只引用 token，禁止散落
 * 硬编码色值/画布尺寸。所有模块经 zvc_ui_widget.h 间接包含本头；也可直接
 * include "zvc_ui_theme.h"（已列入核心公共头白名单）。
 */
#pragma once

#include <stdint.h>

/* 控件颜色，布局与 libObj Panel::setColor 期望的 4 字节 RGBA 一致。 */
typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
} ZvcUiColor;

#define ZVC_UI_RGBA(r, g, b, a) \
    ((ZvcUiColor){(uint8_t)(r), (uint8_t)(g), (uint8_t)(b), (uint8_t)(a)})

/* ---------------- 颜色 token（docs/40-UI与菜单/38 §2.1） ---------------- */
#define ZVC_UI_COLOR_TRANSPARENT ((ZvcUiColor){0u, 0u, 0u, 0u})
#define ZVC_UI_COLOR_BG          ((ZvcUiColor){0u, 0u, 0u, 255u})    /* #000000 菜单页背景 */
#define ZVC_UI_COLOR_HUD_BG      ((ZvcUiColor){10u, 10u, 10u, 255u}) /* #0A0A0A HUD 条底色 */
#define ZVC_UI_COLOR_ROW_BG      ((ZvcUiColor){20u, 20u, 20u, 255u}) /* #141414 列表普通行 */
#define ZVC_UI_COLOR_ACCENT      ((ZvcUiColor){242u, 108u, 0u, 255u}) /* #F26C00 主强调/选中行 */
#define ZVC_UI_COLOR_TEXT        ((ZvcUiColor){255u, 255u, 255u, 255u}) /* #FFFFFF 主文字 */
#define ZVC_UI_COLOR_TEXT_DIM    ((ZvcUiColor){160u, 160u, 160u, 255u}) /* #A0A0A0 次文字 */
#define ZVC_UI_COLOR_DISABLED    ((ZvcUiColor){102u, 102u, 102u, 255u}) /* #666666 禁用/空态 */
#define ZVC_UI_COLOR_DIVIDER     ((ZvcUiColor){58u, 58u, 58u, 255u}) /* #3A3A3A 内容分隔 */
#define ZVC_UI_COLOR_SOFTKEY_BORDER ZVC_UI_COLOR_TEXT /* #FFFFFF 软键/描边框 */
#define ZVC_UI_COLOR_DANGER      ((ZvcUiColor){217u, 72u, 63u, 255u}) /* #D9483F 警示/删除确认 */
#define ZVC_UI_COLOR_DANGER_BG   ((ZvcUiColor){74u, 23u, 23u, 255u}) /* 删除确认底（暗红） */
#define ZVC_UI_COLOR_TAB_BLUE    ((ZvcUiColor){45u, 109u, 181u, 255u}) /* #2D6DB5 包列表块 */
#define ZVC_UI_COLOR_TAB_GREEN   ((ZvcUiColor){47u, 143u, 91u, 255u}) /* #2F8F5B 导入块 */
#define ZVC_UI_COLOR_TAB_RED     ((ZvcUiColor){181u, 74u, 63u, 255u}) /* #B54A3F 删除块 */
#define ZVC_UI_COLOR_TAB_BLUE_ON  ((ZvcUiColor){76u, 148u, 224u, 255u}) /* 当前页块高亮 */
#define ZVC_UI_COLOR_TAB_GREEN_ON ((ZvcUiColor){70u, 184u, 122u, 255u})
#define ZVC_UI_COLOR_TAB_RED_ON   ((ZvcUiColor){222u, 92u, 78u, 255u})

/* 取一个 token 的 RGB 并替换 alpha（半透明 HUD/警示底用）。 */
#define ZVC_UI_COLOR_ALPHA(c, a) \
    ((ZvcUiColor){(uint8_t)((c).r), (uint8_t)((c).g), (uint8_t)((c).b), \
                  (uint8_t)(a)})

/* ---------------- 画布/栅格 token（docs/40-UI与菜单/38 §2.3） ---------------- */
#define ZVC_UI_SCREEN_W 640u
#define ZVC_UI_SCREEN_H 480u
#define ZVC_UI_GRID     8u
#define ZVC_UI_SAFE_X   12u
#define ZVC_UI_SAFE_Y   12u
#define ZVC_UI_RADIUS   0u /* 硬边直角，禁止圆角 */
#define ZVC_UI_BORDER   2u /* 描边/软键边框宽度 */
