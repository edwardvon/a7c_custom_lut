/* ZvcLookAdjust 6 B 布局（原定义于 src/fl4_kmod/dyn_look.h）。
 *
 * 提取为中性 ABI 头，供依赖旧 Host v2-v4 A7cLutSlot 的公共头 a7c_ui_mod.h
 * 引用而不引入 FL4 控制接口；FL4 模块与 LUT 模块仍经 dyn_look.h 使用其
 * 控制常量与辅助函数（dyn_look.h 内部包含本头）。 */
#pragma once

#include <stdint.h>

typedef struct {
    int8_t contrast, saturation, highlights, shadows;
    uint8_t fade, strength10;
} ZvcLookAdjust;

#if defined(__arm__) && !defined(ZVC_PACK_HOST)
_Static_assert(sizeof(ZvcLookAdjust) == 6, "adjust layout");
#endif
