/* dlna_raw 模块主机单测：假 MEM v2 + HOOK v1 服务驱动补丁 get/set 与
 * im.elf 模块打开钩子的后置回调（等待加载、基址变化重打、门禁拒绝、回滚）。 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "a7c_ui_mod.h"
#include "dlna_patch.h"

extern const A7cCmdDef a7c_mod_cmds;
extern const A7cNativeHookDef a7c_mod_hooks;
extern int32_t a7c_mod_init(void);
extern int32_t dlna_raw_im_open_done(uint32_t id);

#define TEST_BASE 0x10000000u

static uint8_t g_buf[0x40000];
static int g_mem_present = 1;
static int g_hook_present = 1;
static uint32_t g_mem_ver = 2u;
static uint32_t g_replay_token = 0x12340001u;
static int g_replay_calls;
static int g_lib_present = 1;
static uint32_t g_lib_base = TEST_BASE;
static int g_fail_write_off = -1;

static const uint8_t g_gate[DLNA_RAW_GATE_LEN] = {
    0xc1, 0x49, 0x28, 0x46, 0x79, 0x44, 0xf0, 0xf7,
    0x4e, 0xee, 0xb8, 0xb1
};
static const uint8_t g_p1_orig[DLNA_RAW_PATCH1_LEN] = { 0x11, 0x20 };
static const uint8_t g_p1_new[DLNA_RAW_PATCH1_LEN]  = { 0xef, 0xe7 };
static const uint8_t g_p2_orig[DLNA_RAW_PATCH2_LEN] = { 0x04, 0xf5, 0x35, 0x73 };
static const uint8_t g_p2_new[DLNA_RAW_PATCH2_LEN]  = { 0x04, 0xf5, 0x0b, 0x73 };
static const uint8_t g_im_open_orig[DLNA_RAW_IM_OPEN_LEN] = {
    0x2d, 0xe9, 0xf0, 0x43, 0x83, 0xb0,
    0x00, 0xaf, 0x00, 0x23, 0x16, 0x46
};

static int fake_read(uint32_t va, void *buf, uint32_t len)
{
    if (!g_lib_present || va < g_lib_base)
        return -1;
    uint32_t off = va - g_lib_base;
    if (off + len > sizeof(g_buf))
        return -1;
    memcpy(buf, g_buf + off, len);
    return 0;
}

static int fake_write(uint32_t va, const void *buf, uint32_t len)
{
    if (!g_lib_present || va < g_lib_base)
        return -1;
    uint32_t off = va - g_lib_base;
    if (off + len > sizeof(g_buf))
        return -1;
    if (g_fail_write_off >= 0 && (int)off == g_fail_write_off)
        return -1;
    memcpy(g_buf + off, buf, len);
    return 0;
}

static int32_t fake_module_base(const char *name, uint32_t *base)
{
    if (!name || !base || strcmp(name, DLNA_RAW_LIB_NAME) != 0)
        return -1;
    if (!g_lib_present || !g_lib_base)
        return -1;
    *base = g_lib_base;
    return 0;
}

static A7cUiMemVt g_mem_vt = {
    .workspace_alloc = 0,
    .workspace_free = 0,
    .read = fake_read,
    .write = fake_write,
    .protect = 0,
    .module_base = fake_module_base,
};

static uint32_t fake_replay(uint32_t index)
{
    g_replay_calls++;
    return index == 0u ? g_replay_token : 0u;
}

static int32_t fake_hook_enable(uint32_t index, uint32_t on)
{
    (void)index;
    (void)on;
    return 0;
}

static int32_t fake_hook_state(uint32_t index)
{
    (void)index;
    return 1;
}

static A7cUiHookSvcVt g_hook_vt = {
    .replay = fake_replay,
    .enable = fake_hook_enable,
    .state = fake_hook_state,
};

static A7cUiService g_mem_svc = {
    .id = A7C_UI_SVC_MEM,
    .version = 2u,
    .size = (uint32_t)sizeof(A7cUiService),
    .reserved = 0u,
    .vt = &g_mem_vt,
};

static A7cUiService g_hook_svc = {
    .id = A7C_UI_SVC_HOOK,
    .version = 1u,
    .size = (uint32_t)sizeof(A7cUiService),
    .reserved = 0u,
    .vt = &g_hook_vt,
};

const A7cUiService *a7c_ui_service_get(uint32_t id, uint32_t min_version)
{
    if (id == A7C_UI_SVC_MEM) {
        if (!g_mem_present || min_version > g_mem_ver)
            return 0;
        return &g_mem_svc;
    }
    if (id == A7C_UI_SVC_HOOK) {
        if (!g_hook_present || min_version > 1u)
            return 0;
        return &g_hook_svc;
    }
    return 0;
}

static void reset_fake(void)
{
    memset(g_buf, 0, sizeof(g_buf));
    memcpy(g_buf + DLNA_RAW_OFF_GATE, g_gate, sizeof(g_gate));
    memcpy(g_buf + DLNA_RAW_OFF_PATCH1, g_p1_orig, sizeof(g_p1_orig));
    memcpy(g_buf + DLNA_RAW_OFF_PATCH2, g_p2_orig, sizeof(g_p2_orig));
    g_mem_present = 1;
    g_hook_present = 1;
    g_mem_ver = 2u;
    g_replay_token = 0x12340001u;
    g_replay_calls = 0;
    g_lib_present = 1;
    g_lib_base = TEST_BASE;
    g_fail_write_off = -1;
}

static int check_bytes(const uint8_t *want, uint32_t off, uint32_t n, const char *tag)
{
    if (memcmp(g_buf + off, want, n) != 0) {
        fprintf(stderr, "%s: bytes mismatch at %#x\n", tag, off);
        return 0;
    }
    return 1;
}

static int check_orig(void)
{
    if (!check_bytes(g_p1_orig, DLNA_RAW_OFF_PATCH1, sizeof(g_p1_orig), "p1o")) return 0;
    if (!check_bytes(g_p2_orig, DLNA_RAW_OFF_PATCH2, sizeof(g_p2_orig), "p2o")) return 0;
    return 1;
}

static int check_new(void)
{
    if (!check_bytes(g_p1_new, DLNA_RAW_OFF_PATCH1, sizeof(g_p1_new), "p1n")) return 0;
    if (!check_bytes(g_p2_new, DLNA_RAW_OFF_PATCH2, sizeof(g_p2_new), "p2n")) return 0;
    return 1;
}

static const A7cCmdItem *item_patch(void) { return &a7c_mod_cmds.items[0]; }
static const A7cCmdItem *item_status(void) { return &a7c_mod_cmds.items[1]; }

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <case>\n", argv[0]);
        return 2;
    }
    const char *tc = argv[1];
    if (a7c_mod_cmds.count != 2u) {
        fprintf(stderr, "cmd count %u\n", a7c_mod_cmds.count);
        return 1;
    }
    const A7cCmdItem *ip = item_patch();
    const A7cCmdItem *is = item_status();
    if (!ip->get || !ip->set || !is->get || !is->set) {
        fprintf(stderr, "missing callbacks\n");
        return 1;
    }

    if (!strcmp(tc, "normal")) {
        reset_fake();
        if (ip->get(ip->id) != 0u || is->get(is->id) != 0u) return 1;
        if (ip->set(ip->id, 1u) != 0) return 1;
        if (!check_new()) return 1;
        if (ip->get(ip->id) != 1u || is->get(is->id) != 2u) return 1;
        if (ip->set(ip->id, 1u) != 0) return 1; /* 幂等 */
        if (ip->set(ip->id, 0u) != 0) return 1;
        if (!check_orig()) return 1;
        if (ip->get(ip->id) != 0u || is->get(is->id) != 1u) return 1;
        if (ip->set(ip->id, 0u) != 0) return 1; /* 幂等 */
        puts("normal ok");
        return 0;
    }
    if (!strcmp(tc, "wait_open")) {
        reset_fake();
        g_lib_present = 0;
        if (ip->get(ip->id) != 0u || is->get(is->id) != 0u) return 1;
        if (ip->set(ip->id, 1u) != 0) return 1;        /* 先记意图 */
        if (ip->get(ip->id) != 1u || is->get(is->id) != 0u) return 1;
        (void)dlna_raw_im_open_done(DLNA_RAW_IMDB_ID_DLNA); /* 库仍未映射 */
        if (!check_orig()) return 1;
        g_lib_present = 1;                             /* 固件 open 返回时库已映射 */
        (void)dlna_raw_im_open_done(DLNA_RAW_IMDB_ID_DLNA);
        if (!check_new()) return 1;
        if (ip->get(ip->id) != 1u || is->get(is->id) != 2u) return 1;
        if (ip->set(ip->id, 0u) != 0) return 1;
        if (!check_orig()) return 1;
        if (is->get(is->id) != 1u) return 1;
        puts("wait_open ok");
        return 0;
    }
    if (!strcmp(tc, "open_other")) {
        reset_fake();
        g_lib_present = 0;
        if (ip->set(ip->id, 1u) != 0) return 1;
        g_lib_present = 1;
        (void)dlna_raw_im_open_done(0x100u);           /* 非 DlnaControl 模块 */
        if (!check_orig() || is->get(is->id) != 0u) return 1;
        (void)dlna_raw_im_open_done(DLNA_RAW_IMDB_ID_DLNA);
        if (!check_new() || is->get(is->id) != 2u) return 1;
        puts("open_other ok");
        return 0;
    }
    if (!strcmp(tc, "remap")) {
        reset_fake();
        if (ip->set(ip->id, 1u) != 0) return 1;
        if (!check_new()) return 1;
        g_lib_present = 0;                             /* 退出模式：库卸载 */
        if (is->get(is->id) != 0u) return 1;           /* 未映射安全回读失败 */
        memset(g_buf, 0, sizeof(g_buf));               /* 新映射：原版字节 */
        memcpy(g_buf + DLNA_RAW_OFF_GATE, g_gate, sizeof(g_gate));
        memcpy(g_buf + DLNA_RAW_OFF_PATCH1, g_p1_orig, sizeof(g_p1_orig));
        memcpy(g_buf + DLNA_RAW_OFF_PATCH2, g_p2_orig, sizeof(g_p2_orig));
        g_lib_base = TEST_BASE + 0x01000000u;
        g_lib_present = 1;
        (void)dlna_raw_im_open_done(DLNA_RAW_IMDB_ID_DLNA); /* 再次打开自动重打 */
        if (!check_new() || is->get(is->id) != 2u) return 1;
        if (ip->set(ip->id, 0u) != 0) return 1;
        if (!check_orig()) return 1;
        puts("remap ok");
        return 0;
    }
    if (!strcmp(tc, "bad_gate")) {
        reset_fake();
        g_buf[DLNA_RAW_OFF_GATE] ^= 0x01u;
        if (is->get(is->id) != 0u) return 1;
        if (ip->set(ip->id, 1u) != -1) return 1;
        if (ip->get(ip->id) != 0u || is->get(is->id) != 0u) return 1;
        if (!check_orig()) return 1;
        puts("bad_gate ok");
        return 0;
    }
    if (!strcmp(tc, "bad_gate_open")) {
        reset_fake();
        g_lib_present = 0;
        if (ip->set(ip->id, 1u) != 0) return 1;
        g_buf[DLNA_RAW_OFF_GATE] ^= 0x01u;
        g_lib_present = 1;
        (void)dlna_raw_im_open_done(DLNA_RAW_IMDB_ID_DLNA); /* 门禁不符：解除意图 */
        if (ip->get(ip->id) != 0u || is->get(is->id) != 0u) return 1;
        if (!check_orig()) return 1;
        puts("bad_gate_open ok");
        return 0;
    }
    if (!strcmp(tc, "bad_mid")) {
        reset_fake();
        memcpy(g_buf + DLNA_RAW_OFF_PATCH1, g_p1_new, sizeof(g_p1_new));
        if (is->get(is->id) != 0u) return 1;
        if (ip->set(ip->id, 1u) != -1) return 1;
        if (!check_bytes(g_p1_new, DLNA_RAW_OFF_PATCH1, sizeof(g_p1_new), "p1")) return 1;
        if (!check_bytes(g_p2_orig, DLNA_RAW_OFF_PATCH2, sizeof(g_p2_orig), "p2")) return 1;
        puts("bad_mid ok");
        return 0;
    }
    if (!strcmp(tc, "partial_retry")) {
        reset_fake();
        g_fail_write_off = (int)DLNA_RAW_OFF_PATCH2;
        if (ip->set(ip->id, 1u) != 0) return 1;        /* 已 armed，先失败 */
        if (!check_orig()) return 1;
        if (ip->get(ip->id) != 1u || is->get(is->id) != 1u) return 1;
        g_fail_write_off = -1;
        (void)dlna_raw_im_open_done(DLNA_RAW_IMDB_ID_DLNA); /* 紧接的打开事件重试 */
        if (!check_new() || is->get(is->id) != 2u) return 1;
        puts("partial_retry ok");
        return 0;
    }
    if (!strcmp(tc, "restore_partial")) {
        reset_fake();
        if (ip->set(ip->id, 1u) != 0) return 1;
        g_fail_write_off = (int)DLNA_RAW_OFF_PATCH2;
        if (ip->set(ip->id, 0u) != -1) return 1;
        if (ip->get(ip->id) != 0u) return 1;
        if (!check_new()) return 1;
        if (is->get(is->id) != 2u) return 1;
        g_fail_write_off = -1;
        if (ip->set(ip->id, 0u) != 0) return 1;
        if (!check_orig() || is->get(is->id) != 1u) return 1;
        puts("restore_partial ok");
        return 0;
    }
    if (!strcmp(tc, "nosvc")) {
        reset_fake();
        g_mem_present = 0;
        if (is->get(is->id) != 0u || ip->get(ip->id) != 0u) return 1;
        if (ip->set(ip->id, 1u) != -1 || ip->set(ip->id, 0u) != -1) return 1;
        puts("nosvc ok");
        return 0;
    }
    if (!strcmp(tc, "mem_v1")) {
        reset_fake();
        g_mem_ver = 1u;
        if (is->get(is->id) != 0u || ip->get(ip->id) != 0u) return 1;
        if (ip->set(ip->id, 1u) != -1) return 1;
        if (!check_orig()) return 1;
        puts("mem_v1 ok");
        return 0;
    }
    if (!strcmp(tc, "init")) {
        reset_fake();
        if (a7c_mod_init() != 0) return 1;
        if (g_replay_calls != 1) return 1;
        puts("init ok");
        return 0;
    }
    if (!strcmp(tc, "init_nohook")) {
        reset_fake();
        g_hook_present = 0;
        if (a7c_mod_init() != -1) return 1;
        puts("init_nohook ok");
        return 0;
    }
    if (!strcmp(tc, "init_noreplay")) {
        reset_fake();
        g_replay_token = 0u;
        if (a7c_mod_init() != -1) return 1;
        puts("init_noreplay ok");
        return 0;
    }
    if (!strcmp(tc, "hook_table")) {
        if (a7c_mod_hooks.magic != A7C_NHOOK_MAGIC ||
            a7c_mod_hooks.version != A7C_NHOOK_VERSION ||
            a7c_mod_hooks.count != 1u)
            return 1;
        const A7cNativeHook *h = &a7c_mod_hooks.hooks[0];
        if (h->base_kind != (uint32_t)A7C_NHOOK_BASE_ABS ||
            h->offset != DLNA_RAW_IM_OPEN_VA ||
            h->orig_len != DLNA_RAW_IM_OPEN_LEN ||
            h->mode != (uint32_t)A7C_NHOOK_MODE_REPLACE ||
            h->handler == 0u)
            return 1;
        if (memcmp(h->orig, g_im_open_orig, DLNA_RAW_IM_OPEN_LEN) != 0)
            return 1;
        puts("hook_table ok");
        return 0;
    }
    if (!strcmp(tc, "ids")) {
        reset_fake();
        if (ip->get(0u) != 0u || is->get(0u) != 0u) return 1;
        if (ip->set(0u, 1u) != -1) return 1;
        if (ip->set(ip->id, 1u) != 0) return 1;
        if (is->set(is->id, 7u) != 0) return 1;
        if (is->get(is->id) != 2u) return 1;
        puts("ids ok");
        return 0;
    }
    fprintf(stderr, "unknown case %s\n", tc);
    return 2;
}
