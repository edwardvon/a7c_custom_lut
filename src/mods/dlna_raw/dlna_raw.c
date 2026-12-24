/* DLNARAW.7CM —— DLNA MediaServer RAW 导出支持（命令型 CMD 模块）。
 *
 * 相机进入 Send to Smartphone 后由 DLNA ContentDirectory/HTTP 暴露照片；
 * 原厂固件把 /ORG_*.ARW 路由到 404，且 ContentHandlerPhotoImpl::Open 的
 * .ARW 路径误用了 MpoInfo 文件名偏移。本模块通过 MEM v1 在本进程内对
 * libInfraDlnaControl.so 打两处运行时补丁，使 /ORG_<name>.ARW 可下载原生
 * ARW（与相机 FTP 原件 SHA256 一致）。补丁仅驻留内存，重启即复原；应用
 * 需提供原字节校验并支持撤销/回滚。
 */
#include <stdint.h>

#include "../../ui_core/zvc_ui.h"
#include "../../ui_core/a7c_ui_mod.h"
#include "../../zvc_lang.h"
#include "dlna_patch.h"

#define A7C_UI_MOD_RAM_BUDGET   0u
#define A7C_UI_MOD_POLICY       0u
#define A7C_UI_MOD_REQUIRED_ABI 7u
#define A7C_UI_MOD_SERVICES     {{A7C_UI_SVC_MEM, 1u}}

#define DLNA_RAW_CMD_PATCH   1u
#define DLNA_RAW_CMD_STATUS  2u
#define DLNA_RAW_ORDER       50

enum {
    DLNA_RAW_ST_UNLOADED = 0,
    DLNA_RAW_ST_ORIGINAL = 1,
    DLNA_RAW_ST_ENABLED  = 2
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

static int dlna_raw_eq(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        if (a[i] != b[i])
            return 0;
    }
    return 1;
}

static const A7cUiMemVt *dlna_raw_mem(void)
{
    const A7cUiService *svc = a7c_ui_service_get(A7C_UI_SVC_MEM, 1u);
    if (!svc)
        return 0;
    if (svc->version < 1u || svc->size < (uint32_t)sizeof(A7cUiService))
        return 0;
    const A7cUiMemVt *vt = (const A7cUiMemVt *)svc->vt;
    if (!vt || !vt->read || !vt->write)
        return 0;
    return vt;
}

static int dlna_raw_state(const A7cUiMemVt *mem)
{
    uint8_t gate[DLNA_RAW_GATE_LEN];
    uint8_t p1[DLNA_RAW_PATCH1_LEN];
    uint8_t p2[DLNA_RAW_PATCH2_LEN];

    if (!mem)
        return DLNA_RAW_ST_UNLOADED;
    if (mem->read(DLNA_RAW_BASE + DLNA_RAW_OFF_GATE, gate, sizeof(gate)) != 0)
        return DLNA_RAW_ST_UNLOADED;
    if (!dlna_raw_eq(gate, g_dlna_gate, sizeof(gate)))
        return DLNA_RAW_ST_UNLOADED;
    if (mem->read(DLNA_RAW_BASE + DLNA_RAW_OFF_PATCH1, p1, sizeof(p1)) != 0 ||
        mem->read(DLNA_RAW_BASE + DLNA_RAW_OFF_PATCH2, p2, sizeof(p2)) != 0)
        return DLNA_RAW_ST_UNLOADED;
    if (dlna_raw_eq(p1, g_patch1_new, sizeof(p1)) &&
        dlna_raw_eq(p2, g_patch2_new, sizeof(p2)))
        return DLNA_RAW_ST_ENABLED;
    if (dlna_raw_eq(p1, g_patch1_orig, sizeof(p1)) &&
        dlna_raw_eq(p2, g_patch2_orig, sizeof(p2)))
        return DLNA_RAW_ST_ORIGINAL;
    return DLNA_RAW_ST_UNLOADED;
}

/* 先写工厂分派，再改 ARW 文件名偏移；任何一步失败都回滚到原字节。
 * Open 的 .ARW 分支只有在工厂分派生效后才会被执行。 */
static int dlna_raw_apply(const A7cUiMemVt *mem)
{
    if (dlna_raw_state(mem) == DLNA_RAW_ST_ENABLED)
        return 0;
    if (dlna_raw_state(mem) != DLNA_RAW_ST_ORIGINAL)
        return -1;
    if (mem->write(DLNA_RAW_BASE + DLNA_RAW_OFF_PATCH1,
                   g_patch1_new, sizeof(g_patch1_new)) != 0)
        return -1;
    if (mem->write(DLNA_RAW_BASE + DLNA_RAW_OFF_PATCH2,
                   g_patch2_new, sizeof(g_patch2_new)) != 0) {
        (void)mem->write(DLNA_RAW_BASE + DLNA_RAW_OFF_PATCH1,
                         g_patch1_orig, sizeof(g_patch1_orig));
        return -1;
    }
    if (dlna_raw_state(mem) != DLNA_RAW_ST_ENABLED) {
        (void)mem->write(DLNA_RAW_BASE + DLNA_RAW_OFF_PATCH1,
                         g_patch1_orig, sizeof(g_patch1_orig));
        (void)mem->write(DLNA_RAW_BASE + DLNA_RAW_OFF_PATCH2,
                         g_patch2_orig, sizeof(g_patch2_orig));
        return -1;
    }
    return 0;
}

static int dlna_raw_restore(const A7cUiMemVt *mem)
{
    if (dlna_raw_state(mem) == DLNA_RAW_ST_ORIGINAL)
        return 0;
    if (dlna_raw_state(mem) != DLNA_RAW_ST_ENABLED)
        return -1;
    if (mem->write(DLNA_RAW_BASE + DLNA_RAW_OFF_PATCH1,
                   g_patch1_orig, sizeof(g_patch1_orig)) != 0)
        return -1;
    if (mem->write(DLNA_RAW_BASE + DLNA_RAW_OFF_PATCH2,
                   g_patch2_orig, sizeof(g_patch2_orig)) != 0) {
        (void)mem->write(DLNA_RAW_BASE + DLNA_RAW_OFF_PATCH1,
                         g_patch1_new, sizeof(g_patch1_new));
        return -1;
    }
    if (dlna_raw_state(mem) != DLNA_RAW_ST_ORIGINAL)
        return -1;
    return 0;
}

static uint32_t dlna_raw_patch_get(uint32_t id)
{
    if (id != DLNA_RAW_CMD_PATCH)
        return 0u;
    return dlna_raw_state(dlna_raw_mem()) == DLNA_RAW_ST_ENABLED ? 1u : 0u;
}

static int32_t dlna_raw_patch_set(uint32_t id, uint32_t v)
{
    if (id != DLNA_RAW_CMD_PATCH)
        return -1;
    const A7cUiMemVt *mem = dlna_raw_mem();
    if (!mem)
        return -1;
    return v ? dlna_raw_apply(mem) : dlna_raw_restore(mem);
}

static uint32_t dlna_raw_status_get(uint32_t id)
{
    if (id != DLNA_RAW_CMD_STATUS)
        return DLNA_RAW_ST_UNLOADED;
    return (uint32_t)dlna_raw_state(dlna_raw_mem());
}

static int32_t dlna_raw_status_set(uint32_t id, uint32_t v)
{
    (void)id;
    (void)v;
    return 0;
}

static const uint32_t g_dlna_status_options[3] = {
    (uint32_t)ZVC_TXT_DLNA_ST_UNLOADED,
    (uint32_t)ZVC_TXT_DLNA_ST_ORIGINAL,
    (uint32_t)ZVC_TXT_DLNA_ST_ENABLED
};

__attribute__((visibility("default")))
const A7cCmdDef a7c_mod_cmds = {
    .count = 2u,
    .items = {
        {
            .title = (uint32_t)ZVC_TXT_DLNA_PATCH,
            .id = DLNA_RAW_CMD_PATCH,
            .type = (uint32_t)A7C_CMD_TOGGLE,
            .order = 10,
            .get = dlna_raw_patch_get,
            .set = dlna_raw_patch_set,
            .option_titles = 0,
            .option_count = 0u,
        },
        {
            .title = (uint32_t)ZVC_TXT_DLNA_STATUS,
            .id = DLNA_RAW_CMD_STATUS,
            .type = (uint32_t)A7C_CMD_CYCLE,
            .order = 20,
            .get = dlna_raw_status_get,
            .set = dlna_raw_status_set,
            .option_titles = g_dlna_status_options,
            .option_count = 3u,
        },
    },
};

const A7cUiModule zvc_mod_dlna_raw = {
    .struct_size = (uint32_t)sizeof(A7cUiModule),
    .id = "dlna_raw",
    .title = (uint32_t)ZVC_TXT_DLNA_RAW,
    .route = 0u,
    .kind = (uint32_t)ZVC_UI_KIND_CMD,
    .panel_budget = 0u,
    .label_budget = 0u,
    .order = DLNA_RAW_ORDER,
};
#if !defined(A7C_UI_DYNAMIC)
A7C_UI_MODULE_REGISTER(zvc_mod_dlna_raw);
#endif

__attribute__((visibility("default")))
const A7cPage7Def a7c_mod_page7 = {
    .count = 1u,
    .entries = {
        { .title = (uint32_t)ZVC_TXT_DLNA_RAW, .route = 0u,
          .kind = A7C_PAGE7_KIND_PAGE, .order = DLNA_RAW_ORDER },
    },
};
