/* LUTMGR.7CM（LUT 管理器）内部声明。 */
#pragma once

#include <stdint.h>
#include "../../ui_core/a7c_ui_mod.h"
#include "../../ui_core/zvc_ui.h"
#include "../../ui_core/zvc_ui_widget.h"

#define A7C_UI_MOD_POLICY 0u
#define A7C_UI_MOD_SERVICES {{A7C_UI_SVC_FS, 2u}, {A7C_UI_SVC_TIME, 1u}, {A7C_UI_SVC_SD, 1u}, {A7C_UI_SVC_MEM, 1u}, {A7C_UI_SVC_NET, 1u}}

#define MGR_PANELS 16u
#define MGR_LABELS 21u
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

/* 供 lut_web.c 复用的最小入口（不改现有语义）。 */
const A7cUiFsV2Vt *mgr_fs_vt(void);
const A7cUiSdVt *mgr_sd_vt(void);
const A7cUiMemVt *mgr_mem_vt(void);
int32_t mgr_name_check(const char *name);
int32_t mgr_active_name(char *out, uint32_t cap);

/* Wi-Fi 网页管理（lut_web.c）。 */
#define LUT_WEB_OK            0
#define LUT_WEB_ERR_SERVICE (-1)
#define LUT_WEB_ERR_NOMEM   (-2)
#define LUT_WEB_ERR_INUSE   (-3)
#define LUT_WEB_ERR_LISTEN  (-4)
#define LUT_WEB_PORT         7790u
int32_t lut_web_start(char *ip_out, uint32_t ip_cap, char *token_out,
                      uint32_t token_cap);
void lut_web_stop(void);
void lut_web_pump(void);
uint32_t lut_web_state(void); /* 0=停止 1=等待连接 2=传输中 */
uint32_t lut_web_take_dirty(void); /* 成功上传/删除后置位，由 UI 取走刷新列表 */
const char *lut_web_ip(void);
const char *lut_web_token(void);
void lut_web_refresh_token(void);

/* 管理页。 */
int32_t lut_manage_enter(ZvcUi *ui);
int32_t lut_manage_action(ZvcUi *ui, ZvcUiKey key);
void lut_manage_draw(ZvcUi *ui);
int32_t lut_manage_leave(ZvcUi *ui);
