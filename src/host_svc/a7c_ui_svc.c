/* 通用服务注册表实现（Host ABI v7，docs/40-UI与菜单/41 §11）。
 *
 * 服务：FS(只读沙箱)、TIME、LOG、IPC(通用外部 daemon 通道，非阻塞)。
 * 全部为定长 POD + 只读函数表；不阻塞、不睡眠、不起线程。 */
#include "a7c_ui_svc.h"
#include "../ui_core/a7c_native_hooks.h"
#if defined(__arm__)
#include "../ui_core/ui_internal.h"
#include "a7c_ui_wifi.h"
#include "../sd_import/zvc_fsys.h"
#endif

/* ---------------- 小工具（无 libc） ---------------- */
static void svc_zero(void *p, uint32_t n)
{
    uint8_t *d = (uint8_t *)p;
    for (uint32_t i = 0; i < n; i++)
        d[i] = 0;
}

static uint32_t svc_len(const char *s)
{
    uint32_t n = 0;
    if (!s)
        return 0u;
    while (s[n])
        n++;
    return n;
}

static void svc_copy_n(char *dst, uint32_t cap, const char *src, uint32_t n)
{
    uint32_t o = 0;
    if (!dst || !cap)
        return;
    if (src) {
        for (uint32_t i = 0; i < n && o + 1u < cap; i++)
            dst[o++] = src[i];
    }
    dst[o] = 0;
}

/* ---------------- FS 路径沙箱 ---------------- */
static int fs_path_ok(const char *path)
{
    static const char root[] = "/tmp/wifi_shell";
    uint32_t rl = (uint32_t)(sizeof(root) - 1u);
    if (!path)
        return 0;
    uint32_t n = 0;
    while (path[n]) {
        unsigned char c = (unsigned char)path[n];
        if (c < 0x20u || c == 0x7fu)
            return 0;
        n++;
        if (n >= 160u)
            return 0;
    }
    if (n == 0u || path[0] != '/')
        return 0;
    /* 段检查：拒绝 //、尾 /、"."、".." */
    uint32_t i = 0;
    while (i < n) {
        if (path[i] != '/')
            return 0;
        i++;
        uint32_t s = i;
        while (i < n && path[i] != '/')
            i++;
        uint32_t sl = i - s;
        if (sl == 0u)
            return 0;
        if (sl == 1u && path[s] == '.')
            return 0;
        if (sl == 2u && path[s] == '.' && path[s + 1u] == '.')
            return 0;
    }
    if (n < rl)
        return 0;
    for (uint32_t k = 0; k < rl; k++)
        if (path[k] != root[k])
            return 0;
    if (n > rl && path[rl] != '/')
        return 0;
    return 1;
}

static int32_t os_fs_stat(const char *path, A7cUiFsStat *out);
static int32_t os_fs_list(const char *path, A7cUiFsEnt *out, uint32_t cap,
                          uint32_t *count);
static int32_t os_fs_read(const char *path, uint32_t off, void *buf,
                          uint32_t cap, uint32_t *out_len);
static uint32_t os_uptime_ms(void);
static uint32_t os_wall_s(void);
static int32_t os_touch_poll(A7cUiTouchRaw *out);
static int32_t os_pm_guard_install(void);
static int32_t os_pm_inhibit(void);
static int32_t os_pm_release(void);
static void os_log_write(uint32_t level, const char *msg);
static int32_t os_ipc_send(uint32_t chan, const void *req, uint32_t len);
static int32_t os_ipc_poll(uint32_t chan, void *reply, uint32_t cap,
                           uint32_t *out_len);
static int32_t os_ipc_status(uint32_t chan, uint32_t *flags, uint32_t *seq);
static int32_t os_fs2_write(const char *path, const void *buf, uint32_t len);
static int32_t os_fs2_remove(const char *path);
static int32_t os_fs2_replace(const char *path, const char *tmp,
                              const void *buf, uint32_t len);
static int32_t os_fs2_mkdir(const char *path);
static int32_t os_fs2_sync(const char *path);
static int32_t os_sd_mounted(void);
static int32_t os_sd_list(const char *dir, A7cUiSdEnt *out, uint32_t cap,
                          uint32_t *count);
static int32_t os_sd_stat(const char *path, uint32_t *size);
static int32_t os_sd_read(const char *path, uint32_t off, void *buf,
                          uint32_t cap, uint32_t *out_len);
static int32_t os_sd_write(const char *path, const void *buf, uint32_t len);
static int32_t os_sd_remove(const char *path);
static int32_t os_kmod_load(const char *path);
static int32_t os_kmod_loaded(const char *name);
static int32_t os_kmod_ctrl(uint32_t fd, uint32_t a, uint32_t b);
static void *os_mem_alloc(uint32_t bytes);
static void os_mem_free(void *p, uint32_t bytes);
static int32_t os_mem_read(uint32_t va, void *buf, uint32_t len);
static int32_t os_mem_write(uint32_t va, const void *buf, uint32_t len);
static int32_t os_mem_protect(uint32_t va, uint32_t len, uint32_t prot);
static int32_t os_mem_module_base(const char *name, uint32_t *base);
static int32_t os_proc_spawn(const char *path, const char *const *argv,
                             const char *const *envp, int32_t *out_pid);
static int32_t os_proc_alive(int32_t pid);
static int32_t os_proc_kill(int32_t pid, int32_t sig);
static int32_t os_proc_chmod(const char *path, uint32_t mode);
static int32_t os_net_listen(uint32_t port);
static int32_t os_net_accept(int32_t lfd);
static int32_t os_net_recv(int32_t cfd, void *buf, uint32_t cap);
static int32_t os_net_send(int32_t cfd, const void *buf, uint32_t len);
static int32_t os_net_close(int32_t fd);
static int32_t os_net_local_ip(char *buf, uint32_t cap);
static int32_t os_net_status(int32_t fd, uint32_t *flags);

/* ---------------- 服务实现 ---------------- */
static int32_t svc_fs_stat(const char *path, A7cUiFsStat *out)
{
    if (!out)
        return A7C_UI_FS_ERR_ARG;
    if (!path)
        return A7C_UI_FS_ERR_ARG;
    if (!fs_path_ok(path))
        return A7C_UI_FS_ERR_DENIED;
    svc_zero(out, (uint32_t)sizeof(*out));
    return os_fs_stat(path, out);
}

static int32_t svc_fs_list(const char *path, A7cUiFsEnt *out, uint32_t cap,
                           uint32_t *count)
{
    if (!path)
        return A7C_UI_FS_ERR_ARG;
    if (!out || !count || cap == 0u || cap > A7C_UI_FS_MAX_LIST)
        return A7C_UI_FS_ERR_ARG;
    if (!fs_path_ok(path))
        return A7C_UI_FS_ERR_DENIED;
    *count = 0u;
    int32_t rc = os_fs_list(path, out, cap, count);
    if (rc == A7C_UI_FS_OK) {
        if (*count > cap)
            *count = cap;
        for (uint32_t i = 0; i < *count; i++) {
            out[i].name[A7C_UI_FS_MAX_NAME - 1u] = 0;
            out[i].reserved = 0u;
        }
    }
    return rc;
}

static int32_t svc_fs_read(const char *path, uint32_t off, void *buf,
                           uint32_t cap, uint32_t *out_len)
{
    if (!path || !buf || !out_len)
        return A7C_UI_FS_ERR_ARG;
    if (cap == 0u || cap > A7C_UI_FS_MAX_READ)
        return A7C_UI_FS_ERR_ARG;
    if (!fs_path_ok(path))
        return A7C_UI_FS_ERR_DENIED;
    *out_len = 0u;
    int32_t rc = os_fs_read(path, off, buf, cap, out_len);
    if (rc == A7C_UI_FS_OK && *out_len > cap)
        *out_len = cap;
    return rc;
}

static uint32_t svc_uptime_ms(void)
{
    return os_uptime_ms();
}

static uint32_t svc_wall_epoch_s(void)
{
    return os_wall_s();
}

static int32_t svc_touch_poll(A7cUiTouchRaw *out)
{
    if (!out)
        return A7C_UI_TOUCH_ERR_ARG;
    out->x = -1;
    out->y = -1;
    out->down = 0u;
    out->reserved = 0u;
    return os_touch_poll(out);
}

static void svc_log_write(uint32_t level, const char *msg)
{
    char buf[A7C_UI_LOG_MAX_MSG];
    if (!msg)
        return;
    svc_copy_n(buf, (uint32_t)sizeof(buf), msg, A7C_UI_LOG_MAX_MSG - 1u);
    buf[A7C_UI_LOG_MAX_MSG - 1u] = 0;
    os_log_write(level, buf);
}

static int ipc_chan_ok(uint32_t chan)
{
    return chan == A7C_UI_IPC_CH_WIFI;
}

static int32_t svc_ipc_send(uint32_t chan, const void *req, uint32_t len)
{
    if (!ipc_chan_ok(chan) || !req || len == 0u)
        return A7C_UI_IPC_ERR_ARG;
    if (len > A7C_UI_IPC_MAX_REQ)
        return A7C_UI_IPC_ERR_TOOBIG;
    return os_ipc_send(chan, req, len);
}

static int32_t svc_ipc_poll(uint32_t chan, void *reply, uint32_t cap,
                            uint32_t *out_len)
{
    if (!ipc_chan_ok(chan) || !reply || !out_len || cap == 0u)
        return A7C_UI_IPC_ERR_ARG;
    *out_len = 0u;
    int32_t rc = os_ipc_poll(chan, reply, cap, out_len);
    if (rc < 0)
        return rc;
    if (rc > 0) {
        if (*out_len > cap)
            return A7C_UI_IPC_ERR_TOOBIG;
        return 1;
    }
    return 0;
}

static int32_t svc_ipc_status(uint32_t chan, uint32_t *flags, uint32_t *seq)
{
    if (!ipc_chan_ok(chan) || !flags || !seq)
        return A7C_UI_IPC_ERR_ARG;
    *flags = 0u;
    *seq = 0u;
    return os_ipc_status(chan, flags, seq);
}

/* ---------------- FS v2 路径沙箱（可读 /setting，可写仅 /setting/a7c） ---------------- */
static int path_syntax_ok(const char *path, uint32_t maxlen)
{
    if (!path)
        return 0;
    uint32_t n = 0;
    while (path[n]) {
        unsigned char c = (unsigned char)path[n];
        if (c < 0x20u || c == 0x7fu)
            return 0;
        n++;
        if (n >= maxlen)
            return 0;
    }
    if (n == 0u || path[0] != '/')
        return 0;
    uint32_t i = 0;
    while (i < n) {
        if (path[i] != '/')
            return 0;
        i++;
        uint32_t s = i;
        while (i < n && path[i] != '/')
            i++;
        uint32_t sl = i - s;
        if (sl == 0u)
            return 0;
        if (sl == 1u && path[s] == '.')
            return 0;
        if (sl == 2u && path[s] == '.' && path[s + 1u] == '.')
            return 0;
    }
    return 1;
}

static int path_under(const char *path, const char *root)
{
    uint32_t rl = svc_len(root);
    for (uint32_t k = 0; k < rl; k++)
        if (path[k] != root[k])
            return 0;
    return path[rl] == 0 || path[rl] == '/';
}

static int fs2_path_ok(const char *path, int write)
{
    if (!path_syntax_ok(path, 192u))
        return 0;
    if (path_under(path, "/tmp/wifi_shell"))
        return 1;
    if (write)
        return path_under(path, "/setting/a7c");
    return path_under(path, "/setting/a7c") || path_under(path, "/setting/zvc");
}

/* SD（B:）路径校验：必须以 B:/ 开头，拒绝控制字符、反斜杠、"."/".."/空段与尾 /。
 * 根目录 "B:/" 允许（list 用）。 */
static int svc_sd_path_ok(const char *path)
{
    if (!path)
        return 0;
    uint32_t n = 0;
    while (path[n]) {
        unsigned char c = (unsigned char)path[n];
        if (c < 0x20u || c == 0x7fu || c == '\\')
            return 0;
        n++;
        if (n >= 160u)
            return 0;
    }
    if (n < 3u || (path[0] != 'B' && path[0] != 'b') || path[1] != ':' ||
        path[2] != '/')
        return 0;
    if (n == 3u)
        return 1; /* "B:/" */
    uint32_t i = 2u;
    while (i < n) {
        if (path[i] != '/')
            return 0;
        i++;
        uint32_t s = i;
        while (i < n && path[i] != '/')
            i++;
        uint32_t sl = i - s;
        if (sl == 0u)
            return 0;
        if (sl == 1u && path[s] == '.')
            return 0;
        if (sl == 2u && path[s] == '.' && path[s + 1u] == '.')
            return 0;
    }
    return 1;
}

/* KMOD 加载路径：仅 SD（B:/）与只读根下模块目录 / 临时区。 */
static int svc_kmod_path_ok(const char *path)
{
    if (!svc_sd_path_ok(path)) {
        if (!path_syntax_ok(path, 192u))
            return 0;
        if (!path_under(path, "/tmp/wifi_shell") &&
            !path_under(path, "/setting/a7c") &&
            !path_under(path, "/setting/zvc"))
            return 0;
    }
    return 1;
}

/* PROC spawn/chmod 路径：仅绝对路径（/tmp/wifi_shell 与 /setting/a7c）。 */
static int svc_proc_path_ok(const char *path)
{
    if (!path_syntax_ok(path, 192u))
        return 0;
    return path_under(path, "/tmp/wifi_shell") || path_under(path, "/setting/a7c");
}

static int32_t svc_fs2_stat(const char *path, A7cUiFsStat *out)
{
    if (!out || !path)
        return A7C_UI_FS_ERR_ARG;
    if (!fs2_path_ok(path, 0))
        return A7C_UI_FS_ERR_DENIED;
    svc_zero(out, (uint32_t)sizeof(*out));
    return os_fs_stat(path, out);
}

static int32_t svc_fs2_list(const char *path, A7cUiFsEnt *out, uint32_t cap,
                            uint32_t *count)
{
    if (!path || !out || !count || cap == 0u || cap > A7C_UI_FS_MAX_LIST)
        return A7C_UI_FS_ERR_ARG;
    if (!fs2_path_ok(path, 0))
        return A7C_UI_FS_ERR_DENIED;
    *count = 0u;
    int32_t rc = os_fs_list(path, out, cap, count);
    if (rc == A7C_UI_FS_OK) {
        if (*count > cap)
            *count = cap;
        for (uint32_t i = 0; i < *count; i++) {
            out[i].name[A7C_UI_FS_MAX_NAME - 1u] = 0;
            out[i].reserved = 0u;
        }
    }
    return rc;
}

static int32_t svc_fs2_read(const char *path, uint32_t off, void *buf,
                            uint32_t cap, uint32_t *out_len)
{
    if (!path || !buf || !out_len || cap == 0u || cap > A7C_UI_FS_MAX_READ)
        return A7C_UI_FS_ERR_ARG;
    if (!fs2_path_ok(path, 0))
        return A7C_UI_FS_ERR_DENIED;
    *out_len = 0u;
    int32_t rc = os_fs_read(path, off, buf, cap, out_len);
    if (rc == A7C_UI_FS_OK && *out_len > cap)
        *out_len = cap;
    return rc;
}

static int32_t svc_fs2_write(const char *path, const void *buf, uint32_t len)
{
    if (!path || (!buf && len))
        return A7C_UI_FS_ERR_ARG;
    if (!fs2_path_ok(path, 1))
        return A7C_UI_FS_ERR_DENIED;
    return os_fs2_write(path, buf, len);
}

static int32_t svc_fs2_remove(const char *path)
{
    if (!path)
        return A7C_UI_FS_ERR_ARG;
    if (!fs2_path_ok(path, 1))
        return A7C_UI_FS_ERR_DENIED;
    return os_fs2_remove(path);
}

static int32_t svc_fs2_replace(const char *path, const char *tmp,
                               const void *buf, uint32_t len)
{
    if (!path || !tmp || (!buf && len))
        return A7C_UI_FS_ERR_ARG;
    if (!fs2_path_ok(path, 1) || !fs2_path_ok(tmp, 1))
        return A7C_UI_FS_ERR_DENIED;
    return os_fs2_replace(path, tmp, buf, len);
}

static int32_t svc_fs2_mkdir(const char *path)
{
    if (!path)
        return A7C_UI_FS_ERR_ARG;
    if (!fs2_path_ok(path, 1))
        return A7C_UI_FS_ERR_DENIED;
    return os_fs2_mkdir(path);
}

static int32_t svc_fs2_sync(const char *path)
{
    if (!path)
        return A7C_UI_FS_ERR_ARG;
    if (!fs2_path_ok(path, 1))
        return A7C_UI_FS_ERR_DENIED;
    return os_fs2_sync(path);
}

/* ---------------- SD 服务 ---------------- */
static int32_t svc_sd_list(const char *dir, A7cUiSdEnt *out, uint32_t cap,
                           uint32_t *count)
{
    if (!dir || !out || !count || cap == 0u || cap > A7C_UI_SD_MAX_LIST)
        return A7C_UI_SD_ERR_ARG;
    if (!svc_sd_path_ok(dir))
        return A7C_UI_SD_ERR_ARG;
    *count = 0u;
    int32_t rc = os_sd_list(dir, out, cap, count);
    if (rc == A7C_UI_SD_OK && *count > cap)
        *count = cap;
    return rc;
}

static int32_t svc_sd_stat(const char *path, uint32_t *size)
{
    if (!path || !svc_sd_path_ok(path))
        return A7C_UI_SD_ERR_ARG;
    return os_sd_stat(path, size);
}

static int32_t svc_sd_read(const char *path, uint32_t off, void *buf,
                           uint32_t cap, uint32_t *out_len)
{
    if (!path || !buf || !out_len || !svc_sd_path_ok(path))
        return A7C_UI_SD_ERR_ARG;
    *out_len = 0u;
    int32_t rc = os_sd_read(path, off, buf, cap, out_len);
    if (rc == A7C_UI_SD_OK && *out_len > cap)
        *out_len = cap;
    return rc;
}

static int32_t svc_sd_write(const char *path, const void *buf, uint32_t len)
{
    if (!path || (!buf && len) || !svc_sd_path_ok(path))
        return A7C_UI_SD_ERR_ARG;
    return os_sd_write(path, buf, len);
}

static int32_t svc_sd_remove(const char *path)
{
    if (!path || !svc_sd_path_ok(path))
        return A7C_UI_SD_ERR_ARG;
    return os_sd_remove(path);
}

/* ---------------- KMOD / MEM 服务 ---------------- */
static void *svc_ws_alloc(uint32_t bytes)
{
    if (!bytes)
        return 0;
    return os_mem_alloc(bytes);
}

static void svc_ws_free(void *p, uint32_t bytes)
{
    os_mem_free(p, bytes);
}

static int32_t svc_kmod_load(const char *path)
{
    if (!path || !svc_kmod_path_ok(path))
        return -1;
    return os_kmod_load(path);
}

static int32_t svc_kmod_loaded(const char *name)
{
    if (!name)
        return 0;
    return os_kmod_loaded(name);
}

static int32_t svc_kmod_ctrl(uint32_t fd, uint32_t a, uint32_t b)
{
    return os_kmod_ctrl(fd, a, b);
}

static int32_t svc_mem_module_base(const char *name, uint32_t *base)
{
    if (!name || !name[0] || !base)
        return -1;
    *base = 0u;
    return os_mem_module_base(name, base);
}

static const A7cUiFsVt g_fs_vt = {
    .stat = svc_fs_stat,
    .list = svc_fs_list,
    .read = svc_fs_read,
};

static const A7cUiFsV2Vt g_fs2_vt = {
    .stat = svc_fs2_stat,
    .list = svc_fs2_list,
    .read = svc_fs2_read,
    .write = svc_fs2_write,
    .remove = svc_fs2_remove,
    .replace = svc_fs2_replace,
    .mkdir = svc_fs2_mkdir,
    .sync_dir = svc_fs2_sync,
};

static const A7cUiSdVt g_sd_vt = {
    .mounted = os_sd_mounted,
    .list = svc_sd_list,
    .stat = svc_sd_stat,
    .read = svc_sd_read,
    .write = svc_sd_write,
    .remove = svc_sd_remove,
};

static const A7cUiKmodVt g_kmod_vt = {
    .load_file = svc_kmod_load,
    .loaded = svc_kmod_loaded,
    .ctrl = svc_kmod_ctrl,
};

static const A7cUiMemVt g_mem_vt = {
    .workspace_alloc = svc_ws_alloc,
    .workspace_free = svc_ws_free,
    .read = os_mem_read,
    .write = os_mem_write,
    .protect = os_mem_protect,
    .module_base = svc_mem_module_base,
};

static const A7cUiTimeVt g_time_vt = {
    .uptime_ms = svc_uptime_ms,
    .wall_epoch_s = svc_wall_epoch_s,
};

static const A7cUiTouchVt g_touch_vt = {
    .poll = svc_touch_poll,
};

static const A7cUiLogVt g_log_vt = {
    .write = svc_log_write,
};

static const A7cUiIpcVt g_ipc_vt = {
    .send = svc_ipc_send,
    .poll = svc_ipc_poll,
    .status = svc_ipc_status,
};

static const A7cUiHookSvcVt g_hook_vt = {
    .replay = a7c_ui_hook_svc_replay,
    .enable = a7c_ui_hook_svc_enable,
    .state = a7c_ui_hook_svc_state,
};

static int32_t svc_proc_spawn(const char *path, const char *const *argv,
                              const char *const *envp, int32_t *out_pid)
{
    if (!path || !out_pid || !svc_proc_path_ok(path))
        return A7C_UI_PROC_ERR_ARG;
    return os_proc_spawn(path, argv, envp, out_pid);
}

static int32_t svc_proc_alive(int32_t pid)
{
    if (pid <= 0)
        return 0;
    return os_proc_alive(pid);
}

static int32_t svc_proc_kill(int32_t pid, int32_t sig)
{
    if (pid <= 1 || sig <= 0)
        return A7C_UI_PROC_ERR_ARG; /* 禁止触碰 init/内核线程 */
    return os_proc_kill(pid, sig);
}

static int32_t svc_proc_chmod(const char *path, uint32_t mode)
{
    if (!path || !svc_proc_path_ok(path))
        return A7C_UI_PROC_ERR_ARG;
    return os_proc_chmod(path, mode);
}
static const A7cUiProcVt g_proc_vt = {
    .spawn = svc_proc_spawn,
    .alive = svc_proc_alive,
    .kill = svc_proc_kill,
    .chmod = svc_proc_chmod,
};

/* ---------------- NET v1（参数校验 + 转发 os_net_*） ---------------- */
static int32_t svc_net_listen(uint32_t port)
{
    if (port == 0u || port > 65535u)
        return A7C_UI_NET_ERR_ARG;
    return os_net_listen(port);
}

static int32_t svc_net_accept(int32_t lfd)
{
    if (lfd < 0)
        return A7C_UI_NET_ERR_ARG;
    return os_net_accept(lfd);
}

static int32_t svc_net_recv(int32_t cfd, void *buf, uint32_t cap)
{
    if (cfd < 0 || !buf || cap == 0u)
        return A7C_UI_NET_ERR_ARG;
    return os_net_recv(cfd, buf, cap);
}

static int32_t svc_net_send(int32_t cfd, const void *buf, uint32_t len)
{
    if (cfd < 0 || (!buf && len) || len == 0u)
        return A7C_UI_NET_ERR_ARG;
    return os_net_send(cfd, buf, len);
}

static int32_t svc_net_close(int32_t fd)
{
    if (fd < 0)
        return A7C_UI_NET_ERR_ARG;
    return os_net_close(fd);
}

static int32_t svc_net_local_ip(char *buf, uint32_t cap)
{
    if (!buf || cap < 16u)
        return A7C_UI_NET_ERR_ARG;
    buf[0] = 0;
    return os_net_local_ip(buf, cap);
}

static int32_t svc_net_status(int32_t fd, uint32_t *flags)
{
    if (fd < 0 || !flags)
        return A7C_UI_NET_ERR_ARG;
    *flags = 0u;
    return os_net_status(fd, flags);
}

static const A7cUiNetVt g_net_vt = {
    .listen_tcp = svc_net_listen,
    .accept = svc_net_accept,
    .recv = svc_net_recv,
    .send = svc_net_send,
    .close_fd = svc_net_close,
    .local_ip = svc_net_local_ip,
    .status = svc_net_status,
};

/* WIDGET v1：转发到 ui_core 的 Label 几何原语（设备/静态核心链接 zvc_ui_widget.c）。 */
extern void zvc_ui_label_rect_i(void *p, uint32_t x, uint32_t y,
                                uint32_t w, uint32_t h);
static void svc_widget_label_rect(void *p, uint32_t x, uint32_t y,
                                  uint32_t w, uint32_t h)
{
    zvc_ui_label_rect_i(p, x, y, w, h);
}
static const A7cUiWidgetVt g_widget_vt = {
    .label_rect_i = svc_widget_label_rect,
};

/* PM v1：休眠保护钩子安装 + 自动关机抑制/解除（设备侧转调固件接口；主机注入测试）。 */
static int32_t svc_pm_guard_install(void)
{
    return os_pm_guard_install();
}
static int32_t svc_pm_inhibit(void)
{
    return os_pm_inhibit();
}
static int32_t svc_pm_release(void)
{
    return os_pm_release();
}
static const A7cUiPmVt g_pm_vt = {
    .suspend_guard_install = svc_pm_guard_install,
    .auto_poweroff_inhibit = svc_pm_inhibit,
    .auto_poweroff_release = svc_pm_release,
};

static const A7cUiService g_svc_fs = {
    A7C_UI_SVC_FS, 2u, (uint32_t)sizeof(A7cUiService), 0u, &g_fs2_vt,
};
static const A7cUiService g_svc_time = {
    A7C_UI_SVC_TIME, 1u, (uint32_t)sizeof(A7cUiService), 0u, &g_time_vt,
};
static const A7cUiService g_svc_ipc = {
    A7C_UI_SVC_IPC, 1u, (uint32_t)sizeof(A7cUiService), 0u, &g_ipc_vt,
};
static const A7cUiService g_svc_log = {
    A7C_UI_SVC_LOG, 1u, (uint32_t)sizeof(A7cUiService), 0u, &g_log_vt,
};
static const A7cUiService g_svc_sd = {
    A7C_UI_SVC_SD, 1u, (uint32_t)sizeof(A7cUiService), 0u, &g_sd_vt,
};
static const A7cUiService g_svc_kmod = {
    A7C_UI_SVC_KMOD, 1u, (uint32_t)sizeof(A7cUiService), 0u, &g_kmod_vt,
};
static const A7cUiService g_svc_mem = {
    A7C_UI_SVC_MEM, 2u, (uint32_t)sizeof(A7cUiService), 0u, &g_mem_vt,
};
static const A7cUiService g_svc_hook = {
    A7C_UI_SVC_HOOK, 1u, (uint32_t)sizeof(A7cUiService), 0u, &g_hook_vt,
};
static const A7cUiService g_svc_proc = {
    A7C_UI_SVC_PROC, 1u, (uint32_t)sizeof(A7cUiService), 0u, &g_proc_vt,
};
static const A7cUiService g_svc_touch = {
    A7C_UI_SVC_TOUCH, 1u, (uint32_t)sizeof(A7cUiService), 0u, &g_touch_vt,
};
static const A7cUiService g_svc_widget = {
    A7C_UI_SVC_WIDGET, 1u, (uint32_t)sizeof(A7cUiService), 0u, &g_widget_vt,
};
static const A7cUiService g_svc_net = {
    A7C_UI_SVC_NET, 1u, (uint32_t)sizeof(A7cUiService), 0u, &g_net_vt,
};
static const A7cUiService g_svc_pm = {
    A7C_UI_SVC_PM, 1u, (uint32_t)sizeof(A7cUiService), 0u, &g_pm_vt,
};

static const A7cUiService *const g_services[] = {
    &g_svc_fs, &g_svc_time, &g_svc_ipc, &g_svc_log,
    &g_svc_sd, &g_svc_kmod, &g_svc_mem, &g_svc_hook, &g_svc_proc,
    &g_svc_touch, &g_svc_widget, &g_svc_net, &g_svc_pm,
};

const A7cUiService *a7c_ui_service_get(uint32_t id, uint32_t min_version)
{
    for (uint32_t i = 0; i < (uint32_t)(sizeof(g_services) / sizeof(g_services[0])); i++) {
        const A7cUiService *s = g_services[i];
        if (s->id == id)
            return s->version >= min_version ? s : 0;
    }
    return 0;
}

/* ========================================================================
 * 设备侧裸 syscall 后端（ARM）
 * ======================================================================== */
#if defined(__arm__)
#define S_NR_read        3
#define S_NR_write       4
#define S_NR_open        5
#define S_NR_close       6
#define S_NR_lseek       19
#define S_NR_kill        37
#define S_NR_chmod       15
#define S_NR_ioctl       54
#define S_NR_fork        2
#define S_NR_execve      11
#define S_NR_exit        1
#define S_NR_getpid      20
#define S_NR_dup2        63
#define S_NR_setsid      66
#define S_NR_waitpid     114
#define S_NR_socketpair  288
#define S_NR_fcntl       55
#define S_NR_poll        168
#define S_NR_nanosleep   162
#define S_NR_socket      281
#define S_NR_bind        282
#define S_NR_connect     283
#define S_NR_listen      284
#define S_NR_accept      285
#define S_NR_send        289
#define S_NR_recv        291
#define S_NR_setsockopt  294
#define S_NR_getsockopt  295
#define S_NR_lstat64     196
#define S_NR_getdents64  217
#define S_NR_clock_gettime 263
#define S_NR_unlink      10
#define S_NR_mkdir       39
#define S_NR_rename      38
#define S_NR_fsync       118
#define S_NR_init_module 128
#define S_NR_mmap2       192
#define S_NR_munmap      91
#define S_NR_mprotect    125
#define S_NR_cacheflush  0x0f0002L

static long svc_sys(long n, long a, long b, long c, long d, long e, long f)
{
    register uint32_t r0 __asm__("r0") = (uint32_t)a;
    register uint32_t r1 __asm__("r1") = (uint32_t)b;
    register uint32_t r2 __asm__("r2") = (uint32_t)c;
    register uint32_t r3 __asm__("r3") = (uint32_t)d;
    register uint32_t r4 __asm__("r4") = (uint32_t)e;
    register uint32_t r5 __asm__("r5") = (uint32_t)f;
    register uint32_t r7 __asm__("r7") = (uint32_t)n;
    __asm__ volatile("svc 0"
                     : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7)
                     : "memory");
    return (long)r0;
}

/* 单参数 close 封装：避免每处内联 7 参 syscall 的寄存器/栈清零样板（控制在 preload 体积预算内）。 */
__attribute__((noinline))
static long svc_close(long fd)
{
    return svc_sys(S_NR_close, fd, 0L, 0L, 0L, 0L, 0L);
}

static uint32_t s_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t s_rd16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static int32_t s_map_err(long rc)
{
    if (rc == -2L || rc == -20L) /* ENOENT / ENOTDIR */
        return A7C_UI_FS_ERR_NOTFOUND;
    if (rc == -1L || rc == -13L) /* EPERM / EACCES */
        return A7C_UI_FS_ERR_DENIED;
    return A7C_UI_FS_ERR_IO;
}

/* ARM EABI struct stat64 为 104 B：st_mode@16、st_size@48（i64）、
 * st_mtim.tv_sec@80（已用 arm-linux-gnueabi 头文件探测核对）。 */
static int32_t os_fs_stat(const char *path, A7cUiFsStat *out)
{
    uint8_t st[128];
    long rc;
    svc_zero(st, (uint32_t)sizeof(st));
    rc = svc_sys(S_NR_lstat64, (long)path, (long)st, 0L, 0L, 0L, 0L);
    if (rc < 0)
        return s_map_err(rc);
    uint32_t mode = s_rd32(st + 16);
    uint32_t ifmt = mode & 0xF000u;
    if (ifmt == 0xA000u) /* 符号链接 */
        return A7C_UI_FS_ERR_DENIED;
    if (ifmt == 0x4000u) {
        out->size = 0u;
        out->is_dir = 1u;
    } else if (ifmt == 0x8000u) {
        out->size = s_rd32(st + 48);
        out->is_dir = 0u;
    } else {
        return A7C_UI_FS_ERR_DENIED; /* 设备/FIFO/套接字等 */
    }
    out->mtime = s_rd32(st + 80);
    out->reserved = 0u;
    return A7C_UI_FS_OK;
}

static uint32_t s_join_path(char *dst, uint32_t cap, const char *dir,
                            const char *name)
{
    uint32_t n = svc_len(dir);
    uint32_t m = svc_len(name);
    if (n + 1u + m + 1u > cap)
        return 0u;
    for (uint32_t i = 0; i < n; i++)
        dst[i] = dir[i];
    dst[n] = '/';
    for (uint32_t i = 0; i < m; i++)
        dst[n + 1u + i] = name[i];
    dst[n + 1u + m] = 0;
    return n + 1u + m;
}

static int32_t os_fs_list(const char *path, A7cUiFsEnt *out, uint32_t cap,
                          uint32_t *count)
{
    A7cUiFsStat st;
    int32_t src = os_fs_stat(path, &st);
    if (src != A7C_UI_FS_OK)
        return src;
    if (!st.is_dir)
        return A7C_UI_FS_ERR_DENIED;
    long fd = svc_sys(S_NR_open, (long)path, 0L, 0L, 0L, 0L, 0L);
    if (fd < 0)
        return s_map_err(fd);
    uint8_t buf[512];
    uint32_t n_out = 0u;
    for (uint32_t round = 0; round < 8u && n_out < cap; round++) {
        long nr = svc_sys(S_NR_getdents64, fd, (long)buf, (long)sizeof(buf),
                          0L, 0L, 0L);
        if (nr < 0) {
            if (nr == -4L)
                continue; /* EINTR */
            svc_close(fd);
            return s_map_err(nr);
        }
        if (nr == 0)
            break;
        uint32_t pos = 0u;
        while (pos + 19u <= (uint32_t)nr && n_out < cap) {
            uint32_t reclen = s_rd16(buf + pos + 16u);
            if (reclen < 19u || pos + reclen > (uint32_t)nr)
                break;
            uint32_t dtype = buf[pos + 18u];
            const char *nm = (const char *)(buf + pos + 19u);
            uint32_t nl = 0u;
            while (19u + nl < reclen && nm[nl])
                nl++;
            if (!(nl == 1u && nm[0] == '.') &&
                !(nl == 2u && nm[0] == '.' && nm[1] == '.')) {
                if (nl > 0u && nl < A7C_UI_FS_MAX_NAME) {
                    A7cUiFsEnt *e = &out[n_out];
                    svc_zero(e, (uint32_t)sizeof(*e));
                    svc_copy_n(e->name, A7C_UI_FS_MAX_NAME, nm, nl);
                    if (dtype == 4u) {
                        e->is_dir = 1u;
                    } else if (dtype == 8u) {
                        e->is_dir = 0u;
                    }
                    if (dtype == 0u || dtype == 4u || dtype == 8u) {
                        char jp[256];
                        if (s_join_path(jp, (uint32_t)sizeof(jp), path,
                                        e->name)) {
                            A7cUiFsStat es;
                            if (os_fs_stat(jp, &es) == A7C_UI_FS_OK) {
                                e->is_dir = es.is_dir;
                                e->size = es.size;
                            }
                        }
                    }
                    n_out++;
                }
            }
            pos += reclen;
        }
    }
    svc_close(fd);
    *count = n_out;
    return A7C_UI_FS_OK;
}

static int32_t os_fs_read(const char *path, uint32_t off, void *buf,
                          uint32_t cap, uint32_t *out_len)
{
    A7cUiFsStat st;
    int32_t src = os_fs_stat(path, &st);
    if (src != A7C_UI_FS_OK)
        return src;
    if (st.is_dir)
        return A7C_UI_FS_ERR_DENIED;
    long fd = svc_sys(S_NR_open, (long)path, 0L, 0L, 0L, 0L, 0L);
    if (fd < 0)
        return s_map_err(fd);
    long sr = svc_sys(S_NR_lseek, fd, (long)off, 0L, 0L, 0L, 0L);
    if (sr < 0) {
        svc_close(fd);
        return s_map_err(sr);
    }
    uint32_t got = 0u;
    while (got < cap) {
        long nr = svc_sys(S_NR_read, fd, (long)((uint8_t *)buf + got),
                          (long)(cap - got), 0L, 0L, 0L);
        if (nr < 0) {
            if (nr == -4L)
                continue;
            svc_close(fd);
            return s_map_err(nr);
        }
        if (nr == 0)
            break;
        got += (uint32_t)nr;
    }
    svc_close(fd);
    *out_len = got;
    return A7C_UI_FS_OK;
}

static uint32_t os_uptime_ms(void)
{
    uint32_t ts[2];
    ts[0] = 0u;
    ts[1] = 0u;
    long rc = svc_sys(S_NR_clock_gettime, 1L, (long)ts, 0L, 0L, 0L, 0L);
    if (rc < 0)
        return 0u;
    return ts[0] * 1000u + ts[1] / 1000000u;
}

static uint32_t os_wall_s(void)
{
    uint32_t ts[2];
    ts[0] = 0u;
    ts[1] = 0u;
    long rc = svc_sys(S_NR_clock_gettime, 0L, (long)ts, 0L, 0L, 0L, 0L);
    if (rc < 0)
        return 0u;
    return ts[0];
}

static void os_log_write(uint32_t level, const char *msg)
{
    (void)level;
    uint32_t n = svc_len(msg);
    if (n > A7C_UI_LOG_MAX_MSG - 2u)
        n = A7C_UI_LOG_MAX_MSG - 2u;
    char buf[A7C_UI_LOG_MAX_MSG];
    for (uint32_t i = 0; i < n; i++)
        buf[i] = msg[i];
    buf[n] = '\n';
    long fd = svc_sys(S_NR_open, (long)"/tmp/zvc_ui.log",
                      0x441L /* O_WRONLY|O_CREAT|O_APPEND */, 0644L,
                      0L, 0L, 0L);
    if (fd < 0)
        return;
    uint32_t off = 0u;
    while (off < n + 1u) {
        long w = svc_sys(S_NR_write, fd, (long)(buf + off),
                         (long)(n + 1u - off), 0L, 0L, 0L);
        if (w <= 0)
            break;
        off += (uint32_t)w;
    }
    svc_close(fd);
}

/* ---------------- IPC 设备后端（通道 WIFI 非阻塞状态机） ---------------- */
#define IPC_ST_IDLE       0u
#define IPC_ST_CONNECTING 1u
#define IPC_ST_WRITING    2u
#define IPC_ST_READING    3u
#define IPC_ST_BODY       4u
#define IPC_ST_DONE       5u
#define IPC_TIMEOUT_MS    5000u
#define IPC_POLLOUT       4
#define IPC_POLLIN        1

typedef struct {
    int32_t fd;
    uint32_t state;
    uint32_t start_ms;
    uint8_t frame[320];
    uint32_t frame_len;
    uint32_t frame_off;
    uint8_t hdr[48];
    uint32_t hdr_len;
    uint32_t body_need;
    uint32_t body_got;
    uint32_t reply_len;
    uint8_t reply[A7C_UI_IPC_MAX_RPL];
} IpcState;

static IpcState g_ipc = { .fd = -1 };
static uint32_t g_ipc_seq;

static void ipc_reset(void)
{
    if (g_ipc.fd >= 0)
        svc_close((long)g_ipc.fd);
    g_ipc.fd = -1;
    g_ipc.state = IPC_ST_IDLE;
    g_ipc.frame_off = 0u;
    g_ipc.frame_len = 0u;
    g_ipc.hdr_len = 0u;
    g_ipc.body_need = 0u;
    g_ipc.body_got = 0u;
    g_ipc.reply_len = 0u;
}

static int ipc_poll_fd(int32_t fd, int16_t events)
{
    struct {
        int fd;
        int16_t events;
        int16_t revents;
    } pfd;
    pfd.fd = fd;
    pfd.events = events;
    pfd.revents = 0;
    long rc = svc_sys(S_NR_poll, (long)&pfd, 1L, 0L, 0L, 0L, 0L);
    if (rc <= 0)
        return 0;
    return (pfd.revents & events) ? 1 : 0;
}

static int ipc_read_port(void)
{
    char b[16];
    long fd = svc_sys(S_NR_open, (long)"/tmp/wifi_shell/wifi_shell.port",
                      0L, 0L, 0L, 0L, 0L);
    if (fd < 0)
        return 7778;
    long n = svc_sys(S_NR_read, fd, (long)b, 15L, 0L, 0L, 0L);
    svc_close(fd);
    if (n <= 0)
        return 7778;
    int v = 0, any = 0;
    for (long i = 0; i < n && b[i] >= '0' && b[i] <= '9'; i++) {
        v = v * 10 + (b[i] - '0');
        any = 1;
    }
    return (any && v >= 1 && v <= 65535) ? v : 7778;
}

static uint32_t ipc_put_uint(char *dst, uint32_t v)
{
    char t[12];
    uint32_t n = 0u, o = 0u;
    if (!v)
        t[n++] = '0';
    while (v) {
        t[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n)
        dst[o++] = t[--n];
    return o;
}

static int32_t ipc_drive(void)
{
    if (g_ipc.state == IPC_ST_IDLE || g_ipc.state == IPC_ST_DONE)
        return g_ipc.state == IPC_ST_DONE ? 1 : 0;
    if (g_ipc.state == IPC_ST_CONNECTING) {
        if (!ipc_poll_fd(g_ipc.fd, IPC_POLLOUT))
            return 0;
        int err = 0, elen = 4;
        if (svc_sys(S_NR_getsockopt, (long)g_ipc.fd, 1L, 4L, (long)&err,
                    (long)&elen, 0L) == 0 && err != 0) {
            ipc_reset();
            return A7C_UI_IPC_ERR_DOWN;
        }
        g_ipc.state = IPC_ST_WRITING;
    }
    if (g_ipc.state == IPC_ST_WRITING) {
        for (uint32_t tries = 0; tries < 8u; tries++) {
            if (g_ipc.frame_off >= g_ipc.frame_len) {
                g_ipc.state = IPC_ST_READING;
                g_ipc.hdr_len = 0u;
                break;
            }
            long w = svc_sys(S_NR_write, (long)g_ipc.fd,
                             (long)(g_ipc.frame + g_ipc.frame_off),
                             (long)(g_ipc.frame_len - g_ipc.frame_off),
                             0L, 0L, 0L);
            if (w > 0) {
                g_ipc.frame_off += (uint32_t)w;
                continue;
            }
            if (w == -11L) /* EAGAIN */
                return 0;
            if (w == -4L) /* EINTR */
                continue;
            ipc_reset();
            return A7C_UI_IPC_ERR_DOWN;
        }
        if (g_ipc.state == IPC_ST_WRITING)
            return 0;
    }
    if (g_ipc.state == IPC_ST_READING) {
        while (g_ipc.hdr_len < 2u || g_ipc.hdr[g_ipc.hdr_len - 1u] != '\n') {
            if (g_ipc.hdr_len >= (uint32_t)sizeof(g_ipc.hdr) - 1u) {
                ipc_reset();
                return A7C_UI_IPC_ERR_REJECT;
            }
            long r = svc_sys(S_NR_read, (long)g_ipc.fd,
                             (long)(g_ipc.hdr + g_ipc.hdr_len), 1L,
                             0L, 0L, 0L);
            if (r == 1L) {
                g_ipc.hdr_len++;
                continue;
            }
            if (r == 0L) {
                ipc_reset();
                return A7C_UI_IPC_ERR_DOWN;
            }
            if (r == -11L)
                return 0;
            if (r == -4L)
                continue;
            ipc_reset();
            return A7C_UI_IPC_ERR_DOWN;
        }
        /* 解析 "OUT <n>\n" */
        if (g_ipc.hdr_len < 5u || g_ipc.hdr[0] != 'O' ||
            g_ipc.hdr[1] != 'U' || g_ipc.hdr[2] != 'T' ||
            g_ipc.hdr[3] != ' ') {
            ipc_reset();
            return A7C_UI_IPC_ERR_REJECT;
        }
        uint32_t m = 0u;
        int any = 0;
        uint32_t i = 4u;
        for (; i < g_ipc.hdr_len; i++) {
            char c = (char)g_ipc.hdr[i];
            if (c == '\n')
                break;
            if (c < '0' || c > '9') {
                ipc_reset();
                return A7C_UI_IPC_ERR_REJECT;
            }
            if (m > 100000u) {
                ipc_reset();
                return A7C_UI_IPC_ERR_TOOBIG;
            }
            m = m * 10u + (uint32_t)(c - '0');
            any = 1;
        }
        if (!any || !m || m > A7C_UI_IPC_MAX_RPL) {
            ipc_reset();
            return m > A7C_UI_IPC_MAX_RPL ? A7C_UI_IPC_ERR_TOOBIG
                                          : A7C_UI_IPC_ERR_REJECT;
        }
        g_ipc.body_need = m;
        g_ipc.body_got = 0u;
        g_ipc.state = IPC_ST_BODY;
    }
    if (g_ipc.state == IPC_ST_BODY) {
        for (uint32_t tries = 0; tries < 16u; tries++) {
            if (g_ipc.body_got >= g_ipc.body_need) {
                g_ipc.reply_len = g_ipc.body_need;
                g_ipc.state = IPC_ST_DONE;
                g_ipc_seq++;
                return 1;
            }
            long r = svc_sys(S_NR_read, (long)g_ipc.fd,
                             (long)(g_ipc.reply + g_ipc.body_got),
                             (long)(g_ipc.body_need - g_ipc.body_got),
                             0L, 0L, 0L);
            if (r > 0) {
                g_ipc.body_got += (uint32_t)r;
                continue;
            }
            if (r == 0L) {
                ipc_reset();
                return A7C_UI_IPC_ERR_DOWN;
            }
            if (r == -11L)
                return 0;
            if (r == -4L)
                continue;
            ipc_reset();
            return A7C_UI_IPC_ERR_DOWN;
        }
        return 0;
    }
    return 0;
}

/* A7C 开机时 lo 默认为 down，连接 127.0.0.1 会得到 ENETUNREACH。
 * IPC 首次发送前用 SIOCGIFFLAGS/SIOCSIFFLAGS 把 lo 拉起（运行时状态，不写 flash）。 */
static int32_t ipc_ensure_loopback(void)
{
    static int s_lo_ready;
    if (s_lo_ready)
        return 0;
    long fd = svc_sys(S_NR_socket, 2L, 2L, 0L, 0L, 0L, 0L);
    if (fd < 0)
        return -1;
    uint8_t ifr[40];
    svc_zero(ifr, (uint32_t)sizeof(ifr));
    ifr[0] = 'l';
    ifr[1] = 'o';
    long rc = svc_sys(S_NR_ioctl, fd, 0x8913L, (long)ifr, 0L, 0L, 0L);
    if (rc == 0L) {
        uint32_t fl = (uint32_t)ifr[16] | ((uint32_t)ifr[17] << 8);
        if (!(fl & 0x1u)) {
            fl |= 0x1u;
            ifr[16] = (uint8_t)(fl & 0xFFu);
            ifr[17] = (uint8_t)((fl >> 8) & 0xFFu);
            rc = svc_sys(S_NR_ioctl, fd, 0x8914L, (long)ifr, 0L, 0L, 0L);
        }
    }
    svc_close(fd);
    if (rc == 0L) {
        s_lo_ready = 1;
        return 0;
    }
    return -1;
}

static int32_t os_ipc_send(uint32_t chan, const void *req, uint32_t len)
{
    if (chan != A7C_UI_IPC_CH_WIFI)
        return A7C_UI_IPC_ERR_ARG;
    if (g_ipc.state != IPC_ST_IDLE)
        return A7C_UI_IPC_ERR_BUSY;
    (void)ipc_ensure_loopback();
    /* 帧：WIFI <len+8>\n<cmd> --async */
    static const char pre[] = "WIFI ";
    static const char suf[] = " --async";
    uint32_t o = 0u;
    for (uint32_t i = 0; i < 5u; i++)
        g_ipc.frame[o++] = (uint8_t)pre[i];
    o += ipc_put_uint((char *)(g_ipc.frame + o), len + 8u);
    g_ipc.frame[o++] = '\n';
    if (o + len + 8u > (uint32_t)sizeof(g_ipc.frame))
        return A7C_UI_IPC_ERR_TOOBIG;
    const uint8_t *rp = (const uint8_t *)req;
    for (uint32_t i = 0; i < len; i++)
        g_ipc.frame[o++] = rp[i];
    for (uint32_t i = 0; i < 8u; i++)
        g_ipc.frame[o++] = (uint8_t)suf[i];
    g_ipc.frame_len = o;
    g_ipc.frame_off = 0u;
    g_ipc.hdr_len = 0u;
    g_ipc.body_need = 0u;
    g_ipc.body_got = 0u;
    g_ipc.reply_len = 0u;

    int port = ipc_read_port();
    long fd = svc_sys(S_NR_socket, 2L, 1L, 0L, 0L, 0L, 0L);
    if (fd < 0)
        return A7C_UI_IPC_ERR_DOWN;
    (void)svc_sys(S_NR_fcntl, fd, 4L, 0x800L, 0L, 0L, 0L); /* O_NONBLOCK */
    struct {
        uint16_t family;
        uint16_t port;
        uint32_t addr;
        uint8_t pad[8];
    } sa;
    svc_zero(&sa, (uint32_t)sizeof(sa));
    sa.family = 2u;
    sa.port = (uint16_t)(((port >> 8) & 0xff) | ((port & 0xff) << 8));
    sa.addr = 0x0100007Fu; /* 127.0.0.1 */
    long rc = svc_sys(S_NR_connect, fd, (long)&sa, (long)sizeof(sa),
                      0L, 0L, 0L);
    if (rc == 0L) {
        g_ipc.state = IPC_ST_WRITING;
    } else if (rc == -115L) { /* EINPROGRESS */
        g_ipc.state = IPC_ST_CONNECTING;
    } else {
        svc_close(fd);
        return A7C_UI_IPC_ERR_DOWN;
    }
    g_ipc.fd = (int32_t)fd;
    g_ipc.start_ms = os_uptime_ms();
    int32_t dr = ipc_drive();
    if (dr < 0)
        return dr;
    return A7C_UI_IPC_OK;
}

static int32_t os_ipc_poll(uint32_t chan, void *reply, uint32_t cap,
                           uint32_t *out_len)
{
    if (chan != A7C_UI_IPC_CH_WIFI)
        return A7C_UI_IPC_ERR_ARG;
    if (g_ipc.state == IPC_ST_IDLE)
        return 0;
    if (g_ipc.state != IPC_ST_DONE) {
        uint32_t now = os_uptime_ms();
        if (now && g_ipc.start_ms && now - g_ipc.start_ms > IPC_TIMEOUT_MS) {
            ipc_reset();
            return A7C_UI_IPC_ERR_DOWN;
        }
        int32_t dr = ipc_drive();
        if (dr < 0)
            return dr;
    }
    if (g_ipc.state != IPC_ST_DONE)
        return 0;
    if (g_ipc.reply_len > cap) {
        uint32_t need = g_ipc.reply_len;
        ipc_reset();
        *out_len = need;
        return A7C_UI_IPC_ERR_TOOBIG;
    }
    uint8_t *dst = (uint8_t *)reply;
    for (uint32_t i = 0; i < g_ipc.reply_len; i++)
        dst[i] = g_ipc.reply[i];
    *out_len = g_ipc.reply_len;
    ipc_reset();
    return 1;
}

static int32_t os_ipc_status(uint32_t chan, uint32_t *flags, uint32_t *seq)
{
    if (chan != A7C_UI_IPC_CH_WIFI)
        return A7C_UI_IPC_ERR_ARG;
    *seq = g_ipc_seq;
    uint32_t f = 0u;
    if (g_ipc.state != IPC_ST_IDLE)
        f |= 2u; /* 通道忙 */
    A7cWifiSnap snap;
    if (a7c_ui_wifi_host_status(&snap) == 0 &&
        (snap.flags & A7C_WIFI_FLAG_ONLINE))
        f |= 1u; /* daemon 存活 */
    *flags = f;
    return A7C_UI_IPC_OK;
}

/* ========================================================================
 * 通用服务设备后端：FS v2 / SD / KMOD / MEM（ARM 裸 syscall / Fsys）
 * ======================================================================== */
static int32_t arm_open_write(const char *path)
{
    return (int32_t)svc_sys(S_NR_open, (long)path,
                            0x241L /* O_WRONLY|O_CREAT|O_TRUNC */, 0600L,
                            0L, 0L, 0L);
}

static int32_t os_fs2_write(const char *path, const void *buf, uint32_t len)
{
    long fd = svc_sys(S_NR_open, (long)path, 0x241L, 0600L, 0L, 0L, 0L);
    if (fd < 0)
        return s_map_err(fd);
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t off = 0u;
    while (off < len) {
        long w = svc_sys(S_NR_write, fd, (long)(p + off), (long)(len - off),
                         0L, 0L, 0L);
        if (w == -4L)
            continue;
        if (w <= 0) {
            svc_close(fd);
            return A7C_UI_FS_ERR_IO;
        }
        off += (uint32_t)w;
    }
    if (len > 0u) {
        long s = svc_sys(S_NR_fsync, fd, 0L, 0L, 0L, 0L, 0L);
        if (s < 0) {
            svc_close(fd);
            return A7C_UI_FS_ERR_IO;
        }
    }
    svc_close(fd);
    return A7C_UI_FS_OK;
}

static int32_t os_fs2_remove(const char *path)
{
    long rc = svc_sys(S_NR_unlink, (long)path, 0L, 0L, 0L, 0L, 0L);
    if (rc == -2L)
        return A7C_UI_FS_ERR_NOTFOUND;
    if (rc < 0)
        return s_map_err(rc);
    return A7C_UI_FS_OK;
}

static int32_t os_fs2_sync(const char *path)
{
    long fd = svc_sys(S_NR_open, (long)path, 0x4000L /* O_RDONLY|O_DIRECTORY */,
                      0L, 0L, 0L, 0L);
    if (fd < 0)
        return s_map_err(fd);
    long rc = svc_sys(S_NR_fsync, fd, 0L, 0L, 0L, 0L, 0L);
    svc_close(fd);
    return rc < 0 ? A7C_UI_FS_ERR_IO : A7C_UI_FS_OK;
}

static int32_t os_fs2_mkdir(const char *path)
{
    long rc = svc_sys(S_NR_mkdir, (long)path, 0700L, 0L, 0L, 0L, 0L);
    if (rc == 0L || rc == -17L) /* 已存在视为成功 */
        return A7C_UI_FS_OK;
    return s_map_err(rc);
}

static int32_t os_fs2_replace(const char *path, const char *tmp,
                              const void *buf, uint32_t len)
{
    int32_t rc = os_fs2_write(tmp, buf, len);
    if (rc != A7C_UI_FS_OK)
        return rc;
    long r = svc_sys(S_NR_rename, (long)tmp, (long)path, 0L, 0L, 0L, 0L);
    if (r < 0) {
        (void)svc_sys(S_NR_unlink, (long)tmp, 0L, 0L, 0L, 0L, 0L);
        return s_map_err(r);
    }
    /* 目录 fsync：取 path 的最后一段之前作为目录。 */
    char dir[192];
    uint32_t n = svc_len(path);
    uint32_t cut = 0u;
    for (uint32_t i = 0; i < n && i + 1u < sizeof(dir); i++) {
        dir[i] = path[i];
        if (path[i] == '/')
            cut = i;
    }
    if (cut == 0u)
        dir[cut++] = '/';
    dir[cut] = 0;
    (void)os_fs2_sync(dir);
    return A7C_UI_FS_OK;
}

static int32_t os_sd_mounted(void)
{
    const ZvcFsysApi *api = zvc_a7c_fsys_api();
    return (api && zvc_fsys_mounted(api)) ? 1 : 0;
}

static int32_t os_sd_list(const char *dir, A7cUiSdEnt *out, uint32_t cap,
                          uint32_t *count)
{
    uint32_t n = 0u;
    const ZvcFsysListEntry *ents = 0;
    int32_t rc = a7c_ui_sd_scan_shared(dir, A7C_UI_SD_MAX_LIST, &n, &ents);
    if (rc == -2)
        return A7C_UI_SD_ERR_NOTMOUNT;
    if (rc != 0)
        return A7C_UI_SD_ERR_IO;
    uint32_t cnt = n;
    if (cnt > cap)
        cnt = cap;
    if (cnt > A7C_UI_SD_MAX_LIST)
        cnt = A7C_UI_SD_MAX_LIST;
    for (uint32_t i = 0; i < cnt; i++) {
        const ZvcFsysListEntry *e = &ents[i];
        const char *nm = e->name[0] ? e->name : e->short_name;
        uint32_t o = 0u;
        for (; nm[o] && o + 1u < A7C_UI_SD_MAX_NAME; o++)
            out[i].name[o] = nm[o];
        out[i].name[o] = 0;
        out[i].size = e->size > 0xffffffffull ? 0xffffffffu : (uint32_t)e->size;
        out[i].is_dir = (e->attr & ZVC_FSYS_ATTR_DIR) ? 1u : 0u;
        out[i].reserved = 0u;
    }
    *count = cnt;
    return A7C_UI_SD_OK;
}

static int32_t os_sd_stat(const char *path, uint32_t *size)
{
    const ZvcFsysApi *api = zvc_a7c_fsys_api();
    if (!api || !zvc_fsys_mounted(api))
        return A7C_UI_SD_ERR_NOTMOUNT;
    if (size)
        *size = 0u;
    int ex = zvc_fsys_exists(api, path);
    if (ex == 1)
        return 1;
    if (ex == 0)
        return 0;
    return A7C_UI_SD_ERR_IO;
}

static int32_t os_sd_read(const char *path, uint32_t off, void *buf,
                          uint32_t cap, uint32_t *out_len)
{
    const ZvcFsysApi *api = zvc_a7c_fsys_api();
    if (!api || !zvc_fsys_mounted(api))
        return A7C_UI_SD_ERR_NOTMOUNT;
    uint32_t h = 0u;
    if (api->open(path, &h, ZVC_FSYS_O_RDONLY) != 0)
        return A7C_UI_SD_ERR_NOTFOUND;
    uint8_t skip[64];
    uint32_t left = off;
    while (left) {
        uint32_t want = left > sizeof(skip) ? (uint32_t)sizeof(skip) : left;
        int r = api->read((int)h, skip, (int32_t)want);
        if (r <= 0) {
            (void)api->close((int)h);
            return r == 0 ? A7C_UI_SD_ERR_NOTFOUND : A7C_UI_SD_ERR_IO;
        }
        left -= (uint32_t)r;
    }
    uint32_t got = 0u;
    while (got < cap) {
        int r = api->read((int)h, (uint8_t *)buf + got, (int32_t)(cap - got));
        if (r < 0) {
            (void)api->close((int)h);
            return A7C_UI_SD_ERR_IO;
        }
        if (r == 0)
            break;
        got += (uint32_t)r;
    }
    (void)api->close((int)h);
    *out_len = got;
    return A7C_UI_SD_OK;
}

static int32_t os_sd_write(const char *path, const void *buf, uint32_t len)
{
    const ZvcFsysApi *api = zvc_a7c_fsys_api();
    if (!api || !zvc_fsys_mounted(api))
        return A7C_UI_SD_ERR_NOTMOUNT;
    int rc = zvc_fsys_write_file(api, path, buf, len);
    if (rc == ZVC_FSYS_OK)
        return A7C_UI_SD_OK;
    if (rc == ZVC_FSYS_EFULL)
        return A7C_UI_SD_ERR_FULL;
    return A7C_UI_SD_ERR_IO;
}

static int32_t os_sd_remove(const char *path)
{
    const ZvcFsysApi *api = zvc_a7c_fsys_api();
    if (!api || !zvc_fsys_mounted(api))
        return A7C_UI_SD_ERR_NOTMOUNT;
    int ex = zvc_fsys_exists(api, path);
    if (ex == 0)
        return A7C_UI_SD_ERR_NOTFOUND;
    int rc = zvc_fsys_remove(api, path);
    return rc == ZVC_FSYS_OK ? A7C_UI_SD_OK : A7C_UI_SD_ERR_IO;
}

static uint8_t *arm_alloc(uint32_t bytes)
{
    uint32_t sz = (bytes + 0xFFFu) & ~0xFFFu;
    if (!sz)
        return 0;
    long r = svc_sys(192L, 0L, (long)sz, 3L, 0x22L, -1L, 0L);
    if ((uint32_t)r >= 0xFFFFF000u)
        return 0;
    return (uint8_t *)(uintptr_t)r;
}

static void arm_free(uint8_t *p, uint32_t bytes)
{
    if (!p)
        return;
    uint32_t sz = (bytes + 0xFFFu) & ~0xFFFu;
    (void)svc_sys(91L, (long)(uintptr_t)p, (long)sz, 0L, 0L, 0L, 0L);
}

static int32_t arm_read_file(const char *path, uint8_t *buf, uint32_t cap)
{
    if (svc_len(path) > 3u && path[0] == 'B' && path[1] == ':') {
        const ZvcFsysApi *api = zvc_a7c_fsys_api();
        if (!api || !zvc_fsys_mounted(api))
            return A7C_UI_SD_ERR_NOTMOUNT;
        uint32_t len = 0u;
        int rc = zvc_fsys_read_file(api, path, buf, cap, &len);
        return rc == ZVC_FSYS_OK ? (int32_t)len : -1;
    }
    long fd = svc_sys(S_NR_open, (long)path, 0L, 0L, 0L, 0L, 0L);
    if (fd < 0)
        return -1;
    uint32_t got = 0u;
    while (got < cap) {
        long n = svc_sys(S_NR_read, fd, (long)(buf + got), (long)(cap - got),
                         0L, 0L, 0L);
        if (n == -4L)
            continue;
        if (n <= 0)
            break;
        got += (uint32_t)n;
    }
    svc_close(fd);
    return (int32_t)got;
}

static int32_t os_kmod_load(const char *path)
{
    const uint32_t cap = 128u * 1024u;
    uint8_t *buf = arm_alloc(cap);
    if (!buf)
        return -1;
    int32_t len = arm_read_file(path, buf, cap);
    if (len <= 0) {
        arm_free(buf, cap);
        return -1;
    }
    static const char no_args[] = "";
    long rc = svc_sys(S_NR_init_module, (long)buf, (long)len,
                   (long)no_args, 0L, 0L, 0L);
    arm_free(buf, cap);
    return rc < 0 ? (int32_t)rc : 0;
}

static int32_t os_kmod_loaded(const char *name)
{
    char buf[4096];
    long fd = svc_sys(S_NR_open, (long)"/proc/modules", 0L, 0L, 0L, 0L, 0L);
    if (fd < 0)
        return 0;
    long n = svc_sys(S_NR_read, fd, (long)buf, (long)sizeof(buf) - 1, 0L, 0L, 0L);
    svc_close(fd);
    if (n <= 0)
        return 0;
    buf[n] = 0;
    char needle[40];
    uint32_t nl = 0u;
    while (name[nl] && nl + 2u < sizeof(needle)) {
        needle[nl] = name[nl];
        nl++;
    }
    needle[nl++] = ' ';
    needle[nl] = 0;
    for (long i = 0; i + (long)nl <= n; i++) {
        long j = 0;
        while (j < (long)nl && buf[i + j] == needle[j])
            j++;
        if (j == (long)nl)
            return 1;
    }
    return 0;
}

static int32_t os_kmod_ctrl(uint32_t fd, uint32_t a, uint32_t b)
{
    long rc = svc_sys(4L /* write */, (long)fd, (long)a, (long)b, 0L, 0L, 0L);
    return rc < 0 ? (int32_t)rc : 0;
}

static void *os_mem_alloc(uint32_t bytes)
{
    return (void *)arm_alloc(bytes);
}

static void os_mem_free(void *p, uint32_t bytes)
{
    arm_free((uint8_t *)p, bytes);
}

/* 区间 [va, va+len) 是否全部落在可读映射内（逐页查 /proc/self/maps）。 */
static int os_mem_readable(uint32_t va, uint32_t len)
{
    if (!len)
        return 1;
    if (va + len < va)
        return 0;
    uint32_t last = va + len - 1u;
    uint32_t pg = va & ~0xFFFu;
    uint32_t endpg = last & ~0xFFFu;
    for (;;) {
        uint32_t p = 0u;
        if (a7c_ui_os_page_prot(pg, &p) != 0 || (p & 1u) == 0u)
            return 0;
        if (pg >= endpg)
            break;
        pg += 0x1000u;
    }
    return 1;
}

static int32_t os_mem_read(uint32_t va, void *buf, uint32_t len)
{
    if (!va || (!buf && len))
        return -1;
    if (!len)
        return 0;
    if (!os_mem_readable(va, len))
        return -1;
    const volatile uint8_t *s = (const volatile uint8_t *)(uintptr_t)va;
    uint8_t *d = (uint8_t *)buf;
    for (uint32_t i = 0; i < len; i++)
        d[i] = s[i];
    return 0;
}

/* 解析 /proc/self/maps 查询 va 所在页保护位（1=R 2=W 4=X）；失败 -1。 */
int32_t a7c_ui_os_page_prot(uint32_t va, uint32_t *prot)
{
    if (!prot)
        return -1;
    *prot = 0u;
    static const char path[] = "/proc/self/maps";
    long fd = svc_sys(S_NR_open, (long)(uintptr_t)path, 0L, 0L, 0L, 0L, 0L);
    if (fd < 0)
        return -1;
    char buf[256];
    uint32_t len = 0u;
    int found = 0;
    for (;;) {
        long n;
        do {
            n = svc_sys(S_NR_read, fd, (long)(uintptr_t)(buf + len),
                        (long)(sizeof(buf) - 1u - len), 0L, 0L, 0L);
        } while (n == -4L);
        if (n <= 0)
            break;
        len += (uint32_t)n;
        uint32_t pos = 0u;
        while (pos < len) {
            uint32_t nl = pos;
            while (nl < len && buf[nl] != '\n')
                nl++;
            if (nl >= len)
                break;
            uint32_t a = 0u, b = 0u;
            uint32_t i = pos;
            while (i < nl) {
                char c = buf[i];
                uint32_t v;
                if (c >= '0' && c <= '9')
                    v = (uint32_t)(c - '0');
                else if (c >= 'a' && c <= 'f')
                    v = (uint32_t)(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F')
                    v = (uint32_t)(c - 'A' + 10);
                else
                    break;
                a = (a << 4) | v;
                i++;
            }
            if (i < nl && buf[i] == '-') {
                i++;
                while (i < nl) {
                    char c = buf[i];
                    uint32_t v;
                    if (c >= '0' && c <= '9')
                        v = (uint32_t)(c - '0');
                    else if (c >= 'a' && c <= 'f')
                        v = (uint32_t)(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F')
                        v = (uint32_t)(c - 'A' + 10);
                    else
                        break;
                    b = (b << 4) | v;
                    i++;
                }
                if (b > a && va >= a && va < b && i < nl && buf[i] == ' ') {
                    i++;
                    uint32_t p = 0u;
                    if (i < nl && buf[i] == 'r') p |= 1u;
                    if (i + 1u < nl && buf[i + 1u] == 'w') p |= 2u;
                    if (i + 2u < nl && buf[i + 2u] == 'x') p |= 4u;
                    *prot = p;
                    found = 1;
                    break;
                }
            }
            pos = nl + 1u;
        }
        if (found)
            break;
        uint32_t rem = len - pos;
        for (uint32_t i = 0u; i < rem; i++)
            buf[i] = buf[pos + i];
        len = rem;
        if (len >= sizeof(buf) - 1u)
            len = 0u;
    }
    svc_close(fd);
    return found ? 0 : -1;
}

static int32_t os_mem_write(uint32_t va, const void *buf, uint32_t len)
{
    if (!va || (!buf && len))
        return -1;
    if (!len)
        return 0;
    uint32_t page = va & ~0xFFFu;
    uint32_t end = (va + len + 0xFFFu) & ~0xFFFu;
    if (end <= page || (end - page) > 0x10000u)
        return -1;
    uint32_t pages = (end - page) >> 12;
    uint32_t saved[16];
    for (uint32_t i = 0; i < pages; i++) {
        uint32_t p = 0u;
        saved[i] = 7u;
        if (a7c_ui_os_page_prot(page + i * 0x1000u, &p) == 0 && p != 0u)
            saved[i] = p;
    }
    if (svc_sys(S_NR_mprotect, (long)page, (long)(end - page), 7L, 0L, 0L, 0L) != 0)
        return -1;
    volatile uint8_t *d = (volatile uint8_t *)(uintptr_t)va;
    const uint8_t *s = (const uint8_t *)buf;
    for (uint32_t i = 0; i < len; i++)
        d[i] = s[i];
    __sync_synchronize();
    (void)svc_sys(S_NR_cacheflush, (long)page, (long)end, 0L, 0L, 0L, 0L);
    int32_t rc = 0;
    for (uint32_t i = 0; i < len; i++)
        if (d[i] != s[i]) {
            rc = -1;
            break;
        }
    for (uint32_t i = 0; i < pages; i++) {
        if (svc_sys(S_NR_mprotect, (long)(page + i * 0x1000u), 0x1000L,
                    (long)saved[i], 0L, 0L, 0L) != 0 && rc == 0)
            rc = -1;
    }
    return rc;
}

static int32_t os_mem_protect(uint32_t va, uint32_t len, uint32_t prot)
{
    if (!va || !len)
        return -1;
    uint32_t page = va & ~0xFFFu;
    uint32_t end = (va + len + 0xFFFu) & ~0xFFFu;
    long rc = svc_sys(S_NR_mprotect, (long)page, (long)(end - page), (long)prot,
                   0L, 0L, 0L);
    return rc < 0 ? (int32_t)rc : 0;
}

static int maps_hex(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/* 单行 /proc/self/maps 匹配：可执行段（r-xp）、文件偏移 0、路径 basename==name。
 * 命中写入行首 VA 并返回 1。 */
static int maps_lib_line(const char *line, uint32_t n, const char *name,
                         uint32_t nl, uint32_t *base)
{
    uint32_t i = 0u;
    uint32_t start = 0u;
    for (; i < n; i++) {
        int v = maps_hex(line[i]);
        if (v < 0)
            break;
        start = (start << 4) | (uint32_t)v;
    }
    if (i == 0u || i >= n || line[i] != '-' || start == 0u)
        return 0;
    uint32_t j = 0u;
    for (; j + 5u < n; j++) {
        if (line[j] == ' ' && line[j + 1u] == 'r' && line[j + 2u] == '-' &&
            line[j + 3u] == 'x' && line[j + 4u] == 'p' && line[j + 5u] == ' ')
            break;
    }
    if (j + 5u >= n)
        return 0;
    uint32_t k = j + 6u;
    uint32_t off = 0u;
    uint32_t digits = 0u;
    for (; k < n; k++) {
        int v = maps_hex(line[k]);
        if (v < 0)
            break;
        off = (off << 4) | (uint32_t)v;
        digits++;
    }
    if (digits == 0u || off != 0u || k >= n || line[k] != ' ')
        return 0;
    for (uint32_t p = k + 1u; p + nl <= n; p++) {
        if (line[p - 1u] != '/')
            continue;
        uint32_t m = 0u;
        while (m < nl && line[p + m] == name[m])
            m++;
        if (m == nl && (p + nl == n || line[p + nl] == ' '))
            return (*base = start, 1);
    }
    return 0;
}

static int32_t os_mem_module_base(const char *name, uint32_t *base)
{
    if (!name || !name[0] || !base)
        return -1;
    uint32_t nl = 0u;
    while (name[nl]) {
        if (nl >= 96u)
            return -1;
        nl++;
    }
    static const char path[] = "/proc/self/maps";
    long fd = svc_sys(S_NR_open, (long)(uintptr_t)path, 0L, 0L, 0L, 0L, 0L);
    if (fd < 0)
        return -1;
    char line[320];
    char chunk[128];
    uint32_t ll = 0u;
    int found = 0;
    while (!found) {
        long n;
        do {
            n = svc_sys(S_NR_read, fd, (long)(uintptr_t)chunk,
                        (long)sizeof(chunk), 0L, 0L, 0L);
        } while (n == -4L);
        if (n <= 0)
            break;
        for (long k = 0; k < n; k++) {
            char c = chunk[k];
            if (c != '\n') {
                if (ll + 1u < sizeof(line))
                    line[ll++] = c;
                continue;
            }
            line[ll] = 0;
            if (maps_lib_line(line, ll, name, nl, base)) {
                found = 1;
                break;
            }
            ll = 0u;
        }
    }
    svc_close(fd);
    return found ? 0 : -1;
}

/* ---------------- PROC 设备实现（裸 syscall，启动后脱离并关闭继承 fd） ----------------
 * 两路 socketpair：pid 通道（中间进程回传孙进程 pid）+ exec 状态通道
 * （孙进程 exec 前设 FD_CLOEXEC；exec 成功内核关闭写端 → 父读到 EOF；失败写
 * 负 errno）。所有读取带 poll 超时，不在 UI 线程无限阻塞；仅 exec 成功才
 * 返回 PROC_OK。 */
typedef struct {
    int32_t fd;
    int16_t events;
    int16_t revents;
} OsProcPoll;

static void proc_write_all(int32_t fd, const void *buf, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    uint32_t off = 0u;
    while (off < len) {
        long n;
        do {
            n = svc_sys(S_NR_write, (long)fd, (long)(p + off),
                        (long)(len - off), 0L, 0L, 0L);
        } while (n == -4L);
        if (n <= 0)
            return;
        off += (uint32_t)n;
    }
}

static int32_t proc_poll_read(int32_t fd, int32_t timeout_ms)
{
    OsProcPoll p;
    p.fd = fd;
    p.events = 1; /* POLLIN */
    p.revents = 0;
    long rc;
    do {
        rc = svc_sys(S_NR_poll, (long)(uintptr_t)&p, 1L, (long)timeout_ms,
                     0L, 0L, 0L);
    } while (rc == -4L);
    if (rc <= 0)
        return 0;
    return (p.revents & 0x39) != 0 ? 1 : 0; /* IN|ERR|HUP|NVAL */
}

/* 最多等待 timeout_ms；返回已读字节数（0=EOF），超时/错误返回 -1。 */
static int32_t proc_read_timeout(int32_t fd, void *buf, uint32_t len,
                                 int32_t timeout_ms)
{
    uint8_t *d = (uint8_t *)buf;
    uint32_t got = 0u;
    while (got < len) {
        if (!proc_poll_read(fd, timeout_ms))
            return -1;
        long n;
        do {
            n = svc_sys(S_NR_read, (long)fd, (long)(d + got),
                        (long)(len - got), 0L, 0L, 0L);
        } while (n == -4L);
        if (n < 0)
            return -1;
        if (n == 0)
            return (int32_t)got; /* EOF */
        got += (uint32_t)n;
    }
    return (int32_t)got;
}

static int32_t os_proc_spawn(const char *path, const char *const *argv,
                             const char *const *envp, int32_t *out_pid)
{
    int sv_pid[2], sv_exec[2];
    long p, p2;
    if (!path || !path[0] || path[0] != '/' || !out_pid)
        return A7C_UI_PROC_ERR_ARG;
    *out_pid = 0;
    /* AF_UNIX=1, SOCK_STREAM=1：exec 状态通道依赖流式 write 端关闭产生的 EOF，
     * 不能沿用旧单消息通道的 SOCK_DGRAM(2)。 */
    if (svc_sys(S_NR_socketpair, 1L, 1L, 0L, (long)sv_pid, 0L, 0L) < 0)
        return A7C_UI_PROC_ERR_FAIL;
    if (svc_sys(S_NR_socketpair, 1L, 1L, 0L, (long)sv_exec, 0L, 0L) < 0) {
        svc_close((long)sv_pid[0]);
        svc_close((long)sv_pid[1]);
        return A7C_UI_PROC_ERR_FAIL;
    }
    p = svc_sys(S_NR_fork, 0L, 0L, 0L, 0L, 0L, 0L);
    if (p < 0) {
        svc_close((long)sv_pid[0]);
        svc_close((long)sv_pid[1]);
        svc_close((long)sv_exec[0]);
        svc_close((long)sv_exec[1]);
        return A7C_UI_PROC_ERR_FAIL;
    }
    if (p == 0) {
        /* 中间子进程：脱离会话后二次 fork，只回传孙进程 pid 并退出。 */
        svc_close((long)sv_pid[0]);
        svc_close((long)sv_exec[0]);
        (void)svc_sys(S_NR_setsid, 0L, 0L, 0L, 0L, 0L, 0L);
        p2 = svc_sys(S_NR_fork, 0L, 0L, 0L, 0L, 0L, 0L);
        if (p2 == 0) {
            /* 孙进程：exec 前 CLOEXEC 状态通道；成功 EOF，失败写 -errno。 */
            svc_close((long)sv_pid[1]);
            (void)svc_sys(S_NR_fcntl, (long)sv_exec[1], 2L /* F_SETFD */,
                          1L /* FD_CLOEXEC */, 0L, 0L, 0L);
            {
                long dn = svc_sys(S_NR_open, (long)"/dev/null", 2L, 0L, 0L,
                                  0L, 0L);
                if (dn >= 0) {
                    (void)svc_sys(S_NR_dup2, dn, 0L, 0L, 0L, 0L, 0L);
                    (void)svc_sys(S_NR_dup2, dn, 1L, 0L, 0L, 0L, 0L);
                    (void)svc_sys(S_NR_dup2, dn, 2L, 0L, 0L, 0L, 0L);
                    if (dn > 2)
                        svc_close(dn);
                }
            }
            for (long fd = 3; fd < 256; fd++) {
                if ((int)fd != sv_exec[1])
                    svc_close(fd);
            }
            {
                const char *def_argv[2];
                const char *const *av = argv;
                static const char *const def_env[] = {
                    "PATH=/bin:/sbin:/usr/bin:/usr/sbin",
                    "HOME=/",
                    "TERM=dumb",
                    "LD_LIBRARY_PATH=/lib:/usr/lib",
                    0
                };
                const char *const *ev = envp ? envp : def_env;
                if (!av) {
                    def_argv[0] = path;
                    def_argv[1] = 0;
                    av = def_argv;
                }
                long erc = svc_sys(S_NR_execve, (long)path, (long)av,
                                   (long)ev, 0L, 0L, 0L);
                int32_t msg = (int32_t)(erc < 0 ? erc : -1L);
                proc_write_all(sv_exec[1], &msg, 4u);
            }
            svc_close((long)sv_exec[1]);
            (void)svc_sys(S_NR_exit, 127L, 0L, 0L, 0L, 0L, 0L);
        }
        /* 中间进程关闭状态通道自身副本，避免拖延 EOF。 */
        svc_close((long)sv_exec[1]);
        {
            int32_t pidmsg = (p2 > 0) ? (int32_t)p2 : 0;
            proc_write_all(sv_pid[1], &pidmsg, 4u);
        }
        svc_close((long)sv_pid[1]);
        (void)svc_sys(S_NR_exit, p2 > 0 ? 0L : 127L, 0L, 0L, 0L, 0L, 0L);
    }
    /* 父进程：先收 pid（超时 1s），再收 exec 状态（超时 2s）。 */
    svc_close((long)sv_pid[1]);
    svc_close((long)sv_exec[1]);
    int32_t pidmsg = 0;
    int32_t pr = proc_read_timeout(sv_pid[0], &pidmsg, 4u, 1000);
    svc_close((long)sv_pid[0]);
    {
        /* 短轮询回收中间子进程（已写完 pid 即将退出），不无限阻塞。 */
        long st = 0;
        for (int i = 0; i < 200; i++) {
            long wr = svc_sys(S_NR_waitpid, p, (long)&st, 1L /* WNOHANG */,
                              0L, 0L, 0L);
            if (wr == p || (wr < 0 && wr != -4L))
                break;
            struct {
                uint32_t sec;
                uint32_t nsec;
            } ts = { 0u, 1000000u };
            (void)svc_sys(S_NR_nanosleep, (long)&ts, 0L, 0L, 0L, 0L, 0L);
        }
    }
    if (pr != 4 || pidmsg <= 0) {
        svc_close((long)sv_exec[0]);
        if (pidmsg > 1)
            (void)svc_sys(S_NR_kill, (long)pidmsg, 9L, 0L, 0L, 0L, 0L);
        return A7C_UI_PROC_ERR_FAIL;
    }
    {
        int32_t stmsg = 0;
        int32_t sr = proc_read_timeout(sv_exec[0], &stmsg, 4u, 2000);
        svc_close((long)sv_exec[0]);
        if (sr == 0) {
            /* EOF：exec 成功，CLOEXEC 关闭了写端。 */
            *out_pid = pidmsg;
            return A7C_UI_PROC_OK;
        }
    }
    /* exec 失败或超时：清理已脱离的孙进程，返回失败。 */
    (void)svc_sys(S_NR_kill, (long)pidmsg, 9L, 0L, 0L, 0L, 0L);
    return A7C_UI_PROC_ERR_FAIL;
}

static int32_t os_proc_alive(int32_t pid)
{
    if (pid <= 0)
        return 0;
    return svc_sys(S_NR_kill, (long)pid, 0L, 0L, 0L, 0L, 0L) == 0 ? 1 : 0;
}

static int32_t os_proc_kill(int32_t pid, int32_t sig)
{
    if (pid <= 0 || sig <= 0)
        return A7C_UI_PROC_ERR_ARG;
    return svc_sys(S_NR_kill, (long)pid, (long)sig, 0L, 0L, 0L, 0L) == 0
               ? A7C_UI_PROC_OK : A7C_UI_PROC_ERR_FAIL;
}

static int32_t os_proc_chmod(const char *path, uint32_t mode)
{
    if (!path || !path[0] || path[0] != '/')
        return A7C_UI_PROC_ERR_ARG;
    return svc_sys(S_NR_chmod, (long)path, (long)mode, 0L, 0L, 0L, 0L) == 0
               ? A7C_UI_PROC_OK : A7C_UI_PROC_ERR_FAIL;
}

/* ---------------- NET 设备实现（裸 syscall，非阻塞 IPv4 TCP） ---------------- */
static int32_t s_net_map(long rc)
{
    if (rc == -11L || rc == -115L) /* EAGAIN / EINPROGRESS */
        return A7C_UI_NET_AGAIN;
    if (rc == -98L) /* EADDRINUSE */
        return A7C_UI_NET_ERR_INUSE;
    if (rc == -1L || rc == -13L) /* EPERM / EACCES */
        return A7C_UI_NET_ERR_DENIED;
    if (rc == -9L) /* EBADF */
        return A7C_UI_NET_ERR_ARG;
    return A7C_UI_NET_ERR_IO;
}

static int s_net_nonblock(long fd)
{
    long fl = svc_sys(S_NR_fcntl, fd, 3L /* F_GETFL */, 0L, 0L, 0L, 0L);
    if (fl < 0)
        return -1;
    long rc = svc_sys(S_NR_fcntl, fd, 4L /* F_SETFL */,
                      fl | 0x800L /* O_NONBLOCK */, 0L, 0L, 0L);
    return rc < 0 ? -1 : 0;
}

static int32_t os_net_listen(uint32_t port)
{
    long fd = svc_sys(S_NR_socket, 2L /* AF_INET */, 1L /* SOCK_STREAM */,
                      0L, 0L, 0L, 0L);
    if (fd < 0)
        return s_net_map(fd);
    int32_t one = 1;
    (void)svc_sys(S_NR_setsockopt, fd, 1L /* SOL_SOCKET */,
                  2L /* SO_REUSEADDR */, (long)&one, 4L, 0L);
    uint8_t sa[16];
    svc_zero(sa, 16u);
    sa[0] = 2u; /* AF_INET */
    sa[2] = (uint8_t)((port >> 8) & 0xFFu);
    sa[3] = (uint8_t)(port & 0xFFu);
    long rc = svc_sys(S_NR_bind, fd, (long)sa, 16L, 0L, 0L, 0L);
    if (rc == 0L)
        rc = svc_sys(S_NR_listen, fd, 4L, 0L, 0L, 0L, 0L);
    if (rc == 0L && s_net_nonblock(fd) != 0)
        rc = -5L;
    if (rc < 0) {
        svc_close(fd);
        return s_net_map(rc);
    }
    return (int32_t)fd;
}

static int32_t os_net_accept(int32_t lfd)
{
    long rc = svc_sys(S_NR_accept, (long)lfd, 0L, 0L, 0L, 0L, 0L);
    if (rc < 0)
        return s_net_map(rc);
    if (s_net_nonblock(rc) != 0) {
        svc_close(rc);
        return A7C_UI_NET_ERR_IO;
    }
    return (int32_t)rc;
}

static int32_t os_net_recv(int32_t cfd, void *buf, uint32_t cap)
{
    long rc = svc_sys(S_NR_recv, (long)cfd, (long)buf, (long)cap,
                      0x40L /* MSG_DONTWAIT */, 0L, 0L);
    if (rc < 0)
        return s_net_map(rc);
    return (int32_t)rc;
}

static int32_t os_net_send(int32_t cfd, const void *buf, uint32_t len)
{
    long rc = svc_sys(S_NR_send, (long)cfd, (long)buf, (long)len,
                      0x4040L /* MSG_DONTWAIT|MSG_NOSIGNAL */, 0L, 0L);
    if (rc < 0)
        return s_net_map(rc);
    if (rc == 0L)
        return A7C_UI_NET_AGAIN;
    return (int32_t)rc;
}

static int32_t os_net_close(int32_t fd)
{
    long rc = svc_close((long)fd);
    return rc < 0 ? s_net_map(rc) : 0;
}

static int32_t os_net_local_ip(char *buf, uint32_t cap)
{
    long fd = svc_sys(S_NR_socket, 2L, 2L /* SOCK_DGRAM */, 0L, 0L, 0L, 0L);
    if (fd < 0)
        return A7C_UI_NET_ERR_IO;
    uint8_t ifr[40];
    svc_zero(ifr, 40u);
    static const char ifn[] = "wlan0";
    for (uint32_t i = 0; i < 5u; i++)
        ifr[i] = (uint8_t)ifn[i];
    long rc = svc_sys(S_NR_ioctl, fd, 0x8915L /* SIOCGIFADDR */, (long)ifr,
                      0L, 0L, 0L);
    svc_close(fd);
    if (rc < 0 || s_rd16(ifr + 16u) != 2u)
        return 0;
    uint8_t oct[4];
    oct[0] = ifr[20];
    oct[1] = ifr[21];
    oct[2] = ifr[22];
    oct[3] = ifr[23];
    if (!(oct[0] | oct[1] | oct[2] | oct[3]))
        return 0;
    uint32_t pos = 0u;
    for (uint32_t i = 0; i < 4u; i++) {
        char t[4];
        uint32_t n = 0u;
        uint32_t v = oct[i];
        if (!v)
            t[n++] = '0';
        while (v) {
            t[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
        while (n)
            buf[pos++] = t[--n];
        if (i < 3u)
            buf[pos++] = '.';
    }
    buf[pos] = 0;
    return 1;
}

static int32_t os_net_status(int32_t fd, uint32_t *flags)
{
    uint8_t pf[8];
    svc_zero(pf, 8u);
    uint32_t ufd = (uint32_t)fd;
    pf[0] = (uint8_t)(ufd & 0xFFu);
    pf[1] = (uint8_t)((ufd >> 8) & 0xFFu);
    pf[2] = (uint8_t)((ufd >> 16) & 0xFFu);
    pf[3] = (uint8_t)((ufd >> 24) & 0xFFu);
    pf[4] = 1u | 4u; /* POLLIN|POLLOUT */
    long rc = svc_sys(S_NR_poll, (long)pf, 1L, 0L, 0L, 0L, 0L);
    if (rc < 0)
        return s_net_map(rc);
    uint32_t rev = (uint32_t)pf[6] | ((uint32_t)pf[7] << 8);
    uint32_t f = 0u;
    if (rev & (0x001u | 0x008u | 0x010u)) /* POLLIN|POLLERR|POLLHUP */
        f |= A7C_UI_NET_FLAG_READABLE;
    if (rev & 0x004u) /* POLLOUT */
        f |= A7C_UI_NET_FLAG_WRITABLE;
    if (rev & (0x008u | 0x010u | 0x020u)) /* POLLERR|POLLHUP|POLLNVAL */
        f |= A7C_UI_NET_FLAG_PEER_CLOSED;
    *flags = f;
    return 0;
}

/* 触摸屏原始状态（仅 ARM；经 zvc_ui_widget.c 的 libObj 封装读取）。 */
static int32_t os_touch_poll(A7cUiTouchRaw *out)
{
    int16_t x = -1, y = -1;
    uint32_t down = 0u;
    int32_t rc = zvc_ui_touch_raw_poll(&x, &y, &down);
    if (rc != A7C_UI_TOUCH_OK)
        return rc;
    out->x = x;
    out->y = y;
    out->down = down ? 1u : 0u;
    out->reserved = 0u;
    return A7C_UI_TOUCH_OK;
}

/* PM v1：WLAN 资源挂起/恢复保护钩子（A7C 2.02 libWlanResource.so 固定映射）。
 * 相机休眠（自动关机或手动待机）时 im.elf 会依次调用 libIMDB 中的 *_sus
 * 回调；其中 wlanResource_sus 会同步投递消息让 WlanResource 线程收尾 WLAN。
 * wifi_shell 自建的 supplicant 仍持有 nl80211/wlan0 时该收尾会卡死导致黑屏
 * 无法唤醒。为此在 wlanResource_sus/res 入口安装跳板：
 *   挂起入口：写 state/pm_suspend 请 daemon 停掉自有 supplicant/pump 并等 ack；
 *   恢复出口：清除请求/应答（post 跳板），daemon 检测到后自动重连上次网络。
 * 只读侦察已确认 libWlanResource.so 在本固件固定映射于 0x099c1000。 */
#define PM_WLANRES_SUS_VA     (0x099c1000u + 0x31acu)
#define PM_WLANRES_RES_VA     (0x099c1000u + 0x33f8u)
#define PM_REQ_PATH           "/tmp/wifi_shell/state/pm_suspend"
#define PM_ACK_PATH           "/tmp/wifi_shell/state/pm_suspend_ack"
#define PM_DAEMON_PID_PATH    "/tmp/wifi_shell/wifi_shell.pid"

static const uint8_t k_pm_sus_orig[8] = {
    0xb0u, 0xb5u, 0x82u, 0xb0u, 0x59u, 0x4cu, 0x00u, 0xafu
};
static const uint8_t k_pm_res_orig[8] = {
    0x08u, 0x28u, 0xb0u, 0xb5u, 0x04u, 0x46u, 0x00u, 0xafu
};

extern uint32_t zvc_pm_sus_tramp_va(void);
extern uint32_t zvc_pm_res_tramp_va(void);

static int pm_file_exists(const char *path)
{
    long fd = svc_sys(S_NR_open, (long)path, 0L, 0L, 0L, 0L, 0L);
    if (fd < 0)
        return 0;
    svc_close(fd);
    return 1;
}

static void pm_write_flag(const char *path, const char *s)
{
    long fd = svc_sys(S_NR_open, (long)path, 0x241L, 0644L, 0L, 0L, 0L);
    if (fd < 0)
        return;
    (void)svc_sys(S_NR_write, fd, (long)s, (long)svc_len(s), 0L, 0L, 0L);
    svc_close(fd);
}

static long pm_read_int(const char *path)
{
    char b[24];
    long n, i = 0, v = 0;
    long fd = svc_sys(S_NR_open, (long)path, 0L, 0L, 0L, 0L, 0L);
    if (fd < 0)
        return -1;
    n = svc_sys(S_NR_read, fd, (long)b, (long)sizeof(b) - 1L, 0L, 0L, 0L);
    svc_close(fd);
    if (n <= 0)
        return -1;
    while (i < n && (b[i] < '0' || b[i] > '9'))
        i++;
    if (i >= n)
        return -1;
    while (i < n && b[i] >= '0' && b[i] <= '9') {
        v = v * 10 + (b[i] - '0');
        i++;
    }
    return v;
}

static void pm_sleep_5ms(void)
{
    struct {
        uint32_t sec;
        uint32_t nsec;
    } ts;
    ts.sec = 0u;
    ts.nsec = 5000000u;
    (void)svc_sys(S_NR_nanosleep, (long)&ts, 0L, 0L, 0L, 0L, 0L);
}

/* 在 /proc/self/maps 中查找子串（带跨块重叠），用于确认固件库已映射。 */
static int pm_maps_has(const char *needle)
{
    char buf[1024];
    int nl = (int)svc_len(needle);
    int carry = 0;
    long fd;
    if (nl <= 0 || nl >= (int)sizeof(buf))
        return 0;
    fd = svc_sys(S_NR_open, (long)"/proc/self/maps", 0L, 0L, 0L, 0L, 0L);
    if (fd < 0)
        return 0;
    for (;;) {
        long k = svc_sys(S_NR_read, fd, (long)(buf + carry),
                         (long)(sizeof(buf) - 1 - carry), 0L, 0L, 0L);
        int total, i;
        if (k <= 0)
            break;
        total = carry + (int)k;
        buf[total] = 0;
        for (i = 0; i + nl <= total; i++) {
            int j = 0;
            while (j < nl && buf[i + j] == needle[j])
                j++;
            if (j == nl) {
                svc_close(fd);
                return 1;
            }
        }
        carry = nl - 1;
        if (carry > total)
            carry = total;
        for (i = 0; i < carry; i++)
            buf[i] = buf[total - carry + i];
    }
    svc_close(fd);
    return 0;
}

/* 由挂起跳板在 im.elf 挂起线程调用：请 daemon 停自有 supplicant 并等待应答。 */
void zvc_pm_sus_pre_hook(void)
{
    long pid = pm_read_int(PM_DAEMON_PID_PATH);
    int i;
    if (pid <= 0)
        return;
    if (svc_sys(S_NR_kill, pid, 0L, 0L, 0L, 0L, 0L) != 0)
        return; /* daemon 不在：不写请求文件，避免残留 */
    (void)svc_sys(S_NR_unlink, (long)PM_ACK_PATH, 0L, 0L, 0L, 0L, 0L);
    pm_write_flag(PM_REQ_PATH, "1");
    for (i = 0; i < 500; i++) { /* 最多等 2.5 s（daemon 轮询 200 ms + 停进程） */
        if (pm_file_exists(PM_ACK_PATH))
            return;
        pm_sleep_5ms();
    }
}

/* 由恢复返回跳板在 im.elf 恢复线程调用：清除请求/应答，daemon 之后自动重连。 */
void zvc_pm_res_post_hook(void)
{
    (void)svc_sys(S_NR_unlink, (long)PM_REQ_PATH, 0L, 0L, 0L, 0L, 0L);
    (void)svc_sys(S_NR_unlink, (long)PM_ACK_PATH, 0L, 0L, 0L, 0L, 0L);
}

static int pm_patch(uint32_t va, const uint8_t *orig, uint32_t handler,
                    int restore)
{
    volatile uint8_t *q = (volatile uint8_t *)(uintptr_t)va;
    uint32_t page = va & ~0xFFFu;
    uint8_t want[8];
    uint32_t i;
    if (!restore) {
        for (i = 0; i < 8u; i++)
            if (q[i] != orig[i])
                return A7C_NHOOK_ERR_ORIG;
        want[0] = 0xDFu;
        want[1] = 0xF8u;
        want[2] = 0x00u;
        want[3] = 0xF0u;
        want[4] = (uint8_t)(handler & 0xFFu);
        want[5] = (uint8_t)((handler >> 8) & 0xFFu);
        want[6] = (uint8_t)((handler >> 16) & 0xFFu);
        want[7] = (uint8_t)((handler >> 24) & 0xFFu);
    } else {
        for (i = 0; i < 8u; i++)
            want[i] = orig[i];
    }
    if (svc_sys(S_NR_mprotect, (long)page, 0x1000L, 7L, 0L, 0L, 0L) != 0)
        return A7C_NHOOK_ERR_PROTECT;
    for (i = 0; i < 8u; i++)
        q[i] = want[i];
    __sync_synchronize();
    (void)svc_sys(S_NR_cacheflush, (long)page, (long)(page + 0x1000u),
                  0L, 0L, 0L, 0L);
    (void)svc_sys(S_NR_mprotect, (long)page, 0x1000L, 5L, 0L, 0L, 0L);
    for (i = 0; i < 8u; i++)
        if (q[i] != want[i])
            return A7C_NHOOK_ERR_WRITE;
    return A7C_NHOOK_OK;
}

static int32_t os_pm_guard_install(void)
{
    static int state = 0; /* 0 未安装 1 已安装 */
    uint32_t sus_tramp, res_tramp;
    if (state == 1)
        return A7C_UI_PM_OK;
    if (!pm_maps_has("/usr/lib/libWlanResource.so"))
        return A7C_UI_PM_ERR_UNAVAIL;
    {
        volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)PM_WLANRES_SUS_VA;
        volatile uint8_t *e = (volatile uint8_t *)(uintptr_t)PM_WLANRES_RES_VA;
        uint32_t i;
        for (i = 0; i < 8u; i++)
            if (p[i] != k_pm_sus_orig[i] || e[i] != k_pm_res_orig[i])
                return A7C_UI_PM_ERR_FAIL;
    }
    if (a7c_native_hooks_reserve(A7C_NHOOK_BASE_ABS, PM_WLANRES_SUS_VA, 8u) !=
            A7C_NHOOK_OK ||
        a7c_native_hooks_reserve(A7C_NHOOK_BASE_ABS, PM_WLANRES_RES_VA, 8u) !=
            A7C_NHOOK_OK)
        return A7C_UI_PM_ERR_FAIL;
    sus_tramp = zvc_pm_sus_tramp_va();
    res_tramp = zvc_pm_res_tramp_va();
    if (!sus_tramp || !res_tramp)
        return A7C_UI_PM_ERR_FAIL;
    if (pm_patch(PM_WLANRES_SUS_VA, k_pm_sus_orig, sus_tramp, 0) !=
        A7C_NHOOK_OK)
        return A7C_UI_PM_ERR_FAIL;
    if (pm_patch(PM_WLANRES_RES_VA, k_pm_res_orig, res_tramp, 0) !=
        A7C_NHOOK_OK) {
        (void)pm_patch(PM_WLANRES_SUS_VA, k_pm_sus_orig, 0u, 1);
        return A7C_UI_PM_ERR_FAIL;
    }
    state = 1;
    return A7C_UI_PM_OK;
}

/* 自动关机抑制：调用 libNetService 官方接口（A7C 2.02 固定映射 0x0c900000；
 * 两个导出 Thumb 无参函数 0x63301/0x632d1，内部经 OSAL 同步消息通知 Upm）。
 * 仅在模块配置“连接后不允许休眠”时由 UI 模块按连接状态调用。 */
#define PM_LIBNETSERVICE_BASE 0x0c900000u
#define PM_FN_AUTOPOWEROFF_DISABLE (PM_LIBNETSERVICE_BASE + 0x63301u)
#define PM_FN_AUTOPOWEROFF_ENABLE  (PM_LIBNETSERVICE_BASE + 0x632d1u)

static int32_t os_pm_inhibit(void)
{
    typedef void (*pm_fn_t)(void);
    pm_fn_t fn;
    if (!pm_maps_has("/usr/lib/libNetService.so"))
        return A7C_UI_PM_ERR_UNAVAIL;
    fn = (pm_fn_t)PM_FN_AUTOPOWEROFF_DISABLE;
    fn();
    return A7C_UI_PM_OK;
}

static int32_t os_pm_release(void)
{
    typedef void (*pm_fn_t)(void);
    pm_fn_t fn;
    if (!pm_maps_has("/usr/lib/libNetService.so"))
        return A7C_UI_PM_ERR_UNAVAIL;
    fn = (pm_fn_t)PM_FN_AUTOPOWEROFF_ENABLE;
    fn();
    return A7C_UI_PM_OK;
}

/* ========================================================================
 * 主机测试注入后端
 * ======================================================================== */
#else
int32_t (*a7c_ui_svc_test_fs_stat)(const char *path, A7cUiFsStat *out);
int32_t (*a7c_ui_svc_test_fs_list)(const char *path, A7cUiFsEnt *out,
                                   uint32_t cap, uint32_t *count);
int32_t (*a7c_ui_svc_test_fs_read)(const char *path, uint32_t off, void *buf,
                                   uint32_t cap, uint32_t *out_len);
uint32_t (*a7c_ui_svc_test_uptime_ms)(void);
uint32_t (*a7c_ui_svc_test_wall_s)(void);
void (*a7c_ui_svc_test_log)(uint32_t level, const char *msg);
int32_t (*a7c_ui_svc_test_ipc_send)(uint32_t chan, const void *req,
                                    uint32_t len);
int32_t (*a7c_ui_svc_test_ipc_poll)(uint32_t chan, void *reply, uint32_t cap,
                                    uint32_t *out_len);
int32_t (*a7c_ui_svc_test_ipc_status)(uint32_t chan, uint32_t *flags,
                                      uint32_t *seq);
int32_t (*a7c_ui_svc_test_fs_write)(const char *path, const void *buf,
                                    uint32_t len);
int32_t (*a7c_ui_svc_test_fs_remove)(const char *path);
int32_t (*a7c_ui_svc_test_fs_replace)(const char *path, const char *tmp,
                                      const void *buf, uint32_t len);
int32_t (*a7c_ui_svc_test_fs_mkdir)(const char *path);
int32_t (*a7c_ui_svc_test_fs_sync)(const char *path);
int32_t (*a7c_ui_svc_test_sd_mounted)(void);
int32_t (*a7c_ui_svc_test_sd_list)(const char *dir, A7cUiSdEnt *out,
                                   uint32_t cap, uint32_t *count);
int32_t (*a7c_ui_svc_test_sd_stat)(const char *path, uint32_t *size);
int32_t (*a7c_ui_svc_test_sd_read)(const char *path, uint32_t off,
                                   void *buf, uint32_t cap,
                                   uint32_t *out_len);
int32_t (*a7c_ui_svc_test_sd_write)(const char *path, const void *buf,
                                    uint32_t len);
int32_t (*a7c_ui_svc_test_sd_remove)(const char *path);
int32_t (*a7c_ui_svc_test_kmod_load)(const char *path);
int32_t (*a7c_ui_svc_test_kmod_loaded)(const char *name);
int32_t (*a7c_ui_svc_test_kmod_ctrl)(uint32_t fd, uint32_t a, uint32_t b);
void *(*a7c_ui_svc_test_mem_alloc)(uint32_t bytes);
void (*a7c_ui_svc_test_mem_free)(void *p, uint32_t bytes);
int32_t (*a7c_ui_svc_test_mem_read)(uint32_t va, void *buf, uint32_t len);
int32_t (*a7c_ui_svc_test_mem_write)(uint32_t va, const void *buf, uint32_t len);
int32_t (*a7c_ui_svc_test_mem_protect)(uint32_t va, uint32_t len, uint32_t prot);
int32_t (*a7c_ui_svc_test_mem_base)(const char *name, uint32_t *base);
int32_t (*a7c_ui_svc_test_proc_spawn)(const char *path,
                                      const char *const *argv,
                                      const char *const *envp,
                                      int32_t *out_pid);
int32_t (*a7c_ui_svc_test_proc_alive)(int32_t pid);
int32_t (*a7c_ui_svc_test_proc_kill)(int32_t pid, int32_t sig);
int32_t (*a7c_ui_svc_test_proc_chmod)(const char *path, uint32_t mode);
int32_t (*a7c_ui_svc_test_touch_poll)(A7cUiTouchRaw *out);
int32_t (*a7c_ui_svc_test_net_listen)(uint32_t port);
int32_t (*a7c_ui_svc_test_net_accept)(int32_t lfd);
int32_t (*a7c_ui_svc_test_net_recv)(int32_t cfd, void *buf, uint32_t cap);
int32_t (*a7c_ui_svc_test_net_send)(int32_t cfd, const void *buf, uint32_t len);
int32_t (*a7c_ui_svc_test_net_close)(int32_t fd);
int32_t (*a7c_ui_svc_test_net_local_ip)(char *buf, uint32_t cap);
int32_t (*a7c_ui_svc_test_net_status)(int32_t fd, uint32_t *flags);
int32_t (*a7c_ui_svc_test_pm_install)(void);
int32_t (*a7c_ui_svc_test_pm_inhibit)(void);
int32_t (*a7c_ui_svc_test_pm_release)(void);

int32_t a7c_ui_os_page_prot(uint32_t va, uint32_t *prot)
{
    (void)va;
    if (prot)
        *prot = 0u;
    return -1;
}

static int32_t os_touch_poll(A7cUiTouchRaw *out)
{
    if (!a7c_ui_svc_test_touch_poll)
        return A7C_UI_TOUCH_ERR_UNAVAIL;
    return a7c_ui_svc_test_touch_poll(out);
}

static int32_t os_fs_stat(const char *path, A7cUiFsStat *out)
{
    if (!a7c_ui_svc_test_fs_stat)
        return A7C_UI_FS_ERR_IO;
    return a7c_ui_svc_test_fs_stat(path, out);
}

static int32_t os_fs_list(const char *path, A7cUiFsEnt *out, uint32_t cap,
                          uint32_t *count)
{
    if (!a7c_ui_svc_test_fs_list)
        return A7C_UI_FS_ERR_IO;
    return a7c_ui_svc_test_fs_list(path, out, cap, count);
}

static int32_t os_fs_read(const char *path, uint32_t off, void *buf,
                          uint32_t cap, uint32_t *out_len)
{
    if (!a7c_ui_svc_test_fs_read)
        return A7C_UI_FS_ERR_IO;
    return a7c_ui_svc_test_fs_read(path, off, buf, cap, out_len);
}

static uint32_t os_uptime_ms(void)
{
    return a7c_ui_svc_test_uptime_ms ? a7c_ui_svc_test_uptime_ms() : 0u;
}

static uint32_t os_wall_s(void)
{
    return a7c_ui_svc_test_wall_s ? a7c_ui_svc_test_wall_s() : 0u;
}

static void os_log_write(uint32_t level, const char *msg)
{
    if (a7c_ui_svc_test_log)
        a7c_ui_svc_test_log(level, msg);
}

static int32_t os_ipc_send(uint32_t chan, const void *req, uint32_t len)
{
    if (!a7c_ui_svc_test_ipc_send)
        return A7C_UI_IPC_ERR_DOWN;
    return a7c_ui_svc_test_ipc_send(chan, req, len);
}

static int32_t os_ipc_poll(uint32_t chan, void *reply, uint32_t cap,
                           uint32_t *out_len)
{
    if (!a7c_ui_svc_test_ipc_poll)
        return A7C_UI_IPC_ERR_DOWN;
    return a7c_ui_svc_test_ipc_poll(chan, reply, cap, out_len);
}

static int32_t os_ipc_status(uint32_t chan, uint32_t *flags, uint32_t *seq)
{
    if (!a7c_ui_svc_test_ipc_status)
        return A7C_UI_IPC_ERR_DOWN;
    return a7c_ui_svc_test_ipc_status(chan, flags, seq);
}

static int32_t os_fs2_write(const char *path, const void *buf, uint32_t len)
{
    return a7c_ui_svc_test_fs_write
               ? a7c_ui_svc_test_fs_write(path, buf, len) : A7C_UI_FS_ERR_IO;
}

static int32_t os_fs2_remove(const char *path)
{
    return a7c_ui_svc_test_fs_remove
               ? a7c_ui_svc_test_fs_remove(path) : A7C_UI_FS_ERR_IO;
}

static int32_t os_fs2_replace(const char *path, const char *tmp,
                              const void *buf, uint32_t len)
{
    return a7c_ui_svc_test_fs_replace
               ? a7c_ui_svc_test_fs_replace(path, tmp, buf, len)
               : A7C_UI_FS_ERR_IO;
}

static int32_t os_fs2_mkdir(const char *path)
{
    return a7c_ui_svc_test_fs_mkdir
               ? a7c_ui_svc_test_fs_mkdir(path) : A7C_UI_FS_ERR_IO;
}

static int32_t os_fs2_sync(const char *path)
{
    return a7c_ui_svc_test_fs_sync
               ? a7c_ui_svc_test_fs_sync(path) : A7C_UI_FS_ERR_IO;
}

static int32_t os_sd_mounted(void)
{
    return a7c_ui_svc_test_sd_mounted ? a7c_ui_svc_test_sd_mounted() : 0;
}

static int32_t os_sd_list(const char *dir, A7cUiSdEnt *out, uint32_t cap,
                          uint32_t *count)
{
    return a7c_ui_svc_test_sd_list
               ? a7c_ui_svc_test_sd_list(dir, out, cap, count)
               : A7C_UI_SD_ERR_NOTMOUNT;
}

static int32_t os_sd_stat(const char *path, uint32_t *size)
{
    return a7c_ui_svc_test_sd_stat
               ? a7c_ui_svc_test_sd_stat(path, size) : A7C_UI_SD_ERR_NOTMOUNT;
}

static int32_t os_sd_read(const char *path, uint32_t off, void *buf,
                          uint32_t cap, uint32_t *out_len)
{
    return a7c_ui_svc_test_sd_read
               ? a7c_ui_svc_test_sd_read(path, off, buf, cap, out_len)
               : A7C_UI_SD_ERR_NOTMOUNT;
}

static int32_t os_sd_write(const char *path, const void *buf, uint32_t len)
{
    return a7c_ui_svc_test_sd_write
               ? a7c_ui_svc_test_sd_write(path, buf, len)
               : A7C_UI_SD_ERR_NOTMOUNT;
}

static int32_t os_sd_remove(const char *path)
{
    return a7c_ui_svc_test_sd_remove
               ? a7c_ui_svc_test_sd_remove(path) : A7C_UI_SD_ERR_NOTMOUNT;
}

static int32_t os_kmod_load(const char *path)
{
    return a7c_ui_svc_test_kmod_load
               ? a7c_ui_svc_test_kmod_load(path) : -1;
}

static int32_t os_kmod_loaded(const char *name)
{
    return a7c_ui_svc_test_kmod_loaded
               ? a7c_ui_svc_test_kmod_loaded(name) : 0;
}

static int32_t os_kmod_ctrl(uint32_t fd, uint32_t a, uint32_t b)
{
    return a7c_ui_svc_test_kmod_ctrl
               ? a7c_ui_svc_test_kmod_ctrl(fd, a, b) : -1;
}

static void *os_mem_alloc(uint32_t bytes)
{
    return a7c_ui_svc_test_mem_alloc
               ? a7c_ui_svc_test_mem_alloc(bytes) : 0;
}

static void os_mem_free(void *p, uint32_t bytes)
{
    if (a7c_ui_svc_test_mem_free)
        a7c_ui_svc_test_mem_free(p, bytes);
}

static int32_t os_mem_read(uint32_t va, void *buf, uint32_t len)
{
    return a7c_ui_svc_test_mem_read
               ? a7c_ui_svc_test_mem_read(va, buf, len) : -1;
}

static int32_t os_mem_write(uint32_t va, const void *buf, uint32_t len)
{
    return a7c_ui_svc_test_mem_write
               ? a7c_ui_svc_test_mem_write(va, buf, len) : -1;
}

static int32_t os_mem_protect(uint32_t va, uint32_t len, uint32_t prot)
{
    return a7c_ui_svc_test_mem_protect
               ? a7c_ui_svc_test_mem_protect(va, len, prot) : -1;
}

static int32_t os_mem_module_base(const char *name, uint32_t *base)
{
    return a7c_ui_svc_test_mem_base
               ? a7c_ui_svc_test_mem_base(name, base) : -1;
}

static int32_t os_proc_spawn(const char *path, const char *const *argv,
                             const char *const *envp, int32_t *out_pid)
{
    return a7c_ui_svc_test_proc_spawn
               ? a7c_ui_svc_test_proc_spawn(path, argv, envp, out_pid)
               : A7C_UI_PROC_ERR_FAIL;
}

static int32_t os_proc_alive(int32_t pid)
{
    return a7c_ui_svc_test_proc_alive
               ? a7c_ui_svc_test_proc_alive(pid) : 0;
}

static int32_t os_proc_kill(int32_t pid, int32_t sig)
{
    return a7c_ui_svc_test_proc_kill
               ? a7c_ui_svc_test_proc_kill(pid, sig)
               : A7C_UI_PROC_ERR_FAIL;
}

static int32_t os_proc_chmod(const char *path, uint32_t mode)
{
    return a7c_ui_svc_test_proc_chmod
               ? a7c_ui_svc_test_proc_chmod(path, mode)
               : A7C_UI_PROC_ERR_FAIL;
}

static int32_t os_net_listen(uint32_t port)
{
    return a7c_ui_svc_test_net_listen
               ? a7c_ui_svc_test_net_listen(port) : A7C_UI_NET_ERR_IO;
}

static int32_t os_net_accept(int32_t lfd)
{
    return a7c_ui_svc_test_net_accept
               ? a7c_ui_svc_test_net_accept(lfd) : A7C_UI_NET_ERR_IO;
}

static int32_t os_net_recv(int32_t cfd, void *buf, uint32_t cap)
{
    return a7c_ui_svc_test_net_recv
               ? a7c_ui_svc_test_net_recv(cfd, buf, cap) : A7C_UI_NET_ERR_IO;
}

static int32_t os_net_send(int32_t cfd, const void *buf, uint32_t len)
{
    return a7c_ui_svc_test_net_send
               ? a7c_ui_svc_test_net_send(cfd, buf, len) : A7C_UI_NET_ERR_IO;
}

static int32_t os_net_close(int32_t fd)
{
    return a7c_ui_svc_test_net_close
               ? a7c_ui_svc_test_net_close(fd) : A7C_UI_NET_ERR_IO;
}

static int32_t os_net_local_ip(char *buf, uint32_t cap)
{
    return a7c_ui_svc_test_net_local_ip
               ? a7c_ui_svc_test_net_local_ip(buf, cap) : 0;
}

static int32_t os_net_status(int32_t fd, uint32_t *flags)
{
    return a7c_ui_svc_test_net_status
               ? a7c_ui_svc_test_net_status(fd, flags) : A7C_UI_NET_ERR_IO;
}

static int32_t os_pm_guard_install(void)
{
    return a7c_ui_svc_test_pm_install
               ? a7c_ui_svc_test_pm_install() : A7C_UI_PM_ERR_UNAVAIL;
}

static int32_t os_pm_inhibit(void)
{
    return a7c_ui_svc_test_pm_inhibit
               ? a7c_ui_svc_test_pm_inhibit() : A7C_UI_PM_ERR_UNAVAIL;
}

static int32_t os_pm_release(void)
{
    return a7c_ui_svc_test_pm_release
               ? a7c_ui_svc_test_pm_release() : A7C_UI_PM_ERR_UNAVAIL;
}
#endif
