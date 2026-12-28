/* LUTSEL.7CM —— LUT 选择器模块（docs/40-UI与菜单/46 §3.2）。
 *
 * 职责：开机加载（boot 策略），读 /setting/a7c/look.conf 定位活动 look 包，
 * 经通用 KMOD/MEM 服务加载 zvc_fl4.ko、灌入 catalog 并注入 viewUnified2 面板
 * 五站点；原生选择/微调接管；微调记忆经 a7c.cfg 持久化。
 * 不负责包库扫描/导入/删除/列表 UI（LUTMGR.7CM）。
 */
#include "lutsel_internal.h"
#include "../../zvc_lang.h"

/* 模块私有加载策略与通用服务依赖声明（见 lutsel_internal.h）。 */
#define A7C_UI_MOD_RAM_BUDGET 4096u

extern const A7cUiModule zvc_mod_lutsel;

static int g_lutsel_ready;

/* 开机加载后由装载器调用的模块初始化入口。 */
__attribute__((visibility("default")))
int32_t a7c_mod_init(void)
{
    if (lutsel_services_ready() != 0) {
        /* 服务缺失时降级保留模块（入口存在但 enter 拒绝），不因 init 负值被整体卸载。 */
        g_lutsel_ready = 0;
        return 0;
    }
    /* 1) viewUnified2 面板站点注入（失败由模块自行逆序回滚）。 */
    int prc = lutsel_init_panel();
    if (prc != 0) {
        /* 非原厂窗口或注入失败并已回滚：保持原厂视图与关闭态，不加载 FL4。 */
        g_lutsel_ready = 0;
        return 0;
    }
    g_lutsel_ready = 1;
    /* 2) 直出 JPG 元数据注入（libmpr 模板/EXIF UserComment 钩子，失败不影响主链）。 */
    (void)lutsel_exif_init();
    /* 3) look.conf → 活动包 → FL4 ko + catalog。初始提交不自动 apply，先标关闭态。 */
    (void)lutsel_reload_active();
    lutsel_exif_sync(0u, 0, 127);
    return 0;
}

static int32_t lutsel_enter(ZvcUi *ui, uint32_t route)
{
    /* 原生选择接管只允许经 page7 VIEW token 的 route=1 进入；其余入口
     * （误从 hub 以 route=0 启动等）直接拒绝，避免半接管叠加原厂微调空间。 */
    if (route != LUTSEL_ROUTE || !g_lutsel_ready)
        return 0;
    /* 每次进入选择器按 look.conf 重新加载（管理器切换后此处生效）。 */
    (void)lutsel_reload_active();
    return lut_select_enter(ui);
}

static int32_t lutsel_action(ZvcUi *ui, ZvcUiKey key)
{
    (void)ui;
    (void)key;
    return 0;
}

static void lutsel_draw(ZvcUi *ui)
{
    (void)ui;
}

static int32_t lutsel_leave(ZvcUi *ui)
{
    (void)ui;
    uint32_t close_to_view = lutsel_take_close_to_view();
    /* 核心在 VIEW_EXIT（sel_on_exit 已回滚/还原）之后才调用 leave，
     * 此时会话内交互已结束，释放 5 个 VIEW_* 钩子（下次 enter 重新原子注册）。 */
    lut_select_hooks_del();
    if (close_to_view)
        return (int32_t)ZVC_UI_LEAVE_CLOSE_TO_VIEW;
    return (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7;
}

const A7cUiModule zvc_mod_lutsel = {
    .struct_size = (uint32_t)sizeof(A7cUiModule),
    .id = "lutsel",
    .title = ZVC_TXT_LUT_SELECT,
    .route = LUTSEL_ROUTE,
    .kind = (uint32_t)ZVC_UI_KIND_PAGE,
    .panel_budget = 1u,
    .label_budget = 1u,
    .order = LUTSEL_ORDER,
    .enter = lutsel_enter,
    .action = lutsel_action,
    .draw = lutsel_draw,
    .leave = lutsel_leave,
};
#if !defined(A7C_UI_DYNAMIC)
A7C_UI_MODULE_REGISTER(zvc_mod_lutsel);
#endif

__attribute__((visibility("default")))
const A7cPage7Def a7c_mod_page7 = {
    .count = 1u,
    .entries = {
        { .title = ZVC_TXT_LUT_SELECT, .route = LUTSEL_ROUTE,
          .kind = A7C_PAGE7_KIND_VIEW, .order = 10 },
    },
};
