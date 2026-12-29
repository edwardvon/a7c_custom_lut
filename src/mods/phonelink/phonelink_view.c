/* A7C 2.02 原厂「发送到智能手机」视图入口封装。
 *
 * 运行期门禁：优先用宿主提供的 libObj 基址（缺失时经 MEM v2
 * module_base("libObj.so") 解析）；读取 libObj+0x140ddc 的前 16 字节必须
 * 与 2.02 固件一致，通过后以 Thumb 函数指针调用
 * viewManagerIf::openView(0xB0, 0)（id 176 = viewSendToSmartphone.so 工厂）。
 * 进入该视图后由原厂 ViewSendToSmartphone 自身状态机驱动 ModelDlnaServer
 * 拉起 p2p 热点与 DLNA（64321/60151），PHONELINK 的 7790 在同热点共存。
 * 只从 UI 线程（页面 action / FRAME_PUMP）调用。
 */
#include "phonelink_internal.h"

#define PL_LIBOBJ_NAME      "libObj.so"
#define PL_OFF_OPENVIEW     0x140ddcu /* 代码地址（偶）；符号含 Thumb 位 +1 */
#define PL_VIEW_SEND_SMART  0xB0u
#define PL_VU2_NAME         "viewUnified2.so"
#define PL_OFF_ISINVALID    0x6aaa9cu /* CmnViewProcessDataElementCustomSendToSmartPhone 可用性检查 */
#define PL_OFF_PVIEWMANAGER 0x148d354u /* libObj .bss 全局 ViewManager*（符号 pViewManager） */

/* 2.02 libObj.so viewManagerIf::openView(int,int) 入口前 16 字节（离线提取）。 */
static const uint8_t pl_gate_openview[16] = {
    0x80, 0xb5, 0x00, 0xaf, 0xff, 0xf7, 0xc0, 0xff,
    0xbd, 0xe8, 0x80, 0x40, 0xc8, 0xf7, 0x92, 0xb8
};

/* 2.02 viewUnified2.so isInvalid 入口 16 字节门禁（离线提取）。 */
static const uint8_t pl_gate_isinvalid[16] = {
    0x2d, 0xe9, 0xf0, 0x41, 0x84, 0xb0, 0x00, 0xaf,
    0x05, 0x46, 0x0e, 0xf0, 0xbf, 0xfc, 0x80, 0x46
};
/* isInvalid 强制返回 0（有效）：movs r0,#0; bx lr。 */
static const uint8_t pl_patch_isinvalid[4] = { 0x00, 0x20, 0x70, 0x47 };

typedef void (*pl_openview_fn)(int32_t, int32_t);
static pl_openview_fn g_ov_fn;
static int32_t g_ov_rc = PL_VIEW_ERR_SVC;
static int32_t g_gate_rc = PL_VIEW_ERR_SVC;
static uint32_t g_gate_base;
static uint8_t g_gate_patched;
static uint32_t g_lob_base;

static int pl_bytes_eq(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

static const A7cUiMemVt *pl_view_mem(void);

int32_t pl_view_resolve(void)
{
    if (g_ov_rc == PL_VIEW_OK)
        return PL_VIEW_OK;
    g_ov_fn = 0;
    const A7cUiService *s = a7c_ui_service_get(A7C_UI_SVC_MEM, 2u);
    if (!s || s->version < 2u || s->size < (uint32_t)sizeof(A7cUiService) ||
        !s->vt) {
        g_ov_rc = PL_VIEW_ERR_SVC;
        return g_ov_rc;
    }
    const A7cUiMemVt *mem = (const A7cUiMemVt *)s->vt;
    if (!mem->read) {
        g_ov_rc = PL_VIEW_ERR_SVC;
        return g_ov_rc;
    }
    uint32_t base = zvc_ui_libobj_base();
    if (!base) {
        if (!mem->module_base ||
            mem->module_base(PL_LIBOBJ_NAME, &base) != 0 || !base) {
            g_ov_rc = PL_VIEW_ERR_SVC;
            return g_ov_rc;
        }
    }
    uint8_t win[16];
    if (mem->read(base + PL_OFF_OPENVIEW, win, 16u) != 0 ||
        !pl_bytes_eq(win, pl_gate_openview, 16u)) {
        g_ov_rc = PL_VIEW_ERR_GATE;
        return g_ov_rc;
    }
    /* Thumb 函数指针：bit0=1（符号 st_value 已含 Thumb 位）。 */
    g_ov_fn = (pl_openview_fn)(uintptr_t)(base + PL_OFF_OPENVIEW + 1u);
    g_lob_base = base;
    g_ov_rc = PL_VIEW_OK;
    return PL_VIEW_OK;
}

static uint32_t pl_rd32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* ViewManager 布局（2.02）：+0 = 视图池容量/条目数（42），+0x20 = 条目数组指针；
 * 条目 16 B：+4 为 view 指针，+8 为 viewId。原厂 onLoad 成功才会留下有效条目。 */
static int32_t pl_view_find(uint32_t view_id, uint32_t *out_ptr)
{
    const A7cUiMemVt *mem = pl_view_mem();
    if (!mem || !g_lob_base)
        return -1;
    uint8_t w[4];
    if (mem->read(g_lob_base + PL_OFF_PVIEWMANAGER, w, 4u) != 0)
        return -1;
    uint32_t vm = pl_rd32_le(w);
    if (!vm || mem->read(vm, w, 4u) != 0)
        return -1;
    uint32_t cnt = pl_rd32_le(w);
    if (!cnt || cnt > 64u || mem->read(vm + 0x20u, w, 4u) != 0)
        return -1;
    uint32_t arr = pl_rd32_le(w);
    if (!arr)
        return -1;
    for (uint32_t i = 0; i < cnt; i++) {
        uint8_t ent[16];
        if (mem->read(arr + i * 16u, ent, 16u) != 0)
            return -1;
        if (pl_rd32_le(ent + 8) == view_id && pl_rd32_le(ent + 4) != 0u) {
            if (out_ptr)
                *out_ptr = pl_rd32_le(ent + 4);
            return 1;
        }
    }
    return 0;
}

int32_t pl_view_has_view(uint32_t view_id)
{
    return pl_view_find(view_id, 0);
}

int32_t pl_view_state(uint32_t view_id, uint32_t *out_view,
                      uint32_t *out_init, uint32_t *out_req)
{
    const A7cUiMemVt *mem = pl_view_mem();
    if (!mem)
        return -1;
    uint32_t vp = 0;
    int32_t fr = pl_view_find(view_id, &vp);
    if (fr != 1)
        return fr;
    uint8_t b[1];
    if (mem->read(vp + 0x306u, b, 1u) != 0)
        return -1;
    uint32_t init = b[0];
    if (mem->read(vp + 0x15cu, b, 1u) != 0)
        return -1;
    uint32_t req = b[0];
    if (out_view)
        *out_view = vp;
    if (out_init)
        *out_init = init;
    if (out_req)
        *out_req = req;
    return 1;
}

/* ViewSendToSmartphone 收到型号 0xDD 的 INFO_DATA_WIFI_AP 后缓存到实例：
 * +0x1b0=SSID(33B)，+0x1d1=KEY(65B)，+0x212=DEVICE_NAME(33B)。 */
int32_t pl_view_read_wifi(uint32_t view_id, char *ssid, uint32_t ssid_cap,
                          char *key, uint32_t key_cap)
{
    if (!ssid || !key || ssid_cap == 0u || key_cap == 0u)
        return -1;
    ssid[0] = 0;
    key[0] = 0;
    const A7cUiMemVt *mem = pl_view_mem();
    if (!mem)
        return -1;
    uint32_t vp = 0;
    int32_t fr = pl_view_find(view_id, &vp);
    if (fr != 1)
        return fr < 0 ? -1 : 0;
    uint8_t sb[33];
    uint8_t kb[65];
    uint8_t db[33];
    if (mem->read(vp + 0x1b0u, sb, sizeof(sb)) != 0)
        return -1;
    if (mem->read(vp + 0x1d1u, kb, sizeof(kb)) != 0)
        return -1;
    if (mem->read(vp + 0x212u, db, sizeof(db)) != 0)
        db[0] = 0;
    uint32_t sl = 0u;
    while (sl < sizeof(sb) && sb[sl])
        sl++;
    uint32_t kl = 0u;
    while (kl < sizeof(kb) && kb[kl])
        kl++;
    uint32_t dl = 0u;
    while (dl < sizeof(db) && db[dl])
        dl++;
    if (!sl || !kl)
        return 0;

    /* 原厂模型 SSID 可能是完整广播名，也可能只是 P2P 后缀（无 DIRECT- / 无设备名后缀）。
     * 统一按实际广播格式 `DIRECT-<ssid>[:<device>]` 归一化；已带 DIRECT- 前缀则不重复加。 */
    char sbuf[33];
    uint32_t sn = 0u;
    int has_prefix = (sl >= 7u);
    if (has_prefix) {
        static const char pfx[] = "DIRECT-";
        for (uint32_t i = 0; i < 7u; i++) {
            if (sb[i] != (uint8_t)pfx[i]) {
                has_prefix = 0;
                break;
            }
        }
    }
    if (!has_prefix) {
        static const char pfx[] = "DIRECT-";
        for (uint32_t i = 0; i < 7u && sn < 32u; i++)
            sbuf[sn++] = pfx[i];
    }
    for (uint32_t i = 0; i < sl && sn < 32u; i++)
        sbuf[sn++] = (char)sb[i];
    int has_colon = 0;
    for (uint32_t i = 0; i < sl; i++) {
        if (sb[i] == ':') {
            has_colon = 1;
            break;
        }
    }
    if (!has_colon && dl) {
        if (sn < 32u)
            sbuf[sn++] = ':';
        for (uint32_t i = 0; i < dl && sn < 32u; i++)
            sbuf[sn++] = (char)db[i];
    }
    sbuf[sn] = 0;

    uint32_t sc = (sn < ssid_cap - 1u) ? sn : ssid_cap - 1u;
    uint32_t kc = (kl < key_cap - 1u) ? kl : key_cap - 1u;
    for (uint32_t i = 0; i < sc; i++)
        ssid[i] = sbuf[i];
    ssid[sc] = 0;
    for (uint32_t i = 0; i < kc; i++)
        key[i] = (char)kb[i];
    key[kc] = 0;
    return 1;
}

int32_t pl_view_set_mode(uint32_t view_id, uint32_t mode)
{
    const A7cUiMemVt *mem = pl_view_mem();
    if (!mem)
        return -1;
    uint32_t vp = 0;
    int32_t fr = pl_view_find(view_id, &vp);
    if (fr != 1)
        return -1;
    uint8_t w[4] = {(uint8_t)mode, (uint8_t)(mode >> 8),
                    (uint8_t)(mode >> 16), (uint8_t)(mode >> 24)};
    if (mem->write(vp + 0x154u, w, 4u) != 0)
        return -1;
    return 0;
}

#if defined(PHONELINK_HOST_TEST)
extern int32_t phonelink_host_test_product_action(uint32_t view_ptr, int32_t action);
#endif

typedef void (*pl_product_action_fn)(uint32_t, int32_t);

/* 原厂 ViewSendToSmartphone 的 ProductAction(action) 是 vtable +0x12c 的虚函数。
 * 实测主流程：入口状态 [view+0x154]=2 → action 14（设 15a 等）→ action 2
 * （发 model 0xDD/event 0xF01 并置 15c=1）；直接 openView 需按此补齐。 */
int32_t pl_view_product_action(uint32_t view_id, int32_t action)
{
    uint32_t vp = 0;
    int32_t fr = pl_view_find(view_id, &vp);
    if (fr != 1)
        return -1;
#if defined(PHONELINK_HOST_TEST)
    return phonelink_host_test_product_action(vp, action);
#else
    const A7cUiMemVt *mem = pl_view_mem();
    if (!mem)
        return -1;
    uint8_t w[4];
    if (mem->read(vp, w, 4u) != 0)
        return -1;
    uint32_t vptr = pl_rd32_le(w);
    if (!vptr || mem->read(vptr + 0x12cu, w, 4u) != 0)
        return -1;
    uint32_t fn = pl_rd32_le(w);
    if (!fn)
        return -1;
    pl_product_action_fn f = (pl_product_action_fn)(uintptr_t)fn;
    f(vp, action);
    return 0;
#endif
}

static const A7cUiMemVt *pl_view_mem(void)
{
    const A7cUiService *s = a7c_ui_service_get(A7C_UI_SVC_MEM, 2u);
    if (!s || s->version < 2u || s->size < (uint32_t)sizeof(A7cUiService) ||
        !s->vt)
        return 0;
    const A7cUiMemVt *mem = (const A7cUiMemVt *)s->vt;
    if (!mem->read || !mem->write || !mem->module_base)
        return 0;
    return mem;
}

/* 原厂 ViewSendToSmartphone::ProductIsBootEnable 会调用菜单项可用性检查
 * isInvalid（viewUnified2 0x6aaa9c），任一相机状态条件不满足即返回 1 并
 * 直接回滚视图创建（openView 无任何可见效果）。这里在发起 openView 前把
 * isInvalid 临时改成 return 0（仅内存代码，不落盘），让原厂视图照常创建并
 * 由其拉起 ModelDlnaServer；launch 完成/失败/停止时立即恢复原字节。 */
int32_t pl_view_gate_arm(void)
{
    if (g_gate_patched && g_gate_rc == PL_VIEW_OK)
        return g_gate_rc;
    g_gate_rc = PL_VIEW_ERR_SVC;
    g_gate_base = 0u;
    g_gate_patched = 0u;
    const A7cUiMemVt *mem = pl_view_mem();
    if (!mem)
        return g_gate_rc;
    uint32_t base = 0u;
    if (mem->module_base(PL_VU2_NAME, &base) != 0 || !base)
        return g_gate_rc;
    uint8_t orig[16];
    if (mem->read(base + PL_OFF_ISINVALID, orig, 16u) != 0)
        return g_gate_rc;
    if (!pl_bytes_eq(orig, pl_gate_isinvalid, 16u)) {
        g_gate_rc = PL_VIEW_ERR_GATE;
        return g_gate_rc;
    }
    if (mem->write(base + PL_OFF_ISINVALID, pl_patch_isinvalid, 4u) != 0) {
        g_gate_rc = PL_VIEW_ERR_CALL;
        return g_gate_rc;
    }
    uint8_t chk[4];
    if (mem->read(base + PL_OFF_ISINVALID, chk, 4u) != 0 ||
        !pl_bytes_eq(chk, pl_patch_isinvalid, 4u)) {
        (void)mem->write(base + PL_OFF_ISINVALID, pl_gate_isinvalid, 4u);
        g_gate_rc = PL_VIEW_ERR_CALL;
        return g_gate_rc;
    }
    g_gate_base = base;
    g_gate_patched = 1u;
    g_gate_rc = PL_VIEW_OK;
    return g_gate_rc;
}

void pl_view_gate_restore(void)
{
    if (!g_gate_patched)
        return;
    const A7cUiMemVt *mem = pl_view_mem();
    if (mem && g_gate_base) {
        uint8_t cur[4];
        if (mem->read(g_gate_base + PL_OFF_ISINVALID, cur, 4u) == 0 &&
            pl_bytes_eq(cur, pl_patch_isinvalid, 4u))
            (void)mem->write(g_gate_base + PL_OFF_ISINVALID,
                             pl_gate_isinvalid, 4u);
    }
    g_gate_patched = 0u;
    g_gate_base = 0u;
}

int32_t pl_view_gate_status(void)
{
    return g_gate_rc;
}

uint32_t pl_view_gate_base(void)
{
    return g_gate_base;
}

#if defined(PHONELINK_HOST_TEST)
/* 主机单测注入：不真正执行 ARM 入口。 */
extern void phonelink_host_test_open_view(int view_id, int arg);
#endif

int32_t pl_view_open_smartphone(void)
{
    if (pl_view_resolve() != PL_VIEW_OK)
        return g_ov_rc;
    (void)pl_view_gate_arm();
#if defined(PHONELINK_HOST_TEST)
    phonelink_host_test_open_view((int)PL_VIEW_SEND_SMART, 0);
#else
    if (!g_ov_fn)
        return PL_VIEW_ERR_CALL;
    g_ov_fn((int32_t)PL_VIEW_SEND_SMART, 0);
#endif
    return PL_VIEW_OK;
}

void pl_view_forget(void)
{
    pl_view_gate_restore();
    g_ov_fn = 0;
    g_ov_rc = PL_VIEW_ERR_SVC;
    g_gate_rc = PL_VIEW_ERR_SVC;
    g_lob_base = 0u;
}
