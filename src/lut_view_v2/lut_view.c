/* preload 侧通用 VIEW 转发壳（架构划分方案 46）。
 *
 * 基座只保留通用 UI 路由状态 zvc_ui_route_state（armed/diag，36 B，与薄壳
 * 暂存区契约一致）与五站点薄转发桩：原生 view 站点触发后统一交 ui_core
 * 按 page7 token/kind 分发到活跃 VIEW 模块。
 * LUT 面板选择/微调状态属于 LUTSEL.7CM 模块私有（lutsel_state.h）；FL4/
 * catalog/选中与微调持久化在 LUTSEL，包库与导入在 LUTMGR。
 */
#include "../ui_core/zvc_ui_route.h"
#include "../ui_core/zvc_ui.h"

typedef int32_t i32;
typedef uint32_t u32;

/* 通用路由状态必须位于 preload 可写段，大小与 shell 暂存区一致（36 B）。 */
__attribute__((used))
ZvcUiRouteState zvc_ui_route_state = {
    .armed = 0u,
};

/* ================= 五站点薄转发桩（交 ui_core 统一路由） ================= */
__attribute__((used)) int lv_on_action(u32 view, u32 action, u32 param)
{
    (void)param;
    return zvc_ui_on_action(view, action);
}

__attribute__((used)) void lv_on_exit(u32 view)
{
    zvc_ui_on_exit(view);
}

__attribute__((used)) i32 lv_on_cursor(u32 view, i32 value, i32 item)
{
    return zvc_ui_on_cursor(view, value, item);
}

__attribute__((used)) u32 lv_on_setvis(u32 view, i32 row, u32 on)
{
    return zvc_ui_on_setvis(view, row, on);
}

__attribute__((used)) int lv_on_render(u32 view)
{
    return zvc_ui_on_render(view);
}
