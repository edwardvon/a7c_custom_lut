/* 基座通用 UI 路由状态（原 LvState 中仅 armed/diag 的通用子集）。
 *
 * 布局契约：
 *   - armed 固定在偏移 0：page7 shim 的 P7Cfg.panel_armed_off=0，
 *     deferred loader 的 sync_armed 也按偏移 0 把暂存 armed 搬到 live；
 *   - 其余字段仅核心诊断用，不持久化、不承载 LUT 业务数据。
 * LUT 面板选择/微调状态属于 LUTSEL.7CM 私有（src/mods/lutsel/lutsel_state.h）。
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t armed;   /* +0x00 page7 动态入口 token / hub / 3=重开第7页签请求 */
    uint32_t diag[8]; /* +0x04 诊断计数，不持久化 */
} ZvcUiRouteState;

_Static_assert(offsetof(ZvcUiRouteState, armed) == 0u, "armed must be at offset 0");
_Static_assert(sizeof(ZvcUiRouteState) == 36u, "ZvcUiRouteState ABI size");
