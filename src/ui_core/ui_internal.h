/* ui_core 内部共享声明（模块不包含本文件）。 */
#pragma once

#include "zvc_ui.h"
#include "a7c_ui_mod.h"
#include "a7c_mod_parse.h"
#include "zvc_ui_route.h"
#include "../sd_import/zvc_fsys.h"

extern ZvcUiRouteState zvc_ui_route_state;

struct ZvcUi {
    uint32_t view;
    const A7cUiModule *mod;
    void *pool;
    const A7cUiModule *pool_owner;
    uint32_t pool_bytes;
};

/* 核心自身 hub 描述符（ui_hub.c 定义）。 */
extern const A7cUiModule zvc_mod_hub;

/* 注册表（ui_registry.c）：首次使用惰性校验链接段并建立运行时表。 */
void a7c_ui_registry_init(void);
uint32_t zvc_ui_module_count(void);
const A7cUiModule *zvc_ui_module_at(uint32_t i);
const A7cUiModule *zvc_ui_find_route(uint32_t route);
const A7cUiModule *zvc_ui_find_id(const char *id);
/* hub 兜底列表可见性：只声明 VIEW 入口的模块（原生视图接管，如 LUT选择）
 * 只能经 page7 直列入口的 VIEW token 进入，不在 hub 中重复列出。 */
int a7c_ui_module_hub_visible(const A7cUiModule *m);
/* 动态模块注册/注销：成功 0；失败返回 A7C_MOD_FAIL_DESC/DUP/NOMEM。 */
int32_t zvc_ui_registry_add(const A7cUiModule *m);
void zvc_ui_registry_remove(const A7cUiModule *m);

/* 共享 SD 目录扫描缓冲（a7c_ui_services.c；UI 线程串行复用，SD 服务 list 与
 * 模块扫描共用同一份 find_info + ents，勿嵌套调用）。 */
int32_t a7c_ui_sd_scan_shared(const char *dir, uint32_t want, uint32_t *count,
                              const ZvcFsysListEntry **ents);
int32_t a7c_ui_sd_subdir_exists(const char *parent, const char *want);

/* 核心服务（a7c_ui_services.c，设备侧实现）。 */
void a7c_ui_services_init(void);
const A7cUiHost *a7c_ui_host(void);
/* 按声明 ABI 返回只读 Host 兼容视图（5=184 B / 6=200 B / 7=188 B）；未知返回 0。 */
const A7cUiHost *a7c_ui_host_view(uint32_t abi);
int a7c_ui_title_valid(uint32_t id);
void *a7c_ui_pool_get(const A7cUiModule *m, uint32_t bytes);
void a7c_ui_pool_release(const A7cUiModule *m);
void a7c_ui_owner_enter(const A7cUiModule *m);
void a7c_ui_owner_leave(void);
void a7c_ui_enter_begin(const A7cUiModule *m);
void a7c_ui_enter_end(void);
void a7c_ui_leave_scope(const A7cUiModule *m);
void a7c_ui_services_set_current(const A7cUiModule *m);
void a7c_ui_services_set_busy(int busy);
int32_t a7c_ui_hooks_evt_dispatch(uint32_t mgr, uint32_t ev, uint32_t flag);
void a7c_ui_hooks_pump_dispatch(void);
int32_t a7c_ui_hooks_view_call(uint32_t kind, uint32_t a, uint32_t b,
                               uint32_t c, int32_t *out);
/* 触摸钩子：是否有注册节点、向当前活跃模块分发、核心帧泵轮询归一化。 */
int a7c_ui_hooks_touch_active(void);
int32_t a7c_ui_hooks_touch_dispatch(const ZvcUiTouchEvent *ev);
void a7c_ui_touch_pump(void);

/* page7 动态入口注册表（ui_core.c）：模块加载成功后注册其定义；卸载时移除。 */
void a7c_ui_page7_register(const A7cUiModule *m, const A7cPage7Def *def);
void a7c_ui_page7_remove(const A7cUiModule *m);
const ZvcPage7Item *zvc_ui_page7_entries(uint32_t *count);

/* 核心钩子跳板安装（ui_core.c）。 */
int32_t a7c_ui_evt_hook_install(void);
int32_t a7c_ui_pump_hook_install(void);
/* 原始触摸读取（zvc_ui_widget.c，libObj WidgetSystem 轮询；仅 ARM 有效）。 */
int32_t zvc_ui_touch_raw_poll(int16_t *x, int16_t *y, uint32_t *down);

/* 命令型模块注册表与核心通用命令页（ui_cmd_page.c）。 */
int32_t a7c_ui_cmd_register(const A7cUiModule *m, const A7cCmdDef *def,
                            uint32_t base, uint32_t span);
void a7c_ui_cmd_remove(const A7cUiModule *m);
uint32_t a7c_ui_cmd_count(const A7cUiModule *m);
int32_t a7c_ui_cmd_activate(const A7cUiModule *m);
const A7cUiModule *a7c_ui_cmd_page_module(void);
const A7cUiModule *a7c_ui_cmd_page_target(void);

/* 历史兼容规则（armed==2 旧路径，docs/40-UI与菜单/42 §7.1）：从非 0 armed 路由进入的
 * 非 hub PAGE 模块按 HUD 方式在 enter/draw 后合成 MENU 关闭宿主视图；hub 自身与 route=0
 * 不触发。v5 page7 token 直列入口走 ui_launch_route，仅 HUD 模块合成 MENU。
 * 纯函数供核心与主机单测共用。 */
static inline int zvc_ui_route_needs_host_close(uint32_t kind,
                                                uint32_t route_armed, int is_hub)
{
    return !is_hub &&
           (kind == (uint32_t)ZVC_UI_KIND_PAGE ||
            kind == (uint32_t)ZVC_UI_KIND_CMD) &&
           route_armed != 0u;
}
