/* wifi_embed.c -- wifi_shell_lite.7CM 内嵌后端解压/落盘/启动（无 libc） */
#include "wifi_embed.h"
#include "wifi_snap.h"
#include "embedded_backend.h"

#define EMB_DIR       "/tmp/wifi_shell"
#define EMB_STATE_DIR "/tmp/wifi_shell/state"
#define EMB_BIN       "/tmp/wifi_shell/wifi_shell"
#define EMB_TMP       "/tmp/wifi_shell/wifi_shell.tmp"
#define EMB_VER       "/tmp/wifi_shell/.backend_ver"
#define EMB_PID       "/tmp/wifi_shell/wifi_shell.pid"
#define EMB_DISABLED  "/tmp/wifi_shell/state/daemon_off"

static uint32_t emb_strlen(const char *s)
{
    uint32_t n = 0;
    if (!s)
        return 0;
    while (s[n])
        n++;
    return n;
}

static int emb_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static uint32_t emb_crc32(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(c & 1u)));
    }
    return c ^ 0xFFFFFFFFu;
}

/* LZ4 block 解码（与 embed.py 的 lz4_compress 对应）。 */
static int emb_lz4_decode(const uint8_t *src, uint32_t slen, uint8_t *dst,
                          uint32_t dcap, uint32_t *out_len)
{
    uint32_t ip = 0, op = 0;
    while (ip < slen) {
        uint32_t tok = src[ip++];
        uint32_t ll = tok >> 4;
        uint32_t ml;
        uint32_t off;
        if (ll == 15u) {
            uint8_t b;
            do {
                if (ip >= slen)
                    return 0;
                b = src[ip++];
                ll += b;
            } while (b == 255u);
        }
        if (ll > slen - ip || ll > dcap - op)
            return 0;
        for (uint32_t k = 0; k < ll; k++)
            dst[op++] = src[ip++];
        if (ip >= slen)
            break;
        if (ip + 2u > slen)
            return 0;
        off = (uint32_t)src[ip] | ((uint32_t)src[ip + 1u] << 8);
        ip += 2u;
        ml = (tok & 15u) + 4u;
        if ((tok & 15u) == 15u) {
            uint8_t b;
            do {
                if (ip >= slen)
                    return 0;
                b = src[ip++];
                ml += b;
            } while (b == 255u);
        }
        if (off == 0u || off > op || ml > dcap - op)
            return 0;
        for (uint32_t k = 0; k < ml; k++) {
            dst[op] = dst[op - off];
            op++;
        }
    }
    *out_len = op;
    return 1;
}

static int emb_marker_ok(const WifiBackend *be)
{
    char mb[64];
    uint32_t n = 0;
    A7cUiFsStat st;
    if (!be->fs || !be->fs->read || !be->fs->stat)
        return 0;
    if (be->fs->read(EMB_VER, 0u, mb, (uint32_t)sizeof(mb) - 1u, &n) !=
        A7C_UI_FS_OK)
        return 0;
    if (n >= (uint32_t)sizeof(mb))
        n = (uint32_t)sizeof(mb) - 1u;
    mb[n] = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (mb[i] == '\n' || mb[i] == '\r')
            mb[i] = 0;
    }
    if (!emb_eq(mb, WIFI_EMBED_ID))
        return 0;
    if (be->fs->stat(EMB_BIN, &st) != A7C_UI_FS_OK)
        return 0;
    return !st.is_dir && st.size == WIFI_EMBED_RAW_SIZE;
}

static int emb_write_marker(const WifiBackend *be)
{
    if (!be->fs2 || !be->fs2->write)
        return 0;
    return be->fs2->write(EMB_VER, WIFI_EMBED_ID, emb_strlen(WIFI_EMBED_ID)) ==
           A7C_UI_FS_OK;
}

static int emb_ensure_binary(const WifiBackend *be)
{
    void *ws;
    uint32_t dn = 0;
    int ok;
    if (!be || !be->fs || !be->fs2 || !be->mem)
        return 0;
    if (!be->fs2->mkdir || !be->fs2->replace || !be->fs2->write)
        return 0;
    if (!be->mem->workspace_alloc || !be->mem->workspace_free)
        return 0;
    if (emb_marker_ok(be))
        return 1;
    (void)be->fs2->mkdir(EMB_DIR);
    (void)be->fs2->mkdir(EMB_STATE_DIR);
    ws = be->mem->workspace_alloc(WIFI_EMBED_RAW_SIZE);
    if (!ws)
        return 0;
    ok = emb_lz4_decode(g_wifi_embed_blob, g_wifi_embed_blob_len,
                        (uint8_t *)ws, WIFI_EMBED_RAW_SIZE, &dn) &&
         dn == WIFI_EMBED_RAW_SIZE &&
         emb_crc32((const uint8_t *)ws, dn) == WIFI_EMBED_RAW_CRC32;
    if (ok) {
        ok = be->fs2->replace(EMB_BIN, EMB_TMP, ws, dn) == A7C_UI_FS_OK;
        if (!ok)
            ok = be->fs2->write(EMB_BIN, ws, dn) == A7C_UI_FS_OK;
        if (ok) {
            if (be->fs2->sync_dir)
                (void)be->fs2->sync_dir(EMB_DIR);
            ok = emb_write_marker(be);
        }
    } else {
        ok = 0;
    }
    be->mem->workspace_free(ws, WIFI_EMBED_RAW_SIZE);
    return ok;
}

static int emb_daemon_alive(const WifiBackend *be)
{
    char pb[24];
    uint32_t n = 0;
    int32_t pid = 0;
    if (!be->fs || !be->fs->read || !be->proc || !be->proc->alive)
        return 0;
    if (be->fs->read(EMB_PID, 0u, pb, (uint32_t)sizeof(pb) - 1u, &n) !=
        A7C_UI_FS_OK)
        return 0;
    if (n >= (uint32_t)sizeof(pb))
        n = (uint32_t)sizeof(pb) - 1u;
    pb[n] = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (pb[i] < '0' || pb[i] > '9')
            break;
        pid = pid * 10 + (int32_t)(pb[i] - '0');
        if (pid > 0x7FFFFFF)
            return 0;
    }
    return pid > 0 && be->proc->alive(pid) == 1;
}

static int emb_ensure_running(const WifiBackend *be)
{
    static const char *const argv[] = {"wifi_shell", "run", 0};
    static const char *const envp[] = {
        "PATH=/bin:/sbin:/usr/bin:/usr/sbin",
        "HOME=/",
        "TERM=dumb",
        "LD_LIBRARY_PATH=/lib:/usr/lib",
        0
    };
    int32_t pid = 0;
    if (!be->proc || !be->proc->spawn)
        return 0;
    if (emb_daemon_alive(be))
        return 1;
    /* FS v2 write 在 /tmp（vfat + posix_attr）创建为 0600，需补可执行位 */
    if (be->proc->chmod &&
        be->proc->chmod(EMB_BIN, 0755u) != A7C_UI_PROC_OK)
        return 0;
    if (be->proc->spawn(EMB_BIN, argv, envp, &pid) != A7C_UI_PROC_OK)
        return 0;
    return pid > 0 ? 1 : 0;
}

static int emb_backend_zero(WifiBackend *be)
{
    uint32_t i;
    uint8_t *p = (uint8_t *)be;
    for (i = 0; i < (uint32_t)sizeof(*be); i++)
        p[i] = 0;
    return wifi_backend_open(be);
}

static int emb_is_disabled(const WifiBackend *be)
{
    A7cUiFsStat st;
    if (!be || !be->fs || !be->fs->stat)
        return 0;
    if (be->fs->stat(EMB_DISABLED, &st) != A7C_UI_FS_OK)
        return 0;
    return !st.is_dir;
}

int wifi_embed_enabled(void)
{
    WifiBackend be;
    if (!emb_backend_zero(&be))
        return 1;
    return emb_is_disabled(&be) ? 0 : 1;
}

int wifi_embed_set_enabled(int on)
{
    WifiBackend be;
    if (!emb_backend_zero(&be) || !be.fs2)
        return 0;
    if (on) {
        if (be.fs2->remove) {
            int32_t rc = be.fs2->remove(EMB_DISABLED);
            return (rc == A7C_UI_FS_OK || rc == A7C_UI_FS_ERR_NOTFOUND) ? 1 : 0;
        }
        /* 无 remove 能力：确认标记不存在才视为已启用。 */
        if (be.fs && be.fs->stat) {
            A7cUiFsStat st;
            if (be.fs->stat(EMB_DISABLED, &st) == A7C_UI_FS_OK && !st.is_dir)
                return 0;
        }
        return 1;
    }
    if (!be.fs2->write)
        return 0;
    return be.fs2->write(EMB_DISABLED, "1", 1u) == A7C_UI_FS_OK;
}

int wifi_embed_stop(void)
{
    static const char *const argv[] = {"wifi_shell", "shutdown", 0};
    static const char *const envp[] = {
        "PATH=/bin:/sbin:/usr/bin:/usr/sbin",
        "HOME=/",
        "TERM=dumb",
        "LD_LIBRARY_PATH=/lib:/usr/lib",
        0
    };
    WifiBackend be;
    int32_t pid = 0;
    if (!emb_backend_zero(&be) || !be.proc || !be.proc->spawn)
        return 0;
    if (be.proc->chmod &&
        be.proc->chmod(EMB_BIN, 0755u) != A7C_UI_PROC_OK)
        return 0;
    if (be.proc->spawn(EMB_BIN, argv, envp, &pid) != A7C_UI_PROC_OK)
        return 0;
    return pid > 0 ? 1 : 0;
}

int wifi_embed_prepare(void)
{
    WifiBackend be;
    if (!emb_backend_zero(&be))
        return 0;
    if (emb_is_disabled(&be))
        return 0;
    return emb_ensure_binary(&be);
}

int wifi_embed_spawn(void)
{
    WifiBackend be;
    if (!emb_backend_zero(&be))
        return 0;
    if (emb_is_disabled(&be))
        return 0;
    return emb_ensure_running(&be);
}

int wifi_embed_ensure(void)
{
    if (!wifi_embed_prepare())
        return 0;
    return wifi_embed_spawn();
}
