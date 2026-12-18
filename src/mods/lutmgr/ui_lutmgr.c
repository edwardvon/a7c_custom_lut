/* LUTMGR.7CM —— LUT 管理模块（docs/40-UI与菜单/46 §3.3）。
 *
 * 职责：包库管理（SD B:/7CM/LUTS、/setting/a7c/packs 缓存、/setting/a7c/import
 * 收件箱）、列表/去重/排序/18 包上限、v1/v2 校验、导入/回滚、删除与活动包回落、
 * 三页签管理 UI；只原子写 /setting/a7c/look.conf，不加载 FL4、不碰运行期。
 * 默认 on_demand（缺省策略 0），不参与开机加载。
 */
#include "lutmgr_internal.h"
#include "../../zvc_lang.h"

#define A7C_UI_MOD_RAM_BUDGET 12288u

uint32_t g_mgr_pool_mem;
uint32_t g_mgr_pool_tag;

uint32_t mgr_pool_get(ZvcUi *ui)
{
    return ui ? (uint32_t)(uintptr_t)zvc_ui_pool(ui, MGR_UI_BYTES) : 0u;
}

static int32_t mgr_enter(ZvcUi *ui, uint32_t route)
{
    (void)route;
    return lut_manage_enter(ui);
}

static int32_t mgr_action(ZvcUi *ui, ZvcUiKey key)
{
    return lut_manage_action(ui, key);
}

static void mgr_draw(ZvcUi *ui)
{
    lut_manage_draw(ui);
}

static int32_t mgr_leave(ZvcUi *ui)
{
    return lut_manage_leave(ui);
}

const A7cUiModule zvc_mod_lutmgr = {
    .struct_size = (uint32_t)sizeof(A7cUiModule),
    .id = "lutmgr",
    .title = ZVC_TXT_LUT_MANAGE,
    .route = 0u,
    .kind = (uint32_t)ZVC_UI_KIND_PAGE,
    .panel_budget = (uint16_t)MGR_PANELS,
    .label_budget = (uint16_t)MGR_LABELS,
    .order = 20,
    .enter = mgr_enter,
    .action = mgr_action,
    .draw = mgr_draw,
    .leave = mgr_leave,
};
#if !defined(A7C_UI_DYNAMIC)
A7C_UI_MODULE_REGISTER(zvc_mod_lutmgr);
#endif

__attribute__((visibility("default")))
const A7cPage7Def a7c_mod_page7 = {
    .count = 1u,
    .entries = {
        { .title = ZVC_TXT_LUT_MANAGE, .route = 0u,
          .kind = A7C_PAGE7_KIND_PAGE, .order = 20 },
    },
};
