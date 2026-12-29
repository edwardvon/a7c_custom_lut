/* PHONELINK 路线 B：手机 BLE 连接触发（不写 flash，L3 进程内存补丁）。
 *
 * A7C 2.02 无 CC08，GATT CC00 不能直接照抄新机型 Wi-Fi 握手；改为在相机侧
 * 进程内监听 LowEnergy 的 GATT 写入事件（手机连接后发任意特征写即触发）：
 *   - 目标：libInfraBluetoothLowEnergy.so 的
 *     InfraBluetoothLowEnergyCommon::pvtCoreBleSeWriteEvt(void*)（2.02 偏移 0x2523C，
 *     GATT server 收到远端写请求的入口；Cl*Evt 是客户端方向，不要挂错）；
 *   - 任意远端 GATT 写（CC02 控制包 / CCCD 订阅）进入即置 pending；
 *   - 用 MEM v2 在模块静态页生成 8 字节回放桩（原 8 字节 + 跳回 target+8），
 *     目标入口改写为 ldr.w pc,[pc,#0] + handler|1；原函数经回放桩调用；
 *   - pending 由常驻帧泵在 UI 线程消费后调用现有 pl_session_start()。
 * 仅在库映射且首 8 字节门禁一致时安装；安装后空闲帧泵只检查 pending。
 * 注意状态位：stub 是 Thumb 机器码（调用时 |1）；handler 是 C 函数指针原值
 * （本模块 zig cc 默认 ARM 模式，为偶地址直接跳转，不能 |1）。
 */
#include "phonelink_internal.h"

static volatile uint32_t g_bt_pending;
static uint32_t g_bt_state = PL_BT_ST_WAIT;
static uint32_t g_bt_base;
static uint32_t g_bt_replay;
static uint32_t g_bt_attempts;

void pl_bt_note_connection(uint32_t connection)
{
    if (connection == 1u) /* 1=CONNECT；3=DISCONNECT（ST_MSG_EVENT +0x7C） */
        g_bt_pending = 1u;
}

int32_t pl_bt_take_pending(void)
{
    if (!g_bt_pending)
        return 0;
    g_bt_pending = 0u;
    return 1;
}

uint32_t pl_bt_state(void)
{
    return g_bt_state;
}

#if defined(__arm__) && !defined(ZVC_PACK_HOST)

#define PL_BT_LIB_NAME       "libInfraBluetoothLowEnergy.so"
#define PL_BT_SEND_EVT_OFF   0x2523Cu
#define PL_BT_SEND_EVT_LEN   8u
/* 2.02 libInfraBluetoothLowEnergy.so .bss：
 * DICameraDeviceControlService::m_wifiConnectionInfo(0x68B)：
 * +0=trans_result(1..5)，+4=SSID(33B C 串)，+0x25=KEY(65B C 串)。 */
#define PL_BT_WIFI_INFO_OFF  0x55BBCu
#define PL_BT_WIFI_INFO_LEN  0x68u

/* 2.02 libInfraBluetoothLowEnergy.so pvtCoreBleSeWriteEvt 入口 8 字节门禁。 */
static const uint8_t g_bt_gate[PL_BT_SEND_EVT_LEN] = {
    0x2d, 0xe9, 0xf0, 0x4f, 0xad, 0xf5, 0x1a, 0x6d
};
static uint8_t g_bt_stub[32] __attribute__((aligned(64)));

static void pl_bt_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void pl_bt_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static const A7cUiMemVt *pl_bt_mem(void)
{
    const A7cUiService *svc = a7c_ui_service_get(A7C_UI_SVC_MEM, 2u);
    if (!svc || svc->version < 2u || svc->size < A7C_UI_SVC_SIZE || !svc->vt)
        return 0;
    const A7cUiMemVt *vt = (const A7cUiMemVt *)svc->vt;
    if (!vt->read || !vt->write || !vt->protect || !vt->module_base)
        return 0;
    return vt;
}

/* 由 pvtCoreBleSeWriteEvt 入口 ldr.w pc 跳转进入：手机侧任意 GATT 写即触发。 */
__attribute__((visibility("hidden")))
int32_t pl_bt_send_evt_hook(uint32_t evt, uint32_t a1, uint32_t a2,
                            uint32_t a3)
{
    (void)evt;
    pl_bt_note_connection(1u);
    typedef int32_t (*WriteEvtFn)(uint32_t, uint32_t, uint32_t, uint32_t);
    WriteEvtFn fn = (WriteEvtFn)(uintptr_t)g_bt_replay;
    return fn ? fn(evt, a1, a2, a3) : 0;
}

static void pl_bt_try_install(void)
{
    const A7cUiMemVt *mem = pl_bt_mem();
    if (!mem) {
        g_bt_state = PL_BT_ST_FAILED;
        return;
    }
    uint32_t base = 0u;
    if (mem->module_base(PL_BT_LIB_NAME, &base) != 0 || base == 0u)
        return; /* 库尚未映射：保持 WAIT，由空闲帧泵节流重试 */

    uint8_t cur[PL_BT_SEND_EVT_LEN];
    if (mem->read(base + PL_BT_SEND_EVT_OFF, cur, sizeof(cur)) != 0)
        return;
    for (uint32_t i = 0; i < sizeof(cur); i++) {
        if (cur[i] != g_bt_gate[i]) {
            g_bt_state = PL_BT_ST_FAILED; /* 固件/库版本不符 */
            return;
        }
    }

    /* 回放桩：原 8 字节 + ldr.w pc,[pc,#0] + (target+8)|1 */
    uint8_t stub[16];
    for (uint32_t i = 0; i < PL_BT_SEND_EVT_LEN; i++)
        stub[i] = g_bt_gate[i];
    pl_bt_wr16(stub + 8, 0xF8DFu);
    pl_bt_wr16(stub + 10, 0xF000u);
    pl_bt_wr32(stub + 12, (base + PL_BT_SEND_EVT_OFF + PL_BT_SEND_EVT_LEN) | 1u);
    uint32_t sa = (uint32_t)(uintptr_t)g_bt_stub;
    if (mem->write(sa, stub, sizeof(stub)) != 0) {
        g_bt_state = PL_BT_ST_FAILED;
        return;
    }
    uint8_t schk[16];
    if (mem->read(sa, schk, sizeof(schk)) != 0) {
        g_bt_state = PL_BT_ST_FAILED;
        return;
    }
    for (uint32_t i = 0; i < sizeof(schk); i++) {
        if (schk[i] != stub[i]) {
            g_bt_state = PL_BT_ST_FAILED;
            return;
        }
    }
    if (mem->protect(sa & ~0xFFFu, 0x1000u, 7u) != 0) {
        g_bt_state = PL_BT_ST_FAILED;
        return;
    }
    /* 回放桩位于模块 .bss 页，必须以 Thumb 指针（bit0=1）调用。 */
    g_bt_replay = sa | 1u;

    uint8_t patch[PL_BT_SEND_EVT_LEN];
    pl_bt_wr16(patch + 0, 0xF8DFu);
    pl_bt_wr16(patch + 2, 0xF000u);
    /* 模块由 zig cc 默认 ARM 模式编译，C 函数指针本身已含正确状态位（ARM 偶地址 /
     * Thumb 奇地址）；不能强行 |1，否则会把 ARM 入口当 Thumb 执行直接死机。 */
    pl_bt_wr32(patch + 4, (uint32_t)(uintptr_t)pl_bt_send_evt_hook);
    if (mem->write(base + PL_BT_SEND_EVT_OFF, patch, sizeof(patch)) != 0) {
        g_bt_replay = 0u;
        g_bt_state = PL_BT_ST_FAILED;
        return;
    }
    uint8_t chk[PL_BT_SEND_EVT_LEN];
    if (mem->read(base + PL_BT_SEND_EVT_OFF, chk, sizeof(chk)) != 0) {
        g_bt_replay = 0u;
        g_bt_state = PL_BT_ST_FAILED;
        return;
    }
    for (uint32_t i = 0; i < sizeof(chk); i++) {
        if (chk[i] != patch[i]) {
            g_bt_replay = 0u;
            g_bt_state = PL_BT_ST_FAILED;
            return;
        }
    }
    g_bt_base = base;
    g_bt_state = PL_BT_ST_READY;
}

int32_t pl_bt_set_wifi_info(const char *ssid, const char *key)
{
    if (!ssid || !key || !ssid[0] || !key[0])
        return -1;
    const A7cUiMemVt *mem = pl_bt_mem();
    if (!mem)
        return -2;
    uint32_t base = g_bt_base;
    if (!base) {
        if (mem->module_base(PL_BT_LIB_NAME, &base) != 0 || !base)
            return -3;
        g_bt_base = base;
    }
    uint8_t info[PL_BT_WIFI_INFO_LEN];
    for (uint32_t i = 0; i < sizeof(info); i++)
        info[i] = 0;
    info[0] = 1u; /* EN_DICAM_TRANS_RESULT 有效值（1=带非空 SSID/KEY 的成功项） */
    uint32_t sl = 0u;
    while (ssid[sl] && sl < 32u)
        sl++;
    uint32_t kl = 0u;
    while (key[kl] && kl < 64u)
        kl++;
    if (!sl || !kl)
        return -1;
    for (uint32_t i = 0; i < sl; i++)
        info[4u + i] = (uint8_t)ssid[i];
    info[4u + sl] = 0u;
    for (uint32_t i = 0; i < kl; i++)
        info[0x25u + i] = (uint8_t)key[i];
    info[0x25u + kl] = 0u;
    uint32_t addr = base + PL_BT_WIFI_INFO_OFF;
    if (mem->write(addr, info, sizeof(info)) != 0)
        return -4;
    uint8_t chk[PL_BT_WIFI_INFO_LEN];
    if (mem->read(addr, chk, sizeof(chk)) != 0)
        return -5;
    for (uint32_t i = 0; i < sizeof(chk); i++) {
        if (chk[i] != info[i])
            return -6;
    }
    return 0;
}

void pl_bt_clear_wifi_info(void)
{
    if (!g_bt_base)
        return;
    const A7cUiMemVt *mem = pl_bt_mem();
    if (!mem)
        return;
    uint8_t zero[PL_BT_WIFI_INFO_LEN];
    for (uint32_t i = 0; i < sizeof(zero); i++)
        zero[i] = 0;
    (void)mem->write(g_bt_base + PL_BT_WIFI_INFO_OFF, zero, sizeof(zero));
}

int32_t pl_bt_init(void)
{
    g_bt_pending = 0u;
    g_bt_state = PL_BT_ST_WAIT;
    g_bt_base = 0u;
    g_bt_replay = 0u;
    g_bt_attempts = 0u;
    return 0;
}

void pl_bt_poll(void)
{
    if (g_bt_state != PL_BT_ST_WAIT)
        return;
    g_bt_attempts++;
    /* 500ms 一次由帧泵节流：30s 内 LowEnergy 库仍未映射则放弃，之后空闲帧泵零开销。 */
    if (g_bt_attempts > 60u) {
        g_bt_state = PL_BT_ST_FAILED;
        return;
    }
    pl_bt_try_install();
}

#else /* 主机单测 / 非 ARM */

int32_t pl_bt_init(void)
{
    g_bt_pending = 0u;
    g_bt_state = PL_BT_ST_FAILED;
    g_bt_base = 0u;
    g_bt_replay = 0u;
    return 0;
}

void pl_bt_poll(void)
{
}

static char g_host_wifi_ssid[33];
static char g_host_wifi_key[65];
static uint32_t g_host_wifi_set;

int32_t pl_bt_set_wifi_info(const char *ssid, const char *key)
{
    if (!ssid || !key || !ssid[0] || !key[0])
        return -1;
    uint32_t i = 0u;
    while (ssid[i] && i < 32u) {
        g_host_wifi_ssid[i] = ssid[i];
        i++;
    }
    g_host_wifi_ssid[i] = 0;
    i = 0u;
    while (key[i] && i < 64u) {
        g_host_wifi_key[i] = key[i];
        i++;
    }
    g_host_wifi_key[i] = 0;
    g_host_wifi_set = 1u;
    return 0;
}

void pl_bt_clear_wifi_info(void)
{
    g_host_wifi_set = 0u;
    g_host_wifi_ssid[0] = 0;
    g_host_wifi_key[0] = 0;
}

int32_t phonelink_host_bt_wifi(char *ssid, uint32_t ssid_cap,
                               char *key, uint32_t key_cap)
{
    if (!g_host_wifi_set)
        return 0;
    uint32_t i = 0u;
    if (ssid && ssid_cap) {
        while (g_host_wifi_ssid[i] && i + 1u < ssid_cap) {
            ssid[i] = g_host_wifi_ssid[i];
            i++;
        }
        ssid[i] = 0;
    }
    i = 0u;
    if (key && key_cap) {
        while (g_host_wifi_key[i] && i + 1u < key_cap) {
            key[i] = g_host_wifi_key[i];
            i++;
        }
        key[i] = 0;
    }
    return 1;
}

#endif
