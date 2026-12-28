/* LUTMGR.7CM（LUT 管理器）内部声明。 */
#pragma once

#include <stdint.h>
#include "../../ui_core/a7c_ui_mod.h"
#include "../../ui_core/zvc_ui.h"
#include "../../ui_core/zvc_ui_widget.h"

#define A7C_UI_MOD_POLICY 0u
/* C3：网页/7790 已迁入 PHONELINK；LUTMGR 只保留包库 UI（FS/SD/MEM）。 */
#define A7C_UI_MOD_SERVICES {{A7C_UI_SVC_FS, 2u}, {A7C_UI_SVC_SD, 1u}, {A7C_UI_SVC_MEM, 1u}}

#define MGR_PANELS 15u
#define MGR_LABELS 20u
#define MGR_UI_BYTES ZVC_UI_BYTES(MGR_PANELS, MGR_LABELS)

extern uint32_t g_mgr_pool_mem;
extern uint32_t g_mgr_pool_tag;
uint32_t mgr_pool_get(ZvcUi *ui);

static inline uint8_t *mgr_panel_ptr(uint32_t i)
{
    return (uint8_t *)(uintptr_t)(g_mgr_pool_mem + i * ZVC_UI_PANEL_SLOT);
}

static inline uint8_t *mgr_label_ptr(uint32_t i)
{
    return (uint8_t *)(uintptr_t)(g_mgr_pool_mem +
                                  MGR_PANELS * ZVC_UI_PANEL_SLOT +
                                  i * ZVC_UI_LABEL_SLOT);
}

/* 包库/导入/激活/删除（lutmgr_store.c，经通用 FS/SD/MEM 服务）。 */
int32_t mgr_list_packs(A7cPackInfo *out, uint32_t cap, char *active,
                       uint32_t active_cap);
int32_t mgr_list_imports(A7cPackInfo *out, uint32_t cap, uint32_t *out_count);
int32_t mgr_activate(const char *name);
int32_t mgr_import_one(const char *name);
int32_t mgr_delete(const char *name, int32_t *out_fallback);

/* 管理页。 */
int32_t lut_manage_enter(ZvcUi *ui);
int32_t lut_manage_action(ZvcUi *ui, ZvcUiKey key);
void lut_manage_draw(ZvcUi *ui);
int32_t lut_manage_leave(ZvcUi *ui);
