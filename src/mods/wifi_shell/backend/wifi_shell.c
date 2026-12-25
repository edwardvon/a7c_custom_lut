/* wifi_shell.c -- standalone no-libc daemon + CLI for A7C Wi-Fi management
 *
 * Build (see NOTES.md):
 *   zig cc -target arm-linux-gnueabihf.2.11 -mcpu=cortex_a5 \
 *     -fno-vectorize -fno-slp-vectorize -O2 -nostdlib -ffreestanding \
 *     -fno-builtin -fno-stack-protector -fno-asynchronous-unwind-tables \
 *     -fno-pic -no-pie -static '-Wl,-e,_start' '-Wl,--build-id=none' \
 *     -o wifi_shell wifi_shell.c wifi_core.c
 *
 * Subcommands: start / run / stop / restart / status / version
 *              wifi status|scan|up|down|connect|disconnect
 *              profiles list|add|remove|use|clear
 *              config get|set|list
 * TCP (default 0.0.0.0:7778): PING, RUN, PULL, PUSH (legacy),
 * plus WIFI <n>\n + command text -> OUT <m>\n + single-line JSON.
 */
#include "wifi_shell.h"

#define IN_MAX   (8 << 20)
#define OUT_MAX  (256 << 10)
#define PUSH_MAX (256 << 10)
#define BAK_MAX  (64 << 10)

static char g_in[IN_MAX];
static char g_out[OUT_MAX + 1];
static char g_scan_arr[16384];
static char g_cmd_out[32768];
static char g_argstore[1024];
static char g_snap_rd[20480];
static char g_snap_build[20480];
static int g_worker_fd = -1;

/* forward declarations */
static void exec_sync(int argc, char **argv, char *out, int cap, int *exitcode);
static int split_args(const char *text, char **argv, int max);
static void join_args(char *out, int cap, char **argv, int argc);
static int daemon_pid(void);
static int daemon_port(void);
static void snap_write_job(const char *name, const char *state, const char *error, const char *message);
static void handle_conn(s32 s);
static void worker_loop(int rfd);
static void daemon_run(int port_override, int ready_fd);
static void set_err_out(jb_t *j, const char *code, const char *msg);
static const char *err_msg_for(const char *code);
static int json_get_str(const char *json, const char *key, char *out, int cap);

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

/* ---------------- legacy protocol: RUN / PULL / PUSH ---------------- */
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

    if (!has_pref(payload, "/tmp/")) { send_all(s, "ERR path\n", 9); return; }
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

/* ---------------- argument text helpers ---------------- */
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
static void join_args(char *out, int cap, char **argv, int argc) {
    int o = 0, i;
    for (i = 0; i < argc; i++) {
        const char *s = argv[i];
        if (i > 0 && o < cap - 1) out[o++] = ' ';
        while (*s && o < cap - 1) {
            if (*s == ' ' || *s == '\\' || *s == '\t' || *s == '\n' || *s == '\r') {
                if (o < cap - 1) out[o++] = '\\';
            }
            out[o++] = *s++;
        }
    }
    out[o] = 0;
}
static void copy_str(char *dst, int cap, const char *src) {
    int o = 0;
    if (cap <= 0) return;
    while (*src && o < cap - 1) dst[o++] = *src++;
    dst[o] = 0;
}
static void map_job_name(char **argv, int argc, char *out, int cap) {
    if (argc < 1) { copy_str(out, cap, ""); return; }
    if (s_eq(argv[0], "profiles") && argc >= 2 && s_eq(argv[1], "use")) {
        copy_str(out, cap, "connect");
        return;
    }
    copy_str(out, cap, argv[0]);
}

static int json_get_str(const char *json, const char *key, char *out, int cap) {
    int klen = s_len(key);
    const char *p = json;
    while (*p) {
        if (*p == '"' && s_ncmp(p + 1, key, klen) && p[1 + klen] == '"' && p[2 + klen] == ':') {
            const char *v = p + 3 + klen;
            int o = 0;
            while (*v == ' ') v++;
            if (*v != '"') return 0;
            v++;
            while (*v && *v != '"') {
                char c = *v++;
                if (c == '\\' && *v) {
                    char e = *v++;
                    if (e == 'n') c = '\n';
                    else if (e == 'r') c = '\r';
                    else if (e == 't') c = '\t';
                    else if (e == 'u') {
                        int k;
                        for (k = 0; k < 4 && *v; k++) v++;
                        c = '?';
                    } else c = e;
                }
                if (o < cap - 1) out[o++] = c;
            }
            out[o] = 0;
            return 1;
        }
        p++;
    }
    return 0;
}

/* ---------------- error helpers ---------------- */
static const char *err_msg_for(const char *code) {
    if (s_eq(code, "no_iface")) return "wlan0 not present (driver not loaded?)";
    if (s_eq(code, "supplicant_start_failed")) return "failed to start wpa_supplicant";
    if (s_eq(code, "wpa_unavailable")) return "wpa_supplicant control socket not responding";
    if (s_eq(code, "scan_timeout")) return "scan did not complete in time";
    if (s_eq(code, "invalid_ssid")) return "ssid must be 1..32 bytes";
    if (s_eq(code, "bad_psk")) return "psk must be 8..64 characters";
    if (s_eq(code, "add_network_failed")) return "wpa_supplicant ADD_NETWORK failed";
    if (s_eq(code, "set_network_failed")) return "wpa_supplicant SET_NETWORK failed";
    if (s_eq(code, "wpa_timeout")) return "association did not complete in 30s";
    if (s_eq(code, "dhcp_timeout")) return "no IPv4 address after pump";
    if (s_eq(code, "lock_timeout")) return "could not acquire wifi management lock";
    if (s_eq(code, "profile_not_found")) return "profile not found";
    if (s_eq(code, "no_snapshot")) return "no cached snapshot yet";
    if (s_eq(code, "daemon_not_running")) return "wifi_shell daemon is not running";
    if (s_eq(code, "daemon_unreachable")) return "cannot reach daemon loopback port";
    if (s_eq(code, "enqueue_failed")) return "cannot queue async job";
    if (s_eq(code, "start_failed")) return "daemon failed to start (bind error?)";
    if (s_eq(code, "io_error")) return "file write failed";
    if (s_eq(code, "invalid_port")) return "port must be 1..65535";
    if (s_eq(code, "invalid_bind")) return "bind must be an IPv4 address";
    if (s_eq(code, "unknown_key")) return "unknown config key";
    if (s_eq(code, "invalid_value")) return "value must be 0 or 1";
    if (s_eq(code, "wifi_disabled")) return "wifi management is disabled";
    if (s_eq(code, "save_disabled")) return "saving passwords is disabled";
    if (s_eq(code, "restart_failed")) return "daemon restart failed";
    if (s_eq(code, "bind_failed")) return "cannot bind listener on new port/address";
    if (s_eq(code, "external_supplicant")) return "Wi-Fi is managed by the camera system stack (im.elf); turn it off in camera menu first";
    if (s_eq(code, "wpa_unavailable")) return "wpa_supplicant control socket not responding";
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
    u32 m = 0, v;
    if (read_file(WS_ST_STATUS, g_snap_rd, sizeof g_snap_rd) > 0) {
        v = json_find_seq(g_snap_rd);
        if (v > m) m = v;
    }
    if (read_file(WS_ST_SCAN, g_snap_rd, sizeof g_snap_rd) > 0) {
        v = json_find_seq(g_snap_rd);
        if (v > m) m = v;
    }
    if (read_file(WS_ST_JOB, g_snap_rd, sizeof g_snap_rd) > 0) {
        v = json_find_seq(g_snap_rd);
        if (v > m) m = v;
    }
    return m + 1u;
}
static u32 snap_write_status_locked(const wifi_status_t *st) {
    u32 seq = next_seq_locked();
    char jname[24], jstate[16], jerr[40];
    u32 jseq = 0u;
    int pid = daemon_pid();
    int port = daemon_port();
    jb_t j;
    jname[0] = 0;
    copy_str(jstate, sizeof jstate, "idle");
    jerr[0] = 0;
    if (read_file(WS_ST_JOB, g_snap_rd, sizeof g_snap_rd) > 0) {
        jseq = json_find_seq(g_snap_rd);
        json_get_str(g_snap_rd, "name", jname, sizeof jname);
        if (!json_get_str(g_snap_rd, "state", jstate, sizeof jstate) || !jstate[0]) {
            copy_str(jstate, sizeof jstate, "idle");
        }
        json_get_str(g_snap_rd, "error", jerr, sizeof jerr);
    }
    jb_init(&j, g_snap_build, sizeof g_snap_build);
    jb_raw(&j, "{\"schema\":1,\"seq\":"); jb_int(&j, (s32)seq);
    jb_raw(&j, ",\"updated_ms\":"); jb_int(&j, (s32)now_ms());
    jb_raw(&j, ",\"daemon\":{\"running\":"); jb_bool(&j, pid > 0);
    jb_raw(&j, ",\"pid\":"); jb_int(&j, pid);
    jb_raw(&j, ",\"port\":"); jb_int(&j, port);
    jb_raw(&j, "},\"wifi\":");
    wifi_status_json(&j, st);
    jb_raw(&j, ",\"job\":{\"name\":"); jb_str(&j, jname);
    jb_raw(&j, ",\"state\":"); jb_str(&j, jstate);
    jb_raw(&j, ",\"error\":"); jb_str(&j, jerr);
    jb_raw(&j, ",\"jseq\":"); jb_int(&j, (s32)jseq);
    jb_raw(&j, ",\"seq\":"); jb_int(&j, (s32)seq);
    jb_raw(&j, "}}");
    write_atomic(WS_ST_STATUS, g_snap_build, j.n, 0644);
    return seq;
}
static u32 snap_update_status(const wifi_status_t *st) {
    u32 seq = 0;
    if (ws_lock("wifi_shell.snap.lock", 3000) != 0) return 0;
    seq = snap_write_status_locked(st);
    ws_unlock("wifi_shell.snap.lock");
    return seq;
}
static void snap_write_job(const char *name, const char *state, const char *error, const char *message) {
    u32 seq;
    jb_t j;
    if (ws_lock("wifi_shell.snap.lock", 3000) != 0) return;
    seq = next_seq_locked();
    jb_init(&j, g_snap_build, sizeof g_snap_build);
    jb_raw(&j, "{\"schema\":1,\"seq\":"); jb_int(&j, (s32)seq);
    jb_raw(&j, ",\"name\":"); jb_str(&j, name);
    jb_raw(&j, ",\"state\":"); jb_str(&j, state);
    jb_raw(&j, ",\"error\":"); jb_str(&j, error);
    jb_raw(&j, ",\"message\":"); jb_str(&j, message);
    jb_raw(&j, ",\"updated_ms\":"); jb_int(&j, (s32)now_ms());
    jb_ch(&j, '}');
    write_atomic(WS_ST_JOB, g_snap_build, j.n, 0644);
    ws_unlock("wifi_shell.snap.lock");
}
static u32 snap_write_scan(const char *arr) {
    u32 seq;
    jb_t j;
    if (ws_lock("wifi_shell.snap.lock", 3000) != 0) return 0;
    seq = next_seq_locked();
    jb_init(&j, g_snap_build, sizeof g_snap_build);
    jb_raw(&j, "{\"schema\":1,\"seq\":"); jb_int(&j, (s32)seq);
    jb_raw(&j, ",\"state\":\"done\",\"updated_ms\":"); jb_int(&j, (s32)now_ms());
    jb_raw(&j, ",\"results\":"); jb_raw(&j, arr);
    jb_ch(&j, '}');
    write_atomic(WS_ST_SCAN, g_snap_build, j.n, 0644);
    ws_unlock("wifi_shell.snap.lock");
    return seq;
}

/* ---------------- wifi/profile/config command execution ---------------- */
static void add_profile(const char *ssid, const char *psk) {
    ws_prof_t arr[WS_PROF_MAX];
    int n = prof_load(arr, WS_PROF_MAX);
    int i, idx = -1;
    if (n < 0) n = 0;
    for (i = 0; i < n; i++) {
        if (s_eq(arr[i].ssid, ssid)) { idx = i; break; }
    }
    if (idx < 0) {
        if (n >= WS_PROF_MAX) return;
        idx = n++;
        memset(&arr[idx], 0, sizeof arr[idx]);
    }
    copy_str(arr[idx].ssid, sizeof arr[idx].ssid, ssid);
    copy_str(arr[idx].psk, sizeof arr[idx].psk, psk);
    copy_str(arr[idx].key_mgmt, sizeof arr[idx].key_mgmt, psk[0] ? "WPA-PSK" : "NONE");
    prof_save(arr, n);
}

static void remember_last_ssid(const char *ssid) {
    ws_prof_t arr[WS_PROF_MAX];
    int n = prof_load(arr, WS_PROF_MAX), i;
    for (i = 0; i < n; i++) {
        if (s_eq(arr[i].ssid, ssid)) {
            write_atomic(WS_LASTSSID, ssid, s_len(ssid), 0600);
            return;
        }
    }
}

static void do_connect(const char *ssid, const char *psk, int save, jb_t *j, int *ec) {
    char err[48];
    int rc;
    wifi_status_t st;
    u32 seq;
    ws_conf_t c;
    err[0] = 0;
    conf_load(&c);
    if (!c.wifi_mgmt) {
        set_err_out(j, "wifi_disabled", err_msg_for("wifi_disabled"));
        *ec = 1;
        return;
    }
    if (save && !c.save_psk) {
        set_err_out(j, "save_disabled", err_msg_for("save_disabled"));
        *ec = 1;
        return;
    }
    if (ws_lock("wifi_shell.lock", 60000) != 0) {
        set_err_out(j, "lock_timeout", err_msg_for("lock_timeout"));
        *ec = 1;
        return;
    }
    rc = wifi_op_connect(ssid, psk, err, sizeof err);
    if (rc == 0 && save) add_profile(ssid, psk);
    if (rc == 0) remember_last_ssid(ssid);
    ws_unlock("wifi_shell.lock");
    if (rc != 0) {
        if (!err[0]) copy_str(err, sizeof err, "connect_failed");
        set_err_out(j, err, err_msg_for(err));
        *ec = 1;
        return;
    }
    wifi_collect_status(&st);
    seq = snap_update_status(&st);
    jb_raw(j, "{\"ok\":true,\"seq\":"); jb_int(j, (s32)seq);
    jb_raw(j, ",\"wifi\":"); wifi_status_json(j, &st);
    if (save) jb_raw(j, ",\"saved\":true");
    jb_ch(j, '}');
    *ec = 0;
}

static void exec_connect(int argc, char **argv, jb_t *j, int *ec) {
    const char *ssid = 0;
    const char *psk = 0;
    const char *profile = 0;
    int save = 0, i;
    ws_prof_t arr[WS_PROF_MAX];
    int n = 0, idx = -1;
    for (i = 1; i < argc; i++) {
        if (s_eq(argv[i], "--psk")) {
            if (i + 1 >= argc) { set_err_out(j, "usage", "--psk needs a value"); *ec = 2; return; }
            psk = argv[++i];
        } else if (s_eq(argv[i], "--profile")) {
            if (i + 1 >= argc) { set_err_out(j, "usage", "--profile needs a value"); *ec = 2; return; }
            profile = argv[++i];
        } else if (s_eq(argv[i], "--save")) {
            save = 1;
        } else if (argv[i][0] == '-' && argv[i][1] == '-') {
            set_err_out(j, "usage", "unknown option");
            *ec = 2;
            return;
        } else if (!ssid) {
            ssid = argv[i];
        } else {
            set_err_out(j, "usage", "unexpected argument");
            *ec = 2;
            return;
        }
    }
    if (profile || ssid) {
        n = prof_load(arr, WS_PROF_MAX);
        for (i = 0; i < n; i++) {
            if (s_eq(arr[i].ssid, profile ? profile : ssid)) { idx = i; break; }
        }
    }
    if (profile && idx < 0) {
        set_err_out(j, "profile_not_found", err_msg_for("profile_not_found"));
        *ec = 1;
        return;
    }
    if (!ssid && idx >= 0) ssid = arr[idx].ssid;
    if (!ssid) { set_err_out(j, "usage", "connect needs <ssid>"); *ec = 2; return; }
    if (!psk) psk = (idx >= 0) ? arr[idx].psk : "";
    do_connect(ssid, psk, save, j, ec);
}

static void exec_profiles(int argc, char **argv, jb_t *j, int *ec) {
    if (argc < 2) { set_err_out(j, "usage", "profiles list|add|remove|use|clear"); *ec = 2; return; }
    if (s_eq(argv[1], "list")) {
        ws_prof_t arr[WS_PROF_MAX];
        int n = prof_load(arr, WS_PROF_MAX), i;
        jb_raw(j, "{\"ok\":true,\"profiles\":[");
        for (i = 0; i < n; i++) {
            if (i > 0) jb_ch(j, ',');
            jb_raw(j, "{\"ssid\":"); jb_str(j, arr[i].ssid);
            jb_raw(j, ",\"key_mgmt\":"); jb_str(j, arr[i].key_mgmt);
            jb_raw(j, ",\"has_psk\":"); jb_bool(j, arr[i].psk[0] != 0);
            jb_ch(j, '}');
        }
        jb_raw(j, "]}");
        *ec = 0;
        return;
    }
    if (s_eq(argv[1], "add")) {
        const char *ssid, *psk;
        char code[24];
        ws_prof_t arr[WS_PROF_MAX];
        int n, i, idx = -1, sl, pl;
        ws_conf_t c;
        if (argc < 3) { set_err_out(j, "usage", "profiles add <ssid> [<psk>]"); *ec = 2; return; }
        conf_load(&c);
        if (!c.save_psk) { set_err_out(j, "save_disabled", err_msg_for("save_disabled")); *ec = 1; return; }
        ssid = argv[2];
        psk = (argc >= 4) ? argv[3] : "";
        sl = s_len(ssid);
        pl = s_len(psk);
        if (sl < 1 || sl > 32) { set_err_out(j, "invalid_ssid", err_msg_for("invalid_ssid")); *ec = 1; return; }
        if (pl > 0 && (pl < 8 || pl > 64)) { set_err_out(j, "bad_psk", err_msg_for("bad_psk")); *ec = 1; return; }
        if (ws_lock("wifi_shell.lock", 60000) != 0) {
            set_err_out(j, "lock_timeout", err_msg_for("lock_timeout"));
            *ec = 1;
            return;
        }
        n = prof_load(arr, WS_PROF_MAX);
        for (i = 0; i < n; i++) {
            if (s_eq(arr[i].ssid, ssid)) { idx = i; break; }
        }
        if (idx < 0) {
            if (n >= WS_PROF_MAX) {
                ws_unlock("wifi_shell.lock");
                set_err_out(j, "profiles_full", "profile table is full");
                *ec = 1;
                return;
            }
            idx = n++;
            memset(&arr[idx], 0, sizeof arr[idx]);
        }
        copy_str(arr[idx].ssid, sizeof arr[idx].ssid, ssid);
        copy_str(arr[idx].psk, sizeof arr[idx].psk, psk);
        copy_str(arr[idx].key_mgmt, sizeof arr[idx].key_mgmt, psk[0] ? "WPA-PSK" : "NONE");
        {
            int rr = prof_save(arr, n);
            ws_unlock("wifi_shell.lock");
            if (rr != 0) { set_err_out(j, "io_error", err_msg_for("io_error")); *ec = 1; return; }
        }
        copy_str(code, sizeof code, psk[0] ? "WPA-PSK" : "NONE");
        jb_raw(j, "{\"ok\":true,\"ssid\":"); jb_str(j, ssid);
        jb_raw(j, ",\"key_mgmt\":"); jb_str(j, code);
        jb_ch(j, '}');
        *ec = 0;
        return;
    }
    if (s_eq(argv[1], "remove")) {
        ws_prof_t arr[WS_PROF_MAX];
        int n, i, idx = -1, removed = 0;
        if (argc < 3) { set_err_out(j, "usage", "profiles remove <ssid>"); *ec = 2; return; }
        if (ws_lock("wifi_shell.lock", 60000) != 0) {
            set_err_out(j, "lock_timeout", err_msg_for("lock_timeout"));
            *ec = 1;
            return;
        }
        n = prof_load(arr, WS_PROF_MAX);
        for (i = 0; i < n; i++) {
            if (s_eq(arr[i].ssid, argv[2])) { idx = i; break; }
        }
        if (idx >= 0) {
            for (i = idx; i + 1 < n; i++) arr[i] = arr[i + 1];
            n--;
            prof_save(arr, n);
            removed = 1;
        }
        ws_unlock("wifi_shell.lock");
        jb_raw(j, "{\"ok\":true,\"removed\":"); jb_bool(j, removed); jb_ch(j, '}');
        *ec = 0;
        return;
    }
    if (s_eq(argv[1], "clear")) {
        ws_prof_t arr[WS_PROF_MAX];
        int rr;
        if (ws_lock("wifi_shell.lock", 60000) != 0) {
            set_err_out(j, "lock_timeout", err_msg_for("lock_timeout"));
            *ec = 1;
            return;
        }
        rr = prof_save(arr, 0);
        ws_unlock("wifi_shell.lock");
        if (rr != 0) { set_err_out(j, "io_error", err_msg_for("io_error")); *ec = 1; return; }
        jb_raw(j, "{\"ok\":true}");
        *ec = 0;
        return;
    }
    if (s_eq(argv[1], "use")) {
        ws_prof_t arr[WS_PROF_MAX];
        int n, i, idx = -1;
        if (argc < 3) { set_err_out(j, "usage", "profiles use <ssid>"); *ec = 2; return; }
        n = prof_load(arr, WS_PROF_MAX);
        for (i = 0; i < n; i++) {
            if (s_eq(arr[i].ssid, argv[2])) { idx = i; break; }
        }
        if (idx < 0) {
            set_err_out(j, "profile_not_found", err_msg_for("profile_not_found"));
            *ec = 1;
            return;
        }
        do_connect(arr[idx].ssid, arr[idx].psk, 0, j, ec);
        return;
    }
    set_err_out(j, "usage", "profiles list|add|remove|use|clear");
    *ec = 2;
}

static int parse_ipv4(const char *s, u32 *out) {
    int part = 0, val = 0, any = 0;
    u32 addr = 0;
    for (;; s++) {
        char c = *s;
        if (c >= '0' && c <= '9') {
            val = val * 10 + (c - '0');
            if (val > 255) return 0;
            any = 1;
        } else if (c == '.' || c == 0) {
            if (!any || part > 3) return 0;
            addr |= ((u32)val) << (part * 8);
            part++;
            val = 0;
            any = 0;
            if (c == 0) break;
        } else {
            return 0;
        }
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
        if (i >= 5) return 0; /* 端口输入最多五位，前导 0 允许 */
        v = v * 10 + (s[i] - '0');
        if (v > 65535) return 0;
    }
    if (v < 1) return 0;
    *out = v;
    return 1;
}
static void active_values(const ws_conf_t *c, char *aport, int pcap, char *abind, int bcap, int *restart_required) {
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
    return s_eq(k, "port") || s_eq(k, "bind") || s_eq(k, "wifi_mgmt") ||
           s_eq(k, "shell") || s_eq(k, "save_psk") ||
           s_eq(k, "auto_reconnect") || s_eq(k, "allow_sleep") ||
           s_eq(k, "autostart");
}
static const char *conf_key_value(const ws_conf_t *c, const char *key) {
    if (s_eq(key, "port")) return c->port;
    if (s_eq(key, "bind")) return c->bind;
    if (s_eq(key, "wifi_mgmt")) return c->wifi_mgmt ? "1" : "0";
    if (s_eq(key, "shell")) return c->shell ? "1" : "0";
    if (s_eq(key, "save_psk")) return c->save_psk ? "1" : "0";
    if (s_eq(key, "auto_reconnect")) return c->auto_reconnect ? "1" : "0";
    if (s_eq(key, "allow_sleep")) return c->allow_sleep ? "1" : "0";
    if (s_eq(key, "autostart")) return c->autostart ? "1" : "0";
    return "";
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
        jb_raw(j, ",\"wifi_mgmt\":"); jb_str(j, c.wifi_mgmt ? "1" : "0");
        jb_raw(j, ",\"shell\":"); jb_str(j, c.shell ? "1" : "0");
        jb_raw(j, ",\"save_psk\":"); jb_str(j, c.save_psk ? "1" : "0");
        jb_raw(j, ",\"auto_reconnect\":"); jb_str(j, c.auto_reconnect ? "1" : "0");
        jb_raw(j, ",\"allow_sleep\":"); jb_str(j, c.allow_sleep ? "1" : "0");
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
        } else {
            if (!((val[0] == '0' || val[0] == '1') && val[1] == 0)) {
                set_err_out(j, "invalid_value", err_msg_for("invalid_value"));
                *ec = 2;
                return;
            }
        }
        if (ws_lock("wifi_shell.lock", 60000) != 0) {
            set_err_out(j, "lock_timeout", err_msg_for("lock_timeout"));
            *ec = 1;
            return;
        }
        conf_load(&c);
        if (s_eq(key, "port")) copy_str(c.port, sizeof c.port, normp);
        else if (s_eq(key, "bind")) copy_str(c.bind, sizeof c.bind, val);
        else if (s_eq(key, "wifi_mgmt")) c.wifi_mgmt = val[0] - '0';
        else if (s_eq(key, "shell")) c.shell = val[0] - '0';
        else if (s_eq(key, "save_psk")) c.save_psk = val[0] - '0';
        else if (s_eq(key, "auto_reconnect")) c.auto_reconnect = val[0] - '0';
        else if (s_eq(key, "allow_sleep")) c.allow_sleep = val[0] - '0';
        else if (s_eq(key, "autostart")) c.autostart = val[0] - '0';
        rr = conf_save(&c);
        if (rr == 0 && s_eq(key, "wifi_mgmt") && !c.wifi_mgmt) {
            char derr[48];
            int stopped = 0;
            (void)wifi_op_down(derr, sizeof derr, &stopped);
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

    if (s_eq(argv[0], "restart")) {
        char res[32];
        int ok = 0, i;
        sc1(NR_unlink, (s32)WS_RESTART_RES);
        sc1(NR_unlink, (s32)WS_RESTART_REQ);
        if (write_atomic(WS_RESTART_REQ, "1", 1, 0644) != 0) {
            set_err_out(&j, "restart_failed", err_msg_for("restart_failed"));
            *exitcode = 1;
            return;
        }
        for (i = 0; i < 60; i++) {
            int n = read_file(WS_RESTART_RES, res, sizeof res);
            if (n > 0) {
                res[n] = 0;
                if (s_ncmp(res, "ok", 2)) { ok = 1; break; }
                if (s_ncmp(res, "err:", 4)) break;
            }
            sleep_ms(50);
        }
        sc1(NR_unlink, (s32)WS_RESTART_RES);
        if (ok) {
            ws_conf_t c;
            conf_load(&c);
            jb_raw(&j, "{\"ok\":true,\"restarted\":true,\"port\":"); jb_str(&j, c.port);
            jb_ch(&j, '}');
            *exitcode = 0;
        } else {
            set_err_out(&j, "restart_failed", err_msg_for("restart_failed"));
            *exitcode = 1;
        }
        return;
    }
    if (s_eq(argv[0], "scan") || s_eq(argv[0], "up") || s_eq(argv[0], "down") ||
        s_eq(argv[0], "disconnect") || s_eq(argv[0], "connect")) {
        ws_conf_t gc;
        conf_load(&gc);
        if (!gc.wifi_mgmt) {
            set_err_out(&j, "wifi_disabled", err_msg_for("wifi_disabled"));
            *exitcode = 1;
            return;
        }
    }
    if (s_eq(argv[0], "status")) {
        int cached = 0, i;
        for (i = 1; i < argc; i++) if (s_eq(argv[i], "--cached")) cached = 1;
        if (cached) {
            if (read_file(WS_ST_STATUS, g_snap_rd, sizeof g_snap_rd) <= 0) {
                set_err_out(&j, "no_snapshot", err_msg_for("no_snapshot"));
                *exitcode = 1;
                return;
            }
            jb_raw(&j, "{\"ok\":true,\"cached\":true,");
            jb_raw(&j, g_snap_rd[0] == '{' ? g_snap_rd + 1 : g_snap_rd);
            if (j.n > 0 && j.b[j.n - 1] != '}') jb_ch(&j, '}');
            *exitcode = 0;
            return;
        }
        {
            wifi_status_t st;
            u32 seq;
            wifi_collect_status(&st);
            seq = snap_update_status(&st);
            jb_raw(&j, "{\"ok\":true,\"seq\":"); jb_int(&j, (s32)seq);
            jb_raw(&j, ",\"wifi\":"); wifi_status_json(&j, &st);
            jb_ch(&j, '}');
            *exitcode = 0;
            return;
        }
    }
    if (s_eq(argv[0], "scan")) {
        char err[48];
        int rc, lk;
        u32 seq;
        err[0] = 0;
        lk = ws_lock("wifi_shell.lock", 60000);
        if (lk != 0) {
            copy_str(err, sizeof err, "lock_timeout");
            rc = -1;
        } else {
            rc = wifi_op_scan(g_scan_arr, sizeof g_scan_arr, err, sizeof err);
            ws_unlock("wifi_shell.lock");
        }
        if (rc != 0) {
            if (!err[0]) copy_str(err, sizeof err, "scan_failed");
            set_err_out(&j, err, err_msg_for(err));
            *exitcode = 1;
            return;
        }
        seq = snap_write_scan(g_scan_arr);
        jb_raw(&j, "{\"ok\":true,\"seq\":"); jb_int(&j, (s32)seq);
        jb_raw(&j, ",\"results\":"); jb_raw(&j, g_scan_arr);
        jb_ch(&j, '}');
        *exitcode = 0;
        return;
    }
    if (s_eq(argv[0], "up")) {
        char err[48];
        int rc, lk, started = 0;
        wifi_status_t st;
        u32 seq;
        err[0] = 0;
        lk = ws_lock("wifi_shell.lock", 60000);
        if (lk != 0) { copy_str(err, sizeof err, "lock_timeout"); rc = -1; }
        else {
            rc = wifi_op_up(err, sizeof err, &started);
            ws_unlock("wifi_shell.lock");
        }
        if (rc != 0) {
            if (!err[0]) copy_str(err, sizeof err, "up_failed");
            set_err_out(&j, err, err_msg_for(err));
            *exitcode = 1;
            return;
        }
        wifi_collect_status(&st);
        seq = snap_update_status(&st);
        jb_raw(&j, "{\"ok\":true,\"seq\":"); jb_int(&j, (s32)seq);
        jb_raw(&j, ",\"started\":"); jb_bool(&j, started);
        jb_raw(&j, ",\"wifi\":"); wifi_status_json(&j, &st);
        jb_ch(&j, '}');
        *exitcode = 0;
        return;
    }
    if (s_eq(argv[0], "down")) {
        char err[48];
        int lk, stopped = 0, rc;
        wifi_status_t st;
        u32 seq;
        err[0] = 0;
        lk = ws_lock("wifi_shell.lock", 60000);
        if (lk != 0) {
            set_err_out(&j, "lock_timeout", err_msg_for("lock_timeout"));
            *exitcode = 1;
            return;
        }
        rc = wifi_op_down(err, sizeof err, &stopped);
        ws_unlock("wifi_shell.lock");
        if (rc != 0) {
            if (!err[0]) copy_str(err, sizeof err, "down_failed");
            set_err_out(&j, err, err_msg_for(err));
            *exitcode = 1;
            return;
        }
        sc1(NR_unlink, (s32)WS_LASTSSID);
        wifi_collect_status(&st);
        seq = snap_update_status(&st);
        jb_raw(&j, "{\"ok\":true,\"seq\":"); jb_int(&j, (s32)seq);
        jb_raw(&j, ",\"stopped\":"); jb_bool(&j, stopped);
        jb_raw(&j, ",\"wifi\":"); wifi_status_json(&j, &st);
        jb_ch(&j, '}');
        *exitcode = 0;
        return;
    }
    if (s_eq(argv[0], "disconnect")) {
        char err[48];
        int lk, rc;
        wifi_status_t st;
        u32 seq;
        err[0] = 0;
        lk = ws_lock("wifi_shell.lock", 60000);
        if (lk != 0) {
            set_err_out(&j, "lock_timeout", err_msg_for("lock_timeout"));
            *exitcode = 1;
            return;
        }
        rc = wifi_op_disconnect(err, sizeof err);
        ws_unlock("wifi_shell.lock");
        if (rc != 0) {
            if (!err[0]) copy_str(err, sizeof err, "disconnect_failed");
            set_err_out(&j, err, err_msg_for(err));
            *exitcode = 1;
            return;
        }
        sc1(NR_unlink, (s32)WS_LASTSSID);
        wifi_collect_status(&st);
        seq = snap_update_status(&st);
        jb_raw(&j, "{\"ok\":true,\"seq\":"); jb_int(&j, (s32)seq);
        jb_raw(&j, ",\"wifi\":"); wifi_status_json(&j, &st);
        jb_ch(&j, '}');
        *exitcode = 0;
        return;
    }
    if (s_eq(argv[0], "connect")) {
        exec_connect(argc, argv, &j, exitcode);
        return;
    }
    if (s_eq(argv[0], "profiles")) {
        exec_profiles(argc, argv, &j, exitcode);
        return;
    }
    if (s_eq(argv[0], "config")) {
        exec_config(argc, argv, &j, exitcode);
        return;
    }
    set_err_out(&j, "unknown_command", "unknown wifi command");
    *exitcode = 2;
}

/* ---------------- async submission (CLI -> daemon loopback) ---------------- */
static int submit_to_daemon(const char *text, char *out, int cap) {
    int port = daemon_port();
    s32 fd;
    struct { u16 family, port; u32 addr; char pad[8]; } sa;
    char line[48], hdr[64];
    int o = 0, i = 0, n = s_len(text), m, got;
    if (daemon_pid() <= 0) return -1;
    fd = sc3(NR_socket, 2, 1, 0);
    if (fd < 0) return -1;
    memset(&sa, 0, sizeof sa);
    sa.family = 2;
    sa.port = (u16)(((port >> 8) & 0xff) | ((port & 0xff) << 8));
    sa.addr = 0x0100007F; /* 127.0.0.1 */
    if (sc3(NR_connect, fd, (s32)&sa, (s32)sizeof sa) < 0) {
        sc1(NR_close, fd);
        return -1;
    }
    line[o++] = 'W'; line[o++] = 'I'; line[o++] = 'F'; line[o++] = 'I'; line[o++] = ' ';
    o += u2s(line + o, (u32)n);
    line[o++] = '\n';
    send_all(fd, line, o);
    send_all(fd, text, n);
    for (;;) {
        char c;
        s32 k = sc3(NR_read, fd, (s32)&c, 1);
        if (k <= 0) { sc1(NR_close, fd); return -1; }
        if (c == '\n') break;
        if (i < (int)sizeof hdr - 1) hdr[i++] = c;
    }
    hdr[i] = 0;
    if (!s_pref(hdr, "OUT ")) { sc1(NR_close, fd); return -1; }
    m = parse_i(hdr + 4);
    if (m < 0) m = 0;
    if (m > cap - 1) m = cap - 1;
    got = recv_all(fd, out, m);
    out[got] = 0;
    sc1(NR_close, fd);
    return (got == m) ? 0 : -1;
}

/* ---------------- TCP WIFI frame + legacy handler ---------------- */
static void reply_wifi(s32 s, const char *text) {
    char *argv[16];
    int argc = split_args(text, argv, 16);
    int async = 0, i, k;
    jb_t j;
    for (i = 0; i < argc; i++) {
        if (s_eq(argv[i], "--async")) { async = 1; break; }
    }
    if (async) {
        char jobname[24], jt[2048];
        int ec = 0;
        for (k = i; k + 1 < argc; k++) argv[k] = argv[k + 1];
        argc--;
        if (argc < 1) {
            jb_init(&j, g_cmd_out, sizeof g_cmd_out);
            set_err_out(&j, "usage", "missing command");
            ec = 2;
        } else {
            map_job_name(argv, argc, jobname, sizeof jobname);
            join_args(jt, sizeof jt, argv, argc);
            snap_write_job(jobname, "queued", "", "");
            jb_init(&j, g_cmd_out, sizeof g_cmd_out);
            if (g_worker_fd < 0 || sc4(NR_send, g_worker_fd, (s32)jt, s_len(jt), 0) < 0) {
                set_err_out(&j, "enqueue_failed", err_msg_for("enqueue_failed"));
            } else {
                jb_raw(&j, "{\"ok\":true,\"job\":"); jb_str(&j, jobname); jb_ch(&j, '}');
            }
        }
    } else {
        int ec = 0;
        exec_sync(argc, argv, g_cmd_out, sizeof g_cmd_out, &ec);
    }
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
            if (i >= (int)sizeof line - 1) break;
            s32 c = sc3(NR_read, s, (s32)&line[i], 1);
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

/* ---------------- worker ---------------- */
static void worker_run_job(const char *text) {
    char *argv[16];
    char jobname[24];
    int argc = split_args(text, argv, 16);
    int ec = 0;
    if (argc < 1) return;
    map_job_name(argv, argc, jobname, sizeof jobname);
    snap_write_job(jobname, "running", "", "");
    {
        wifi_status_t st;
        wifi_collect_status(&st);
        snap_update_status(&st);
    }
    exec_sync(argc, argv, g_cmd_out, sizeof g_cmd_out, &ec);
    if (ec == 0) {
        snap_write_job(jobname, "done", "", "");
    } else {
        char erc[40], emsg[120];
        erc[0] = 0;
        emsg[0] = 0;
        json_get_str(g_cmd_out, "error", erc, sizeof erc);
        json_get_str(g_cmd_out, "message", emsg, sizeof emsg);
        snap_write_job(jobname, "error", erc, emsg);
    }
    {
        wifi_status_t st;
        wifi_collect_status(&st);
        snap_update_status(&st);
    }
}

static void worker_loop(int rfd) {
    static char buf[1024];
    {
        char pb[16];
        int n = u2s(pb, (u32)sc0(NR_getpid));
        write_atomic(WS_WPID, pb, n, 0644);
    }
    for (;;) {
        s32 n = sc4(NR_recv, rfd, (s32)buf, (s32)sizeof buf - 1, 0);
        if (n <= 0) break;
        buf[n] = 0;
        worker_run_job(buf);
    }
    sc1(NR_unlink, (s32)WS_WPID);
    sc1(NR_exit, 0);
}

/* ---------------- daemon core ---------------- */
static int parent_make_listener(int port, u32 bindaddr, s32 *out) {
    s32 l = sc3(NR_socket, 2, 1, 0);
    if (l < 0) return -1;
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
            sc1(NR_close, l);
            return -1;
        }
    }
    if (sc2(NR_listen, l, 8) != 0) {
        sc1(NR_close, l);
        return -1;
    }
    *out = l;
    return 0;
}

static void daemon_apply_restart(s32 *lp, int *pport, u32 *pbind) {
    ws_conf_t c;
    s32 nl = -1;
    int newport;
    u32 newbind = 0;
    conf_load(&c);
    newport = (int)parse_i(c.port);
    if (newport < 1 || newport > 65535) newport = *pport;
    if (!parse_ipv4(c.bind, &newbind)) newbind = *pbind;
    if (newport == *pport && newbind == *pbind) {
        (void)write_atomic(WS_RESTART_RES, "ok", 2, 0644);
        return;
    }
    if (newport != *pport) {
        if (parent_make_listener(newport, newbind, &nl) != 0) {
            (void)write_atomic(WS_RESTART_RES, "err:bind_failed", 15, 0644);
            return;
        }
        sc1(NR_close, *lp);
        *lp = nl;
    } else {
        sc1(NR_close, *lp);
        *lp = -1;
        if (parent_make_listener(newport, newbind, &nl) != 0) {
            if (parent_make_listener(*pport, *pbind, &nl) != 0) {
                (void)write_atomic(WS_RESTART_RES, "err:bind_failed", 15, 0644);
                return;
            }
            *lp = nl;
            (void)write_atomic(WS_RESTART_RES, "err:bind_failed", 15, 0644);
            return;
        }
        *lp = nl;
    }
    *pport = newport;
    *pbind = newbind;
    {
        char b[24];
        int n = u2s(b, (u32)newport);
        (void)write_atomic(WS_PORTFILE, b, n, 0644);
        (void)write_atomic(WS_BINDFILE, c.bind, s_len(c.bind), 0644);
    }
    (void)write_atomic(WS_RESTART_RES, "ok", 2, 0644);
}

static int daemon_job_busy(void) {
    char jb[1024];
    char stt[16];
    int n = read_file(WS_ST_JOB, jb, (int)sizeof jb - 1);
    if (n <= 0) return 0;
    jb[n] = 0;
    if (json_get_str(jb, "state", stt, sizeof stt) &&
        (s_eq(stt, "queued") || s_eq(stt, "running")))
        return 1;
    return 0;
}

static int daemon_send_connect_profile(const char *ssid) {
    char cmd[160];
    int i, o = 0;
    static const char pre[] = "connect --profile ";
    if (!ssid || !ssid[0] || g_worker_fd < 0) return 0;
    for (i = 0; pre[i] && o < (int)sizeof cmd - 2; i++) cmd[o++] = pre[i];
    for (i = 0; ssid[i] && o < (int)sizeof cmd - 3; i++) {
        char ch = ssid[i];
        if (ch == ' ' || ch == '\\' || ch == '\t' || ch == '\n' || ch == '\r')
            cmd[o++] = '\\';
        cmd[o++] = ch;
    }
    cmd[o] = 0;
    return sc4(NR_send, g_worker_fd, (s32)cmd, o, 0) >= 0;
}

/* 休眠握手：宿主 PM 钩子在 wlanResource_sus 前写 WS_PM_REQ 并等 WS_PM_ACK；
 * 这里停自有 supplicant/pump 后应答，保留 last_ssid。恢复后宿主清除
 * WS_PM_REQ，daemon 检测到后重连上次网络（最多 10 次）。 */
static void daemon_pm_tick(int *susp, char *rssid, u32 *retry_ms, int *tries) {
    u32 now = now_ms();
    if (!*susp) {
        if (exists(WS_PM_REQ)) {
            char ls[68];
            int n;
            int stopped = 0;
            char e[24];
            *susp = 1;
            rssid[0] = 0;
            *retry_ms = 0u;
            *tries = 0;
            n = read_file(WS_LASTSSID, ls, (int)sizeof ls - 1);
            if (n > 0) {
                while (n > 0 && (ls[n - 1] == '\n' || ls[n - 1] == '\r' ||
                                 ls[n - 1] == ' '))
                    n--;
                ls[n] = 0;
                if (ls[0]) copy_str(rssid, 68, ls);
            }
            e[0] = 0;
            wifi_op_suspend_stop(e, (int)sizeof e, &stopped);
            ws_log("pm", stopped ? "suspend stop supplicant" : "suspend idle");
            (void)write_atomic(WS_PM_ACK, "1", 1, 0644);
        }
        return;
    }
    if (!exists(WS_PM_REQ)) {
        *susp = 0;
        sc1(NR_unlink, (s32)WS_PM_ACK);
        if (rssid[0]) {
            *retry_ms = now;
            ws_log("pm", "resume reconnect");
        } else {
            ws_log("pm", "resumecd");
        }
        return;
    }
    if (rssid[0] && *tries < 10) {
        wifi_status_t st;
        if (*retry_ms != 0u && (u32)(now - *retry_ms) < 1000u) return;
        wifi_collect_status(&st);
        if (st.connected) {
            rssid[0] = 0;
            ws_log("pm", "resume connected");
            return;
        }
        if (daemon_job_busy()) return;
        if (daemon_send_connect_profile(rssid)) {
            (*tries)++;
            *retry_ms = now;
        }
        return;
    }
    if (rssid[0]) {
        rssid[0] = 0;
        ws_log("pm", "resume giveup");
    }
}

/* 后台默认不启动；一旦启动后若持续 60s 未连接 Wi-Fi（含启动即未连接/断线后），
 * 自动停自有 supplicant/pump + worker 并退出，避免后台常驻耗电。 */
#define WS_AUTO_OFF_MS 60000u

static void daemon_stop_worker(void) {
    s32 wp = read_int_file(WS_WPID);
    int i;
    if (wp <= 0 || wp == sc0(NR_getpid) || !proc_alive(wp)) return;
    sc2(NR_kill, wp, 15);
    for (i = 0; i < 10; i++) {
        if (!proc_alive(wp)) break;
        sleep_ms(100);
    }
    if (proc_alive(wp)) sc2(NR_kill, wp, 9);
}

static void daemon_auto_shutdown(void) {
    char serr[24];
    wifi_status_t st;
    serr[0] = 0;
    ws_log("watchdog", "wifi not connected 60s; auto shutdown");
    /* 仅停自有 supplicant/pump（保留 last_ssid），不碰外部/原生 supplicant */
    wifi_op_suspend_stop(serr, (int)sizeof serr, 0);
    daemon_stop_worker();
    sc1(NR_unlink, (s32)WS_PID);
    sc1(NR_unlink, (s32)WS_PORTFILE);
    sc1(NR_unlink, (s32)WS_BINDFILE);
    sc1(NR_unlink, (s32)WS_WPID);
    sc1(NR_unlink, (s32)WS_RESTART_REQ);
    sc1(NR_unlink, (s32)WS_RESTART_RES);
    sc1(NR_unlink, (s32)WS_PM_REQ);
    sc1(NR_unlink, (s32)WS_PM_ACK);
    wifi_collect_status(&st);
    snap_update_status(&st);
    snap_write_job("", "idle", "", "");
    sc1(NR_exit, 0);
}

/* 5s tick 调用：按 tick 计数（不依赖 wall clock，避免相机校时/对时跳变导致误关）。
 * 持续未连接满 12 tick（60s）返回 1；任务尚未收尾时先不打断（成功连接会清计数）。
 * autostart=1（开机自启/期望常驻后台）时豁免自动关闭，避免开机自启 60s 后失效。 */
static int daemon_auto_off_due(u32 *off_ticks, int pm_active, int autostart) {
    wifi_status_t st;
    if (autostart) {
        *off_ticks = 0u;
        return 0;
    }
    if (pm_active) {
        *off_ticks = 0u;
        return 0;
    }
    wifi_collect_status(&st);
    if (st.connected) {
        *off_ticks = 0u;
        return 0;
    }
    if (*off_ticks < 0xFFFFFFFFu) (*off_ticks)++;
    if (*off_ticks < (WS_AUTO_OFF_MS / 5000u)) return 0;
    if (daemon_job_busy()) return 0;
    return 1;
}

static void daemon_autoreconnect(u32 *last_try) {
    ws_conf_t c;
    char ls[68];
    char jb[1024];
    char stt[16];
    char cmd[160];
    wifi_status_t st;
    u32 now = now_ms();
    int n, i, o;
    conf_load(&c);
    if (!c.auto_reconnect || !c.wifi_mgmt) {
        *last_try = 0u;
        return;
    }
    if (*last_try != 0u && (u32)(now - *last_try) < 30000u)
        return;
    if (read_int_file(WS_EXT_SUP_PID) > 0)
        return;
    n = read_file(WS_LASTSSID, ls, (int)sizeof ls - 1);
    if (n <= 0)
        return;
    while (n > 0 && (ls[n - 1] == '\n' || ls[n - 1] == '\r' ||
                     ls[n - 1] == ' '))
        n--;
    ls[n] = 0;
    if (!ls[0])
        return;
    n = read_file(WS_ST_JOB, jb, (int)sizeof jb - 1);
    if (n > 0) {
        jb[n] = 0;
        if (json_get_str(jb, "state", stt, sizeof stt) &&
            (s_eq(stt, "queued") || s_eq(stt, "running")))
            return;
    }
    wifi_collect_status(&st);
    if (!st.present)
        return;
    if (st.connected) {
        *last_try = 0u;
        return;
    }
    o = 0;
    {
        static const char pre[] = "connect --profile ";
        for (i = 0; pre[i] && o < (int)sizeof cmd - 2; i++)
            cmd[o++] = pre[i];
    }
    for (i = 0; ls[i] && o < (int)sizeof cmd - 3; i++) {
        char ch = ls[i];
        if (ch == ' ' || ch == '\\' || ch == '\t' || ch == '\n' || ch == '\r')
            cmd[o++] = '\\';
        cmd[o++] = ch;
    }
    cmd[o] = 0;
    if (g_worker_fd >= 0 &&
        sc4(NR_send, g_worker_fd, (s32)cmd, o, 0) >= 0)
        *last_try = now;
}

static void daemon_run(int port_override, int ready_fd) {
    ws_conf_t c;
    int port;
    u32 bindaddr = 0;
    u32 off_ticks = 0u;
    s32 l;
    int wsv[2];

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

    /* worker process: owns all long-running jobs, serial */
    if (sc4(NR_socketpair, 1 /*AF_UNIX*/, 2 /*SOCK_DGRAM*/, 0, (s32)wsv) == 0) {
        s32 wp = sc0(NR_fork);
        if (wp == 0) {
            sc1(NR_close, wsv[0]);
            sc1(NR_close, l);
            if (ready_fd >= 0) sc1(NR_close, ready_fd);
            worker_loop(wsv[1]);
            sc1(NR_exit, 0);
        }
        sc1(NR_close, wsv[1]);
        g_worker_fd = wsv[0];
    } else {
        g_worker_fd = -1;
        ws_log("daemon", "worker socketpair fail");
    }

    /* 清理上次残留的休眠握手文件，避免启动即误判挂起 */
    sc1(NR_unlink, (s32)WS_PM_REQ);
    sc1(NR_unlink, (s32)WS_PM_ACK);

    snap_write_job("", "idle", "", "");
    {
        wifi_status_t st;
        wifi_collect_status(&st);
        snap_update_status(&st);
    }
    if (ready_fd >= 0) {
        char ok = '1';
        sc3(NR_write, ready_fd, (s32)&ok, 1);
        sc1(NR_close, ready_fd);
    }

    {
        u32 last_cfg_ms = now_ms();
        u32 ar_last_try = 0u;
        int pm_susp = 0;
        char pm_ssid[68];
        u32 pm_retry_ms = 0u;
        int pm_tries = 0;
        pm_ssid[0] = 0;
        for (;;) {
            s32 stw;
            s32 cl;
            struct { s32 fd; short events, revents; } pfd;
            char rb[16];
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
            if (read_file(WS_RESTART_REQ, rb, (int)sizeof rb) > 0) {
                sc1(NR_unlink, (s32)WS_RESTART_REQ);
                daemon_apply_restart(&l, &port, &bindaddr);
                if (l < 0)
                    goto fail;
            }
            daemon_pm_tick(&pm_susp, pm_ssid, &pm_retry_ms, &pm_tries);
            {
                u32 now = now_ms();
                if ((u32)(now - last_cfg_ms) >= 5000u) {
                    last_cfg_ms = now;
                    conf_load(&c); /* autostart 等配置可经 IPC 热改，无需重启 daemon */
                    if (!pm_susp && !pm_ssid[0])
                        daemon_autoreconnect(&ar_last_try);
                    if (daemon_auto_off_due(&off_ticks,
                                            pm_susp || pm_ssid[0] != 0,
                                            c.autostart))
                        daemon_auto_shutdown();
                }
            }
        }
    }

fail:
    sc1(NR_unlink, (s32)WS_PID);
    sc1(NR_unlink, (s32)WS_PORTFILE);
    sc1(NR_unlink, (s32)WS_BINDFILE);
    sc1(NR_unlink, (s32)WS_RESTART_REQ);
    sc1(NR_unlink, (s32)WS_RESTART_RES);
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
    s32 wp;
    int i;
    *stopped = 0;
    if (pid <= 0) {
        sc1(NR_unlink, (s32)WS_PID);
        sc1(NR_unlink, (s32)WS_PORTFILE);
        sc1(NR_unlink, (s32)WS_BINDFILE);
        sc1(NR_unlink, (s32)WS_WPID);
        return;
    }
    wp = read_int_file(WS_WPID);
    if (wp > 0 && wp != pid && proc_alive(wp)) {
        sc2(NR_kill, wp, 15);
        for (i = 0; i < 10; i++) {
            if (!proc_alive(wp)) break;
            sleep_ms(100);
        }
        if (proc_alive(wp)) sc2(NR_kill, wp, 9);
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
    sc1(NR_unlink, (s32)WS_WPID);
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
            set_err_out(&j, "already_running", "wifi_shell daemon is already running");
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
        int stopped = 0, susp = 0;
        char serr[24];
        serr[0] = 0;
        /* 停后端前先停自有 supplicant/pump（保留 last_ssid），避免遗留联网耗电 */
        wifi_op_suspend_stop(serr, (int)sizeof serr, &susp);
        do_stop(&stopped);
        jb_raw(&j, "{\"ok\":true,\"stopped\":"); jb_bool(&j, stopped);
        jb_raw(&j, ",\"supplicant\":"); jb_bool(&j, susp);
        jb_ch(&j, '}');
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
        if (read_file(WS_ST_STATUS, g_snap_rd, sizeof g_snap_rd) > 0) {
            seq = json_find_seq(g_snap_rd);
        }
        jb_raw(&j, "{\"ok\":true,\"daemon\":{\"running\":"); jb_bool(&j, pid > 0);
        jb_raw(&j, ",\"pid\":"); jb_int(&j, pid);
        jb_raw(&j, ",\"port\":"); jb_int(&j, port);
        jb_raw(&j, ",\"seq\":"); jb_int(&j, (s32)seq);
        jb_raw(&j, "}}");
        print_json(out);
        return 0;
    }
    if (s_eq(cmd, "version")) {
        jb_raw(&j, "{\"ok\":true,\"name\":\"wifi_shell\",\"version\":\"");
        jb_raw(&j, WS_VERSION);
        jb_raw(&j, "\",\"schema\":1,\"protocol\":1}");
        print_json(out);
        return 0;
    }
    return 2;
}

static int cli_exec_args(int argc, char **argv, int allow_async) {
    char out[512];
    int i, has_async = 0;
    if (allow_async) {
        for (i = 0; i < argc; i++) {
            if (s_eq(argv[i], "--async")) { has_async = 1; break; }
        }
    }
    if (has_async) {
        char text[2048];
        jb_t j;
        join_args(text, sizeof text, argv, argc);
        if (daemon_pid() <= 0) {
            jb_init(&j, out, sizeof out);
            set_err_out(&j, "daemon_not_running", err_msg_for("daemon_not_running"));
            print_json(out);
            return 1;
        }
        if (submit_to_daemon(text, g_cmd_out, sizeof g_cmd_out) != 0) {
            jb_init(&j, out, sizeof out);
            set_err_out(&j, "daemon_unreachable", err_msg_for("daemon_unreachable"));
            print_json(out);
            return 1;
        }
        print_json(g_cmd_out);
        return 0;
    }
    {
        int ec = 0;
        exec_sync(argc, argv, g_cmd_out, sizeof g_cmd_out, &ec);
        print_json(g_cmd_out);
        return ec;
    }
}

/* Diagnostic subcommands for isolating which syscall/query affects the live
 * Wi-Fi stack. They intentionally do not write snapshots unless asked. */
static int cli_diag(int argc, char **argv) {
    char out[2048];
    jb_t j;
    jb_init(&j, out, sizeof out);
    if (argc < 1) {
        set_err_out(&j, "usage", "diag sysfs|status|snap|wpa");
        print_json(out);
        return 2;
    }
    if (s_eq(argv[0], "sysfs") || s_eq(argv[0], "status")) {
        wifi_status_t st;
        wifi_collect_status_ex(&st, s_eq(argv[0], "status"));
        jb_raw(&j, "{\"ok\":true,\"diag\":"); jb_str(&j, argv[0]);
        jb_raw(&j, ",\"wifi\":"); wifi_status_json(&j, &st);
        jb_ch(&j, '}');
        print_json(out);
        return 0;
    }
    if (s_eq(argv[0], "snap")) {
        wifi_status_t st;
        u32 seq;
        wifi_collect_status(&st);
        seq = snap_update_status(&st);
        jb_raw(&j, "{\"ok\":true,\"diag\":\"snap\",\"seq\":"); jb_int(&j, (s32)seq);
        jb_raw(&j, ",\"wifi\":"); wifi_status_json(&j, &st);
        jb_ch(&j, '}');
        print_json(out);
        return 0;
    }
    if (s_eq(argv[0], "wpa")) {
        char rep[1024];
        if (wpa_cmd("STATUS", rep, sizeof rep, 1500) != 0) {
            set_err_out(&j, "wpa_unavailable", err_msg_for("wpa_unavailable"));
            print_json(out);
            return 1;
        }
        jb_raw(&j, "{\"ok\":true,\"diag\":\"wpa\",\"reply\":"); jb_str(&j, rep);
        jb_ch(&j, '}');
        print_json(out);
        return 0;
    }
    set_err_out(&j, "usage", "diag sysfs|status|snap|wpa");
    print_json(out);
    return 2;
}

int cmain(int argc, char **argv) {
    const char *cmd;
    if (argc < 2) {
        char out[192];
        jb_t j;
        jb_init(&j, out, sizeof out);
        set_err_out(&j, "usage", "wifi_shell start|run|stop|shutdown|restart|status|version|wifi|profiles|config|diag");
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
    if (s_eq(cmd, "wifi")) {
        int rc = cli_exec_args(argc - 2, argv + 2, 1);
        sc1(NR_exit, rc);
    }
    if (s_eq(cmd, "profiles")) {
        int rc = cli_exec_args(argc - 1, argv + 1, 1);
        sc1(NR_exit, rc);
    }
    if (s_eq(cmd, "config")) {
        int rc = cli_exec_args(argc - 1, argv + 1, 0);
        sc1(NR_exit, rc);
    }
    if (s_eq(cmd, "diag")) {
        int rc = cli_diag(argc - 2, argv + 2);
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
