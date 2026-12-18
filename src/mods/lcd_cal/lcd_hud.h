/* 独立 LCD 校准 HUD（原厂 libObj WidgetSystem 图层 + GEN_Panel/GEN_Label）。
 *
 * 入口由统一菜单模块 ui_lcd_cal.c 驱动（宿主耦合的 set_host/host_exited/
 * host_action 声明在该模块内部）。HUD 激活后跨取景 / 回放视图保持显示；
 * 参数经 v7 SD 服务持久化到 B:/7CM/LCDCAL.CFG，模块加载/首次进入时自动
 * 载入并在 enabled 时应用到显示页 RAM，重启由 SD 配置恢复。
 */
#pragma once

#include <stdint.h>
#include "../../ui_core/zvc_ui.h"

/* 重新把 HUD 图层置顶显示（宿主层刷新后调用）。 */
void lcd_hud_retop(void);

/* 独立激活 / 退出（入口与退出解耦的稳定 API）。 */
void lcd_hud_enter(ZvcUi *ui);
void lcd_hud_exit(void);
int lcd_hud_active(void);

/* 模块加载时调用：读 SD B:/7CM/LCDCAL.CFG 并在 enabled 时恢复校准（幂等）。 */
void lcd_hud_preload(void);

/* EventManager::push 入口 hook 的 C 处理器（经 Host hook_add 注册、由核心
 * 跳板统一分发）：返回 1 = 消费事件，0 = 原样放行。 */
int lcd_hud_evt_hook(uint32_t mgr, uint32_t ev, uint32_t flag);
