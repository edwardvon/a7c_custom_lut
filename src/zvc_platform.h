/* A7C（ILCE-7C 2.02）平台适配层：平台差异的唯一真源。
 *
 * 所有从上游搬来的运行时代码只通过本头文件取平台常量与能力位，
 * 避免地址/能力假设散落在各 .c 中。
 */
#pragma once

#include <stdint.h>

/* preload 与 zvc_boot 之间的运行期绑定 ABI。 */
#define ZVC_UI_ABI 1u

typedef struct {
    uint32_t abi;           /* +0x00 ZVC_UI_ABI */
    uint32_t view_base;     /* +0x04 viewUnified2 运行期基址 */
    uint32_t libobj_base;   /* +0x08 libObj 运行期基址 */
    uint32_t route_state;   /* +0x0C ZvcUiRouteState*（preload 内 zvc_ui_route_state） */
    uint32_t reserved0;     /* +0x10 保留，必须为 0 */
    uint32_t reserved1;     /* +0x14 保留，必须为 0 */
    uint32_t stage_route;   /* +0x18 page7 shim 侧路由状态*（deferred 下是 cave 暂存状态，
                             *       非 deferred 与 route_state 同址） */
    uint32_t reserved;      /* +0x1C 保留，必须为 0 */
} ZvcUiBinding;

_Static_assert(sizeof(ZvcUiBinding) == 32, "ZvcUiBinding ABI size");

/* 定义在 preload 的 zvc_runtime.c；boot 在装 hook 前写入。 */
extern ZvcUiBinding zvc_ui_binding;

/* ---------------- 已知地址（2026-11-28 实测，无 ASLR） ---------------- */
#define ZVC_VU2_BASE        0x16529000u  /* viewUnified2 r-xp 基址 */
#define ZVC_LIBOBJ_BASE     0x063DA000u  /* libObj r-xp 基址 */
#define ZVC_UI_CAVE_OFF     0x9E40A8u    /* 面板 cave 在 viewUnified2 内偏移 */
#define ZVC_UI_CAVE_SIZE    12000u       /* 连续零区长度 */
#define ZVC_UI_CAVE_VA      (ZVC_VU2_BASE + ZVC_UI_CAVE_OFF)

/* page7/菜单槽位与视图契约。 */
#define ZVC_PAGE7_ROWS      3u
#define ZVC_PAGE7_TABS      7u

/* ---------------- 平台能力位 ---------------- */
#define ZVC_PLATFORM_HAS_SD        0  /* 常规态 SD 断电（EIO），导入走 Wi-Fi 暂存 */
#define ZVC_PLATFORM_HAS_MENU_TOUCH 0 /* A7C 菜单触控不移植 */
#define ZVC_PLATFORM_HAS_EC_GAMMA  0  /* M1 侦察前按无 EC Gamma 四槽处理 */
#define ZVC_PLATFORM_HAS_LCD_CAL   1  /* A7C 2.02 路线 A LCD 校准：后端探针 + 面板第 4 页真机验收通过 */

/* libObj.so LkmLanguageIF::GetMode（含 Thumb 位）。A7C 2.02/2.03 同一偏移，
 * 符号 st_value = 0x15EB2D；真机读 [obj+0xC] = 7（简体中文）。 */
#define ZVC_LANG_GETMODE_OFF        0x15EB2Du

/* ---------------- 待定位占位（探测开关） ---------------- */
#define ZVC_PLATFORM_LANG_GETTER    ZVC_LANG_GETMODE_OFF
#define ZVC_PLATFORM_PP_PE_FLAG     0u /* PP/PE 标志地址待定位 */
#define ZVC_PLATFORM_LCD_PREVIEW_HOOK 0u /* LCD 预览钩子待定位 */
