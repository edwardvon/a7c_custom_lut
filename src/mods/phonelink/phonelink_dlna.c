/* PHONELINK 内置 DLNA RAW 支持（原 DLNARAW.7CM 合并）。
 *
 * 相机进入原厂 Send to Smartphone 时固件才按需加载 libInfraDlnaControl.so，
 * 且运行期基址随加载顺序变化。本模块不写死基址、也不做后台轮询：
 *   - 声明式原生钩子（a7c_mod_hooks）挂在 im.elf 的 IMDB 模块打开入口
 *     0xb7b0（REPLACE，回放原函数后执行后置回调）；
 *   - 会话开启时 arm（启用意图）；固件打开 0x141（DlnaControl）模块返回时
 *     库已加载并初始化，钩子回调经 MEM v2 module_base() 解析当前基址，校验
 *     门禁后写入两处 L3 运行时补丁；
 *   - 退出模式库卸载后再次进入、库重载到新基址时，同一次打开事件会重新
 *     解析基址并自动重打；
 *   - 会话停止时 disarm：立即撤销当前基址上的补丁（不再等待/轮询）。
 * 补丁仅驻留内存，重启即复原。
 */
#include "phonelink_internal.h"
#include "phonelink_dlna.h"

enum {
    PL_DLNA_ST_UNLOADED = 0,
    PL_DLNA_ST_ORIGINAL = 1,
    PL_DLNA_ST_ENABLED  = 2
};

static const uint8_t g_dlna_gate[DLNA_RAW_GATE_LEN] = {
    0xc1, 0x49, 0x28, 0x46, 0x79, 0x44, 0xf0, 0xf7,
    0x4e, 0xee, 0xb8, 0xb1
};
static const uint8_t g_patch1_orig[DLNA_RAW_PATCH1_LEN] = { 0x11, 0x20 };
static const uint8_t g_patch1_new[DLNA_RAW_PATCH1_LEN]  = { 0xef, 0xe7 };
static const uint8_t g_patch2_orig[DLNA_RAW_PATCH2_LEN] = {
    0x04, 0xf5, 0x35, 0x73
};
static const uint8_t g_patch2_new[DLNA_RAW_PATCH2_LEN] = {
    0x04, 0xf5, 0x0b, 0x73
};

static uint8_t g_armed;   /* 1=会话要求启用（等待/维持补丁） */
static uint8_t g_state;   /* 最近观测到的状态（PL_DLNA_ST_*） */
static uint32_t g_base;   /* 最近解析到的库基址（0=未映射/未知） */
static uint32_t g_replay; /* 原生钩子回放桩（模块 init 时缓存） */

static int pl_dlna_eq(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        if (a[i] != b[i])
            return 0;
    }
    return 1;
}

static const A7cUiMemVt *pl_dlna_mem(void)
{
    const A7cUiService *svc = a7c_ui_service_get(A7C_UI_SVC_MEM, 2u);
    if (!svc)
        return 0;
    if (svc->version < 2u || svc->size < (uint32_t)sizeof(A7cUiService))
        return 0;
    const A7cUiMemVt *vt = (const A7cUiMemVt *)svc->vt;
    if (!vt || !vt->read || !vt->write || !vt->module_base)
        return 0;
    return vt;
}

static const A7cUiHookSvcVt *pl_dlna_hook_svc(void)
{
    const A7cUiService *svc = a7c_ui_service_get(A7C_UI_SVC_HOOK, 1u);
    if (!svc)
        return 0;
    if (svc->version < 1u || svc->size < (uint32_t)sizeof(A7cUiService))
        return 0;
    const A7cUiHookSvcVt *vt = (const A7cUiHookSvcVt *)svc->vt;
    if (!vt || !vt->replay)
        return 0;
    return vt;
}

static int pl_dlna_state_at(const A7cUiMemVt *mem, uint32_t base)
{
    uint8_t gate[DLNA_RAW_GATE_LEN];
    uint8_t p1[DLNA_RAW_PATCH1_LEN];
    uint8_t p2[DLNA_RAW_PATCH2_LEN];

    if (!mem || !base)
        return PL_DLNA_ST_UNLOADED;
    if (mem->read(base + DLNA_RAW_OFF_GATE, gate, sizeof(gate)) != 0)
        return PL_DLNA_ST_UNLOADED;
    if (!pl_dlna_eq(gate, g_dlna_gate, sizeof(gate)))
        return PL_DLNA_ST_UNLOADED;
    if (mem->read(base + DLNA_RAW_OFF_PATCH1, p1, sizeof(p1)) != 0 ||
        mem->read(base + DLNA_RAW_OFF_PATCH2, p2, sizeof(p2)) != 0)
        return PL_DLNA_ST_UNLOADED;
    if (pl_dlna_eq(p1, g_patch1_new, sizeof(p1)) &&
        pl_dlna_eq(p2, g_patch2_new, sizeof(p2)))
        return PL_DLNA_ST_ENABLED;
    if (pl_dlna_eq(p1, g_patch1_orig, sizeof(p1)) &&
        pl_dlna_eq(p2, g_patch2_orig, sizeof(p2)))
        return PL_DLNA_ST_ORIGINAL;
    return PL_DLNA_ST_UNLOADED;
}

/* 先写工厂分派，再改 ARW 文件名偏移；任何一步失败都回滚到原字节。
 * Open 的 .ARW 分支只有在工厂分派生效后才会被执行。 */
static int pl_dlna_apply_at(const A7cUiMemVt *mem, uint32_t base)
{
    if (pl_dlna_state_at(mem, base) == PL_DLNA_ST_ENABLED)
        return 0;
    if (pl_dlna_state_at(mem, base) != PL_DLNA_ST_ORIGINAL)
        return -1;
    if (mem->write(base + DLNA_RAW_OFF_PATCH1,
                   g_patch1_new, sizeof(g_patch1_new)) != 0)
        return -1;
    if (mem->write(base + DLNA_RAW_OFF_PATCH2,
                   g_patch2_new, sizeof(g_patch2_new)) != 0) {
        (void)mem->write(base + DLNA_RAW_OFF_PATCH1,
                         g_patch1_orig, sizeof(g_patch1_orig));
        return -1;
    }
    if (pl_dlna_state_at(mem, base) != PL_DLNA_ST_ENABLED) {
        (void)mem->write(base + DLNA_RAW_OFF_PATCH1,
                         g_patch1_orig, sizeof(g_patch1_orig));
        (void)mem->write(base + DLNA_RAW_OFF_PATCH2,
                         g_patch2_orig, sizeof(g_patch2_orig));
        return -1;
    }
    return 0;
}

static int pl_dlna_restore_at(const A7cUiMemVt *mem, uint32_t base)
{
    if (pl_dlna_state_at(mem, base) == PL_DLNA_ST_ORIGINAL)
        return 0;
    if (pl_dlna_state_at(mem, base) != PL_DLNA_ST_ENABLED)
        return -1;
    if (mem->write(base + DLNA_RAW_OFF_PATCH1,
                   g_patch1_orig, sizeof(g_patch1_orig)) != 0)
        return -1;
    if (mem->write(base + DLNA_RAW_OFF_PATCH2,
                   g_patch2_orig, sizeof(g_patch2_orig)) != 0) {
        (void)mem->write(base + DLNA_RAW_OFF_PATCH1,
                         g_patch1_new, sizeof(g_patch1_new));
        return -1;
    }
    if (pl_dlna_state_at(mem, base) != PL_DLNA_ST_ORIGINAL)
        return -1;
    return 0;
}

/* 重新解析基址并更新 g_state；已 armed 且库为原版时自动施加补丁。
 * 返回 1=库未映射（等待固件加载），0=正常，-1=已映射但门禁/字节不符。 */
static int pl_dlna_refresh(const A7cUiMemVt *mem)
{
    uint32_t base = 0u;
    if (mem->module_base(DLNA_RAW_LIB_NAME, &base) != 0 || base == 0u) {
        g_base = 0u;
        g_state = (uint8_t)PL_DLNA_ST_UNLOADED;
        return 1;
    }
    g_base = base;
    int st = pl_dlna_state_at(mem, base);
    if (st == PL_DLNA_ST_UNLOADED) {
        g_state = (uint8_t)PL_DLNA_ST_UNLOADED;
        return -1;
    }
    if (g_armed && st == PL_DLNA_ST_ORIGINAL) {
        if (pl_dlna_apply_at(mem, base) == 0)
            st = PL_DLNA_ST_ENABLED;
    }
    g_state = (uint8_t)st;
    return 0;
}

/* 原函数（im.elf 模块打开入口）返回后的处理：若刚打开的是 DlnaControl
 * 模块（0x141）且会话已 arm，库此时已加载并初始化，立即解析基址并补丁。 */
__attribute__((visibility("hidden")))
int32_t pl_dlna_im_open_done(uint32_t id)
{
    if (id != DLNA_RAW_IMDB_ID_DLNA || !g_armed)
        return 0;
    const A7cUiMemVt *mem = pl_dlna_mem();
    if (mem && pl_dlna_refresh(mem) < 0)
        g_armed = 0u; /* 库已映射但门禁不符：固件/库版本不支持 */
    return 0;
}

typedef int32_t (*DlnaImOpenFn)(uint32_t, uint32_t, uint32_t, uint32_t);

/* 原生钩子包装：先经回放桩完整执行原模块打开入口，再走打开后处理。 */
__attribute__((visibility("hidden")))
int32_t pl_dlna_im_open_hook(uint32_t a0, uint32_t a1, uint32_t a2,
                             uint32_t a3)
{
    DlnaImOpenFn fn = (DlnaImOpenFn)(uintptr_t)g_replay;
    int32_t rc = fn ? fn(a0, a1, a2, a3) : 0;
    (void)pl_dlna_im_open_done(a0);
    return rc;
}

/* 模块 init：缓存回放桩；缺失则整模块回滚（不留无法回放原函数的钩子）。 */
int32_t pl_dlna_init(void)
{
    g_armed = 0u;
    g_state = (uint8_t)PL_DLNA_ST_UNLOADED;
    g_base = 0u;
    g_replay = 0u;
    const A7cUiHookSvcVt *hk = pl_dlna_hook_svc();
    if (!hk)
        return -1;
    uint32_t r = hk->replay(0u);
    if (!r)
        return -1;
    g_replay = r;
    return 0;
}

/* 会话开启时调用：设置启用意图并立即尝试一次（库已映射则直接补丁）。 */
int32_t pl_dlna_arm(void)
{
    const A7cUiMemVt *mem = pl_dlna_mem();
    if (!mem)
        return PL_DLNA_ERR_SVC;
    if (!g_replay)
        return PL_DLNA_ERR_SVC;
    g_armed = 1u;
    if (pl_dlna_refresh(mem) < 0) {
        g_armed = 0u;
        return PL_DLNA_ERR_GATE;
    }
    return PL_DLNA_OK;
}

uint32_t pl_dlna_base(void)
{
    return g_base;
}

/* 会话停止时调用：撤销当前基址补丁并清除启用意图（尽力而为）。 */
void pl_dlna_disarm(void)
{
    g_armed = 0u;
    const A7cUiMemVt *mem = pl_dlna_mem();
    if (!mem)
        return;
    uint32_t base = 0u;
    if (mem->module_base(DLNA_RAW_LIB_NAME, &base) != 0 || base == 0u) {
        g_base = 0u;
        g_state = (uint8_t)PL_DLNA_ST_UNLOADED;
        return;
    }
    g_base = base;
    int st = pl_dlna_state_at(mem, base);
    if (st == PL_DLNA_ST_ENABLED) {
        if (pl_dlna_restore_at(mem, base) == 0)
            st = PL_DLNA_ST_ORIGINAL;
        else
            st = PL_DLNA_ST_ENABLED;
    }
    g_state = (uint8_t)st;
}

/* 帧泵轮询：刷新基址/状态；已 arm 时若库重载到新基址自动重打补丁。
 * 返回 PL_DLNA_ST_*（0=未映射/门禁不符，1=原版，2=已启用）。 */
uint32_t pl_dlna_poll(void)
{
    const A7cUiMemVt *mem = pl_dlna_mem();
    if (!mem)
        return (uint32_t)g_state;
    if (pl_dlna_refresh(mem) < 0)
        g_armed = 0u;
    return (uint32_t)g_state;
}

#if UINTPTR_MAX == 0xFFFFFFFFu
#define PL_DLNA_HOOK_HANDLER ((uint32_t)(uintptr_t)pl_dlna_im_open_hook)
#else
#define PL_DLNA_HOOK_HANDLER 0x00000001u /* 仅主机单测（64 位）占位 */
#endif
__attribute__((visibility("default")))
const A7cNativeHookDef a7c_mod_hooks = {
    .magic = A7C_NHOOK_MAGIC,
    .version = A7C_NHOOK_VERSION,
    .count = 1u,
    .hooks = {
        {
            .base_kind = (uint32_t)A7C_NHOOK_BASE_ABS,
            .offset = DLNA_RAW_IM_OPEN_VA,
            .orig_len = DLNA_RAW_IM_OPEN_LEN,
            .handler = PL_DLNA_HOOK_HANDLER,
            .arg = 0u,
            .mode = (uint32_t)A7C_NHOOK_MODE_REPLACE,
            .orig = {
                0x2d, 0xe9, 0xf0, 0x43, 0x83, 0xb0,
                0x00, 0xaf, 0x00, 0x23, 0x16, 0x46
            },
        },
    },
};
