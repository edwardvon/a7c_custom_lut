/* wifi_core.c -- pure-syscall backend for wifi_shell (no libc)
 *
 * Contents: string/format helpers, JSON builder, file/lock/log helpers,
 * wpa_supplicant control-port client, wifi status/scan/up/down/connect,
 * config and profiles storage.
 *
 * Notes:
 *   - Target is Cortex-A5 (no NEON), glibc 2.11.2 device, no libc linked.
 *   - Avoids runtime division helpers (__aeabi_uidiv etc.): only constant
 *     divisors are used.
 *   - All files live under /tmp/wifi_shell (vfat, shared 12MB with /etc),
 *     so logs are size-bounded and snapshots are small.
 */
#include "wifi_shell.h"

/* ---------------- minimal libc ---------------- */
void *memset(void *d, int c, u32 n) {
    unsigned char *p = d;
    while (n--) *p++ = (unsigned char)c;
    return d;
}
void *memcpy(void *d, const void *s, u32 n) {
    unsigned char *dp = d;
    const unsigned char *sp = s;
    while (n--) *dp++ = *sp++;
    return d;
}
void *memmove(void *d, const void *s, u32 n) {
    unsigned char *dp = d;
    const unsigned char *sp = s;
    if (dp == sp) return d;
    if (dp < sp) {
        while (n--) *dp++ = *sp++;
    } else {
        dp += n;
        sp += n;
        while (n--) *--dp = *--sp;
    }
    return d;
}

int s_len(const char *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}
int s_eq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
int s_pref(const char *s, const char *p) {
    while (*p) {
        if (*s++ != *p++) return 0;
    }
    return 1;
}
int s_ncmp(const char *a, const char *b, int n) {
    int i;
    for (i = 0; i < n; i++) {
        if (a[i] != b[i]) return 0;
        if (!a[i]) return 1;
    }
    return 1;
}
int u2s(char *p, u32 v) {
    char t[12];
    int n = 0, i;
    if (!v) { p[0] = '0'; return 1; }
    while (v) { t[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    for (i = 0; i < n; i++) p[i] = t[n - 1 - i];
    return n;
}
int i2s(char *p, s32 v) {
    int o = 0;
    u32 u;
    if (v < 0) {
        p[o++] = '-';
        u = (u32)(-(v + 1)) + 1u;
    } else {
        u = (u32)v;
    }
    o += u2s(p + o, u);
    return o;
}
s32 parse_i(const char *s) {
    s32 v = 0;
    int neg = 0, any = 0;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') s++;
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        s++;
        any = 1;
    }
    if (!any) return 0;
    return neg ? -v : v;
}

void sleep_ms(int ms) {
    struct { s32 sec, nsec; } ts;
    if (ms <= 0) return;
    ts.sec = ms / 1000;
    ts.nsec = (ms % 1000) * 1000000;
    while (sc2(NR_nanosleep, (s32)&ts, 0) == -4 /*EINTR*/) ;
}
u32 now_ms(void) {
    struct { s32 sec, usec; } tv;
    if (sc2(NR_gettimeofday, (s32)&tv, 0) < 0) return 0;
    return (u32)tv.sec * 1000u + (u32)tv.usec / 1000u;
}

/* ---------------- file helpers ---------------- */
int read_file(const char *path, char *buf, int cap) {
    s32 fd;
    int n = 0;
    if (cap <= 0) return -1;
    fd = sc3(NR_open, (s32)path, 0 /*O_RDONLY*/, 0);
    if (fd < 0) return -1;
    while (n < cap - 1) {
        s32 k = sc3(NR_read, fd, (s32)(buf + n), cap - 1 - n);
        if (k <= 0) break;
        n += k;
    }
    sc1(NR_close, fd);
    buf[n] = 0;
    return n;
}
int write_file(const char *path, const char *data, int len, int mode) {
    s32 fd;
    int off = 0;
    fd = sc3(NR_open, (s32)path, 0x241 /*O_WRONLY|O_CREAT|O_TRUNC*/, mode);
    if (fd < 0) return -1;
    while (off < len) {
        s32 k = sc3(NR_write, fd, (s32)(data + off), len - off);
        if (k <= 0) { sc1(NR_close, fd); return -1; }
        off += k;
    }
    sc1(NR_close, fd);
    if (mode) sc2(NR_chmod, (s32)path, mode);
    return 0;
}
int write_atomic(const char *path, const char *data, int len, int mode) {
    char tmp[128];
    int o = 0;
    int plen = s_len(path);
    if (plen > 118) return -1;
    while (o < plen) { tmp[o] = path[o]; o++; }
    tmp[o++] = '.'; tmp[o++] = 't'; tmp[o++] = 'm'; tmp[o++] = 'p'; tmp[o] = 0;
    if (write_file(tmp, data, len, mode) != 0) {
        sc1(NR_unlink, (s32)tmp);
        return -1;
    }
    if (sc2(NR_rename, (s32)tmp, (s32)path) == 0) {
        if (mode) sc2(NR_chmod, (s32)path, mode);
        return 0;
    }
    /* vfat rename over existing may fail: drop target then retry */
    sc1(NR_unlink, (s32)path);
    if (sc2(NR_rename, (s32)tmp, (s32)path) == 0) {
        if (mode) sc2(NR_chmod, (s32)path, mode);
        return 0;
    }
    sc1(NR_unlink, (s32)tmp);
    return -1;
}
int exists(const char *p) {
    s32 fd = sc3(NR_open, (s32)p, 0, 0);
    if (fd < 0) return 0;
    sc1(NR_close, fd);
    return 1;
}
int ensure_dir(const char *p, int mode) {
    s32 r = sc2(NR_mkdir, (s32)p, mode);
    if (r == 0) return 0;
    if (r == -17 /*EEXIST*/) return 0;
    return -1;
}
s32 read_int_file(const char *path) {
    char b[32];
    int n = read_file(path, b, sizeof b);
    if (n <= 0) return -1;
    return parse_i(b);
}
int proc_alive(s32 pid) {
    char path[40];
    char b[256];
    int o = 0;
    const char *pre = "/proc/";
    const char *suf = "/stat";
    if (pid <= 0) return 0;
    if (sc2(NR_kill, pid, 0) != 0) return 0;
    while (*pre) path[o++] = *pre++;
    o += u2s(path + o, (u32)pid);
    while (*suf) path[o++] = *suf++;
    path[o] = 0;
    if (read_file(path, b, sizeof b) <= 0) return 1;
    {
        const char *p = b, *last = 0;
        while (*p) {
            if (*p == ')') last = p;
            p++;
        }
        if (last && last[1] == ' ' && last[2] == 'Z') return 0;
    }
    return 1;
}

/* ---------------- lock ---------------- */
/* Locks live entirely under /tmp/wifi_shell (no writes into /tmp_network). */
static void lock_path(const char *name, char *out, int cap) {
    const char *pre = "/tmp/wifi_shell/.";
    int o = 0;
    while (*pre && o < cap - 1) out[o++] = *pre++;
    while (*name && o < cap - 1) out[o++] = *name++;
    out[o] = 0;
}
int ws_lock(const char *name, int timeout_ms) {
    char path[96];
    u32 t0 = now_ms();
    lock_path(name, path, sizeof path);
    for (;;) {
        s32 fd = sc3(NR_open, (s32)path, 0xC1 /*O_WRONLY|O_CREAT|O_EXCL*/, 0644);
        if (fd >= 0) {
            char pb[16];
            int n = u2s(pb, (u32)sc0(NR_getpid));
            sc3(NR_write, fd, (s32)pb, n);
            sc1(NR_close, fd);
            return 0;
        }
        {
            char b[24];
            int n = read_file(path, b, sizeof b);
            if (n > 0) {
                s32 p = parse_i(b);
                if (p > 0 && !proc_alive(p)) sc1(NR_unlink, (s32)path);
            }
        }
        if ((u32)(now_ms() - t0) >= (u32)timeout_ms) return -1;
        sleep_ms(50);
    }
}
void ws_unlock(const char *name) {
    char path[96];
    lock_path(name, path, sizeof path);
    sc1(NR_unlink, (s32)path);
}

/* ---------------- bounded log ---------------- */
void ws_log(const char *tag, const char *detail) {
    char line[256];
    int o = 0;
    s32 fd, sz;
    o += u2s(line + o, now_ms());
    if (o < 230) line[o++] = ' ';
    while (*tag && o < 240) line[o++] = *tag++;
    if (detail && *detail) {
        if (o < 240) line[o++] = ' ';
        while (*detail && o < 253) line[o++] = *detail++;
    }
    line[o++] = '\n';
    fd = sc3(NR_open, (s32)WS_LOGF, 0x441 /*O_WRONLY|O_CREAT|O_APPEND*/, 0644);
    if (fd < 0) return;
    sz = sc3(NR_lseek, fd, 0, 2 /*SEEK_END*/);
    if (sz > 32768) {
        sc1(NR_close, fd);
        sc1(NR_unlink, (s32)WS_LOGF);
        fd = sc3(NR_open, (s32)WS_LOGF, 0x441, 0644);
        if (fd < 0) return;
    }
    sc3(NR_write, fd, (s32)line, o);
    sc1(NR_close, fd);
}

/* ---------------- JSON builder ---------------- */
void jb_init(jb_t *j, char *buf, int cap) {
    j->b = buf;
    j->cap = cap;
    j->n = 0;
    j->over = 0;
    if (cap > 0) buf[0] = 0;
}
void jb_ch(jb_t *j, char c) {
    if (j->n < j->cap - 1) {
        j->b[j->n++] = c;
        j->b[j->n] = 0;
    } else {
        j->over = 1;
    }
}
void jb_raw(jb_t *j, const char *s) {
    while (*s) jb_ch(j, *s++);
}
void jb_int(jb_t *j, s32 v) {
    char t[16];
    int n = i2s(t, v);
    int i;
    for (i = 0; i < n; i++) jb_ch(j, t[i]);
}
void jb_bool(jb_t *j, int v) {
    jb_raw(j, v ? "true" : "false");
}
void jb_str(jb_t *j, const char *s) {
    static const char hexd[] = "0123456789abcdef";
    jb_ch(j, '"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"') jb_raw(j, "\\\"");
        else if (c == '\\') jb_raw(j, "\\\\");
        else if (c == '\n') jb_raw(j, "\\n");
        else if (c == '\r') jb_raw(j, "\\r");
        else if (c == '\t') jb_raw(j, "\\t");
        else if (c < 0x20) {
            jb_raw(j, "\\u00");
            jb_ch(j, hexd[c >> 4]);
            jb_ch(j, hexd[c & 15]);
        } else {
            jb_ch(j, (char)c);
        }
    }
    jb_ch(j, '"');
}

/* ---------------- small string builder ---------------- */
typedef struct { char *b; int cap; int n; } sb_t;
static void sb_init(sb_t *s, char *b, int cap) { s->b = b; s->cap = cap; s->n = 0; if (cap > 0) b[0] = 0; }
static void sb_ch(sb_t *s, char c) {
    if (s->n < s->cap - 1) { s->b[s->n++] = c; s->b[s->n] = 0; }
}
static void sb_str(sb_t *s, const char *t) { while (*t) sb_ch(s, *t++); }
static void sb_u(sb_t *s, u32 v) { char t[12]; int n = u2s(t, v); int i; for (i = 0; i < n; i++) sb_ch(s, t[i]); }

/* ---------------- wpa_supplicant control ---------------- */
struct wsockaddr_un { u16 family; char path[108]; };

static char wpa_buf[8192];
/* Control socket target: wifi_shell-owned supplicant by default, or the
 * im.elf-managed supplicant socket when operating through the camera stack. */
static const char *g_wpa_ctrl = WS_WPA_CTRL;

int wpa_cmd(const char *cmd, char *out, int cap, int timeout_ms) {
    struct wsockaddr_un sa, me;
    char mypath[40];
    int plen = s_len(g_wpa_ctrl), mlen = 0, i;
    s32 fd, r, n;
    u32 t0;
    if (plen > 100) return -1;
    {
        const char *pre = "/tmp/.ws_c";
        while (pre[mlen]) { mypath[mlen] = pre[mlen]; mlen++; }
        mlen += u2s(mypath + mlen, (u32)sc0(NR_getpid));
        mypath[mlen] = 0;
    }
    memset(&sa, 0, sizeof sa);
    sa.family = 1;
    for (i = 0; i < plen; i++) sa.path[i] = g_wpa_ctrl[i];
    fd = sc3(NR_socket, 1 /*AF_UNIX*/, 2 /*SOCK_DGRAM*/, 0);
    if (fd < 0) return -1;
    sc1(NR_unlink, (s32)mypath);
    memset(&me, 0, sizeof me);
    me.family = 1;
    for (i = 0; i < mlen; i++) me.path[i] = mypath[i];
    r = sc3(NR_bind, fd, (s32)&me, 2 + mlen + 1);
    if (r < 0) { sc1(NR_close, fd); return -1; }
    r = sc6(NR_sendto, fd, (s32)cmd, s_len(cmd), 0, (s32)&sa, 2 + plen + 1);
    if (r < 0) { sc1(NR_close, fd); sc1(NR_unlink, (s32)mypath); return -1; }
    t0 = now_ms();
    n = 0;
    for (;;) {
        n = sc6(NR_recvfrom, fd, (s32)wpa_buf, (s32)sizeof wpa_buf - 1, 0x40 /*MSG_DONTWAIT*/, 0, 0);
        if (n > 0) break;
        if (n < 0 && n != -11 /*EAGAIN*/) { n = -1; break; }
        if ((u32)(now_ms() - t0) >= (u32)timeout_ms) { n = -1; break; }
        sleep_ms(20);
    }
    sc1(NR_close, fd);
    sc1(NR_unlink, (s32)mypath);
    if (n <= 0) return -1;
    if (n >= cap) n = cap - 1;
    memcpy(out, wpa_buf, (u32)n);
    out[n] = 0;
    return 0;
}

int wpa_kv(const char *buf, const char *key, char *out, int cap) {
    int klen = s_len(key);
    const char *p = buf;
    while (*p) {
        const char *e = p;
        int len;
        while (*e && *e != '\n') e++;
        len = (int)(e - p);
        if (len > klen + 1 && s_ncmp(p, key, klen) && p[klen] == '=') {
            int vlen = len - klen - 1, o = 0, i;
            const char *v = p + klen + 1;
            while (vlen > 0 && (v[vlen - 1] == '\r' || v[vlen - 1] == ' ')) vlen--;
            for (i = 0; i < vlen && o < cap - 1; i++) out[o++] = v[i];
            out[o] = 0;
            return 1;
        }
        p = *e ? e + 1 : e;
    }
    return 0;
}

static int wpa_ok(const char *cmd) {
    char b[256];
    if (wpa_cmd(cmd, b, sizeof b, 2000) < 0) return 0;
    return !s_pref(b, "FAIL");
}

static void wpa_do_cmd2(const char *a, int id, int *okp) {
    char cmd[64];
    sb_t s;
    char rep[256];
    sb_init(&s, cmd, sizeof cmd);
    sb_str(&s, a);
    sb_u(&s, (u32)id);
    if (wpa_cmd(cmd, rep, sizeof rep, 2000) < 0 || s_pref(rep, "FAIL")) {
        if (okp) *okp = 0;
    } else if (okp) {
        *okp = 1;
    }
}

/* ---------------- process execution ---------------- */
static int run_prog(const char *path, char **argv) {
    s32 p = sc0(NR_fork);
    if (p < 0) return -1;
    if (p == 0) {
        char *envp[5];
        s32 dn;
        if (argv[0]) {
            char *env0 = "PATH=/bin:/sbin:/usr/bin:/usr/sbin";
            char *env1 = "HOME=/";
            char *env2 = "TERM=dumb";
            char *env3 = "LD_LIBRARY_PATH=/lib:/usr/lib";
            envp[0] = env0; envp[1] = env1; envp[2] = env2; envp[3] = env3; envp[4] = 0;
        } else {
            envp[0] = 0;
        }
        dn = sc3(NR_open, (s32)"/dev/null", 0, 0);
        if (dn >= 0) {
            sc2(NR_dup2, dn, 0);
            sc2(NR_dup2, dn, 1);
            sc2(NR_dup2, dn, 2);
            if (dn > 2) sc1(NR_close, dn);
        }
        sc3(NR_execve, (s32)path, (s32)argv, (s32)envp);
        sc1(NR_exit, 127);
    }
    {
        s32 st = 0;
        sc4(NR_waitpid, p, (s32)&st, 0, 0);
        if ((st & 0x7f) == 0) return (st >> 8) & 0xff;
        return -1;
    }
}

static void run_ifconfig(const char *arg4) {
    char *argv[5];
    argv[0] = "busybox";
    argv[1] = "ifconfig";
    argv[2] = "wlan0";
    argv[3] = (char *)arg4;
    argv[4] = 0;
    run_prog("/bin/busybox", argv);
}

static void run_pump(void) {
    char *argv[7];
    argv[0] = "pump";
    argv[1] = "-c";
    argv[2] = "/usr/lib/netconf/pump_dns.conf";
    argv[3] = "-iwlan0";
    argv[4] = "-hSonyImagingDevice";
    argv[5] = 0;
    run_prog("/usr/sbin/pump", argv);
}

static void start_supplicant(void) {
    char *argv[11];
    argv[0] = "wpa_supplicant";
    argv[1] = "-Dnl80211";
    argv[2] = "-iwlan0";
    argv[3] = "-c";
    argv[4] = (char *)WS_WPA_CONF;
    argv[5] = "-B";
    argv[6] = "-P";
    argv[7] = (char *)WS_SUP_PID;
    argv[8] = "-e";
    argv[9] = "/tmp/wifi_shell/entropy.bin";
    argv[10] = 0;
    run_prog("/usr/bin/wpa_supplicant", argv);
}

/* ---------------- interface info (ioctl / route) ---------------- */
static int ifaddr_get(int req, u32 *be_out) {
    char ifr[40];
    s32 fd, r;
    memset(ifr, 0, sizeof ifr);
    ifr[0] = 'w'; ifr[1] = 'l'; ifr[2] = 'a'; ifr[3] = 'n'; ifr[4] = '0';
    fd = sc3(NR_socket, 2 /*AF_INET*/, 2 /*SOCK_DGRAM*/, 0);
    if (fd < 0) return -1;
    r = sc3(NR_ioctl, fd, req, (s32)ifr);
    sc1(NR_close, fd);
    if (r < 0) return -1;
    memcpy(be_out, ifr + 20, 4);
    return 0;
}

static void fmt_ip(u32 be, char *out) {
    const unsigned char *p = (const unsigned char *)&be;
    int o = 0, i;
    for (i = 0; i < 4; i++) {
        o += u2s(out + o, p[i]);
        if (i < 3) out[o++] = '.';
    }
    out[o] = 0;
}

static int prefix_from_mask(u32 be) {
    const unsigned char *p = (const unsigned char *)&be;
    int i, cnt = 0;
    for (i = 0; i < 4; i++) {
        unsigned char v = p[i];
        while (v) { cnt += v & 1; v >>= 1; }
    }
    return cnt;
}

static int hex1(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int tok_eq(const char *ts, int tl, const char *lit) {
    int ll = s_len(lit);
    if (tl != ll) return 0;
    return s_ncmp(ts, lit, ll);
}

static void gw_from_route(char *out, int cap) {
    char b[2048];
    int n = read_file("/proc/net/route", b, sizeof b);
    const char *p;
    if (n <= 0) { out[0] = 0; return; }
    p = b;
    while (*p && *p != '\n') p++;
    if (*p) p++;
    while (*p) {
        const char *e = p;
        const char *ts[3];
        int tl[3], nt = 0;
        const char *q = p;
        while (*e && *e != '\n') e++;
        while (nt < 3) {
            while (q < e && (*q == ' ' || *q == '\t')) q++;
            ts[nt] = q;
            while (q < e && *q != ' ' && *q != '\t') q++;
            tl[nt] = (int)(q - ts[nt]);
            nt++;
        }
        if (tok_eq(ts[0], tl[0], "wlan0") && tok_eq(ts[1], tl[1], "00000000") &&
            !tok_eq(ts[2], tl[2], "00000000") && tl[2] == 8) {
            int h[8], i, ok = 1;
            for (i = 0; i < 8; i++) {
                h[i] = hex1(ts[2][i]);
                if (h[i] < 0) ok = 0;
            }
            if (ok) {
                int o = 0;
                for (i = 3; i >= 0; i--) {
                    int v = (h[i * 2] << 4) | h[i * 2 + 1];
                    char t[4];
                    int tn = u2s(t, (u32)v);
                    int k;
                    for (k = 0; k < tn && o < cap - 1; k++) out[o++] = t[k];
                    if (i > 0 && o < cap - 1) out[o++] = '.';
                }
                out[o] = 0;
                return;
            }
        }
        p = *e ? e + 1 : e;
    }
    out[0] = 0;
}

static void trim_tail(char *s) {
    int n = s_len(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) {
        s[--n] = 0;
    }
}

/* ---------------- status (kernel-only, never touches wpa_supplicant) ----
 * 2026-12-17 incident: reading Wi-Fi status via the im.elf-owned supplicant
 * control socket repeatedly coincided with the camera rebooting / losing
 * Wi-Fi (removing SIGNAL_POLL did not help). Decoupled design: status is
 * derived purely from kernel state (sysfs / proc / ioctl), no control query.
 */
static s32 own_sup_pid(void);
static int parse_wireless_signal(void) {
    char b[1024];
    const char *p;
    if (read_file("/proc/net/wireless", b, sizeof b) <= 0) return 0;
    p = b;
    while (*p) {
        const char *e = p;
        while (*e && *e != '\n') e++;
        if (e - p > 6 && s_ncmp(p, "wlan0:", 6)) {
            const char *q = p + 6;
            int field = 0;
            while (q < e) {
                const char *ts;
                while (q < e && (*q == ' ' || *q == '\t')) q++;
                if (q >= e) break;
                ts = q;
                while (q < e && *q != ' ' && *q != '\t') q++;
                if (field == 2) {
                    char t[16];
                    int len = (int)(q - ts), o = 0;
                    while (len > 0 && o < 15) { t[o++] = *ts++; len--; }
                    t[o] = 0;
                    return parse_i(t);
                }
                field++;
            }
        }
        p = *e ? e + 1 : e;
    }
    return 0;
}

static void link_save(const char *ssid, const char *bssid) {
    char hx[160], b[256];
    sb_t s;
    if (!ssid[0]) return;
    if (hex_enc(ssid, s_len(ssid), hx, sizeof hx) < 0) return;
    sb_init(&s, b, sizeof b);
    sb_str(&s, "ssid_hex="); sb_str(&s, hx);
    sb_str(&s, " bssid="); sb_str(&s, bssid);
    sb_ch(&s, '\n');
    write_atomic(WS_LINK, b, s.n, 0644);
}

static void link_load(char *ssid, int scap, char *bssid, int bcap) {
    char b[512], hx[160];
    const char *p;
    int o;
    ssid[0] = 0;
    bssid[0] = 0;
    if (read_file(WS_LINK, b, sizeof b) <= 0) return;
    p = b;
    /* find "ssid_hex=" */
    while (*p) {
        if (s_ncmp(p, "ssid_hex=", 9)) break;
        p++;
    }
    if (*p) {
        p += 9;
        o = 0;
        while (*p && *p != ' ' && *p != '\n' && *p != '\r' && o < 159) hx[o++] = *p++;
        hx[o] = 0;
        hex_dec(hx, o, ssid, scap);
    }
    p = b;
    while (*p) {
        if (s_ncmp(p, "bssid=", 6)) break;
        p++;
    }
    if (*p) {
        p += 6;
        o = 0;
        while (*p && *p != ' ' && *p != '\n' && *p != '\r' && o < bcap - 1) bssid[o++] = *p++;
        bssid[o] = 0;
    }
}

int wifi_collect_status_ex(wifi_status_t *st, int do_ioctl) {
    int carrier = -1;
    memset(st, 0, sizeof *st);
    st->present = exists("/sys/class/net/wlan0/operstate");
    if (exists("/sys/module/bcmdhd")) {
        const char *d = "bcmdhd";
        int i;
        for (i = 0; d[i] && i < 15; i++) st->driver[i] = d[i];
        st->driver[i] = 0;
    }
    if (!st->present) return 0;
    if (read_file("/sys/class/net/wlan0/operstate", st->operstate, sizeof st->operstate) > 0) {
        trim_tail(st->operstate);
    }
    {
        char cb[16];
        if (read_file("/sys/class/net/wlan0/carrier", cb, sizeof cb) > 0) {
            trim_tail(cb);
            carrier = parse_i(cb);
        }
    }
    if (do_ioctl) {
        u32 be = 0;
        if (ifaddr_get(0x8915 /*SIOCGIFADDR*/, &be) == 0 && be != 0) {
            fmt_ip(be, st->ip);
            if (ifaddr_get(0x891b /*SIOCGIFNETMASK*/, &be) == 0) {
                st->prefix = prefix_from_mask(be);
            }
        }
        gw_from_route(st->gw, sizeof st->gw);
    }
    if (s_eq(st->operstate, "up") && (carrier == 1 || (carrier < 0 && st->ip[0] != 0))) {
        st->connected = 1;
    }
    if (st->connected) {
        st->signal = parse_wireless_signal();
        if (own_sup_pid() > 0) {
            link_load(st->ssid, sizeof st->ssid, st->bssid, sizeof st->bssid);
        }
    }
    {
        /* derived wpa_state (no control query) */
        const char *ws = st->connected ? "COMPLETED" : "DISCONNECTED";
        int i = 0;
        while (ws[i] && i < (int)sizeof st->wpa_state - 1) { st->wpa_state[i] = ws[i]; i++; }
        st->wpa_state[i] = 0;
    }
    st->stale_ip = (!st->connected && st->ip[0] != 0);
    return 0;
}

int wifi_collect_status(wifi_status_t *st) {
    return wifi_collect_status_ex(st, 1);
}

void wifi_status_json(jb_t *j, const wifi_status_t *st) {
    jb_raw(j, "{\"present\":"); jb_bool(j, st->present);
    jb_raw(j, ",\"driver\":"); jb_str(j, st->driver);
    jb_raw(j, ",\"operstate\":"); jb_str(j, st->operstate);
    jb_raw(j, ",\"wpa_state\":"); jb_str(j, st->wpa_state);
    jb_raw(j, ",\"ssid\":"); jb_str(j, st->ssid);
    jb_raw(j, ",\"bssid\":"); jb_str(j, st->bssid);
    jb_raw(j, ",\"freq\":"); jb_int(j, st->freq);
    jb_raw(j, ",\"signal\":"); jb_int(j, st->signal);
    jb_raw(j, ",\"ip\":"); jb_str(j, st->ip);
    jb_raw(j, ",\"prefix\":"); jb_int(j, st->prefix);
    jb_raw(j, ",\"gw\":"); jb_str(j, st->gw);
    jb_raw(j, ",\"connected\":"); jb_bool(j, st->connected);
    jb_raw(j, ",\"stale_ip\":"); jb_bool(j, st->stale_ip);
    jb_ch(j, '}');
}

/* ---------------- supplicant lifecycle (owned instance only) ---------------- */

static void set_err(char *err, int cap, const char *code) {
    int o = 0;
    if (!err || cap <= 0) return;
    while (*code && o < cap - 1) err[o++] = *code++;
    err[o] = 0;
}

static int proc_comm_is(s32 pid, const char *name) {
    char path[40], b[32];
    int o = 0, i;
    const char *pre = "/proc/";
    const char *suf = "/comm";
    if (pid <= 0 || !proc_alive(pid)) return 0;
    while (*pre) path[o++] = *pre++;
    o += u2s(path + o, (u32)pid);
    while (*suf) path[o++] = *suf++;
    path[o] = 0;
    if (read_file(path, b, sizeof b) <= 0) return 0;
    trim_tail(b);
    i = 0;
    while (b[i] && b[i] == name[i]) i++;
    return b[i] == 0 && name[i] == 0;
}

static s32 own_sup_pid(void) {
    s32 p = read_int_file(WS_SUP_PID);
    if (p > 0 && proc_comm_is(p, "wpa_supplicant")) return p;
    return 0;
}

/* Scan /proc for a process whose comm matches name (skip_pid=0 -> any). */
static s32 find_proc_by_comm(const char *want, s32 skip_pid) {
    static char dbuf[2048];
    s32 fd;
    fd = sc3(NR_open, (s32)"/proc", 0, 0);
    if (fd < 0) return -1;
    for (;;) {
        s32 n = sc3(NR_getdents64, fd, (s32)dbuf, (s32)sizeof dbuf);
        int off;
        if (n <= 0) break;
        off = 0;
        while (off + 20 <= n) {
            u16 reclen;
            const char *name;
            memcpy(&reclen, dbuf + off + 16, 2);
            if (reclen == 0) break;
            name = dbuf + off + 19;
            {
                s32 pid = parse_i(name);
                if (pid > 0 && pid != skip_pid && proc_comm_is(pid, want)) {
                    sc1(NR_close, fd);
                    return pid;
                }
            }
            off += reclen;
        }
    }
    sc1(NR_close, fd);
    return -1;
}

/* Scan /proc for any other wpa_supplicant (im.elf-owned or leftover). */
static s32 find_wpa_supplicant(s32 skip_pid) {
    return find_proc_by_comm("wpa_supplicant", skip_pid);
}

static void stop_supplicant_pid(s32 pid) {
    int i;
    if (pid <= 0 || !proc_alive(pid)) return;
    sc2(NR_kill, pid, 15 /*SIGTERM*/);
    for (i = 0; i < 20; i++) {
        if (!proc_alive(pid)) return;
        sleep_ms(100);
    }
    sc2(NR_kill, pid, 9 /*SIGKILL*/);
    for (i = 0; i < 10; i++) {
        if (!proc_alive(pid)) return;
        sleep_ms(100);
    }
}

static const char own_wpa_conf[] =
    "ctrl_interface=/tmp/wifi_shell/wpa\n"
    "update_config=0\n"
    "\n"
    "### BSS ATTRIBUTE ###\n"
    "ap_scan=0\n"
    "p2p_disabled=1\n"
    "disable_scan_offload=1\n"
    "wps_cred_processing=1\n"
    "\n"
    "### WPS INFO ###\n"
    "manufacturer=Sony Corporation\n"
    "model_name=SonyImagingDevice\n"
    "model_number=0\n"
    "device_name=WCM-Sample-Device\n"
    "device_type=1-0050F204-1\n"
    "serial_number=0\n"
    "config_methods=physical_display virtual_push_button\n"
    "os_version=80000000\n"
    "uuid=12345678-9abc-def0-1234-56789abcdef0\n"
    "eapol_version=1\n";

/* Wake the WLAN driver through im.elf's own WlanResource module.
 * The camera's libWlanResource registers an OSAL queue at 0xA503FB; sync
 * message 0x1000 restores normal (non-test) firmware, sets power mode and
 * posts the internal start request that runs GPIO power-on + module insmod
 * inside im.elf. No flash write, no UI involvement. */
static int start_wifi_via_im(void) {
    char *argv[7];
    int i;
    argv[0] = "sndcmd.elf";
    argv[1] = "--sync";
    argv[2] = "0xA503FB";
    argv[3] = "d:0x1000";
    argv[4] = "d:0x0000";
    argv[5] = "d:0x0000";
    argv[6] = 0;
    if (!exists("/usr/bin/sndcmd.elf")) return -1;
    ws_log("wifi", "no wlan0; start via im.elf");
    run_prog("/usr/bin/sndcmd.elf", argv);
    for (i = 0; i < 80; i++) {
        if (exists("/sys/class/net/wlan0/operstate")) return 0;
        sleep_ms(250);
    }
    return -1;
}

static int ensure_iface(char *err, int ecap) {
    if (exists("/sys/class/net/wlan0/operstate")) return 0;
    if (start_wifi_via_im() == 0) return 0;
    set_err(err, ecap, "no_iface");
    return -1;
}

/* im.elf-managed supplicant is in charge when no wifi_shell-owned one runs. */
static int wifi_ext_managed(void) {
    if (own_sup_pid() > 0) return 0;
    if (find_wpa_supplicant(0) > 0) return 1;
    return 0;
}

static int start_own_supplicant(char *err, int ecap, int *started) {
    char b[512];
    int i;
    if (started) *started = 0;
    g_wpa_ctrl = WS_WPA_CTRL;
    if (ensure_iface(err, ecap) < 0) return -1;
    ensure_dir(WS_DIR, 0755);
    ensure_dir(WS_STATE_DIR, 0755);
    ensure_dir(WS_WPA_DIR, 0750);
    sc2(NR_chmod, (s32)WS_WPA_DIR, 0750);
    write_atomic(WS_WPA_CONF, own_wpa_conf, (int)sizeof own_wpa_conf - 1, 0600);
    run_ifconfig("up");
    sc1(NR_unlink, (s32)WS_SUP_PID);
    start_supplicant();
    for (i = 0; i < 25; i++) {
        if (wpa_cmd("STATUS", b, sizeof b, 1200) == 0) {
            if (started) *started = 1;
            ws_log("supplicant", "started (owned)");
            return 0;
        }
        sleep_ms(200);
    }
    set_err(err, ecap, "supplicant_start_failed");
    return -1;
}

/* Hard policy (2026-12-17): NEVER touch an external (im.elf-owned)
 * supplicant or take over its runtime. Control ops are refused with
 * "external_supplicant" unless no external supplicant is running.
 */
static int ensure_own_supplicant(char *err, int ecap, int *started) {
    char b[512];
    int i;
    s32 own, other;
    if (started) *started = 0;
    g_wpa_ctrl = WS_WPA_CTRL;
    if (ensure_iface(err, ecap) < 0) return -1;
    own = own_sup_pid();
    if (own > 0) {
        for (i = 0; i < 10; i++) {
            if (wpa_cmd("STATUS", b, sizeof b, 1200) == 0) return 0;
            sleep_ms(200);
        }
        set_err(err, ecap, "wpa_unavailable");
        return -1;
    }
    other = find_wpa_supplicant(0);
    if (other > 0) {
        set_err(err, ecap, "external_supplicant");
        return -1;
    }
    return start_own_supplicant(err, ecap, started);
}

int wifi_op_up(char *err, int ecap, int *started) {
    char op[512];
    s32 own, other;
    if (started) *started = 0;
    g_wpa_ctrl = WS_WPA_CTRL;
    if (ensure_iface(err, ecap) < 0) return -1;
    own = own_sup_pid();
    if (own > 0) {
        int i;
        for (i = 0; i < 10; i++) {
            if (wpa_cmd("STATUS", op, sizeof op, 1200) == 0) return 0;
            sleep_ms(200);
        }
        return 0;
    }
    other = find_wpa_supplicant(0);
    if (other > 0) {
        if (wifi_ext_managed()) return 0;
        set_err(err, ecap, "external_supplicant");
        return -1;
    }
    return start_own_supplicant(err, ecap, started);
}

int wifi_op_down(char *err, int ecap, int *stopped) {
    s32 own = own_sup_pid();
    if (stopped) *stopped = 0;
    g_wpa_ctrl = WS_WPA_CTRL;
    if (own > 0) {
        stop_supplicant_pid(own);
        if (stopped) *stopped = 1;
        ws_log("supplicant", "stopped (owned)");
    } else if (find_wpa_supplicant(0) > 0) {
        set_err(err, ecap, "external_supplicant");
        return -1;
    }
    sc1(NR_unlink, (s32)WS_SUP_PID);
    sc1(NR_unlink, (s32)WS_WPA_CTRL);
    sc1(NR_unlink, (s32)WS_LINK);
    return 0;
}

/* 挂起路径专用的快速停机：SIGTERM 最多等 400 ms，再 SIGKILL */
static void stop_pid_fast(s32 pid) {
    int i;
    if (pid <= 0 || !proc_alive(pid)) return;
    sc2(NR_kill, pid, 15 /*SIGTERM*/);
    for (i = 0; i < 8; i++) {
        if (!proc_alive(pid)) return;
        sleep_ms(50);
    }
    sc2(NR_kill, pid, 9 /*SIGKILL*/);
    for (i = 0; i < 6; i++) {
        if (!proc_alive(pid)) return;
        sleep_ms(50);
    }
}

/* 相机休眠前停止自有 supplicant/pump，保留 last_ssid 供唤醒后重连。
 * 仅当自有 supplicant 在运行时才动手；官方 supplicant/其它状态一律不碰。 */
int wifi_op_suspend_stop(char *err, int ecap, int *stopped) {
    s32 own = own_sup_pid();
    int i;
    (void)err;
    (void)ecap;
    if (stopped) *stopped = 0;
    g_wpa_ctrl = WS_WPA_CTRL;
    if (own <= 0) return 0;
    stop_pid_fast(own);
    if (stopped) *stopped = 1;
    ws_log("supplicant", "stopped (suspend)");
    for (i = 0; i < 4; i++) {
        s32 p = find_proc_by_comm("pump", 0);
        if (p <= 0) break;
        stop_pid_fast(p);
    }
    sc1(NR_unlink, (s32)WS_SUP_PID);
    sc1(NR_unlink, (s32)WS_WPA_CTRL);
    sc1(NR_unlink, (s32)WS_LINK);
    return 0;
}

/* ---------------- scan ---------------- */
static int parse_lead_int(const char *p, int len) {
    int sign = 1, v = 0, any = 0;
    int i = 0;
    while (i < len && (p[i] == ' ' || p[i] == '\t')) i++;
    if (i < len && p[i] == '-') { sign = -1; i++; }
    while (i < len && p[i] >= '0' && p[i] <= '9') {
        v = v * 10 + (p[i] - '0');
        i++;
        any = 1;
    }
    return any ? sign * v : 0;
}

static void copy_tok(char *dst, int cap, const char *src, int len) {
    int i, o = 0;
    if (cap <= 0) return;
    for (i = 0; i < len && o < cap - 1; i++) dst[o++] = src[i];
    dst[o] = 0;
}

static int scan_parse(const char *buf, char *arr, int arrcap, int *count_out) {
    jb_t j;
    const char *p = buf;
    int count = 0;
    jb_init(&j, arr, arrcap);
    jb_ch(&j, '[');
    while (*p) {
        const char *e = p;
        int len;
        while (*e && *e != '\n') e++;
        len = (int)(e - p);
        if (len > 0 && !(len >= 5 && s_ncmp(p, "bssid", 5)) && !(len >= 4 && s_ncmp(p, "FAIL", 4))) {
            const char *fp[5];
            int fl[5], nf = 0;
            const char *q = p;
            while (nf < 5) {
                const char *ts = q;
                while (q < e && *q != '\t') q++;
                fp[nf] = ts;
                fl[nf] = (int)(q - ts);
                nf++;
                if (q >= e) break;
                q++;
            }
            if (nf >= 5 && count < 32) {
                char bssid[24], flags[96], ssid[68];
                int freq, sig;
                copy_tok(bssid, sizeof bssid, fp[0], fl[0]);
                freq = parse_lead_int(fp[1], fl[1]);
                sig = parse_lead_int(fp[2], fl[2]);
                copy_tok(flags, sizeof flags, fp[3], fl[3]);
                /* ssid is the remainder of the line (may contain tabs) */
                copy_tok(ssid, sizeof ssid, fp[4], (int)(e - fp[4]));
                if (count > 0) jb_ch(&j, ',');
                jb_raw(&j, "{\"bssid\":"); jb_str(&j, bssid);
                jb_raw(&j, ",\"freq\":"); jb_int(&j, freq);
                jb_raw(&j, ",\"signal\":"); jb_int(&j, sig);
                jb_raw(&j, ",\"flags\":"); jb_str(&j, flags);
                jb_raw(&j, ",\"ssid\":"); jb_str(&j, ssid);
                jb_ch(&j, '}');
                count++;
            }
        }
        p = *e ? e + 1 : e;
    }
    jb_ch(&j, ']');
    *count_out = count;
    return j.over ? -1 : 0;
}

int wifi_op_scan(char *arr, int arrcap, char *err, int ecap) {
    static char sbuf[8192];
    u32 t0;
    int got_valid = 0;
    if (ensure_iface(err, ecap) < 0) return -1;
    if (wifi_ext_managed()) g_wpa_ctrl = WS_EXT_CTRL;
    else if (ensure_own_supplicant(err, ecap, 0) < 0) return -1;
    wpa_cmd("SET ap_scan 1", sbuf, sizeof sbuf, 2000);
    wpa_ok("SCAN");
    t0 = now_ms();
    for (;;) {
        if (wpa_cmd("SCAN_RESULTS", sbuf, sizeof sbuf, 2000) == 0 && !s_pref(sbuf, "FAIL")) {
            int cnt = 0;
            if (scan_parse(sbuf, arr, arrcap, &cnt) == 0) {
                if (cnt > 0) return 0;
                got_valid = 1;
            }
        }
        if ((u32)(now_ms() - t0) >= 10000u) break;
        sleep_ms(500);
    }
    if (got_valid) return 0;
    set_err(err, ecap, "scan_timeout");
    return -1;
}

/* ---------------- connect / disconnect ---------------- */
static int wpa_set_val(int id, const char *key, const char *val, int quoted) {
    char cmd[320];
    char rep[256];
    sb_t s;
    sb_init(&s, cmd, sizeof cmd);
    sb_str(&s, "SET_NETWORK ");
    sb_u(&s, (u32)id);
    sb_ch(&s, ' ');
    sb_str(&s, key);
    sb_ch(&s, ' ');
    if (quoted) {
        sb_ch(&s, '"');
        while (*val) {
            if (*val == '"' || *val == '\\') sb_ch(&s, '\\');
            sb_ch(&s, *val);
            val++;
        }
        sb_ch(&s, '"');
    } else {
        sb_str(&s, val);
    }
    if (wpa_cmd(cmd, rep, sizeof rep, 2000) < 0) return -1;
    if (s_pref(rep, "FAIL")) return -1;
    return 0;
}

static int assoc_completed(void) {
    char b[1024], ws[24];
    if (wpa_cmd("STATUS", b, sizeof b, 1500) < 0) return 0;
    if (!wpa_kv(b, "wpa_state", ws, sizeof ws)) return 0;
    return s_eq(ws, "COMPLETED");
}

static int link_ready(void) {
    char op[32];
    u32 be = 0;
    if (!assoc_completed()) return 0;
    if (read_file("/sys/class/net/wlan0/operstate", op, sizeof op) <= 0) return 0;
    trim_tail(op);
    if (!s_eq(op, "up")) return 0;
    if (ifaddr_get(0x8915, &be) < 0 || be == 0) return 0;
    return 1;
}

int wifi_op_connect(const char *ssid, const char *psk, char *err, int ecap) {
    int sl = s_len(ssid), pl = s_len(psk);
    char rep[512];
    int id, ok = 1;
    u32 t0;
    int attempt;
    if (sl < 1 || sl > 32) { set_err(err, ecap, "invalid_ssid"); return -1; }
    if (pl > 0 && (pl < 8 || pl > 64)) { set_err(err, ecap, "bad_psk"); return -1; }
    if (ensure_iface(err, ecap) < 0) return -1;
    if (wifi_ext_managed()) g_wpa_ctrl = WS_EXT_CTRL;
    else if (ensure_own_supplicant(err, ecap, 0) < 0) return -1;
    {
        u32 be = 0;
        if (ifaddr_get(0x8915, &be) == 0 && be != 0) run_ifconfig("0.0.0.0");
    }
    wpa_cmd("SET ap_scan 1", rep, sizeof rep, 2000);
    if (wpa_cmd("ADD_NETWORK", rep, sizeof rep, 2000) < 0 || s_pref(rep, "FAIL")) {
        set_err(err, ecap, "add_network_failed");
        return -1;
    }
    id = parse_i(rep);
    if (id < 0) {
        set_err(err, ecap, "add_network_failed");
        return -1;
    }
    if (wpa_set_val(id, "ssid", ssid, 1) < 0) {
        set_err(err, ecap, "set_network_failed");
        return -1;
    }
    if (pl == 0) {
        if (wpa_set_val(id, "key_mgmt", "NONE", 0) < 0) {
            set_err(err, ecap, "set_network_failed");
            return -1;
        }
    } else {
        if (wpa_set_val(id, "psk", psk, 1) < 0) {
            set_err(err, ecap, "bad_psk");
            return -1;
        }
        if (wpa_set_val(id, "key_mgmt", "WPA-PSK", 0) < 0) {
            set_err(err, ecap, "set_network_failed");
            return -1;
        }
    }
    if (wpa_set_val(id, "scan_ssid", "1", 0) < 0) {
        set_err(err, ecap, "set_network_failed");
        return -1;
    }
    wpa_do_cmd2("ENABLE_NETWORK ", id, &ok);
    wpa_do_cmd2("SELECT_NETWORK ", id, &ok);
    /* wait for association (poll, never re-ADD) */
    t0 = now_ms();
    for (;;) {
        if (assoc_completed()) break;
        if ((u32)(now_ms() - t0) >= 30000u) {
            set_err(err, ecap, "wpa_timeout");
            return -1;
        }
        sleep_ms(400);
    }
    /* DHCP via the camera's own pump */
    for (attempt = 0; attempt < 3; attempt++) {
        u32 t1;
        run_pump();
        t1 = now_ms();
        for (;;) {
            if (link_ready()) {
                char sb[1024], bssid[24];
                bssid[0] = 0;
                if (wpa_cmd("STATUS", sb, sizeof sb, 1200) == 0) {
                    wpa_kv(sb, "bssid", bssid, sizeof bssid);
                }
                link_save(ssid, bssid);
                return 0;
            }
            if ((u32)(now_ms() - t1) >= 4000u) break;
            sleep_ms(250);
        }
    }
    set_err(err, ecap, "dhcp_timeout");
    return -1;
}

int wifi_op_disconnect(char *err, int ecap) {
    char b[256];
    if (own_sup_pid() > 0) {
        g_wpa_ctrl = WS_WPA_CTRL;
        wpa_cmd("DISCONNECT", b, sizeof b, 1500);
        return 0;
    }
    if (wifi_ext_managed()) {
        g_wpa_ctrl = WS_EXT_CTRL;
        wpa_cmd("DISCONNECT", b, sizeof b, 1500);
        return 0;
    }
    if (find_wpa_supplicant(0) > 0) {
        set_err(err, ecap, "external_supplicant");
        return -1;
    }
    return 0;
}

/* ---------------- config ---------------- */
void conf_load(ws_conf_t *c) {
    char b[2048];
    const char *p;
    sb_t s;
    sb_init(&s, c->port, sizeof c->port); sb_str(&s, "7778");
    sb_init(&s, c->bind, sizeof c->bind); sb_str(&s, "0.0.0.0");
    c->wifi_mgmt = 1;
    c->shell = 1;
    c->save_psk = 1;
    c->auto_reconnect = 0;
    c->allow_sleep = 1;
    c->autostart = 0;
    if (read_file(WS_CONF, b, sizeof b) <= 0) return;
    p = b;
    while (*p) {
        const char *e = p;
        int len;
        while (*e && *e != '\n') e++;
        len = (int)(e - p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ')) len--;
        if (len > 5 && s_ncmp(p, "port=", 5)) {
            char v[16];
            copy_tok(v, sizeof v, p + 5, len - 5);
            if (s_len(v) > 0 && parse_i(v) >= 1 && parse_i(v) <= 65535) {
                sb_init(&s, c->port, sizeof c->port); sb_str(&s, v);
            }
        } else if (len > 5 && s_ncmp(p, "bind=", 5)) {
            char v[20];
            copy_tok(v, sizeof v, p + 5, len - 5);
            if (s_len(v) > 0) {
                sb_init(&s, c->bind, sizeof c->bind); sb_str(&s, v);
            }
        } else if (len > 10 && s_ncmp(p, "wifi_mgmt=", 10)) {
            char v[4];
            copy_tok(v, sizeof v, p + 10, len - 10);
            if (s_len(v) == 1 && (v[0] == '0' || v[0] == '1'))
                c->wifi_mgmt = v[0] - '0';
        } else if (len > 6 && s_ncmp(p, "shell=", 6)) {
            char v[4];
            copy_tok(v, sizeof v, p + 6, len - 6);
            if (s_len(v) == 1 && (v[0] == '0' || v[0] == '1'))
                c->shell = v[0] - '0';
        } else if (len > 9 && s_ncmp(p, "save_psk=", 9)) {
            char v[4];
            copy_tok(v, sizeof v, p + 9, len - 9);
            if (s_len(v) == 1 && (v[0] == '0' || v[0] == '1'))
                c->save_psk = v[0] - '0';
        } else if (len > 15 && s_ncmp(p, "auto_reconnect=", 15)) {
            char v[4];
            copy_tok(v, sizeof v, p + 15, len - 15);
            if (s_len(v) == 1 && (v[0] == '0' || v[0] == '1'))
                c->auto_reconnect = v[0] - '0';
        } else if (len > 12 && s_ncmp(p, "allow_sleep=", 12)) {
            char v[4];
            copy_tok(v, sizeof v, p + 12, len - 12);
            if (s_len(v) == 1 && (v[0] == '0' || v[0] == '1'))
                c->allow_sleep = v[0] - '0';
        } else if (len > 10 && s_ncmp(p, "autostart=", 10)) {
            char v[4];
            copy_tok(v, sizeof v, p + 10, len - 10);
            if (s_len(v) == 1 && (v[0] == '0' || v[0] == '1'))
                c->autostart = v[0] - '0';
        }
        p = *e ? e + 1 : e;
    }
}

int conf_save(const ws_conf_t *c) {
    char b[192];
    sb_t s;
    ensure_dir(WS_DIR, 0755);
    sb_init(&s, b, sizeof b);
    sb_str(&s, "port="); sb_str(&s, c->port); sb_ch(&s, '\n');
    sb_str(&s, "bind="); sb_str(&s, c->bind); sb_ch(&s, '\n');
    sb_str(&s, "wifi_mgmt="); sb_ch(&s, (char)('0' + (c->wifi_mgmt ? 1 : 0))); sb_ch(&s, '\n');
    sb_str(&s, "shell="); sb_ch(&s, (char)('0' + (c->shell ? 1 : 0))); sb_ch(&s, '\n');
    sb_str(&s, "save_psk="); sb_ch(&s, (char)('0' + (c->save_psk ? 1 : 0))); sb_ch(&s, '\n');
    sb_str(&s, "auto_reconnect="); sb_ch(&s, (char)('0' + (c->auto_reconnect ? 1 : 0))); sb_ch(&s, '\n');
    sb_str(&s, "allow_sleep="); sb_ch(&s, (char)('0' + (c->allow_sleep ? 1 : 0))); sb_ch(&s, '\n');
    sb_str(&s, "autostart="); sb_ch(&s, (char)('0' + (c->autostart ? 1 : 0))); sb_ch(&s, '\n');
    return write_atomic(WS_CONF, b, s.n, 0644);
}

/* ---------------- profiles (hex encoded, 0600) ---------------- */
int hex_enc(const char *in, int len, char *out, int cap) {
    static const char hx[] = "0123456789abcdef";
    int i, o = 0;
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)in[i];
        if (o + 2 >= cap) return -1;
        out[o++] = hx[c >> 4];
        out[o++] = hx[c & 15];
    }
    out[o] = 0;
    return o;
}
int hex_dec(const char *in, int len, char *out, int cap) {
    int i, o = 0;
    if (len % 2) return -1;
    for (i = 0; i < len; i += 2) {
        int a = hex1((unsigned char)in[i]);
        int b = hex1((unsigned char)in[i + 1]);
        if (a < 0 || b < 0) return -1;
        if (o >= cap - 1) return -1;
        out[o++] = (char)((a << 4) | b);
    }
    out[o] = 0;
    return o;
}

static int tok_copy_val(const char *line, const char *key, char *out, int cap) {
    int klen = s_len(key);
    const char *p = line;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (s_ncmp(p, key, klen) && p[klen] == '=') {
            const char *v = p + klen + 1;
            const char *e = v;
            int len, o = 0;
            while (*e && *e != ' ' && *e != '\t' && *e != '\r' && *e != '\n') e++;
            len = (int)(e - v);
            for (; v < e && o < cap - 1; v++) out[o++] = *v;
            out[o] = 0;
            return 1;
        }
        while (*p && *p != ' ' && *p != '\t') p++;
    }
    return 0;
}

int prof_load(ws_prof_t *arr, int max) {
    char b[4096];
    const char *p;
    int n = 0;
    if (read_file(WS_PROFILES, b, sizeof b) <= 0) return 0;
    p = b;
    while (*p && n < max) {
        const char *e = p;
        int len;
        char hxssid[160], hxpsk[160], km[16];
        while (*e && *e != '\n') e++;
        len = (int)(e - p);
        if (len > 0) {
            if (tok_copy_val(p, "ssid_hex", hxssid, sizeof hxssid)) {
                memset(&arr[n], 0, sizeof arr[n]);
                if (hex_dec(hxssid, s_len(hxssid), arr[n].ssid, sizeof arr[n].ssid) >= 0 &&
                    arr[n].ssid[0]) {
                    if (tok_copy_val(p, "psk_hex", hxpsk, sizeof hxpsk)) {
                        if (hex_dec(hxpsk, s_len(hxpsk), arr[n].psk, sizeof arr[n].psk) < 0) {
                            arr[n].psk[0] = 0;
                        }
                    }
                    if (tok_copy_val(p, "key_mgmt", km, sizeof km)) {
                        copy_tok(arr[n].key_mgmt, sizeof arr[n].key_mgmt, km, s_len(km));
                    } else {
                        const char *k = arr[n].psk[0] ? "WPA-PSK" : "NONE";
                        copy_tok(arr[n].key_mgmt, sizeof arr[n].key_mgmt, k, s_len(k));
                    }
                    n++;
                }
            }
        }
        p = *e ? e + 1 : e;
    }
    return n;
}

int prof_save(const ws_prof_t *arr, int n) {
    static char b[6144];
    sb_t s;
    int i;
    ensure_dir(WS_DIR, 0755);
    sb_init(&s, b, sizeof b);
    for (i = 0; i < n; i++) {
        char hx1[160], hx2[160];
        if (hex_enc(arr[i].ssid, s_len(arr[i].ssid), hx1, sizeof hx1) < 0) continue;
        if (hex_enc(arr[i].psk, s_len(arr[i].psk), hx2, sizeof hx2) < 0) continue;
        sb_str(&s, "ssid_hex="); sb_str(&s, hx1);
        sb_str(&s, " psk_hex="); sb_str(&s, hx2);
        sb_str(&s, " key_mgmt="); sb_str(&s, arr[i].key_mgmt[0] ? arr[i].key_mgmt : "WPA-PSK");
        sb_ch(&s, '\n');
    }
    if (write_atomic(WS_PROFILES, b, s.n, 0600) != 0) return -1;
    sc2(NR_chmod, (s32)WS_PROFILES, 0600);
    return 0;
}
