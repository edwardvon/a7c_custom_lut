/* PHONELINK.7CM（手机直连）内部声明。
 *
 * 职责：boot 常驻模块；入口二选一：
 *   1) page7「手机直连」按 OK：调原厂 viewManagerIf::openView(0xB0,0)；
 *   2) 手机 BLE 连接到相机（路线 B）：常驻钩子监听 LowEnergy 事件，置 pending，
 *      由常驻帧泵在 UI 线程自动执行同一会话启动流程。
 * 会话启动后依次 arm 内置 DLNA RAW 补丁、监听 7790 管理服务，生命周期
 * （离开页面保持、停止/空闲超时/原厂视图退出收尾）。
 * 不写 flash、不触碰 ui_core/preload；IDLE 帧泵只做 pending/一次性钩子安装检查。
 */
#pragma once

#include <stdint.h>
#include "../../ui_core/a7c_ui_mod.h"
#include "../../ui_core/zvc_ui.h"
#include "../../ui_core/zvc_ui_widget.h"

#define A7C_UI_MOD_POLICY 1u
#define A7C_UI_MOD_SERVICES {{A7C_UI_SVC_FS, 2u}, {A7C_UI_SVC_SD, 1u}, {A7C_UI_SVC_TIME, 1u}, {A7C_UI_SVC_MEM, 2u}, {A7C_UI_SVC_NET, 1u}, {A7C_UI_SVC_PM, 1u}, {A7C_UI_SVC_HOOK, 1u}}

#define PL_PANELS 8u   /* 页面 7 + 原厂页叠加条 1 */
#define PL_LABELS 16u  /* 页面 14 + 原厂页叠加条 2 */
#define PL_UI_BYTES ZVC_UI_BYTES(PL_PANELS, PL_LABELS)
#define PL_SESSION_IDLE_MS 600000u  /* 10 分钟无请求自动停止 */
#define PL_START_TIMEOUT_MS 25000u  /* 原厂视图/热点/DLNA 未就绪回滚超时 */
#define PL_DLNA_POLL_START_MS 200u  /* STARTING 期间 DLNA 基址/状态轮询周期 */
#define PL_DLNA_POLL_SERVE_MS 1000u /* SERVING 期间状态轮询周期 */
#define PL_READY_DELAY_MS 4000u     /* 动作 14/2 后等待热点起来的宽限（实测约 3.2s） */
#define PL_SWITCH_CLEAR_MS 800u     /* openView 后 leave 视图切换标记保护期 */
#define PL_VIEW_REJECT_MS 2000u     /* 未创建视图且无 DLNA 时快速判定原厂拒绝 */
#define PL_FIELD_POLL_MS 100u       /* 轮询原厂 view 字段（ProductInitialize/模型请求）周期 */
#define PL_GATE_HOLD_MS 1200u       /* 切视图后保持可用性门禁补丁的宽限 */
#define PL_DLNA_PORT 64321u
#define PL_DLNA_PORT2 60151u        /* 原厂 Send to Smartphone 伴随端口 */

extern uint32_t g_pl_pool_mem;
extern uint32_t g_pl_pool_tag;

static inline uint8_t *pl_panel_ptr(uint32_t i)
{
    return (uint8_t *)(uintptr_t)(g_pl_pool_mem + i * ZVC_UI_PANEL_SLOT);
}

static inline uint8_t *pl_label_ptr(uint32_t i)
{
    return (uint8_t *)(uintptr_t)(g_pl_pool_mem +
                                  PL_PANELS * ZVC_UI_PANEL_SLOT +
                                  i * ZVC_UI_LABEL_SLOT);
}

/* 包库服务端逻辑（phonelink_store.c，与 LUTMGR 同契约源码，独立编译进本模块）。 */
int32_t mgr_list_packs(A7cPackInfo *out, uint32_t cap, char *active,
                       uint32_t active_cap);
int32_t mgr_list_imports(A7cPackInfo *out, uint32_t cap, uint32_t *out_count);
int32_t mgr_activate(const char *name);
int32_t mgr_import_one(const char *name);
int32_t mgr_delete(const char *name, int32_t *out_fallback);
const A7cUiFsV2Vt *mgr_fs_vt(void);
const A7cUiSdVt *mgr_sd_vt(void);
const A7cUiMemVt *mgr_mem_vt(void);
int32_t mgr_name_check(const char *name);
int32_t mgr_active_name(char *out, uint32_t cap);

/* 7790 HTTP / token / 包库 API（phonelink_web.c）。 */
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
uint32_t lut_web_take_dirty(void);
const char *lut_web_ip(void);
const char *lut_web_token(void);
uint32_t lut_web_last_activity_ms(void);
int32_t lut_web_peek_token(char *out, uint32_t cap);
void lut_web_refresh_token(void);

/* 原厂「发送到智能手机」视图入口（phonelink_view.c，openView(0xB0,0)）。 */
#define PL_VIEW_OK          0
#define PL_VIEW_ERR_SVC   (-1)
#define PL_VIEW_ERR_BASE  (-2)
#define PL_VIEW_ERR_GATE  (-3)
#define PL_VIEW_ERR_CALL  (-4)
int32_t pl_view_resolve(void);
int32_t pl_view_open_smartphone(void);
void pl_view_forget(void);
/* 原厂可用性门禁补丁（viewUnified2.so isInvalid）：arm/restore 幂等。 */
int32_t pl_view_gate_arm(void);
void pl_view_gate_restore(void);
int32_t pl_view_gate_status(void);
uint32_t pl_view_gate_base(void);
/* 查询 ViewManager 当前已创建的视图池是否含 viewId（1=存在，0=不存在，-1=读取失败）。 */
int32_t pl_view_has_view(uint32_t view_id);
/* 读取 view 字段：+0x306=ProductInitialize 完成标记（1）、
 * +0x15c=模型请求已发出标记（1）。返回 1=找到，0=未找到，-1=读取失败。 */
int32_t pl_view_state(uint32_t view_id, uint32_t *out_view,
                      uint32_t *out_init, uint32_t *out_req);
/* 写 view+0x154（原厂入口初始状态值，正常流程为 2；我们直达 openView 时为 0）。 */
int32_t pl_view_set_mode(uint32_t view_id, uint32_t mode);
/* 对原厂视图调用 ProductAction(action)（vtable +0x12c，Thumb）。返回 0 成功。 */
int32_t pl_view_product_action(uint32_t view_id, int32_t action);
/* 读取原厂 ViewSendToSmartphone 缓存的 INFO_DATA_WIFI_AP：
 * view+0x1b0=SSID(33B)、view+0x1d1=KEY(65B)。返回 1=非空，0=空，-1=读取失败。 */
int32_t pl_view_read_wifi(uint32_t view_id, char *ssid, uint32_t ssid_cap,
                          char *key, uint32_t key_cap);

/* 内置 DLNA RAW 钩子/补丁状态机（phonelink_dlna.c，原 DLNARAW 合并）。 */
#define PL_DLNA_OK          0
#define PL_DLNA_ERR_SVC   (-1)
#define PL_DLNA_ERR_GATE  (-2)
int32_t pl_dlna_init(void);
int32_t pl_dlna_arm(void);
void pl_dlna_disarm(void);
uint32_t pl_dlna_poll(void);
uint32_t pl_dlna_base(void);

/* 7790 /api/v1/info 诊断字段（帧泵心跳、会话态、DLNA 补丁态）。 */


/* 路线 B：BLE 连接触发（phonelink_bt.c）。
 * g_bt_state：0=未安装（等待/重试映射 LowEnergy 库），1=已安装，2=不支持/门禁失败。 */
#define PL_BT_ST_WAIT    0u
#define PL_BT_ST_READY   1u
#define PL_BT_ST_FAILED  2u
int32_t pl_bt_init(void);
void pl_bt_poll(void);
uint32_t pl_bt_state(void);
int32_t pl_bt_take_pending(void);
void pl_bt_note_connection(uint32_t connection);
/* 将热点 SSID/密码写入 LowEnergy 的 m_wifiConnectionInfo（CC06/CC07 数据源）；
 * 仅在内存中填充，不落盘。返回 0 成功。 */
int32_t pl_bt_set_wifi_info(const char *ssid, const char *key);
void pl_bt_clear_wifi_info(void);
