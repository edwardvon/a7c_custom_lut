/* PHONELINK.7CM —— 手机直连模块（统一入口：原厂 Send to Smartphone + DLNA RAW + 7790）。
 *
 * 页面状态机：IDLE → STARTING → SERVING → STOPPING → IDLE。
 *  - 开启按钮（UI 线程 action）：校验 openView 门禁 → arm DLNA RAW 补丁 →
 *    启动 7790 监听/FRAME_PUMP/PM inhibit → 调用原厂 viewManagerIf::openView(0xB0,0)
 *    切到原厂「发送到智能手机」视图（由其拉起 p2p 热点与 DLNA 64321/60151）；
 *  - 原厂入口补齐：[view+0x154]=2 → ProductAction(14) → ProductAction(2)；
 *    就绪判定：动作后宽限 4s、view 仍在池中、15c=1 且 DLNA RAW 补丁生效，
 *    超时 25s 回滚并提示，禁止假成功；
 *  - SERVING 期间离开页面保持会话；原厂视图退出（DLNA 卸载/64321 关闭）
 *    自动收尾；再次进入页面可手动停止；
 *  - 10 分钟无请求自动停止（7790 请求/活跃连接续期），并合成 MENU 退出原厂视图；
 *  - 停止：关闭 7790、撤销 DLNA RAW 补丁、释放 PM（帧泵保持注册供 BLE 触发）。
 *  - 路线 B：boot 常驻；BLE 连接事件置 pending，帧泵自动调用同一启动流程。
 * 不写 flash、不改 ui_core/preload；页面 7 Panel + 14 Label，原厂页 HUD 1 Panel + 2 Label。
 */
#include "phonelink_internal.h"
#include "../../zvc_lang.h"

#define A7C_UI_MOD_RAM_BUDGET 12288u
#define PL_WIFI_POLL_MS 500u    /* 原厂视图缓存热点 SSID/密码的轮询周期 */

typedef uint32_t u32;
typedef uint8_t u8;

uint32_t g_pl_pool_mem;
uint32_t g_pl_pool_tag;

/* 控件索引：8 Panel + 16 Label（页面 7+14，原厂页叠加条 1+2）。 */
enum {
    PL_P_BG = 0,
    PL_P_ACCENT,
    PL_P_BADGE,
    PL_P_HERO,
    PL_P_KEYCAP,
    PL_P_CARD,
    PL_P_FOOT,
    PL_P_HUD,
};
enum {
    PL_L_TITLE = 0,
    PL_L_STATE,
    PL_L_HERO1,
    PL_L_HERO2,
    PL_L_KEYCAP,
    PL_L_FEAT0,
    PL_L_FEAT1,
    PL_L_FEAT2,
    PL_L_INFO1,
    PL_L_INFO2,
    PL_L_INFO3,
    PL_L_NOTICE,
    PL_L_FOOT_L,
    PL_L_FOOT_R,
    PL_L_HUD_L,
    PL_L_HUD_R,
};

/* 会话状态 */
enum {
    PLS_IDLE = 0,
    PLS_STARTING,
    PLS_SERVING,
    PLS_STOPPING,
};
/* 提示码 */
enum {
    PL_N_NONE = 0,
    PL_N_STARTED,
    PL_N_STOPPED,
    PL_N_TIMEOUT,
    PL_N_VIEW_EXIT,
    PL_N_VIEW_BASE,
    PL_N_VIEW_GATE,
    PL_N_DLNA,
    PL_N_SVC,
    PL_N_PORT,
    PL_N_HOOKFAIL,
    PL_N_STARTFAIL,
    PL_N_STARTTIMEOUT,
    PL_N_VIEW_REJECT,
};

/* 64321 端口探测结果 */
enum {
    PL_PROBE_ERR = 0,
    PL_PROBE_BUSY,
    PL_PROBE_FREE,
};

typedef struct {
    u32 state;
    u32 dlna_armed;
    u32 dlna_seen;       /* 会话内是否观测到补丁生效 */
    u32 dlna_state;      /* 最近一次 DLNA 状态（0/1/2） */
    u32 port_busy_seen;  /* 是否已观测到 64321 被占用（监听中） */
    u32 switching;       /* 刚调 openView：leave 返回 CLOSE_TO_VIEW 不回第7页签 */
    u32 switch_seen;     /* openView 后已观测到原厂视图切换（leave sw=1） */
    u32 view_created;    /* ViewManager 视图池已出现 view 0xB0（onLoad 通过） */
    u32 view_created_ms;
    u32 last_view_check_ms;
    u32 action_sent;     /* 已补发 ProductAction(2)（或检测到原厂已发模型请求） */
    u32 action_ms;
    u32 last_field_check_ms;
    u32 view_ptr;
    u32 view_init;
    u32 view_req;
    u32 gate_restore_ms; /* 可用性门禁补丁恢复时刻（leave 后宽限） */
    u32 switch_ms;
    u32 start_ms;
    u32 enabled_ms;
    u32 last_dlna_poll_ms;
    u32 last_probe_ms;
    u32 web_state;
    u32 last_act_ms;
    u32 last_web_act;
    u32 notice;
    u32 wifi_filled;       /* 已把热点 SSID/密码写入 LowEnergy（CC06/CC07 可读） */
    u32 last_wifi_poll_ms;
} PlSess;

static PlSess g_sess;
static ZvcUiLayer g_pl_layer;
static ZvcUiLayer g_pl_hud;
static u32 g_pl_layer_state; /* 0=未建 1=已建 2=失败 */
static u8 g_pl_active;
static u8 g_pl_hud_shown;
static u32 g_pl_last_hud_top_ms;
static const A7cUiTimeVt *g_pl_time;
static const A7cUiPmVt *g_pl_pm;
static u8 g_pl_pm_inhibited;
static u32 g_bt_try_ms;
static u32 g_bt_tried;

static u8 *pl_panel(u32 i)
{
    return pl_panel_ptr(i);
}

static u32 pl_now_ms(void);


static u8 *pl_label(u32 i)
{
    return pl_label_ptr(i);
}

static void pl_zero(void *dst, u32 n)
{
    u8 *d = (u8 *)dst;
    for (u32 i = 0; i < n; i++)
        d[i] = 0;
}

static char *pl_put(char *p, const char *s)
{
    while (s && *s)
        *p++ = *s++;
    return p;
}

/* 6 位口令显示为 "XXX XXX"，不足 6 位原样输出。 */
static char *pl_put_token(char *p, const char *t)
{
    u32 i = 0;
    while (t && t[i] && i < 6u) {
        if (i == 3u)
            *p++ = ' ';
        *p++ = t[i++];
    }
    return p;
}

static char *pl_putu(char *p, u32 v)
{
    char t[12];
    u32 n = 0;
    if (!v)
        t[n++] = '0';
    while (v) {
        t[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n)
        *p++ = t[--n];
    return p;
}

static u32 pl_now_ms(void)
{
    if (!g_pl_time) {
        const A7cUiService *st = a7c_ui_service_get(A7C_UI_SVC_TIME, 1u);
        if (!st || st->version < 1u || st->size < A7C_UI_SVC_SIZE || !st->vt)
            return 0u;
        g_pl_time = (const A7cUiTimeVt *)st->vt;
    }
    if (g_pl_time && g_pl_time->uptime_ms)
        return g_pl_time->uptime_ms();
    return 0u;
}

/* 会话期间禁止相机自动关机/休眠（PM v1，缺失时静默降级）。 */
static int pl_pm_load(void)
{
    const A7cUiService *sp;
    if (g_pl_pm)
        return 1;
    sp = a7c_ui_service_get(A7C_UI_SVC_PM, 1u);
    if (!sp || sp->version < 1u || sp->size < A7C_UI_SVC_SIZE || !sp->vt)
        return 0;
    g_pl_pm = (const A7cUiPmVt *)sp->vt;
    return 1;
}

static void pl_pm_inhibit(void)
{
    if (!pl_pm_load() || !g_pl_pm)
        return;
    if (g_pl_pm->auto_poweroff_inhibit && !g_pl_pm_inhibited) {
        if (g_pl_pm->auto_poweroff_inhibit() == A7C_UI_PM_OK)
            g_pl_pm_inhibited = 1u;
    }
}

static void pl_pm_release(void)
{
    if (!g_pl_pm || !g_pl_pm_inhibited)
        return;
    if (g_pl_pm->auto_poweroff_release &&
        g_pl_pm->auto_poweroff_release() == A7C_UI_PM_OK)
        g_pl_pm_inhibited = 0u;
}

/* ---------------- UI 控件 ---------------- */
static void pl_ui_pcol(u32 i, ZvcUiColor c)
{
    zvc_ui_panel_color(pl_panel(i), c);
}

static int pl_ui_label_new(u32 i, u32 x, u32 y, u32 w, u32 h,
                           u32 ha, const char *s)
{
    return zvc_ui_label_init_i(&g_pl_layer, pl_label(i), x, y, w, h,
                               ha, s, zvc_ui_label_attr);
}

static void pl_ui_text(u32 i, const char *s)
{
    zvc_ui_label_text(pl_label(i), s);
}

static int pl_ui_ensure(ZvcUi *ui)
{
    if (g_pl_layer_state == 2u)
        return 0;
    if (g_pl_pool_tag == 1u) {
        g_pl_layer_state = 1u;
        return 1;
    }
    if (g_pl_layer_state == 0u) {
        if (!zvc_ui_layer_new(&g_pl_layer, "ZVC_PL_UI", 1)) {
            g_pl_layer_state = 2u;
            return 0;
        }
        if (!zvc_ui_layer_new(&g_pl_hud, "ZVC_PL_HUD", 0)) {
            g_pl_layer_state = 2u;
            return 0;
        }
        zvc_ui_layer_active(g_pl_hud.layer, 0);
    }
    /* 页面 enter 上下文用模块池配额；BLE 触发且未进入页面时无 ZvcUi，直接向 libObj 申请控件池，
     * 让原厂「发送到智能手机」页也能叠加口令/地址 HUD。 */
    u32 mem = ui ? (u32)(uintptr_t)zvc_ui_pool(ui, PL_UI_BYTES)
                 : (u32)(uintptr_t)zvc_ui_pool_alloc(PL_UI_BYTES);
    if (!mem) {
        g_pl_layer_state = 2u;
        return 0;
    }
    g_pl_pool_mem = mem;
    zvc_ui_panel_init_i(&g_pl_layer, pl_panel(PL_P_BG), 0u, 0u,
                        ZVC_UI_SCREEN_W, ZVC_UI_SCREEN_H, ZVC_UI_COLOR_BG);
    zvc_ui_panel_init_i(&g_pl_layer, pl_panel(PL_P_ACCENT), 20u, 14u, 6u, 32u,
                        ZVC_UI_COLOR_ACCENT);
    zvc_ui_panel_init_i(&g_pl_layer, pl_panel(PL_P_BADGE), 494u, 14u, 126u, 36u,
                        ZVC_UI_COLOR_ROW_BG);
    zvc_ui_panel_init_i(&g_pl_layer, pl_panel(PL_P_HERO), 20u, 76u, 600u, 144u,
                        ZVC_UI_COLOR_ROW_BG);
    zvc_ui_panel_init_i(&g_pl_layer, pl_panel(PL_P_KEYCAP), 40u, 100u, 96u, 96u,
                        ZVC_UI_COLOR_ACCENT);
    zvc_ui_panel_init_i(&g_pl_layer, pl_panel(PL_P_CARD), 20u, 240u, 600u, 116u,
                        ZVC_UI_COLOR_ROW_BG);
    zvc_ui_panel_init_i(&g_pl_layer, pl_panel(PL_P_FOOT), 0u, 424u,
                        ZVC_UI_SCREEN_W, 56u, ZVC_UI_COLOR_HUD_BG);
    int ok = 1;
    ok &= pl_ui_label_new(PL_L_TITLE, 36u, 8u, 300u, 38u, ZVC_UI_HA_LEFT, "");
    ok &= pl_ui_label_new(PL_L_STATE, 494u, 14u, 126u, 36u, ZVC_UI_HA_CENTER, "");
    ok &= pl_ui_label_new(PL_L_HERO1, 160u, 108u, 440u, 42u, ZVC_UI_HA_LEFT, "");
    ok &= pl_ui_label_new(PL_L_HERO2, 160u, 154u, 440u, 42u, ZVC_UI_HA_LEFT, "");
    ok &= pl_ui_label_new(PL_L_KEYCAP, 40u, 124u, 96u, 48u, ZVC_UI_HA_CENTER, "");
    ok &= pl_ui_label_new(PL_L_FEAT0, 30u, 284u, 180u, 44u, ZVC_UI_HA_CENTER, "");
    ok &= pl_ui_label_new(PL_L_FEAT1, 230u, 284u, 180u, 44u, ZVC_UI_HA_CENTER, "");
    ok &= pl_ui_label_new(PL_L_FEAT2, 430u, 284u, 180u, 44u, ZVC_UI_HA_CENTER, "");
    ok &= pl_ui_label_new(PL_L_INFO1, 44u, 250u, 552u, 36u, ZVC_UI_HA_LEFT, "");
    ok &= pl_ui_label_new(PL_L_INFO2, 44u, 286u, 552u, 36u, ZVC_UI_HA_LEFT, "");
    ok &= pl_ui_label_new(PL_L_INFO3, 44u, 322u, 552u, 36u, ZVC_UI_HA_LEFT, "");
    ok &= pl_ui_label_new(PL_L_NOTICE, 40u, 260u, 560u, 76u, ZVC_UI_HA_CENTER, "");
    ok &= pl_ui_label_new(PL_L_FOOT_L, 24u, 432u, 300u, 40u, ZVC_UI_HA_LEFT, "");
    ok &= pl_ui_label_new(PL_L_FOOT_R, 336u, 432u, 280u, 40u, ZVC_UI_HA_RIGHT, "");
    zvc_ui_panel_init_i(&g_pl_hud, pl_panel(PL_P_HUD), 16u, 420u,
                        ZVC_UI_SCREEN_W - 32u, 44u,
                        ZVC_UI_COLOR_ALPHA(ZVC_UI_COLOR_HUD_BG, 205u));
    ok &= zvc_ui_label_init_i(&g_pl_hud, pl_label(PL_L_HUD_L), 30u, 426u,
                              260u, 32u, ZVC_UI_HA_LEFT, "", zvc_ui_label_attr);
    ok &= zvc_ui_label_init_i(&g_pl_hud, pl_label(PL_L_HUD_R), 290u, 426u,
                              320u, 32u, ZVC_UI_HA_RIGHT, "", zvc_ui_label_attr);
    if (!ok) {
        g_pl_layer_state = 2u;
        return 0;
    }
    g_pl_pool_tag = 1u;
    g_pl_layer_state = 1u;
    return 1;
}

static void pl_ui_show(void)
{
    if (g_pl_layer_state == 1u)
        zvc_ui_layer_show(g_pl_layer.layer);
}

static void pl_ui_hide(void)
{
    if (g_pl_layer_state == 1u)
        zvc_ui_layer_hide(g_pl_layer.layer);
}

/* 原厂「发送到智能手机」页面上的半透明小条：左侧口令、右侧 7790 地址，
 * 保留原厂页面主体（二维码/连接信息不被遮挡）。 */
static void pl_hud_draw(void)
{
    if (g_pl_layer_state != 1u)
        return;
    char buf[48];
    char tok[10];
    char *p = buf;
    p = pl_put(p, "口令 ");
    if (lut_web_peek_token(tok, (u32)sizeof(tok)) > 0)
        p = pl_put_token(p, tok);
    else
        p = pl_put(p, "------");
    *p = 0;
    zvc_ui_label_text(pl_label(PL_L_HUD_L), buf);
    zvc_ui_label_text(pl_label(PL_L_HUD_R), "192.168.122.1:7790");
}

static void pl_hud_show(void)
{
    if (g_pl_layer_state != 1u)
        return;
    pl_hud_draw();
    zvc_ui_layer_show(g_pl_hud.layer);
    g_pl_hud_shown = 1u;
    g_pl_last_hud_top_ms = pl_now_ms();
}

static void pl_hud_hide(void)
{
    if (g_pl_layer_state == 1u)
        zvc_ui_layer_hide(g_pl_hud.layer);
    g_pl_hud_shown = 0u;
}

static const char *pl_state_text(u32 st)
{
    switch (st) {
    case PLS_STARTING: return "启动中";
    case PLS_SERVING:  return "服务中";
    case PLS_STOPPING: return "停止中";
    default:           return "已停止";
    }
}

static int pl_notice_is_error(u32 code)
{
    return code >= PL_N_VIEW_BASE && code <= PL_N_VIEW_REJECT;
}

static const char *pl_notice_text(u32 code, u32 st)
{
    switch (code) {
    case PL_N_STARTED:  return "已启动：手机连热点后访问";
    case PL_N_STOPPED:  return "已停止：热点与 7790 已关闭";
    case PL_N_TIMEOUT:  return "空闲超时：10 分钟无访问已停止";
    case PL_N_VIEW_EXIT:return "原厂页面已退出，会话结束";
    case PL_N_VIEW_BASE:return "启动失败：view 入口基址不符";
    case PL_N_VIEW_GATE:return "启动失败：view 入口门禁不符";
    case PL_N_DLNA:     return "启动失败：DLNA RAW 门禁不符";
    case PL_N_SVC:      return "启动失败：通用服务不可用";
    case PL_N_PORT:     return "7790 端口被占用，请先停止其他会话";
    case PL_N_HOOKFAIL: return "启动失败：FRAME_PUMP 注册失败";
    case PL_N_STARTFAIL:return "启动失败：7790 服务启动失败";
    case PL_N_STARTTIMEOUT:return "启动超时：热点/照片接收未就绪";
    case PL_N_VIEW_REJECT:return "原厂拒绝打开：当前相机状态不支持";
    default:
        if (st == PLS_STARTING)
            return "请稍候 · 通常 3~5 秒";
        if (st == PLS_STOPPING)
            return "正在关闭热点与 7790…";
        return "";
    }
}

static void pl_ui_draw(void)
{
    if (g_pl_layer_state != 1u || !g_pl_active)
        return;
    char buf[48];
    char tok[10];
    char *p;
    u32 st = g_sess.state;

    pl_ui_text(PL_L_TITLE, "手机直连");
    pl_ui_text(PL_L_STATE, pl_state_text(st));
    pl_ui_text(PL_L_FEAT0, "");
    pl_ui_text(PL_L_FEAT1, "");
    pl_ui_text(PL_L_FEAT2, "");
    pl_ui_text(PL_L_INFO1, "");
    pl_ui_text(PL_L_INFO2, "");
    pl_ui_text(PL_L_INFO3, "");
    pl_ui_text(PL_L_NOTICE, "");

    pl_ui_pcol(PL_P_ACCENT, ZVC_UI_COLOR_ACCENT);
    pl_ui_pcol(PL_P_HERO, ZVC_UI_COLOR_ROW_BG);
    pl_ui_pcol(PL_P_CARD, ZVC_UI_COLOR_ROW_BG);
    pl_ui_pcol(PL_P_KEYCAP, st == PLS_STOPPING ? ZVC_UI_COLOR_DIVIDER
                                               : ZVC_UI_COLOR_ACCENT);
    pl_ui_pcol(PL_P_BADGE, st == PLS_SERVING ? ZVC_UI_COLOR_ACCENT
                          : st == PLS_IDLE ? ZVC_UI_COLOR_ROW_BG
                                           : ZVC_UI_COLOR_DIVIDER);

    if (st == PLS_SERVING) {
        pl_ui_text(PL_L_HERO1, "网页口令");
        p = buf;
        if (lut_web_peek_token(tok, (u32)sizeof(tok)) > 0)
            p = pl_put_token(p, tok);
        else
            p = pl_put(p, "------");
        *p = 0;
        pl_ui_text(PL_L_HERO2, buf);
        pl_ui_text(PL_L_KEYCAP, "7790");
        pl_ui_text(PL_L_INFO1, "192.168.122.1:7790");
        pl_ui_text(PL_L_INFO2, "手机连接相机热点后打开");
        pl_ui_text(PL_L_INFO3, "照片接收 · RAW · LUT 管理");
        pl_ui_text(PL_L_FOOT_L, "OK 停止 · MENU 返回");
        pl_ui_text(PL_L_FOOT_R, "离开本页保持运行");
        return;
    }

    if (st == PLS_STARTING) {
        pl_ui_text(PL_L_HERO1, "正在打开原厂发送页");
        pl_ui_text(PL_L_HERO2, "热点与照片接收准备中");
        pl_ui_text(PL_L_KEYCAP, "启动");
        pl_ui_text(PL_L_NOTICE, "请稍候 · 通常 3~5 秒");
        pl_ui_text(PL_L_FOOT_L, "OK 取消 · MENU 返回");
        pl_ui_text(PL_L_FOOT_R, "启动中请稍候");
        return;
    }

    if (st == PLS_STOPPING) {
        pl_ui_text(PL_L_HERO1, "正在停止…");
        pl_ui_text(PL_L_HERO2, "关闭热点与 7790");
        pl_ui_text(PL_L_KEYCAP, "停止");
        pl_ui_text(PL_L_NOTICE, "正在关闭热点与 7790…");
        pl_ui_text(PL_L_FOOT_L, "MENU 返回");
        pl_ui_text(PL_L_FOOT_R, "正在关闭…");
        return;
    }

    pl_ui_text(PL_L_HERO1, "开启手机直连");
    pl_ui_text(PL_L_HERO2, "按 OK 启动原厂发送页");
    pl_ui_text(PL_L_KEYCAP, "OK");
    if (g_sess.notice != PL_N_NONE) {
        pl_ui_text(PL_L_NOTICE, pl_notice_text(g_sess.notice, st));
        if (pl_notice_is_error(g_sess.notice))
            pl_ui_pcol(PL_P_CARD, ZVC_UI_COLOR_DANGER_BG);
        pl_ui_text(PL_L_FOOT_L, "OK 重试 · MENU 返回");
    } else {
        pl_ui_text(PL_L_FEAT0, "照片接收");
        pl_ui_text(PL_L_FEAT1, "DLNA RAW");
        pl_ui_text(PL_L_FEAT2, "LUT 网页");
        pl_ui_text(PL_L_FOOT_L, "OK 启动 · MENU 返回");
    }
    pl_ui_text(PL_L_FOOT_R, "10 分钟空闲停止");
}

/* ---------------- 会话状态机 ---------------- */
static int32_t pl_pump_cb(uint32_t a, uint32_t b, uint32_t c, uint32_t arg);

static void pl_session_stop(u32 notice, u32 exit_view)
{
    if (g_sess.state == PLS_IDLE)
        return;
    g_sess.state = PLS_STOPPING;
    g_sess.notice = PL_N_NONE;
    pl_view_gate_restore();
    pl_hud_hide();
    if (g_sess.wifi_filled) {
        pl_bt_clear_wifi_info();
        g_sess.wifi_filled = 0u;
    }
    pl_ui_draw();
    if (exit_view)
        a7c_ui_reopen_menu_tab7(); /* 合成 MENU 退出原厂发送到手机视图（释放 DLNA/热点） */
    lut_web_stop();
    if (g_sess.dlna_armed) {
        pl_dlna_disarm();
        g_sess.dlna_armed = 0u;
    }
    pl_pm_release();
    g_sess.state = PLS_IDLE;
    g_sess.web_state = 0u;
    g_sess.dlna_seen = 0u;
    g_sess.dlna_state = 0u;
    g_sess.port_busy_seen = 0u;
    g_sess.switching = 0u;
    g_sess.switch_seen = 0u;
    g_sess.view_created = 0u;
    g_sess.view_created_ms = 0u;
    g_sess.last_view_check_ms = 0u;
    g_sess.action_sent = 0u;
    g_sess.action_ms = 0u;
    g_sess.last_field_check_ms = 0u;
    g_sess.view_ptr = 0u;
    g_sess.view_init = 0u;
    g_sess.view_req = 0u;
    g_sess.gate_restore_ms = 0u;
    g_sess.last_act_ms = 0u;
    g_sess.last_web_act = 0u;
    g_sess.notice = notice;
    g_sess.wifi_filled = 0u;
    g_sess.last_wifi_poll_ms = 0u;
    pl_ui_draw();
}

static void pl_session_start(void)
{
    if (g_sess.state != PLS_IDLE)
        return;
    g_sess.state = PLS_STARTING;
    g_sess.notice = PL_N_NONE;
    g_sess.dlna_seen = 0u;
    g_sess.dlna_state = 0u;
    g_sess.port_busy_seen = 0u;
    g_sess.switching = 0u;
    g_sess.switch_seen = 0u;
    g_sess.view_created = 0u;
    g_sess.view_created_ms = 0u;
    g_sess.last_view_check_ms = 0u;
    g_sess.action_sent = 0u;
    g_sess.action_ms = 0u;
    g_sess.last_field_check_ms = 0u;
    g_sess.view_ptr = 0u;
    g_sess.view_init = 0u;
    g_sess.view_req = 0u;
    g_sess.gate_restore_ms = 0u;
    g_sess.wifi_filled = 0u;
    g_sess.last_wifi_poll_ms = 0u;
    pl_ui_draw();

    int32_t rc = pl_view_resolve();
    if (rc != PL_VIEW_OK) {
        g_sess.state = PLS_IDLE;
        if (rc == PL_VIEW_ERR_BASE)
            g_sess.notice = PL_N_VIEW_BASE;
        else if (rc == PL_VIEW_ERR_GATE)
            g_sess.notice = PL_N_VIEW_GATE;
        else
            g_sess.notice = PL_N_SVC;
        pl_ui_draw();
        return;
    }
    rc = pl_dlna_arm();
    if (rc != PL_DLNA_OK) {
        g_sess.state = PLS_IDLE;
        g_sess.notice = (rc == PL_DLNA_ERR_SVC) ? PL_N_SVC : PL_N_DLNA;
        pl_ui_draw();
        return;
    }
    g_sess.dlna_armed = 1u;

    char ip[16];
    char tok[10];
    int32_t wr = lut_web_start(ip, (u32)sizeof(ip), tok, (u32)sizeof(tok));
    if (wr != LUT_WEB_OK) {
        pl_dlna_disarm();
        g_sess.dlna_armed = 0u;
        g_sess.state = PLS_IDLE;
        if (wr == LUT_WEB_ERR_INUSE)
            g_sess.notice = PL_N_PORT;
        else if (wr == LUT_WEB_ERR_SERVICE)
            g_sess.notice = PL_N_SVC;
        else
            g_sess.notice = PL_N_STARTFAIL;
        pl_ui_draw();
        return;
    }
    u32 now = pl_now_ms();
    g_sess.start_ms = now;
    g_sess.enabled_ms = 0u;
    g_sess.last_dlna_poll_ms = now;
    g_sess.last_act_ms = now;
    g_sess.last_web_act = lut_web_last_activity_ms();
    g_sess.web_state = lut_web_state();
    pl_pm_inhibit();
    /* 切到原厂「发送到智能手机」等待连接画面；由原厂视图拉起热点与 DLNA。 */
    g_sess.switching = 1u;
    g_sess.switch_ms = now;
    g_sess.last_view_check_ms = now;
    g_sess.last_field_check_ms = now;
    (void)pl_view_gate_arm();
    (void)pl_view_open_smartphone();
    pl_ui_draw();
}

static int32_t pl_pump_cb(uint32_t a, uint32_t b, uint32_t c, uint32_t arg)
{
    (void)a;
    (void)b;
    (void)c;
    (void)arg;
    if (pl_bt_take_pending() && g_sess.state == PLS_IDLE)
        pl_session_start();
    if (g_sess.state == PLS_IDLE) {
        /* 空闲路径：仅等待一次性的 BLE 钩子安装；安装后每帧只做上面的 pending 检查。 */
        if (pl_bt_state() == PL_BT_ST_WAIT) {
            u32 nowt = pl_now_ms();
            if (!g_bt_tried || (nowt && (int32_t)(nowt - g_bt_try_ms) >= 0)) {
                g_bt_tried = 1u;
                g_bt_try_ms = nowt + 500u;
                pl_bt_poll();
            }
        }
        return 0;
    }
    lut_web_pump();
    if (g_sess.state != PLS_STARTING && g_sess.state != PLS_SERVING)
        return 0;

    u32 now = pl_now_ms();
    if (!now)
        return 0;

    if (g_pl_hud_shown && (int32_t)(now - g_pl_last_hud_top_ms) >= 1000) {
        g_pl_last_hud_top_ms = now;
        if (g_pl_layer_state == 1u)
            zvc_ui_layer_show(g_pl_hud.layer);
    }

    if (g_sess.switching &&
        (int32_t)(now - g_sess.switch_ms) >= (int32_t)PL_SWITCH_CLEAR_MS)
        g_sess.switching = 0u;

    if (g_sess.gate_restore_ms &&
        (int32_t)(now - g_sess.gate_restore_ms) >= 0) {
        pl_view_gate_restore();
        g_sess.gate_restore_ms = 0u;
    }

    /* openView 是否真正创建了原厂视图：直接读 ViewManager 视图池（id=0xB0）。
     * 不能只依赖本页 leave——原厂视图可能已创建而本页退出回调未触发。 */
    if (g_sess.state == PLS_STARTING && !g_sess.view_created &&
        (int32_t)(now - g_sess.last_view_check_ms) >= 100) {
        g_sess.last_view_check_ms = now;
        int32_t hv = pl_view_has_view(0xB0u);
        if (hv == 1) {
            g_sess.view_created = 1u;
            g_sess.view_created_ms = now;
            g_sess.last_field_check_ms = now;
            /* 纯 BLE 路径未进过 page7，页面图层尚未构建；此时按需建层以显示 HUD。 */
            (void)pl_ui_ensure(0);
            pl_ui_hide();
            pl_hud_show();
        }
    }

    /* 动作发出后原厂视图从池中消失（用户 MENU 退出或原厂关闭）：自动收尾。 */
    if ((g_sess.state == PLS_STARTING || g_sess.state == PLS_SERVING) &&
        g_sess.view_created && g_sess.action_sent &&
        (int32_t)(now - g_sess.last_view_check_ms) >= 100) {
        g_sess.last_view_check_ms = now;
        if (pl_view_has_view(0xB0u) == 0) {
            pl_session_stop(PL_N_VIEW_EXIT, 0u);
            return 0;
        }
    }

    /* 等原厂 ProductInitialize 完成（[view+0x306]==1）：先置 [view+0x154]=2，
     * 再补发 ProductAction(14)（设 15a、激活模型准备）与 ProductAction(2)
     * （发 model 0xDD/event 0xF01 并置 15c=1）；若原厂已自行发出请求（15c!=0）则不重发。 */
    if (g_sess.state == PLS_STARTING && g_sess.view_created &&
        (int32_t)(now - g_sess.last_field_check_ms) >= (int32_t)PL_FIELD_POLL_MS) {
        g_sess.last_field_check_ms = now;
        u32 vp = 0u, init = 0u, req = 0u;
        int32_t st = pl_view_state(0xB0u, &vp, &init, &req);
        if (st == 1) {
            g_sess.view_ptr = vp;
            g_sess.view_init = init;
            g_sess.view_req = req;
        }
        if (st == 1 && !g_sess.action_sent && init == 1u && req == 0u) {
            int32_t mrc = pl_view_set_mode(0xB0u, 2u);
            int32_t a14 = (mrc == 0) ? pl_view_product_action(0xB0u, 14) : mrc;
            int32_t a2 = (a14 == 0) ? pl_view_product_action(0xB0u, 2) : a14;
            if (mrc == 0 && a14 == 0 && a2 == 0) {
                g_sess.action_sent = 1u;
                g_sess.action_ms = now;
            }
        }
    }

    /* BLE 直连路径绕过了原厂 GATT 握手，LowEnergy 的 m_wifiConnectionInfo 不会
     * 被主程序填充（CC06/CC07 恒为空包 02 00 00）。原厂 ViewSendToSmartphone
     * 收到 INFO_DATA_WIFI_AP 后会缓存在 view+0x1b0/+0x1d1，这里轮询读取后写入
     * LowEnergy，让 CC06/CC07 能返回真实 SSID/密码供 App 自动入网。 */
    if ((g_sess.state == PLS_STARTING || g_sess.state == PLS_SERVING) &&
        g_sess.view_created && g_sess.action_sent && !g_sess.wifi_filled &&
        (int32_t)(now - g_sess.last_wifi_poll_ms) >= (int32_t)PL_WIFI_POLL_MS) {
        g_sess.last_wifi_poll_ms = now;
        char ssid[33];
        char key[65];
        int32_t vr = pl_view_read_wifi(0xB0u, ssid, (u32)sizeof(ssid),
                                       key, (u32)sizeof(key));
        if (vr == 1 && pl_bt_set_wifi_info(ssid, key) == 0)
            g_sess.wifi_filled = 1u;
    }

    /* 已发起 openView 但既未切走页面、视图池也没有 0xB0、DLNA 也未映射：
     * 原厂视图创建被拒绝（onLoad=-1 回滚），立即判失败而不是等 15s。 */
    if (g_sess.state == PLS_STARTING && !g_sess.switch_seen &&
        !g_sess.view_created && !g_sess.dlna_seen &&
        (int32_t)(now - g_sess.switch_ms) >= (int32_t)PL_VIEW_REJECT_MS) {
        (void)pl_view_has_view(0xB0u);
        pl_session_stop(PL_N_VIEW_REJECT, 0u);
        return 0;
    }

    u32 act = lut_web_last_activity_ms();
    u32 ws = lut_web_state();
    if (ws == 2u) {
        /* 连接活跃中：持续续期 */
        g_sess.last_act_ms = now;
        g_sess.last_web_act = act;
    } else if (act != g_sess.last_web_act) {
        g_sess.last_web_act = act;
        g_sess.last_act_ms = now;
    }

    if (g_sess.state == PLS_SERVING &&
        (int32_t)(now - g_sess.last_act_ms) >= (int32_t)PL_SESSION_IDLE_MS) {
        pl_session_stop(PL_N_TIMEOUT, 1u);
        return 0;
    }
    if (g_sess.state == PLS_STARTING &&
        (int32_t)(now - g_sess.start_ms) >= (int32_t)PL_START_TIMEOUT_MS) {
        pl_session_stop(PL_N_STARTTIMEOUT,
                        (g_sess.dlna_seen || g_sess.switch_seen ||
                         g_sess.view_created) ? 1u : 0u);
        return 0;
    }

    u32 poll_ms = (g_sess.state == PLS_STARTING) ? PL_DLNA_POLL_START_MS
                                                 : PL_DLNA_POLL_SERVE_MS;
    if ((int32_t)(now - g_sess.last_dlna_poll_ms) >= (int32_t)poll_ms) {
        g_sess.last_dlna_poll_ms = now;
        u32 ds = pl_dlna_poll();
        g_sess.dlna_state = ds;
        if (ds == 2u) {
            if (!g_sess.dlna_seen) {
                g_sess.dlna_seen = 1u;
                g_sess.enabled_ms = now;
            }
        } else if (g_sess.dlna_seen) {
            /* 已生效后库卸载/门禁失效：原厂发送到手机链路已退出 */
            pl_session_stop(PL_N_VIEW_EXIT, 0u);
            return 0;
        }

        if (g_sess.state == PLS_STARTING && g_sess.action_sent &&
            g_sess.view_req == 1u && ds == 2u &&
            (int32_t)(now - g_sess.action_ms) >= (int32_t)PL_READY_DELAY_MS) {
            g_sess.state = PLS_SERVING;
            g_sess.notice = PL_N_STARTED;
            g_sess.last_act_ms = now;
            g_sess.last_web_act = lut_web_last_activity_ms();
            g_sess.web_state = ws;
            /* 原厂热点已就绪（动作后宽限 4s、view 仍在、15c=1、DLNA 已生效），
             * 恢复可用性门禁补丁。 */
            pl_view_gate_restore();
            g_sess.gate_restore_ms = 0u;
            pl_ui_draw();
        }
    }

    u32 dirty = lut_web_take_dirty();
    if (dirty || ws != g_sess.web_state) {
        g_sess.web_state = ws;
        pl_ui_draw();
    }
    return 0;
}

/* ---------------- 模块入口 ---------------- */
__attribute__((visibility("default")))
int32_t a7c_mod_init(void)
{
    pl_zero(&g_sess, (u32)sizeof(g_sess));
    g_sess.state = PLS_IDLE;
    g_pl_time = 0;
    g_pl_pm = 0;
    g_pl_pm_inhibited = 0u;
    pl_view_forget();
    g_bt_try_ms = 0u;
    g_bt_tried = 0u;
    /* 合并 DLNA RAW 钩子：缓存回放桩；缺失时整模块回滚（不留无法回放的钩子）。 */
    int32_t drc = pl_dlna_init();
    if (drc != 0)
        return -1;
    (void)pl_bt_init();
    /* boot 常驻帧泵：IDLE 只做 pending/钩子安装检查，会话中推进 7790 与状态机。 */
    if (a7c_ui_hook_add(A7C_HOOK_FRAME_PUMP, (void *)pl_pump_cb, 0u) != 0)
        return -1;
    /* 注：page7 入口标题暂复用现有 ZVC_TXT_WEB_TITLE（避免改动 preload 文案表）；
     * 页面内标题固定为「手机直连」。后续若新增 ZVC_TXT_PHONELINK 需重建 preload。 */
    return 0;
}

static int32_t pl_enter(ZvcUi *ui, uint32_t route)
{
    (void)route;
    if (g_pl_active)
        return 0;
    if (!pl_ui_ensure(ui))
        return 0;
    g_pl_active = 1u;
    pl_ui_show();
    pl_ui_draw();
    return 1;
}

static int32_t pl_action(ZvcUi *ui, ZvcUiKey key)
{
    (void)ui;
    if (key == ZVC_UI_KEY_OK) {
        if (g_sess.state == PLS_IDLE)
            pl_session_start();
        else if (g_sess.state == PLS_SERVING || g_sess.state == PLS_STARTING)
            pl_session_stop(PL_N_STOPPED, 0u);
        else
            pl_ui_draw();
        return 1;
    }
    if (key == ZVC_UI_KEY_REFRESH) {
        if (g_sess.state == PLS_SERVING)
            lut_web_refresh_token();
        pl_ui_draw();
        return 1;
    }
    if (key == ZVC_UI_KEY_LEFT || key == ZVC_UI_KEY_RIGHT ||
        key == ZVC_UI_KEY_UP || key == ZVC_UI_KEY_DOWN ||
        key == ZVC_UI_KEY_DIAL) {
        pl_ui_draw();
        return 1;
    }
    return 0;
}

static void pl_draw(ZvcUi *ui)
{
    (void)ui;
    pl_ui_draw();
}

static int32_t pl_leave(ZvcUi *ui)
{
    (void)ui;
    /* 离开页面不停止会话；FRAME_PUMP 继续推进 7790 与空闲超时。
     * 若退出由本模块 openView 切到原厂视图触发（switching），返回
     * CLOSE_TO_VIEW 阻止核心合成 MENU 重开自绘菜单（否则会把原厂视图顶掉）。 */
    u32 sw = g_sess.switching;
    g_sess.switching = 0u;
    if (sw)
        g_sess.switch_seen = 1u;
    pl_ui_hide();
    g_pl_active = 0u;
    if (sw)
        return (int32_t)ZVC_UI_LEAVE_CLOSE_TO_VIEW;
    return (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7;
}

const A7cUiModule zvc_mod_phonelink = {
    .struct_size = (uint32_t)sizeof(A7cUiModule),
    .id = "phonelink",
    .title = (uint32_t)ZVC_TXT_WEB_TITLE,
    .route = 0u,
    .kind = (uint32_t)ZVC_UI_KIND_PAGE,
    .panel_budget = (uint16_t)PL_PANELS,
    .label_budget = (uint16_t)PL_LABELS,
    .order = 25,
    .enter = pl_enter,
    .action = pl_action,
    .draw = pl_draw,
    .leave = pl_leave,
};
#if !defined(A7C_UI_DYNAMIC)
A7C_UI_MODULE_REGISTER(zvc_mod_phonelink);
#endif

__attribute__((visibility("default")))
const A7cPage7Def a7c_mod_page7 = {
    .count = 1u,
    .entries = {
        { .title = (uint32_t)ZVC_TXT_WEB_TITLE, .route = 0u,
          .kind = A7C_PAGE7_KIND_PAGE, .order = 25 },
    },
};
