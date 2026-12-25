/* 统一自绘菜单接口层（S1）：模块只看到这个头文件。
 *
 * 设计见 docs/40-UI与菜单/40、接口说明见 docs/40-UI与菜单/41、视觉规范见 docs/40-UI与菜单/38。
 * 模块不出现 libObj 地址常量与原生 view action 号；控件构造只走
 * zvc_ui_widget.h 的核心原语。
 */
#pragma once

#include <stdint.h>

typedef struct ZvcUi ZvcUi; /* 核心句柄，不透明 */

/* 统一按键（核心把原生 view action 归一化后交给模块）。 */
typedef enum {
    ZVC_UI_KEY_UP = 1,
    ZVC_UI_KEY_DOWN,
    ZVC_UI_KEY_LEFT,
    ZVC_UI_KEY_RIGHT,
    ZVC_UI_KEY_OK,
    ZVC_UI_KEY_BACK,
    ZVC_UI_KEY_MENU,
    ZVC_UI_KEY_PLAYBACK,
    ZVC_UI_KEY_DIAL,
    ZVC_UI_KEY_REFRESH_PASS,
    ZVC_UI_KEY_REFRESH
} ZvcUiKey;

/* 触摸事件（可选输入，经 A7C_HOOK_TOUCH 注册回调；由核心在 UI 线程分发）。
 * 坐标为逻辑屏幕坐标（640×480 左上原点），仅当前活跃模块收到其注册的回调。 */
typedef enum {
    ZVC_UI_TOUCH_DOWN = 1,
    ZVC_UI_TOUCH_MOVE = 2,
    ZVC_UI_TOUCH_UP = 3,
    ZVC_UI_TOUCH_CANCEL = 4
} ZvcUiTouchPhase;

#define ZVC_UI_TOUCH_FLAG_MOVED 1u /* 距 DOWN 起点超过 tap 阈值（20px） */

typedef struct ZvcUiTouchEvent {
    uint32_t phase;   /* ZvcUiTouchPhase */
    int16_t  x, y;    /* 当前坐标（0..639 / 0..479） */
    int16_t  sx, sy;  /* DOWN 起点坐标 */
    uint32_t flags;   /* ZVC_UI_TOUCH_FLAG_* */
} ZvcUiTouchEvent;

typedef enum {
    ZVC_UI_KIND_PAGE = 1, /* 占用 view 0x20 宿主，全屏自绘菜单页 */
    ZVC_UI_KIND_HUD = 2,  /* 跨 view 叠加层（自带 layer 与键 hook） */
    ZVC_UI_KIND_CMD = 3   /* 命令型模块：核心通用命令页渲染/交互（模块只声明 a7c_mod_cmds） */
} ZvcUiKind;

typedef enum {
    ZVC_UI_LEAVE_STAY = 0,          /* 留在宿主内（返回上一级/首页） */
    ZVC_UI_LEAVE_CLOSE_TO_VIEW = 1, /* 关闭 view 0x20，停在取景/回放 */
    ZVC_UI_LEAVE_CLOSE_TO_TAB7 = 2, /* 关闭 view 0x20 并回第 7 页签 */
    /* 值 3 为历史遗留：当前核心与 CLOSE_TO_TAB7 等价（回第 7 页签），
     * 不提供“停在 hub”语义；新模块请直接返回 CLOSE_TO_TAB7。 */
    ZVC_UI_LEAVE_CLOSE_TO_HUB = 3
} ZvcUiLeave;

/* 模块描述符（ABI 固定 44 B @ ARM32；字段只增不改序）。 */
typedef struct A7cUiModule {
    uint32_t struct_size;     /* sizeof(A7cUiModule) */
    const char *id;           /* 稳定标识，如 "lut_manage" / "lcd_cal" */
    uint32_t title;           /* zvc_lang 文本 ID（ZVC_TXT_*） */
    uint32_t route;           /* 模块路由标识；page7 直接入口的 route 由入口显式声明 */
    uint32_t kind;            /* ZvcUiKind */
    uint16_t panel_budget;    /* 向核心申请的 Panel 预算 */
    uint16_t label_budget;    /* 向核心申请的 Label 预算 */
    int16_t order;            /* 首页排序（小在前） */

    int32_t (*enter)(ZvcUi *ui, uint32_t route); /* action 上下文，非 0=成功 */
    int32_t (*action)(ZvcUi *ui, ZvcUiKey key);  /* 1=消费，0=交还核心 */
    void (*draw)(ZvcUi *ui);                     /* 仅 enter/action 上下文调用 */
    int32_t (*leave)(ZvcUi *ui);                 /* 返回 ZvcUiLeave */
} A7cUiModule;

#if defined(__arm__)
_Static_assert(sizeof(A7cUiModule) == 44u, "A7cUiModule ABI size");
#endif

/* 控件预算上限。
 * 模块预算合计（含 hub）硬封顶：48 Panel + 96 Label = 120 KB；
 * 核心通用命令页（ZVC_UI_KIND_CMD）另需固定 5 Panel + 14 Label，独立预扣在
 * ZVC_UI_MAX_* 中，不占模块预算（全局硬顶 53 Panel + 110 Label，约 136.5 KB）。 */
#define ZVC_UI_MOD_PANELS_MAX 48u
#define ZVC_UI_MOD_LABELS_MAX 96u
#define ZVC_CMD_PANELS 5u
#define ZVC_CMD_LABELS 14u
#define ZVC_UI_MAX_PANELS (ZVC_UI_MOD_PANELS_MAX + ZVC_CMD_PANELS)
#define ZVC_UI_MAX_LABELS (ZVC_UI_MOD_LABELS_MAX + ZVC_CMD_LABELS)

#define ZVC_UI_BYTES(panels, labels) \
    ((uint32_t)(panels) * 0x200u + (uint32_t)(labels) * 0x400u)

/* 同时可注册/可加载的模块上限（含静态与后续动态模块）。 */
#define A7C_UI_MAX_MODULES 16u

/* 核心自身 hub 的预算与路由（其它模块的预算/路由常量由各模块私有定义）。
 * hub 实际使用 5 Panel + 9 Label，预算按实际用量声明以给 LUT 管理页留额度。 */
#define ZVC_MOD_HUB_PANELS 5u
#define ZVC_MOD_HUB_LABELS 9u
#define ZVC_MOD_HUB_ROUTE  2u

/* 链接段自注册：模块在定义描述符的文件里写一行
 *   A7C_UI_MODULE_REGISTER(zvc_mod_<id>);
 * 链接器合成 __start_a7c_ui_modules / __stop_a7c_ui_modules，核心按段遍历。 */
extern const A7cUiModule *const __start_a7c_ui_modules[];
extern const A7cUiModule *const __stop_a7c_ui_modules[];
#define A7C_UI_MODULE_REGISTER(sym) \
    const A7cUiModule *const a7c_ui_reg_##sym \
        __attribute__((used, section("a7c_ui_modules"))) = &sym;

/* 核心服务（模块可用）。 */
uint32_t zvc_ui_view(const ZvcUi *ui);
void *zvc_ui_pool(ZvcUi *ui, uint32_t bytes);
int32_t zvc_ui_launch(ZvcUi *ui, const A7cUiModule *mod);

/* 宿主五站点统一入口（由平台层转发；核心按 page7 token/kind 分发给活跃 VIEW 模块）。 */
uint32_t zvc_ui_on_setvis(uint32_t view, int32_t row, uint32_t on);
int32_t zvc_ui_on_action(uint32_t view, uint32_t raw);
int32_t zvc_ui_on_cursor(uint32_t view, int32_t value, int32_t item);
int32_t zvc_ui_on_render(uint32_t view);
void zvc_ui_on_exit(uint32_t view);

/* 向 EventManager 队列投递合成 MENU 按下事件（armed=3 由 page7 shim 消费）。 */
void zvc_ui_reopen_menu_tab7(void);
