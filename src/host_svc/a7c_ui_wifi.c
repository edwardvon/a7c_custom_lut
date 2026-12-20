/* wifi_shell 快照/异步命令宿主适配实现（Host ABI v6）。
 *
 * 模块不直接做文件/网络 I/O：这里提供最小的只读快照解析与 loopback
 * `WIFI <n>` 异步命令投递。快照 schema 见 a7c_wifi_agent/PLAN_WIFI_SHELL.md
 * §5.2；路径与 wifi_shell.h 一致（全部在 /tmp/wifi_shell/）。
 * 设备侧只用裸 syscall（无 libc）；主机单测经 a7c_wifi_test_* 注入。 */
#include "a7c_ui_wifi.h"

#define WS_ROOT      "/tmp/wifi_shell"
#define WS_ST_STATUS WS_ROOT "/state/status"
#define WS_ST_SCAN   WS_ROOT "/state/scan"
#define WS_ST_JOB    WS_ROOT "/state/job"
#define WS_PROFILES  WS_ROOT "/profiles.conf"
#define WS_PORTFILE  WS_ROOT "/wifi_shell.port"

/* ---------------- 基础工具（无 libc） ---------------- */
static uint32_t w_len(const char *s)
{
    uint32_t n = 0;
    if (!s)
        return 0;
    while (s[n])
        n++;
    return n;
}

static int w_eq(const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static int w_starts(const char *s, const char *pre)
{
    if (!s || !pre)
        return 0;
    while (*pre) {
        if (*s++ != *pre++)
            return 0;
    }
    return 1;
}

static void w_zero(void *p, uint32_t n)
{
    uint8_t *d = (uint8_t *)p;
    for (uint32_t i = 0; i < n; i++)
        d[i] = 0;
}

static void w_copy(char *dst, uint32_t cap, const char *src, uint32_t n)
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

static uint32_t w_putu(char *dst, uint32_t v)
{
    char t[12];
    uint32_t n = 0, o = 0;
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

/* ---------------- JSON 字段读取（有界线性扫描） ---------------- */
static const char *j_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
        p++;
    return p;
}

static const char *j_find_r(const char *s, const char *end, const char *key)
{
    uint32_t klen = w_len(key);
    if (!s || !end || !klen)
        return 0;
    while (s < end && *s) {
        if (*s == '"') {
            uint32_t i = 0;
            while (i < klen && s + 1u + i < end && s[1u + i] == key[i])
                i++;
            if (i == klen && s + 1u + klen < end && s[1u + klen] == '"') {
                const char *p = j_ws(s + 2u + klen, end);
                if (p < end && *p == ':') {
                    p = j_ws(p + 1, end);
                    return p < end ? p : 0;
                }
            }
        }
        s++;
    }
    return 0;
}

static int j_str_r(const char *s, const char *end, const char *key,
                   char *out, uint32_t cap)
{
    const char *p = j_find_r(s, end, key);
    if (!p || *p != '"')
        return 0;
    p++;
    uint32_t o = 0;
    while (p < end && *p && *p != '"') {
        char c = *p++;
        if (c == '\\' && p < end && *p) {
            char e = *p++;
            if (e == 'n')
                c = '\n';
            else if (e == 'r')
                c = '\r';
            else if (e == 't')
                c = '\t';
            else if (e == 'u') {
                uint32_t k;
                for (k = 0; k < 4u && p < end && *p; k++)
                    p++;
                c = '?';
            } else {
                c = e;
            }
        }
        if (o + 1u < cap)
            out[o++] = c;
    }
    if (cap)
        out[o] = 0;
    return p < end && *p == '"';
}

static int j_int_r(const char *s, const char *end, const char *key,
                   int32_t *out)
{
    const char *p = j_find_r(s, end, key);
    if (!p || p >= end)
        return 0;
    int32_t sign = 1;
    int32_t v = 0;
    int any = 0;
    if (*p == '-') {
        sign = -1;
        p++;
    }
    while (p < end && *p >= '0' && *p <= '9') {
        v = v * 10 + (int32_t)(*p - '0');
        p++;
        any = 1;
    }
    if (!any)
        return 0;
    if (out)
        *out = sign * v;
    return 1;
}

static int j_bool_r(const char *s, const char *end, const char *key,
                    uint32_t *out)
{
    const char *p = j_find_r(s, end, key);
    if (!p || p >= end)
        return 0;
    if (p + 4 <= end && p[0] == 't' && p[1] == 'r' && p[2] == 'u' &&
        p[3] == 'e') {
        if (out)
            *out = 1u;
        return 1;
    }
    if (p + 5 <= end && p[0] == 'f' && p[1] == 'a' && p[2] == 'l' &&
        p[3] == 's' && p[4] == 'e') {
        if (out)
            *out = 0u;
        return 1;
    }
    return 0;
}

static const char *j_obj_end(const char *p, const char *end)
{
    if (!p || p >= end || *p != '{')
        return 0;
    int depth = 0;
    int instr = 0;
    while (p < end && *p) {
        char c = *p++;
        if (instr) {
            if (c == '\\' && p < end)
                p++;
            else if (c == '"')
                instr = 0;
            continue;
        }
        if (c == '"')
            instr = 1;
        else if (c == '{')
            depth++;
        else if (c == '}') {
            depth--;
            if (depth == 0)
                return p - 1;
        }
    }
    return 0;
}

static int j_get_str(const char *s, const char *key, char *out, uint32_t cap)
{
    if (!s)
        return 0;
    return j_str_r(s, s + w_len(s), key, out, cap);
}

static int j_get_int(const char *s, const char *key, int32_t *out)
{
    if (!s)
        return 0;
    return j_int_r(s, s + w_len(s), key, out);
}

static int j_get_bool(const char *s, const char *key, uint32_t *out)
{
    if (!s)
        return 0;
    return j_bool_r(s, s + w_len(s), key, out);
}

/* ---------------- I/O 抽象 ---------------- */
/* 快照/配置读缓冲（常驻 BSS 由 20 KB 收到 8 KB）：status/job/profiles 典型 <2 KB，
 * scan 解析按 A7C_WIFI_MAX_SCAN=32 条上限循环，超长截断只会少列尾部热点，不越界。 */
#define A7C_WIFI_RD_BYTES 8192u
static char g_rd[A7C_WIFI_RD_BYTES];

#if defined(__arm__)
#define W_NR_read    3
#define W_NR_write   4
#define W_NR_open    5
#define W_NR_close   6
#define W_NR_kill    37
#define W_NR_fcntl   55
#define W_NR_poll    168
#define W_NR_socket  281
#define W_NR_connect 283
#define W_NR_getsockopt 295

static long w_sys(long n, long a, long b, long c, long d, long e, long f)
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

static int io_read_file(const char *path, char *buf, uint32_t cap)
{
    long fd, n;
    uint32_t total = 0;
    if (!buf || cap < 2u)
        return -1;
    buf[0] = 0;
    fd = w_sys(W_NR_open, (long)path, 0L, 0L, 0L, 0L, 0L);
    if (fd < 0)
        return -1;
    while (total + 1u < cap) {
        n = w_sys(W_NR_read, fd, (long)(buf + total),
                  (long)(cap - 1u - total), 0L, 0L, 0L);
        if (n <= 0)
            break;
        total += (uint32_t)n;
    }
    (void)w_sys(W_NR_close, fd, 0L, 0L, 0L, 0L, 0L);
    buf[total] = 0;
    return total > 0u ? (int)total : -1;
}

static int io_pid_alive(int pid)
{
    if (pid <= 0)
        return 0;
    return w_sys(W_NR_kill, (long)pid, 0L, 0L, 0L, 0L, 0L) == 0 ? 1 : 0;
}

static int io_wait(int fd, int16_t events, int timeout_ms)
{
    struct {
        int fd;
        int16_t events;
        int16_t revents;
    } pfd;
    long rc;
    pfd.fd = fd;
    pfd.events = events;
    pfd.revents = 0;
    rc = w_sys(W_NR_poll, (long)&pfd, 1L, (long)timeout_ms, 0L, 0L, 0L);
    return rc > 0 ? 1 : (int)rc;
}

static int io_read_port(void)
{
    char b[16];
    int n = io_read_file(WS_PORTFILE, b, sizeof b);
    int v = 0, any = 0;
    if (n <= 0)
        return 7778;
    for (int i = 0; i < n && b[i] >= '0' && b[i] <= '9'; i++) {
        v = v * 10 + (b[i] - '0');
        any = 1;
    }
    return (any && v >= 1 && v <= 65535) ? v : 7778;
}

static int io_post(const char *frame, uint32_t len, char *reply, uint32_t rcap)
{
    int port = io_read_port();
    struct {
        uint16_t family;
        uint16_t port;
        uint32_t addr;
        uint8_t pad[8];
    } sa;
    char hdr[48];
    long fd, rc;
    uint32_t sent = 0, hi = 0, i;
    int m = 0, got = 0, tries;

    fd = w_sys(W_NR_socket, 2L, 1L, 0L, 0L, 0L, 0L);
    if (fd < 0)
        return -1;
    (void)w_sys(W_NR_fcntl, fd, 4L, 0x800L, 0L, 0L, 0L); /* O_NONBLOCK */
    w_zero(&sa, (uint32_t)sizeof sa);
    sa.family = 2u;
    sa.port = (uint16_t)(((port >> 8) & 0xff) | ((port & 0xff) << 8));
    sa.addr = 0x0100007Fu; /* 127.0.0.1 */
    rc = w_sys(W_NR_connect, fd, (long)&sa, (long)sizeof sa, 0L, 0L, 0L);
    if (rc != 0) {
        if (rc != -115L) { /* not EINPROGRESS */
            (void)w_sys(W_NR_close, fd, 0L, 0L, 0L, 0L, 0L);
            return -1;
        }
        if (io_wait((int)fd, 4 /*POLLOUT*/, 80) <= 0) {
            (void)w_sys(W_NR_close, fd, 0L, 0L, 0L, 0L, 0L);
            return -1;
        }
        {
            int err = 0, elen = 4;
            if (w_sys(W_NR_getsockopt, fd, 1L, 4L, (long)&err,
                      (long)&elen, 0L) == 0 && err != 0) {
                (void)w_sys(W_NR_close, fd, 0L, 0L, 0L, 0L, 0L);
                return -1;
            }
        }
    }
    tries = 0;
    while (sent < len && tries < 8) {
        long n = w_sys(W_NR_write, fd, (long)(frame + sent),
                       (long)(len - sent), 0L, 0L, 0L);
        if (n > 0) {
            sent += (uint32_t)n;
            tries = 0;
            continue;
        }
        if (n == -11L) { /* EAGAIN */
            if (io_wait((int)fd, 4, 40) <= 0)
                break;
            tries++;
            continue;
        }
        break;
    }
    if (sent != len) {
        (void)w_sys(W_NR_close, fd, 0L, 0L, 0L, 0L, 0L);
        return -1;
    }
    /* 响应头逐字节读到 '\n'（避免一次 read 吞掉 body）。 */
    for (tries = 0; tries < 12; tries++) {
        if (io_wait((int)fd, 1 /*POLLIN*/, 60) <= 0)
            break;
        if (w_sys(W_NR_read, fd, (long)&hdr[hi], 1L, 0L, 0L, 0L) != 1L)
            break;
        if (hdr[hi] == '\n') {
            hi++;
            break;
        }
        hi++;
        if (hi >= sizeof hdr - 1u)
            break;
    }
    hdr[hi] = 0;
    if (hi == 0 || hdr[hi - 1u] != '\n' || !w_starts(hdr, "OUT ")) {
        (void)w_sys(W_NR_close, fd, 0L, 0L, 0L, 0L, 0L);
        return -1;
    }
    for (i = 4u; i < hi && hdr[i] >= '0' && hdr[i] <= '9'; i++)
        m = m * 10 + (hdr[i] - '0');
    if (m <= 0 || (uint32_t)m + 1u > rcap) {
        (void)w_sys(W_NR_close, fd, 0L, 0L, 0L, 0L, 0L);
        return -1;
    }
    for (tries = 0; got < m && tries < 16; tries++) {
        if (io_wait((int)fd, 1, 40) <= 0)
            break;
        {
            long n = w_sys(W_NR_read, fd, (long)(reply + got),
                           (long)(m - got), 0L, 0L, 0L);
            if (n <= 0)
                break;
            got += (int)n;
        }
    }
    (void)w_sys(W_NR_close, fd, 0L, 0L, 0L, 0L, 0L);
    reply[got] = 0;
    return got == m ? got : -1;
}
#else
int (*a7c_wifi_test_read_file)(const char *path, char *buf, uint32_t cap);
int (*a7c_wifi_test_pid_alive)(int pid);
int (*a7c_wifi_test_post)(const char *frame, uint32_t len, char *reply,
                          uint32_t rcap);

static int io_read_file(const char *path, char *buf, uint32_t cap)
{
    int n;
    if (!a7c_wifi_test_read_file)
        return -1;
    n = a7c_wifi_test_read_file(path, buf, cap);
    if (n > 0 && (uint32_t)n < cap)
        buf[n] = 0;
    return n;
}

static int io_pid_alive(int pid)
{
    if (!a7c_wifi_test_pid_alive)
        return -1;
    return a7c_wifi_test_pid_alive(pid);
}

static int io_post(const char *frame, uint32_t len, char *reply, uint32_t rcap)
{
    int n;
    if (!a7c_wifi_test_post)
        return -1;
    n = a7c_wifi_test_post(frame, len, reply, rcap);
    if (n > 0 && (uint32_t)n < rcap)
        reply[n] = 0;
    return n;
}
#endif

/* ---------------- 快照解析 ---------------- */
static void parse_job_file(A7cWifiSnap *out)
{
    int n = io_read_file(WS_ST_JOB, g_rd, (uint32_t)sizeof g_rd);
    if (n <= 0)
        return;
    int32_t v;
    if (j_get_int(g_rd, "seq", &v))
        out->job_seq = (uint32_t)v;
    j_get_str(g_rd, "name", out->job_name, sizeof out->job_name);
    j_get_str(g_rd, "state", out->job_state, sizeof out->job_state);
    j_get_str(g_rd, "error", out->job_error, sizeof out->job_error);
}

int32_t a7c_ui_wifi_host_status(A7cWifiSnap *out)
{
    int n;
    if (!out)
        return A7C_WIFI_ERR_ARG;
    w_zero(out, (uint32_t)sizeof *out);
    n = io_read_file(WS_ST_STATUS, g_rd, (uint32_t)sizeof g_rd);
    if (n <= 0)
        return -1;
    {
        int32_t v;
        uint32_t bv = 0;
        uint32_t running = 0;
        int32_t pid = 0;
        const char *daemon = j_find_r(g_rd, g_rd + n, "daemon");
        const char *wifi = j_find_r(g_rd, g_rd + n, "wifi");
        if (j_get_int(g_rd, "schema", &v))
            out->schema = (uint32_t)v;
        if (j_get_int(g_rd, "seq", &v))
            out->seq = (uint32_t)v;
        if (daemon) {
            const char *end = g_rd + n;
            j_bool_r(daemon, end, "running", &running);
            j_int_r(daemon, end, "pid", &pid);
        }
        if (pid > 0) {
            int alive = io_pid_alive(pid);
            if (alive == 0)
                running = 0;
            else if (alive > 0)
                running = 1;
        }
        if (running)
            out->flags |= A7C_WIFI_FLAG_ONLINE;
        if (wifi) {
            const char *end = g_rd + n;
            j_bool_r(wifi, end, "present", &bv);
            if (bv)
                out->flags |= A7C_WIFI_FLAG_PRESENT;
            j_bool_r(wifi, end, "connected", &bv);
            if (bv)
                out->flags |= A7C_WIFI_FLAG_CONNECTED;
            j_bool_r(wifi, end, "stale_ip", &bv);
            if (bv)
                out->flags |= A7C_WIFI_FLAG_STALE_IP;
            if (j_int_r(wifi, end, "freq", &v))
                out->freq = v;
            if (j_int_r(wifi, end, "signal", &v))
                out->signal = v;
            if (j_int_r(wifi, end, "prefix", &v))
                out->prefix = v;
            j_str_r(wifi, end, "ssid", out->ssid, sizeof out->ssid);
            j_str_r(wifi, end, "bssid", out->bssid, sizeof out->bssid);
            j_str_r(wifi, end, "ip", out->ip, sizeof out->ip);
            j_str_r(wifi, end, "gw", out->gw, sizeof out->gw);
            j_str_r(wifi, end, "wpa_state", out->wpa_state,
                    sizeof out->wpa_state);
            j_str_r(wifi, end, "operstate", out->operstate,
                    sizeof out->operstate);
        }
        /* 内嵌 job 对象先填，独立 state/job 文件更新鲜则覆盖。 */
        {
            const char *job = j_find_r(g_rd, g_rd + n, "job");
            if (job) {
                const char *end = g_rd + n;
                j_str_r(job, end, "name", out->job_name,
                        sizeof out->job_name);
                j_str_r(job, end, "state", out->job_state,
                        sizeof out->job_state);
                j_str_r(job, end, "error", out->job_error,
                        sizeof out->job_error);
            }
        }
    }
    parse_job_file(out);
    return 0;
}

static int flags_secured(const char *flags)
{
    static const char *const k[] = {
        "WPA", "RSN", "SAE", "WEP", "WAPI", "802.1X",
    };
    for (uint32_t i = 0; i < (uint32_t)(sizeof k / sizeof k[0]); i++) {
        const char *needle = k[i];
        uint32_t nl = w_len(needle);
        for (const char *p = flags; *p; p++) {
            uint32_t j = 0;
            while (j < nl && p[j] == needle[j])
                j++;
            if (j == nl)
                return 1;
        }
    }
    return 0;
}

int32_t a7c_ui_wifi_host_scan(A7cWifiScan *out)
{
    int n;
    if (!out)
        return A7C_WIFI_ERR_ARG;
    w_zero(out, (uint32_t)sizeof *out);
    n = io_read_file(WS_ST_SCAN, g_rd, (uint32_t)sizeof g_rd);
    if (n <= 0)
        return -1;
    {
        const char *end = g_rd + n;
        int32_t v;
        char sb[12];
        const char *res;
        const char *p;
        uint32_t count = 0;
        w_copy(sb, sizeof sb, "", 0);
        if (j_get_int(g_rd, "schema", &v))
            out->schema = (uint32_t)v;
        if (j_get_int(g_rd, "seq", &v))
            out->seq = (uint32_t)v;
        if (j_str_r(g_rd, end, "state", sb, sizeof sb) && w_eq(sb, "done"))
            out->state = 1u;
        res = j_find_r(g_rd, end, "results");
        if (!res)
            return 0;
        p = res;
        if (p < end && *p == '[')
            p++;
        while (p < end && *p && count < A7C_WIFI_MAX_SCAN) {
            while (p < end && *p && *p != '{' && *p != ']')
                p++;
            if (p >= end || *p != '{')
                break;
            {
                const char *oe = j_obj_end(p, end);
                A7cWifiScanEnt *ent;
                char fbuf[96];
                int32_t iv = 0;
                if (!oe)
                    break;
                ent = &out->items[count];
                j_str_r(p, oe, "ssid", ent->ssid, sizeof ent->ssid);
                j_str_r(p, oe, "bssid", ent->bssid, sizeof ent->bssid);
                if (j_int_r(p, oe, "freq", &iv))
                    ent->freq = iv;
                if (j_int_r(p, oe, "signal", &iv))
                    ent->signal = iv;
                w_copy(fbuf, sizeof fbuf, "", 0);
                j_str_r(p, oe, "flags", fbuf, sizeof fbuf);
                if (flags_secured(fbuf))
                    ent->flags |= A7C_WIFI_SCAN_SECURED;
                count++;
                p = oe + 1;
            }
        }
        out->count = count;
    }
    return 0;
}

/* ---------------- profiles.conf（hex 编码） ---------------- */
static int hex_val(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int hex_decode_bounded(const char *s, const char *end, char *out,
                              uint32_t cap)
{
    uint32_t o = 0;
    while (s + 1 < end) {
        int a = hex_val(s[0]);
        int b = hex_val(s[1]);
        if (a < 0 || b < 0)
            break;
        if (o + 1u >= cap)
            return -1;
        out[o++] = (char)((a << 4) | b);
        s += 2;
    }
    if (cap)
        out[o] = 0;
    return (int)o;
}

/* 在行 [line,end) 内找 key=value，返回 value 起止。 */
static int line_token(const char *line, const char *end, const char *key,
                      const char **vs, const char **ve)
{
    uint32_t klen = w_len(key);
    const char *p = line;
    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t'))
            p++;
        if (p >= end)
            break;
        {
            uint32_t i = 0;
            while (i < klen && p + i < end && p[i] == key[i])
                i++;
            if (i == klen && p + klen < end && p[klen] == '=') {
                const char *v = p + klen + 1u;
                const char *e = v;
                while (e < end && *e != ' ' && *e != '\t' && *e != '\r' &&
                       *e != '\n')
                    e++;
                if (vs)
                    *vs = v;
                if (ve)
                    *ve = e;
                return 1;
            }
        }
        while (p < end && *p != ' ' && *p != '\t')
            p++;
    }
    return 0;
}

int32_t a7c_ui_wifi_host_profiles(A7cWifiProfiles *out)
{
    int n;
    if (!out)
        return A7C_WIFI_ERR_ARG;
    w_zero(out, (uint32_t)sizeof *out);
    n = io_read_file(WS_PROFILES, g_rd, (uint32_t)sizeof g_rd);
    if (n <= 0)
        return 0;
    {
        const char *p = g_rd;
        const char *end = g_rd + n;
        uint32_t count = 0;
        while (p < end && *p && count < A7C_WIFI_MAX_PROFILES) {
            const char *e = p;
            while (e < end && *e && *e != '\n')
                e++;
            if (e > p) {
                const char *vs = 0, *ve = 0;
                if (line_token(p, e, "ssid_hex", &vs, &ve) && ve > vs) {
                    A7cWifiProfile *it = &out->items[count];
                    int dl = hex_decode_bounded(vs, ve, it->ssid,
                                                sizeof it->ssid);
                    if (dl > 0) {
                        const char *ps = 0, *pe = 0;
                        const char *ks = 0, *ke = 0;
                        it->has_psk =
                            (line_token(p, e, "psk_hex", &ps, &pe) &&
                             pe > ps) ? 1u : 0u;
                        if (line_token(p, e, "key_mgmt", &ks, &ke) &&
                            ke > ks) {
                            w_copy(it->key_mgmt, sizeof it->key_mgmt, ks,
                                   (uint32_t)(ke - ks));
                        } else {
                            w_copy(it->key_mgmt, sizeof it->key_mgmt,
                                   it->has_psk ? "WPA-PSK" : "NONE",
                                   w_len(it->has_psk ? "WPA-PSK" : "NONE"));
                        }
                        count++;
                    }
                }
            }
            p = (e < end && *e) ? e + 1 : e;
        }
        out->count = count;
    }
    return 0;
}

/* ---------------- 异步命令投递 ---------------- */
int32_t a7c_ui_wifi_host_cmd(const char *cmd)
{
    uint32_t len = 0, i, o = 0;
    char frame[160];
    char reply[256];
    int rc;
    int allowed = 0;
    if (!cmd)
        return A7C_WIFI_ERR_ARG;
    while (cmd[len] && len <= 96u)
        len++;
    if (!len || len > 96u)
        return A7C_WIFI_ERR_ARG;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)cmd[i];
        if (c < 0x20u || c == 0x7fu)
            return A7C_WIFI_ERR_ARG;
    }
    if (w_eq(cmd, "scan") || w_eq(cmd, "up") || w_eq(cmd, "down") ||
        w_eq(cmd, "disconnect")) {
        allowed = 1;
    } else if (w_starts(cmd, "connect ") && cmd[8] != 0 &&
               cmd[8] != '-' && len - 8u <= 64u) {
        allowed = 1;
    }
    if (!allowed)
        return A7C_WIFI_ERR_ARG;

    {
        uint32_t mlen = len + 8u; /* cmd + " --async" */
        static const char pre[] = "WIFI ";
        static const char suf[] = " --async";
        for (i = 0; i < 5u; i++)
            frame[o++] = pre[i];
        o += w_putu(frame + o, mlen);
        frame[o++] = '\n';
        for (i = 0; i < len; i++)
            frame[o++] = cmd[i];
        for (i = 0; i < 8u; i++)
            frame[o++] = suf[i];
    }
    rc = io_post(frame, o, reply, (uint32_t)sizeof reply);
    if (rc <= 0)
        return A7C_WIFI_ERR_DAEMON;
    {
        uint32_t ok = 0;
        if (j_bool_r(reply, reply + rc, "ok", &ok) && ok)
            return A7C_WIFI_OK;
    }
    return A7C_WIFI_ERR_REJECT;
}

/* ---------------- 模块侧静态入口（动态构建由 shim 覆盖） ---------------- */
int32_t a7c_ui_wifi_status(A7cWifiSnap *out)
{
    return a7c_ui_wifi_host_status(out);
}

int32_t a7c_ui_wifi_scan(A7cWifiScan *out)
{
    return a7c_ui_wifi_host_scan(out);
}

int32_t a7c_ui_wifi_profiles(A7cWifiProfiles *out)
{
    return a7c_ui_wifi_host_profiles(out);
}

int32_t a7c_ui_wifi_cmd(const char *cmd)
{
    return a7c_ui_wifi_host_cmd(cmd);
}

void a7c_ui_wifi_fill_v6_view(uint8_t *view)
{
    if (!view)
        return;
#if defined(__arm__)
    const uint32_t vals[4] = {
        (uint32_t)(uintptr_t)a7c_ui_wifi_host_status,
        (uint32_t)(uintptr_t)a7c_ui_wifi_host_scan,
        (uint32_t)(uintptr_t)a7c_ui_wifi_host_profiles,
        (uint32_t)(uintptr_t)a7c_ui_wifi_host_cmd,
    };
    for (uint32_t i = 0; i < 4u; i++) {
        uint32_t off = 184u + i * 4u;
        view[off] = (uint8_t)vals[i];
        view[off + 1u] = (uint8_t)(vals[i] >> 8);
        view[off + 2u] = (uint8_t)(vals[i] >> 16);
        view[off + 3u] = (uint8_t)(vals[i] >> 24);
    }
#else
    (void)view;
#endif
}
