/* dlna_raw 模块主机单测：用假 MEM v1 服务驱动 a7c_mod_cmds 的 get/set，
 * 校验两处补丁的施加、幂等、回滚、错误固件拒绝与撤销。 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "a7c_ui_mod.h"
#include "dlna_patch.h"

extern const A7cCmdDef a7c_mod_cmds;

static uint8_t g_buf[0x40000];
static int g_mem_present = 1;
static int g_fail_write_off = -1;

static const uint8_t g_gate[DLNA_RAW_GATE_LEN] = {
    0xc1, 0x49, 0x28, 0x46, 0x79, 0x44, 0xf0, 0xf7,
    0x4e, 0xee, 0xb8, 0xb1
};
static const uint8_t g_p1_orig[DLNA_RAW_PATCH1_LEN] = { 0x11, 0x20 };
static const uint8_t g_p1_new[DLNA_RAW_PATCH1_LEN]  = { 0xef, 0xe7 };
static const uint8_t g_p2_orig[DLNA_RAW_PATCH2_LEN] = { 0x04, 0xf5, 0x35, 0x73 };
static const uint8_t g_p2_new[DLNA_RAW_PATCH2_LEN]  = { 0x04, 0xf5, 0x0b, 0x73 };

static int fake_read(uint32_t va, void *buf, uint32_t len)
{
    if (va < DLNA_RAW_BASE)
        return -1;
    uint32_t off = va - DLNA_RAW_BASE;
    if (off + len > sizeof(g_buf))
        return -1;
    memcpy(buf, g_buf + off, len);
    return 0;
}

static int fake_write(uint32_t va, const void *buf, uint32_t len)
{
    if (va < DLNA_RAW_BASE)
        return -1;
    uint32_t off = va - DLNA_RAW_BASE;
    if (off + len > sizeof(g_buf))
        return -1;
    if (g_fail_write_off >= 0 && (int)off == g_fail_write_off)
        return -1;
    memcpy(g_buf + off, buf, len);
    return 0;
}

static A7cUiMemVt g_mem_vt = {
    .workspace_alloc = 0,
    .workspace_free = 0,
    .read = fake_read,
    .write = fake_write,
    .protect = 0,
};

static A7cUiService g_mem_svc = {
    .id = A7C_UI_SVC_MEM,
    .version = 1u,
    .size = (uint32_t)sizeof(A7cUiService),
    .reserved = 0u,
    .vt = &g_mem_vt,
};

const A7cUiService *a7c_ui_service_get(uint32_t id, uint32_t min_version)
{
    if (!g_mem_present || id != A7C_UI_SVC_MEM || min_version > 1u)
        return 0;
    return &g_mem_svc;
}

static void reset_fake(void)
{
    memset(g_buf, 0, sizeof(g_buf));
    memcpy(g_buf + DLNA_RAW_OFF_GATE, g_gate, sizeof(g_gate));
    memcpy(g_buf + DLNA_RAW_OFF_PATCH1, g_p1_orig, sizeof(g_p1_orig));
    memcpy(g_buf + DLNA_RAW_OFF_PATCH2, g_p2_orig, sizeof(g_p2_orig));
    g_mem_present = 1;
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
        if (is->get(is->id) != 1u || ip->get(ip->id) != 0u) return 1;
        if (ip->set(ip->id, 1u) != 0) return 1;
        if (!check_bytes(g_p1_new, DLNA_RAW_OFF_PATCH1, sizeof(g_p1_new), "p1")) return 1;
        if (!check_bytes(g_p2_new, DLNA_RAW_OFF_PATCH2, sizeof(g_p2_new), "p2")) return 1;
        if (ip->get(ip->id) != 1u || is->get(is->id) != 2u) return 1;
        if (ip->set(ip->id, 1u) != 0) return 1; /* 幂等 */
        if (ip->set(ip->id, 0u) != 0) return 1;
        if (!check_bytes(g_p1_orig, DLNA_RAW_OFF_PATCH1, sizeof(g_p1_orig), "p1r")) return 1;
        if (!check_bytes(g_p2_orig, DLNA_RAW_OFF_PATCH2, sizeof(g_p2_orig), "p2r")) return 1;
        if (ip->get(ip->id) != 0u || is->get(is->id) != 1u) return 1;
        if (ip->set(ip->id, 0u) != 0) return 1; /* 幂等 */
        puts("normal ok");
        return 0;
    }
    if (!strcmp(tc, "bad_gate")) {
        reset_fake();
        g_buf[DLNA_RAW_OFF_GATE] ^= 0x01u;
        if (is->get(is->id) != 0u) return 1;
        if (ip->set(ip->id, 1u) != -1) return 1;
        if (!check_bytes(g_p1_orig, DLNA_RAW_OFF_PATCH1, sizeof(g_p1_orig), "p1")) return 1;
        if (!check_bytes(g_p2_orig, DLNA_RAW_OFF_PATCH2, sizeof(g_p2_orig), "p2")) return 1;
        puts("bad_gate ok");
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
    if (!strcmp(tc, "partial")) {
        reset_fake();
        g_fail_write_off = (int)DLNA_RAW_OFF_PATCH2;
        if (ip->set(ip->id, 1u) != -1) return 1;
        if (!check_bytes(g_p1_orig, DLNA_RAW_OFF_PATCH1, sizeof(g_p1_orig), "p1")) return 1;
        if (!check_bytes(g_p2_orig, DLNA_RAW_OFF_PATCH2, sizeof(g_p2_orig), "p2")) return 1;
        if (is->get(is->id) != 1u || ip->get(ip->id) != 0u) return 1;
        puts("partial ok");
        return 0;
    }
    if (!strcmp(tc, "restore_partial")) {
        reset_fake();
        if (ip->set(ip->id, 1u) != 0) return 1;
        g_fail_write_off = (int)DLNA_RAW_OFF_PATCH2;
        if (ip->set(ip->id, 0u) != -1) return 1;
        if (!check_bytes(g_p1_new, DLNA_RAW_OFF_PATCH1, sizeof(g_p1_new), "p1")) return 1;
        if (!check_bytes(g_p2_new, DLNA_RAW_OFF_PATCH2, sizeof(g_p2_new), "p2")) return 1;
        if (is->get(is->id) != 2u) return 1;
        g_fail_write_off = -1;
        if (ip->set(ip->id, 0u) != 0) return 1;
        if (is->get(is->id) != 1u) return 1;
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
    if (!strcmp(tc, "ids")) {
        reset_fake();
        if (ip->get(0u) != 0u || is->get(0u) != 0u) return 1;
        if (ip->set(0u, 1u) != -1) return 1;
        if (is->set(is->id, 7u) != 0) return 1;
        if (is->get(is->id) != 1u) return 1;
        puts("ids ok");
        return 0;
    }
    fprintf(stderr, "unknown case %s\n", tc);
    return 2;
}
