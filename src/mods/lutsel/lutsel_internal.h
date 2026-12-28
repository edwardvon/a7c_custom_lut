/* LUTSEL.7CM（LUT 选择器）内部声明。
 *
 * 模块只 include 核心公共头与允许的共享头；通过 v7 通用服务访问文件/SD/内核
 * 模块/内存，不依赖 host_svc 内部实现，也不与 LUTMGR 共享内存状态。
 */
#pragma once

#include <stdint.h>
#include "../../ui_core/a7c_ui_mod.h"
#include "../../ui_core/zvc_ui.h"
#include "../../ui_core/zvc_ui_widget.h"
#include "lutsel_state.h"
#include "look_bundle.h"

#define A7C_UI_MOD_POLICY 1u
#define A7C_UI_MOD_SERVICES {{A7C_UI_SVC_FS, 2u}, {A7C_UI_SVC_SD, 1u}, {A7C_UI_SVC_KMOD, 1u}, {A7C_UI_SVC_MEM, 1u}}

#define LUTSEL_ROUTE 1u
#define LUTSEL_ORDER 10

#define LUTSEL_LOOK_CONF "/setting/a7c/look.conf"
#define LUTSEL_LOOK_CONF_TMP "/setting/a7c/look.conf.tmp"
/* 选择器运行文件统一放 SD 独立目录 B:/7CM/LUTSEL/（不混入 B:/7CM/LUTS 包库）：
 *   zvc_fl4.ko       FL4 内核模块（唯一来源）
 *   a7c_looks.bin    单包回退（look.conf 缺失/非法/损坏时使用） */
#define LUTSEL_RUNTIME_DIR "B:/7CM/LUTSEL"
#define LUTSEL_LEGACY_LOOKS "B:/7CM/LUTSEL/a7c_looks.bin"
#define LUTSEL_KO_SD "B:/7CM/LUTSEL/zvc_fl4.ko"
#define LUTSEL_CFG_PATH "/setting/a7c/a7c.cfg"
#define LUTSEL_CFG_TMP "/setting/a7c/a7c.cfg.new"
/* 旧版每包微调/选中记忆：仅在新 a7c.cfg 缺失时一次性迁移当前活动包。 */
#define LUTSEL_LEGACY_ADJ "/setting/a7c/look_adj.bin"
#define LUTSEL_LEGACY_SEL "/setting/a7c/pack_sel.bin"

/* 模块私有面板选择状态（不与基座路由状态共享）。 */
extern LvState g_sel;
extern char g_sel_code[NUM_SLOTS][5];
extern ZvcBundleMeta g_sel_meta;
extern char g_sel_path[96];

/* 通用服务后端（lutsel_backend.c）。 */
int lutsel_services_ready(void);
int lutsel_init_panel(void);
int lutsel_init_fl4(const uint8_t *bundle, uint32_t len, uint32_t sel,
                    const ZvcLookAdjust *sel_adj);
int lutsel_reload_active(void);
int lutsel_cfg_load(void);
int lutsel_cfg_save(uint32_t sel);
int lutsel_kmod_ctrl(uint32_t fd, uint32_t a, uint32_t b);

/* 原生选择接管（route=1）。 */
int32_t lut_select_enter(ZvcUi *ui);
/* 摘除本模块注册的全部 VIEW_* 钩子（leave 在核心派发 VIEW_EXIT 之后调用）。 */
void lut_select_hooks_del(void);
/* OK 提交成功后的退出目标查询（读取即清零）。 */
uint32_t lutsel_take_close_to_view(void);

/* 直出 JPG 元数据注入（lutsel_exif.c）：libmpr XMP 模板 + EXIF UserComment。 */
int lutsel_exif_init(void);
void lutsel_exif_sync(uint32_t sel, const ZvcLookAdjust *adj,
                      int32_t sharpness);
