/* wifi_shell_lite.c -- wifi_shell_lite 专用精简后端（无 Wi-Fi 管理栈）
 *
 * 保留：TCP shell 服务（PING/RUN/PULL/PUSH）+ 控制面（config get/set/list 的
 * port/bind/shell/autostart、status/version、生命周期 start/run/stop/shutdown/
 * restart） + PM 休眠握手 + 状态快照（state/status）。
 * 移除：wpa_supplicant 控制、扫描/连接/断开/up/down、profiles、Wi-Fi 状态采集、
 * 自动重连、60s 未连接自动关闭、扫描/job 异步队列。
 * 未引用的 wifi_core.c 符号由链接器 --gc-sections 裁剪，不进入最终 ELF。
 */
#include "wifi_shell.h"

#define IN_MAX   (8 << 20)
#define OUT_MAX  (256 << 10)
#define PUSH_MAX (256 << 10)
#define BAK_MAX  (64 << 10)

static char g_in[IN_MAX];
static char g_out[OUT_MAX + 1];
static char g_cmd_out[4096];
static char g_argstore[1024];
static char g_snap_rd[2048];
static char g_snap_build[2048];
static char g_conf_rd[2048];
static char g_conf_wr[2048];

static void handle_conn(s32 s);
static void daemon_run(int port_override, int ready_fd);
static void print_json(const char *s);
static const char *err_msg_for(const char *code);
static void set_err_out(jb_t *j, const char *code, const char *msg);

/* ---------------- socket helpers ---------------- */
static void send_all(s32 s, const void *b, int n) {
    const char *p = b;
    int sent = 0;
    while (sent < n) {
        s32 k = sc3(NR_write, s, (s32)(p + sent), n - sent);
        if (k <= 0) return;
        sent += k;
    }
}
static int recv_all(s32 s, char *b, int n) {
    int got = 0;
    while (got < n) {
        s32 k = sc3(NR_read, s, (s32)(b + got), n - got);
        if (k <= 0) return got;
        got += k;
    }
    return got;
}
static void send_hdr(s32 s, const char *tag, int n) {
    char h[32];
    int o = 0;
    while (*tag) h[o++] = *tag++;
    h[o++] = ' ';
    o += u2s(h + o, (u32)n);
    h[o++] = '\n';
    send_all(s, h, o);
}
static int parse_hdr(const char *line, char *op, int *n) {
    int i = 0, v = 0, neg = 0, any = 0;
    while (line[i] && line[i] != ' ' && i < 15) { op[i] = line[i]; i++; }
    op[i] = 0;
    if (line[i] != ' ') return 0;
    i++;
    if (line[i] == '-') { neg = 1; i++; }
    while (line[i] >= '0' && line[i] <= '9') {
        v = v * 10 + (line[i] - '0');
        i++;
        any = 1;
    }
    if (!any) return 0;
    *n = neg ? -v : v;
    return 1;
}
static void print_json(const char *s) {
    sc3(NR_write, 1, (s32)s, s_len(s));
    sc3(NR_write, 1, (s32)"\n", 1);
}

/* ---------------- TCP shell protocol: RUN / PULL / PUSH ---------------- */
static int run_capture(const char *cmd, char *out, int cap) {
    char tmp[40];
    int o = 0;
    const char *pre = "/tmp/.ws.";
    s32 fd, p;
    while (*pre) tmp[o++] = *pre++;
    o += u2s(tmp + o, (u32)sc0(NR_getpid));
    tmp[o] = 0;

    fd = sc3(NR_open, (s32)tmp, 0x241, 0666);
    if (fd < 0) return -1;
    p = sc0(NR_fork);
    if (p < 0) { sc1(NR_close, fd); return -1; }
    if (p == 0) {
        s32 dn;
        sc2(NR_dup2, fd, 1);
        sc2(NR_dup2, fd, 2);
        dn = sc3(NR_open, (s32)"/dev/null", 0, 0);
        if (dn >= 0) { sc2(NR_dup2, dn, 0); sc1(NR_close, dn); }
        if (fd > 2) sc1(NR_close, fd);
        {
            char *argv[4];
            char *envp[5];
            argv[0] = "sh";
            argv[1] = "-c";
            argv[2] = (char *)cmd;
            argv[3] = 0;
            envp[0] = "PATH=/bin:/sbin:/usr/bin:/usr/sbin";
            envp[1] = "HOME=/";
            envp[2] = "TERM=dumb";
            envp[3] = "LD_LIBRARY_PATH=/lib:/usr/lib";
            envp[4] = 0;
            sc3(NR_execve, (s32)"/bin/sh", (s32)argv, (s32)envp);
        }
        sc1(NR_exit, 127);
    }
    sc1(NR_close, fd);
    {
        s32 st = 0;
        int n = 0, rd;
        sc4(NR_waitpid, p, (s32)&st, 0, 0);
        rd = sc3(NR_open, (s32)tmp, 0, 0);
        if (rd >= 0) {
            while (n < cap - 1) {
                s32 k = sc3(NR_read, rd, (s32)(out + n), cap - 1 - n);
                if (k <= 0) break;
                n += k;
            }
            sc1(NR_close, rd);
        }
        sc1(NR_unlink, (s32)tmp);
        out[n] = 0;
        return n;
    }
}

static int has_pref(const char *s, const char *p) {
    while (*p) {
        if (*s++ != *p++) return 0;
    }
    return 1;
}
static int size_upto(const char *p, int lim) {
    unsigned char t[512];
    s32 fd = sc3(NR_open, (s32)p, 0, 0), total = 0;
    if (fd < 0) return -1;
    for (;;) {
        s32 k = sc3(NR_read, fd, (s32)t, (s32)sizeof t);
        if (k <= 0) break;
        total += k;
        if (total > lim) { sc1(NR_close, fd); return -2; }
    }
    sc1(NR_close, fd);
    return total;
}
static void copy_file(const char *src, const char *dst) {
    unsigned char t[4096];
    s32 a = sc3(NR_open, (s32)src, 0, 0);
    s32 b;
    if (a < 0) return;
    b = sc3(NR_open, (s32)dst, 0x241, 0644);
    if (b < 0) { sc1(NR_close, a); return; }
    for (;;) {
        s32 k = sc3(NR_read, a, (s32)t, (s32)sizeof t);
        if (k <= 0) break;
        sc3(NR_write, b, (s32)t, k);
    }
    sc1(NR_close, a);
    sc1(NR_close, b);
}

static void reply_run(s32 s, const char *cmd) {
    int n = run_capture(cmd, g_out, OUT_MAX);
    if (n < 0) { send_all(s, "ERR exec\n", 9); return; }
    send_hdr(s, "OUT", n);
    send_all(s, g_out, n);
}
static void reply_pull(s32 s, const char *path) {
    s32 fd = sc3(NR_open, (s32)path, 0, 0);
    if (fd < 0) { send_all(s, "ERR open\n", 9); return; }
    {
        int n = 0;
        while (n < IN_MAX) {
            s32 k = sc3(NR_read, fd, (s32)(g_in + n), IN_MAX - n);
            if (k <= 0) break;
            n += k;
        }
        sc1(NR_close, fd);
        send_hdr(s, "DATA", n);
        send_all(s, g_in, n);
    }
}
static int push_path_ok(const char *p) {
    const char *s;
    if (!p || !has_pref(p, "/tmp/")) return 0;
    /* 拒绝路径段 ".."（如 /tmp/../x、/tmp/a/..），防止越出 /tmp。 */
    for (s = p; *s; s++) {
        if (s[0] == '/' && s[1] == '.' && s[2] == '.' &&
            (s[3] == '/' || s[3] == 0))
            return 0;
    }
    return 1;
}
static void reply_push(s32 s, char *payload, int len) {
    int plen = 0, dlen, i, w;
    char bak[1024];
    s32 fd;
    const char *data;

    while (plen < len && payload[plen]) plen++;
    if (plen >= len) { send_all(s, "ERR fmt\n", 8); return; }
    if (plen <= 0 || plen > 1000) { send_all(s, "ERR path\n", 9); return; }
    data = payload + plen + 1;
    dlen = len - plen - 1;

    if (!push_path_ok(payload)) { send_all(s, "ERR path\n", 9); return; }
    if (dlen > PUSH_MAX) { send_all(s, "ERR size\n", 9); return; }

    memcpy(bak, payload, (u32)plen);
    memcpy(bak + plen, ".orig", 5);
    bak[plen + 5] = 0;
    if (size_upto(payload, BAK_MAX) >= 0 && !exists(bak)) copy_file(payload, bak);

    fd = sc3(NR_open, (s32)payload, 0x241, 0755);
    if (fd < 0) { send_all(s, "ERR create\n", 11); return; }
    w = 0;
    for (i = 0; i < dlen; ) {
        s32 k = sc3(NR_write, fd, (s32)(data + i), dlen - i);
        if (k <= 0) break;
        i += k;
        w = i;
    }
    sc1(NR_close, fd);
    if (w != dlen) { send_all(s, "ERR write\n", 10); return; }
    send_all(s, "OK\n", 3);
}

/* ---------------- argument / error helpers ---------------- */
static int split_args(const char *text, char **argv, int max) {
    int argc = 0;
    const char *r = text;
    char *w = g_argstore;
    char *wend = g_argstore + sizeof g_argstore - 1;
    while (*r) {
        while (*r == ' ' || *r == '\t' || *r == '\n' || *r == '\r') r++;
        if (!*r) break;
        if (argc >= max || w >= wend - 2) break;
        argv[argc++] = w;
        while (*r && *r != ' ' && *r != '\t' && *r != '\n' && *r != '\r' && w < wend) {
            if (*r == '\\' && r[1]) r++;
            *w++ = *r++;
        }
        *w++ = 0;
    }
    return argc;
}
static void copy_str(char *dst, int cap, const char *src) {
    int o = 0;
    if (cap <= 0) return;
    while (*src && o < cap - 1) dst[o++] = *src++;
    dst[o] = 0;
}

static const char *err_msg_for(const char *code) {
    if (s_eq(code, "start_failed")) return "daemon failed to start (bind error?)";
    if (s_eq(code, "io_error")) return "file write failed";
    if (s_eq(code, "invalid_port")) return "port must be 1..65535";
    if (s_eq(code, "invalid_bind")) return "bind must be an IPv4 address";
    if (s_eq(code, "unknown_key")) return "unknown config key";
    if (s_eq(code, "invalid_value")) return "value must be 0 or 1";
    if (s_eq(code, "lock_timeout")) return "could not acquire wifi_shell lock";
    if (s_eq(code, "unsupported"))
        return "wifi management not available in wifi_shell_lite";
    if (s_eq(code, "usage")) return "usage error";
    if (s_eq(code, "already_running")) return "wifi_shell daemon is already running";
    return "operation failed";
}
static void set_err_out(jb_t *j, const char *code, const char *msg) {
    jb_raw(j, "{\"ok\":false,\"error\":");
    jb_str(j, code);
    jb_raw(j, ",\"message\":");
    jb_str(j, msg);
    jb_ch(j, '}');
}

/* ---------------- daemon / snapshot helpers ---------------- */
static int daemon_pid(void) {
    s32 p = read_int_file(WS_PID);
    if (p > 0 && proc_alive(p)) return (int)p;
    return 0;
}
static int daemon_port(void) {
    ws_conf_t c;
    conf_load(&c);
    if (daemon_pid() > 0) {
        s32 p = read_int_file(WS_PORTFILE);
        if (p > 0 && p < 65536) return (int)p;
    }
    return (int)parse_i(c.port);
}
static u32 json_find_seq(const char *s) {
    while (*s) {
        if (s[0] == '"' && s_ncmp(s, "\"seq\":", 6)) return (u32)parse_i(s + 6);
        s++;
    }
    return 0;
}
static u32 next_seq_locked(void) {
    u32 m = 0;
    if (read_file(WS_ST_STATUS, g_snap_rd, sizeof g_snap_rd) > 0)
        m = json_find_seq(g_snap_rd);
    return m + 1u;
}
/* 精简状态快照：只保留 daemon 运行态/端口与空 job（lite UI 只用 ONLINE 标志）。 */
static u32 snap_write_status_locked(void) {
    u32 seq = next_seq_locked();
    int pid = daemon_pid();
    int port = daemon_port();
    jb_t j;
    jb_init(&j, g_snap_build, sizeof g_snap_build);
    jb_raw(&j, "{\"schema\":1,\"seq\":"); jb_int(&j, (s32)seq);
    jb_raw(&j, ",\"updated_ms\":"); jb_int(&j, (s32)now_ms());
    jb_raw(&j, ",\"daemon\":{\"running\":"); jb_bool(&j, pid > 0);
    jb_raw(&j, ",\"pid\":"); jb_int(&j, pid);
    jb_raw(&j, ",\"port\":"); jb_int(&j, port);
    jb_raw(&j, "},\"job\":{\"name\":\"\",\"state\":\"idle\",\"error\":\"\","
               "\"jseq\":0,\"seq\":");
    jb_int(&j, (s32)seq);
    jb_raw(&j, "}}");
    write_atomic(WS_ST_STATUS, g_snap_build, j.n, 0644);
    return seq;
}
static u32 snap_update_status(void) {
    u32 seq = 0;
    if (ws_lock("wifi_shell.snap.lock", 3000) != 0) return 0;
    seq = snap_write_status_locked();
    ws_unlock("wifi_shell.snap.lock");
    return seq;
}

/* ---------------- config ---------------- */
static int parse_ipv4(const char *s, u32 *out) {
    u32 addr = 0;
    int part = 0, val = 0, any = 0;
    while (*s) {
        char c = *s++;
        if (c >= '0' && c <= '9') {
            val = val * 10 + (c - '0');
            any = 1;
            if (val > 255) return 0;
        } else if (c == '.') {
            if (!any) return 0;
            addr = (addr << 8) | (u32)val;
            val = 0;
            any = 0;
            part++;
            if (part > 3) return 0;
        } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (!any) break;
            break;
        } else {
            return 0;
        }
    }
    if (!any) {
        if (part != 3) return 0;
    } else {
        addr = (addr << 8) | (u32)val;
        part++;
    }
    if (part != 4) return 0;
    if (out) *out = addr;
    return 1;
}
static int parse_port_val(const char *s, int *out) {
    int i, v = 0;
    if (!s[0]) return 0;
    for (i = 0; s[i]; i++) {
        if (s[i] < '0' || s[i] > '9') return 0;
        if (i >= 5) return 0;
        v = v * 10 + (s[i] - '0');
        if (v > 65535) return 0;
    }
    if (v < 1) return 0;
    *out = v;
    return 1;
}
static void active_values(const ws_conf_t *c, char *aport, int pcap,
                          char *abind, int bcap, int *restart_required) {
    copy_str(aport, pcap, c->port);
    copy_str(abind, bcap, c->bind);
    if (daemon_pid() > 0) {
        s32 p = read_int_file(WS_PORTFILE);
        if (p > 0 && p < 65536) {
            int n = u2s(aport, (u32)p);
            aport[n] = 0;
        }
        {
            char fb[32];
            int n = read_file(WS_BINDFILE, fb, sizeof fb);
            if (n > 0) {
                int o = 0;
                while (o < n && fb[o] && fb[o] != '\n' && fb[o] != '\r' &&
                       fb[o] != ' ' && o < bcap - 1) {
                    abind[o] = fb[o];
                    o++;
                }
                abind[o] = 0;
            }
        }
    }
    *restart_required = !s_eq(aport, c->port) || !s_eq(abind, c->bind);
}
static int conf_key_valid(const char *k) {
    return s_eq(k, "port") || s_eq(k, "bind") || s_eq(k, "shell") ||
           s_eq(k, "autostart");
}
static const char *conf_key_value(const ws_conf_t *c, const char *key) {
    if (s_eq(key, "port")) return c->port;
    if (s_eq(key, "bind")) return c->bind;
    if (s_eq(key, "shell")) return c->shell ? "1" : "0";
    if (s_eq(key, "autostart")) return c->autostart ? "1" : "0";
    return "";
}
/* 原位改写 wifi_shell.conf 中单个 key（保留其它键/注释/顺序）。
 * 返回 0=成功，1=文件不存在或为空（由调用方生成完整默认配置），-1=失败/超限。 */
static int conf_patch_kv(const char *key, const char *val) {
    int n, klen, vlen, o = 0, patched = 0;
    const char *p;
    n = read_file(WS_CONF, g_conf_rd, (int)sizeof g_conf_rd - 1);
    if (n <= 0) return 1;
    g_conf_rd[n] = 0;
    klen = s_len(key);
    vlen = s_len(val);
    p = g_conf_rd;
    while (*p) {
        const char *e = p;
        int ll, cr, body;
        while (*e && *e != '\n') e++;
        ll = (int)(e - p);
        cr = (ll > 0 && p[ll - 1] == '\r') ? 1 : 0;
        body = ll - cr;
        if (body >= klen + 1 && s_ncmp(p, key, klen) && p[klen] == '=') {
            if (o + klen + 1 + vlen + cr + 1 >= (int)sizeof g_conf_wr) return -1;
            memcpy(g_conf_wr + o, p, (u32)klen);
            o += klen;
            g_conf_wr[o++] = '=';
            memcpy(g_conf_wr + o, val, (u32)vlen);
            o += vlen;
            if (cr) g_conf_wr[o++] = '\r';
            g_conf_wr[o++] = '\n';
            patched = 1;
        } else {
            if (o + ll + 2 >= (int)sizeof g_conf_wr) return -1;
            if (ll > 0) memcpy(g_conf_wr + o, p, (u32)ll);
            o += ll;
            if (*e == '\n') g_conf_wr[o++] = '\n';
        }
        if (*e == 0) break;
        p = e + 1;
    }
    if (!patched) {
        if (o > 0 && g_conf_wr[o - 1] != '\n') {
            if (o + 1 >= (int)sizeof g_conf_wr) return -1;
            g_conf_wr[o++] = '\n';
        }
        if (o + klen + 1 + vlen + 1 >= (int)sizeof g_conf_wr) return -1;
        memcpy(g_conf_wr + o, key, (u32)klen);
        o += klen;
        g_conf_wr[o++] = '=';
        memcpy(g_conf_wr + o, val, (u32)vlen);
        o += vlen;
        g_conf_wr[o++] = '\n';
    }
    g_conf_wr[o] = 0;
    return write_atomic(WS_CONF, g_conf_wr, o, 0644) == 0 ? 0 : -1;
}
static void exec_config(int argc, char **argv, jb_t *j, int *ec) {
    if (argc < 2) { set_err_out(j, "usage", "config get|set|list"); *ec = 2; return; }
    if (s_eq(argv[1], "list")) {
        ws_conf_t c;
        char aport[16], abind[24];
        int rr;
        conf_load(&c);
        active_values(&c, aport, sizeof aport, abind, sizeof abind, &rr);
        jb_raw(j, "{\"ok\":true,\"config\":{\"port\":"); jb_str(j, c.port);
        jb_raw(j, ",\"bind\":"); jb_str(j, c.bind);
        jb_raw(j, ",\"shell\":"); jb_str(j, c.shell ? "1" : "0");
        jb_raw(j, ",\"autostart\":"); jb_str(j, c.autostart ? "1" : "0");
        jb_raw(j, "},\"active\":{\"port\":"); jb_str(j, aport);
        jb_raw(j, ",\"bind\":"); jb_str(j, abind);
        jb_raw(j, "},\"restart_required\":"); jb_bool(j, rr);
        jb_ch(j, '}');
        *ec = 0;
        return;
    }
    if (s_eq(argv[1], "get")) {
        ws_conf_t c;
        char aport[16], abind[24];
        int rr, key_rr;
        const char *key, *val, *act;
        if (argc < 3) { set_err_out(j, "usage", "config get <key>"); *ec = 2; return; }
        key = argv[2];
        if (!conf_key_valid(key)) {
            set_err_out(j, "unknown_key", err_msg_for("unknown_key"));
            *ec = 2;
            return;
        }
        conf_load(&c);
        active_values(&c, aport, sizeof aport, abind, sizeof abind, &rr);
        val = conf_key_value(&c, key);
        act = val;
        key_rr = 0;
        if (s_eq(key, "port")) { act = aport; key_rr = rr; }
        else if (s_eq(key, "bind")) { act = abind; key_rr = rr; }
        jb_raw(j, "{\"ok\":true,\"key\":"); jb_str(j, key);
        jb_raw(j, ",\"value\":"); jb_str(j, val);
        jb_raw(j, ",\"active\":"); jb_str(j, act);
        jb_raw(j, ",\"restart_required\":"); jb_bool(j, key_rr);
        jb_ch(j, '}');
        *ec = 0;
        return;
    }
    if (s_eq(argv[1], "set")) {
        ws_conf_t c;
        char aport[16], abind[24], normp[12];
        int rr;
        const char *key, *val;
        int portv;
        if (argc < 4) { set_err_out(j, "usage", "config set <key> <value>"); *ec = 2; return; }
        key = argv[2];
        val = argv[3];
        if (!conf_key_valid(key)) {
            set_err_out(j, "unknown_key", err_msg_for("unknown_key"));
            *ec = 2;
            return;
        }
        if (s_eq(key, "port")) {
            int n;
            if (!parse_port_val(val, &portv)) {
                set_err_out(j, "invalid_port", err_msg_for("invalid_port"));
                *ec = 2;
                return;
            }
            n = u2s(normp, (u32)portv);
            normp[n] = 0;
        } else if (s_eq(key, "bind")) {
            if (!parse_ipv4(val, 0)) {
                set_err_out(j, "invalid_bind", err_msg_for("invalid_bind"));
                *ec = 2;
                return;
            }
        } else if (!((val[0] == '0' || val[0] == '1') && val[1] == 0)) {
            set_err_out(j, "invalid_value", err_msg_for("invalid_value"));
            *ec = 2;
            return;
        }
        if (ws_lock("wifi_shell.lock", 60000) != 0) {
            set_err_out(j, "lock_timeout", err_msg_for("lock_timeout"));
            *ec = 1;
            return;
        }
        conf_load(&c);
        if (s_eq(key, "port")) copy_str(c.port, sizeof c.port, normp);
        else if (s_eq(key, "bind")) copy_str(c.bind, sizeof c.bind, val);
        else if (s_eq(key, "shell")) c.shell = val[0] - '0';
        else if (s_eq(key, "autostart")) c.autostart = val[0] - '0';
        {
            int pr = conf_patch_kv(key, conf_key_value(&c, key));
            rr = (pr == 1) ? conf_save(&c) : pr;
        }
        ws_unlock("wifi_shell.lock");
        if (rr != 0) { set_err_out(j, "io_error", err_msg_for("io_error")); *ec = 1; return; }
        active_values(&c, aport, sizeof aport, abind, sizeof abind, &rr);
        jb_raw(j, "{\"ok\":true,\"key\":"); jb_str(j, key);
        jb_raw(j, ",\"value\":"); jb_str(j, conf_key_value(&c, key));
        jb_raw(j, ",\"active\":"); jb_str(j, s_eq(key, "port") ? aport :
                                      (s_eq(key, "bind") ? abind : conf_key_value(&c, key)));
        jb_raw(j, ",\"restart_required\":");
        jb_bool(j, (s_eq(key, "port") || s_eq(key, "bind")) ? rr : 0);
        jb_ch(j, '}');
        *ec = 0;
        return;
    }
    set_err_out(j, "usage", "config get|set|list");
    *ec = 2;
}

static void exec_sync(int argc, char **argv, char *out, int cap, int *exitcode) {
    jb_t j;
    *exitcode = 0;
    jb_init(&j, out, cap);
    if (argc < 1) { set_err_out(&j, "usage", "missing command"); *exitcode = 2; return; }
    if (s_eq(argv[0], "config")) {
        exec_config(argc, argv, &j, exitcode);
        return;
    }
    if (s_eq(argv[0], "status")) {
        int pid = daemon_pid();
        int port = daemon_port();
        u32 seq = 0;
        if (read_file(WS_ST_STATUS, g_snap_rd, sizeof g_snap_rd) > 0)
            seq = json_find_seq(g_snap_rd);
        jb_raw(&j, "{\"ok\":true,\"daemon\":{\"running\":"); jb_bool(&j, pid > 0);
        jb_raw(&j, ",\"pid\":"); jb_int(&j, pid);
        jb_raw(&j, ",\"port\":"); jb_int(&j, port);
        jb_raw(&j, ",\"seq\":"); jb_int(&j, (s32)seq);
        jb_raw(&j, "}}");
        *exitcode = 0;
        return;
    }
    set_err_out(&j, "unsupported", err_msg_for("unsupported"));
    *exitcode = 1;
}

/* ---------------- TCP WIFI frame + legacy handler ---------------- */
static void reply_wifi(s32 s, const char *text) {
    char *argv[16];
    int argc = split_args(text, argv, 16);
    int i, k, ec = 0;
    for (i = 0; i < argc; i++) {
        if (s_eq(argv[i], "--async")) {
            for (k = i; k + 1 < argc; k++) argv[k] = argv[k + 1];
            argc--;
            break;
        }
    }
    exec_sync(argc, argv, g_cmd_out, sizeof g_cmd_out, &ec);
    send_hdr(s, "OUT", s_len(g_cmd_out));
    send_all(s, g_cmd_out, s_len(g_cmd_out));
}

static void handle_conn(s32 s) {
    char line[256];
    for (;;) {
        int i = 0;
        char op[16];
        int n = 0;
        for (;;) {
            s32 c;
            if (i >= (int)sizeof line - 1) {
                /* 超长协议头：直接报错并断开，避免与后续帧错位。 */
                send_all(s, "ERR proto\n", 10);
                return;
            }
            c = sc3(NR_read, s, (s32)&line[i], 1);
            if (c <= 0) return;
            if (line[i] == '\n') break;
            i++;
        }
        line[i] = 0;
        if (line[0] == 'P' && line[1] == 'I' && line[2] == 'N' && line[3] == 'G') {
            send_all(s, "PONG\n", 5);
            continue;
        }
        if (!parse_hdr(line, op, &n)) { send_all(s, "ERR proto\n", 10); continue; }
        if (n < 0 || n > IN_MAX - 1) { send_all(s, "ERR size\n", 9); continue; }
        if (recv_all(s, g_in, n) != n) return;
        if (s_eq(op, "RUN") || s_eq(op, "PULL") || s_eq(op, "PUSH")) {
            ws_conf_t lc;
            conf_load(&lc);
            if (!lc.shell) {
                send_all(s, "ERR disabled\n", 13);
                continue;
            }
        }
        if (s_eq(op, "RUN")) {
            g_in[n] = 0;
            reply_run(s, g_in);
        } else if (s_eq(op, "PULL")) {
            g_in[n] = 0;
            reply_pull(s, g_in);
        } else if (s_eq(op, "PUSH")) {
            reply_push(s, g_in, n);
        } else if (s_eq(op, "WIFI")) {
            g_in[n] = 0;
            reply_wifi(s, g_in);
        } else {
            send_all(s, "ERR op\n", 7);
        }
    }
}

/* ---------------- daemon core ---------------- */
/* 休眠握手：宿主 PM 钩子写 WS_PM_REQ 并等 WS_PM_ACK；lite 无 supplicant，直接应答。 */
static void daemon_pm_tick(int *susp) {
    if (!*susp) {
        if (exists(WS_PM_REQ)) {
            *susp = 1;
            (void)write_atomic(WS_PM_ACK, "1", 1, 0644);
            ws_log("pm", "suspend ack");
        }
        return;
    }
    if (!exists(WS_PM_REQ)) {
        *susp = 0;
        sc1(NR_unlink, (s32)WS_PM_ACK);
        ws_log("pm", "resume");
    }
}

static void daemon_run(int port_override, int ready_fd) {
    ws_conf_t c;
    int port;
    u32 bindaddr = 0;
    s32 l;

    conf_load(&c);
    port = port_override > 0 ? port_override : (int)parse_i(c.port);
    if (port < 1 || port > 65535) port = 7778;
    if (!parse_ipv4(c.bind, &bindaddr)) bindaddr = 0;

    ensure_dir(WS_DIR, 0755);
    ensure_dir(WS_STATE_DIR, 0755);
    {
        char b[24];
        int n = u2s(b, (u32)sc0(NR_getpid));
        write_atomic(WS_PID, b, n, 0644);
        n = u2s(b, (u32)port);
        write_atomic(WS_PORTFILE, b, n, 0644);
        write_atomic(WS_BINDFILE, c.bind, s_len(c.bind), 0644);
    }

    l = sc3(NR_socket, 2, 1, 0);
    if (l < 0) { ws_log("daemon", "socket fail"); goto fail; }
    {
        int one = 1;
        sc5(NR_setsockopt, l, 1 /*SOL_SOCKET*/, 2 /*SO_REUSEADDR*/, (s32)&one, 4);
    }
    {
        struct { u16 family, port; u32 addr; char pad[8]; } sa;
        memset(&sa, 0, sizeof sa);
        sa.family = 2;
        sa.port = (u16)(((port >> 8) & 0xff) | ((port & 0xff) << 8));
        sa.addr = bindaddr;
        if (sc3(NR_bind, l, (s32)&sa, (s32)sizeof sa) != 0) {
            ws_log("daemon", "bind fail");
            sc1(NR_close, l);
            goto fail;
        }
    }
    if (sc2(NR_listen, l, 8) != 0) {
        ws_log("daemon", "listen fail");
        sc1(NR_close, l);
        goto fail;
    }
    {
        char pb[16];
        int n = u2s(pb, (u32)port);
        pb[n] = 0;
        ws_log("daemon listen", pb);
    }

    sc1(NR_unlink, (s32)WS_PM_REQ);
    sc1(NR_unlink, (s32)WS_PM_ACK);
    (void)snap_update_status();
    if (ready_fd >= 0) {
        char ok = '1';
        sc3(NR_write, ready_fd, (s32)&ok, 1);
        sc1(NR_close, ready_fd);
    }

    {
        int pm_susp = 0;
        for (;;) {
            s32 stw;
            s32 cl;
            struct { s32 fd; short events, revents; } pfd;
            while (sc4(NR_waitpid, -1, (s32)&stw, 1 /*WNOHANG*/, 0) > 0) ;
            pfd.fd = l;
            pfd.events = 1;
            pfd.revents = 0;
            if (sc3(NR_poll, (s32)&pfd, 1, 200) > 0 && (pfd.revents & 1)) {
                cl = sc3(NR_accept, l, 0, 0);
                if (cl >= 0) {
                    if (sc0(NR_fork) == 0) {
                        sc1(NR_close, l);
                        handle_conn(cl);
                        sc1(NR_close, cl);
                        sc1(NR_exit, 0);
                    }
                    sc1(NR_close, cl);
                }
            }
            daemon_pm_tick(&pm_susp);
        }
    }

fail:
    sc1(NR_unlink, (s32)WS_PID);
    sc1(NR_unlink, (s32)WS_PORTFILE);
    sc1(NR_unlink, (s32)WS_BINDFILE);
    if (ready_fd >= 0) {
        char bad = '0';
        sc3(NR_write, ready_fd, (s32)&bad, 1);
        sc1(NR_close, ready_fd);
    } else {
        jb_t j;
        char b[256];
        jb_init(&j, b, sizeof b);
        set_err_out(&j, "start_failed", err_msg_for("start_failed"));
        print_json(b);
    }
    sc1(NR_exit, 1);
}

/* ---------------- lifecycle commands ---------------- */
static int parse_port_flag(int argc, char **argv) {
    int i;
    for (i = 0; i < argc; i++) {
        if (s_eq(argv[i], "--port") && i + 1 < argc) {
            int v;
            if (parse_port_val(argv[i + 1], &v)) return v;
        }
    }
    return 0;
}

static int do_start(int port_override, int *out_pid, int *out_port, int *out_started) {
    int sv[2];
    s32 p;
    *out_started = 0;
    {
        int pid = daemon_pid();
        if (pid > 0) {
            *out_pid = pid;
            *out_port = daemon_port();
            return 0;
        }
    }
    ensure_dir(WS_DIR, 0755);
    ensure_dir(WS_STATE_DIR, 0755);
    if (sc4(NR_socketpair, 1, 2, 0, (s32)sv) < 0) return -1;
    p = sc0(NR_fork);
    if (p < 0) { sc1(NR_close, sv[0]); sc1(NR_close, sv[1]); return -1; }
    if (p == 0) {
        s32 p2;
        sc1(NR_close, sv[0]);
        sc0(NR_setsid);
        p2 = sc0(NR_fork);
        if (p2 > 0) sc1(NR_exit, 0);
        {
            s32 dn = sc3(NR_open, (s32)"/dev/null", 0, 0);
            if (dn >= 0) {
                sc2(NR_dup2, dn, 0);
                sc2(NR_dup2, dn, 1);
                sc2(NR_dup2, dn, 2);
                if (dn > 2) sc1(NR_close, dn);
            }
        }
        daemon_run(port_override, sv[1]);
        sc1(NR_exit, 1);
    }
    sc1(NR_close, sv[1]);
    {
        s32 st;
        sc4(NR_waitpid, p, (s32)&st, 0, 0);
    }
    {
        struct { s32 fd; short events, revents; } pfd;
        char c = 0;
        s32 n = 0;
        pfd.fd = sv[0];
        pfd.events = 1;
        pfd.revents = 0;
        if (sc3(NR_poll, (s32)&pfd, 1, 5000) > 0) {
            n = sc3(NR_read, sv[0], (s32)&c, 1);
        }
        sc1(NR_close, sv[0]);
        if (!(n == 1 && c == '1')) return -1;
    }
    *out_pid = daemon_pid();
    *out_port = daemon_port();
    *out_started = 1;
    return 0;
}

static void do_stop(int *stopped) {
    int pid = daemon_pid();
    int i;
    *stopped = 0;
    if (pid <= 0) {
        sc1(NR_unlink, (s32)WS_PID);
        sc1(NR_unlink, (s32)WS_PORTFILE);
        sc1(NR_unlink, (s32)WS_BINDFILE);
        (void)snap_update_status();
        return;
    }
    sc2(NR_kill, pid, 15);
    for (i = 0; i < 30; i++) {
        if (!proc_alive(pid)) break;
        sleep_ms(100);
    }
    if (proc_alive(pid)) {
        sc2(NR_kill, pid, 9);
        sleep_ms(100);
    }
    sc1(NR_unlink, (s32)WS_PID);
    sc1(NR_unlink, (s32)WS_PORTFILE);
    sc1(NR_unlink, (s32)WS_BINDFILE);
    (void)snap_update_status();
    *stopped = 1;
}

static int cmd_lifecycle(int argc, char **argv, const char *cmd) {
    char out[512];
    jb_t j;
    int port_override = parse_port_flag(argc, argv);
    jb_init(&j, out, sizeof out);

    if (s_eq(cmd, "start")) {
        int pid = 0, port = 0, started = 0;
        if (do_start(port_override, &pid, &port, &started) != 0) {
            set_err_out(&j, "start_failed", err_msg_for("start_failed"));
            print_json(out);
            return 1;
        }
        jb_raw(&j, "{\"ok\":true,\"started\":"); jb_bool(&j, started);
        jb_raw(&j, ",\"pid\":"); jb_int(&j, pid);
        jb_raw(&j, ",\"port\":"); jb_int(&j, port);
        jb_ch(&j, '}');
        print_json(out);
        return 0;
    }
    if (s_eq(cmd, "run")) {
        if (daemon_pid() > 0) {
            set_err_out(&j, "already_running", err_msg_for("already_running"));
            print_json(out);
            return 1;
        }
        ensure_dir(WS_DIR, 0755);
        ensure_dir(WS_STATE_DIR, 0755);
        daemon_run(port_override, -1);
        return 1;
    }
    if (s_eq(cmd, "stop")) {
        int stopped = 0;
        do_stop(&stopped);
        jb_raw(&j, "{\"ok\":true,\"stopped\":"); jb_bool(&j, stopped); jb_ch(&j, '}');
        print_json(out);
        return 0;
    }
    if (s_eq(cmd, "shutdown")) {
        int stopped = 0;
        do_stop(&stopped);
        jb_raw(&j, "{\"ok\":true,\"stopped\":"); jb_bool(&j, stopped); jb_ch(&j, '}');
        print_json(out);
        return 0;
    }
    if (s_eq(cmd, "restart")) {
        int stopped = 0, pid = 0, port = 0, started = 0;
        do_stop(&stopped);
        if (do_start(port_override, &pid, &port, &started) != 0) {
            set_err_out(&j, "start_failed", err_msg_for("start_failed"));
            print_json(out);
            return 1;
        }
        jb_raw(&j, "{\"ok\":true,\"restarted\":true,\"stopped\":"); jb_bool(&j, stopped);
        jb_raw(&j, ",\"started\":"); jb_bool(&j, started);
        jb_raw(&j, ",\"pid\":"); jb_int(&j, pid);
        jb_raw(&j, ",\"port\":"); jb_int(&j, port);
        jb_ch(&j, '}');
        print_json(out);
        return 0;
    }
    if (s_eq(cmd, "status")) {
        int pid = daemon_pid();
        int port = daemon_port();
        u32 seq = 0;
        if (read_file(WS_ST_STATUS, g_snap_rd, sizeof g_snap_rd) > 0)
            seq = json_find_seq(g_snap_rd);
        jb_raw(&j, "{\"ok\":true,\"daemon\":{\"running\":"); jb_bool(&j, pid > 0);
        jb_raw(&j, ",\"pid\":"); jb_int(&j, pid);
        jb_raw(&j, ",\"port\":"); jb_int(&j, port);
        jb_raw(&j, ",\"seq\":"); jb_int(&j, (s32)seq);
        jb_raw(&j, "}}");
        print_json(out);
        return 0;
    }
    if (s_eq(cmd, "version")) {
        jb_raw(&j, "{\"ok\":true,\"name\":\"wifi_shell_lite\",\"version\":\"");
        jb_raw(&j, WS_VERSION);
        jb_raw(&j, "\",\"schema\":1,\"protocol\":1}");
        print_json(out);
        return 0;
    }
    return 2;
}

static int cli_config(int argc, char **argv) {
    char out[1024];
    int ec = 0;
    exec_sync(argc, argv, out, sizeof out, &ec);
    print_json(out);
    return ec;
}

int cmain(int argc, char **argv) {
    const char *cmd;
    if (argc < 2) {
        char out[256];
        jb_t j;
        jb_init(&j, out, sizeof out);
        set_err_out(&j, "usage", "wifi_shell start|run|stop|shutdown|restart|status|version|config");
        print_json(out);
        sc1(NR_exit, 2);
    }
    cmd = argv[1];
    if (s_eq(cmd, "start") || s_eq(cmd, "run") || s_eq(cmd, "stop") ||
        s_eq(cmd, "shutdown") || s_eq(cmd, "restart") ||
        s_eq(cmd, "status") || s_eq(cmd, "version")) {
        int rc = cmd_lifecycle(argc - 2, argv + 2, cmd);
        sc1(NR_exit, rc);
    }
    if (s_eq(cmd, "config")) {
        int rc = cli_config(argc - 1, argv + 1);
        sc1(NR_exit, rc);
    }
    {
        char out[192];
        jb_t j;
        jb_init(&j, out, sizeof out);
        set_err_out(&j, "unknown_command", "unknown command");
        print_json(out);
    }
    sc1(NR_exit, 2);
    return 2;
}

__attribute__((naked, noreturn)) void _start(void) {
    asm volatile(
        "mov r0, sp\n\t"
        "ldr r2, [r0]\n\t"      /* argc */
        "add r1, r0, #4\n\t"    /* argv */
        "mov r0, r2\n\t"
        "b cmain\n\t");
}
