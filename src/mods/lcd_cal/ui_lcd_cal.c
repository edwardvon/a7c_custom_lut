/* LCD 校准模块：原 LUT 管理第 4 页的 HUD 调试入口迁出为独立模块。
 *
 * HUD 本体与泵/hook 在同目录 lcd_hud.c（不改动）；这里只做模块壳：
 * 宿主标志、进入/退出与按键映射到 lcd_hud_host_action 的既有动作码。
 */
#include "../../ui_core/zvc_ui.h"
#include "../../ui_core/a7c_ui_mod.h"
#include "../../zvc_lang.h"
#include "lcd_hud.h"

/* 无 Host mem_alloc 动态分配；面板/标签池经 zvc_ui_pool 由核心按 owner 提供。 */
#define A7C_UI_MOD_RAM_BUDGET 0u

/* boot 策略：冷开机首帧由核心帧泵装载并执行 a7c_mod_init（校准生效 hook），
 * HUD 调节界面仍只在进入菜单入口时 enter 构建。 */
#define A7C_UI_MOD_POLICY 1u

/* 模块私有预算/路由/排序（核心不再集中登记）。 */
#define A7C_LCD_CAL_PANELS 10u
#define A7C_LCD_CAL_LABELS 16u
#define A7C_LCD_CAL_ROUTE  0u
#define A7C_LCD_CAL_ORDER  30

/* 宿主耦合接口保留在 lcd_hud.c，仅本模块使用（见 lcd_hud.h 注释）。 */
extern void lcd_hud_set_host(int on);
extern void lcd_hud_host_exited(void);
extern int lcd_hud_host_action(uint32_t action);

/* 模块加载后由装载器调用：从 SD 读取已保存的校准并自动应用。 */
__attribute__((visibility("default")))
int32_t a7c_mod_init(void)
{
    lcd_hud_preload();
    return 0;
}

static int32_t lcd_cal_enter(ZvcUi *ui, uint32_t route)
{
    (void)route;
    lcd_hud_set_host(1);
    lcd_hud_enter(ui);
    return 1;
}

static int32_t lcd_cal_action(ZvcUi *ui, ZvcUiKey key)
{
    (void)ui;
    uint32_t raw;
    switch (key) {
    case ZVC_UI_KEY_UP:    raw = 20u; break;
    case ZVC_UI_KEY_DOWN:  raw = 21u; break;
    case ZVC_UI_KEY_LEFT:  raw = 6u; break;
    case ZVC_UI_KEY_RIGHT: raw = 5u; break;
    case ZVC_UI_KEY_OK:    raw = 1u; break;
    default:               return 0;
    }
    return lcd_hud_host_action(raw);
}

static void lcd_cal_draw(ZvcUi *ui)
{
    (void)ui;
}

static int32_t lcd_cal_leave(ZvcUi *ui)
{
    (void)ui;
    lcd_hud_host_exited();
    return (int32_t)ZVC_UI_LEAVE_CLOSE_TO_VIEW;
}

const A7cUiModule zvc_mod_lcd_cal = {
    .struct_size = (uint32_t)sizeof(A7cUiModule),
    .id = "lcd_cal",
    .title = ZVC_TXT_LCD,
    .route = A7C_LCD_CAL_ROUTE,
    .kind = (uint32_t)ZVC_UI_KIND_HUD,
    .panel_budget = (uint16_t)A7C_LCD_CAL_PANELS,
    .label_budget = (uint16_t)A7C_LCD_CAL_LABELS,
    .order = A7C_LCD_CAL_ORDER,
    .enter = lcd_cal_enter,
    .action = lcd_cal_action,
    .draw = lcd_cal_draw,
    .leave = lcd_cal_leave,
};
#if !defined(A7C_UI_DYNAMIC)
A7C_UI_MODULE_REGISTER(zvc_mod_lcd_cal);
#endif

/* page7 入口定义：模块成功加载后由核心解析并注入；无 LCDCAL.7CM 即不显示。 */
__attribute__((visibility("default")))
const A7cPage7Def a7c_mod_page7 = {
    .count = 1u,
    .entries = {
        { .title = ZVC_TXT_LCD, .route = 0u,
          .kind = A7C_PAGE7_KIND_PAGE, .order = 30 },
    },
};
