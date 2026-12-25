/* wifi_shell 快照解析与命令投递（模块私有，经 FS/IPC 通用服务）。 */
#include "wifi_snap.h"

static uint32_t s_len(const char *s)
{
    uint32_t n = 0u;
    if (!s)
        return 0u;
    while (s[n])
        n++;
    return n;
}

static int s_eq(const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static int s_starts(const char *s, const char *pre)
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
        d[i] = 0u;
}

static void w_copy(char *dst, uint32_t cap, const char *src, uint32_t n)
{
    uint32_t o = 0u;
    if (!dst || !cap)
        return;
    if (src) {
        for (uint32_t i = 0; i < n && o + 1u < cap; i++)
            dst[o++] = src[i];
    }
    dst[o] = 0;
}

/* ---------------- 服务解析 ---------------- */
static const void *svc_vt_ok(const A7cUiService *s, uint32_t minv)
{
    /* 先判 NULL，再按 version/size 校验后才访问 vt（Phase 4 门禁静态核对）。 */
    if (!s || s->version < minv || s->reserved != 0u)
        return 0;
    if (s->size < (uint32_t)sizeof(A7cUiService))
        return 0;
    if (!s->vt)
        return 0;
    return s->vt;
}

int wifi_backend_open(WifiBackend *be)
{
    const A7cUiService *sfs;
    const A7cUiService *sfs2;
    const A7cUiService *sipc;
    const A7cUiService *smem;
    const A7cUiService *sproc;
    const A7cUiService *spm;
    if (!be)
        return 0;
    sfs = a7c_ui_service_get(A7C_UI_SVC_FS, 1u);
    if (sfs)
        be->fs = (const A7cUiFsVt *)svc_vt_ok(sfs, 1u);
    sfs2 = a7c_ui_service_get(A7C_UI_SVC_FS, 2u);
    if (sfs2)
        be->fs2 = (const A7cUiFsV2Vt *)svc_vt_ok(sfs2, 2u);
    sipc = a7c_ui_service_get(A7C_UI_SVC_IPC, 1u);
    if (sipc)
        be->ipc = (const A7cUiIpcVt *)svc_vt_ok(sipc, 1u);
    smem = a7c_ui_service_get(A7C_UI_SVC_MEM, 1u);
    if (smem)
        be->mem = (const A7cUiMemVt *)svc_vt_ok(smem, 1u);
    sproc = a7c_ui_service_get(A7C_UI_SVC_PROC, 1u);
    if (sproc)
        be->proc = (const A7cUiProcVt *)svc_vt_ok(sproc, 1u);
    spm = a7c_ui_service_get(A7C_UI_SVC_PM, 1u);
    if (spm)
        be->pm = (const A7cUiPmVt *)svc_vt_ok(spm, 1u);
    return (be->fs && be->ipc) ? 1 : 0;
}

/* ---------------- FS 分块读取（单次 ≤4 KB） ---------------- */
static int read_all(const A7cUiFsVt *fs, const char *path, char *buf,
                    uint32_t cap, int *out_n)
{
    if (!fs || !fs->read || !buf || cap < 2u)
        return 0;
    uint32_t total = 0u;
    while (total + 1u < cap) {
        uint32_t chunk = cap - 1u - total;
        if (chunk > A7C_UI_FS_MAX_READ)
            chunk = A7C_UI_FS_MAX_READ;
        uint32_t got = 0u;
        int32_t rc = fs->read(path, total, buf + total, chunk, &got);
        if (rc != A7C_UI_FS_OK)
            return 0;
        if (got > chunk)
            got = chunk;
        total += got;
        if (got < chunk)
            break;
    }
    buf[total] = 0;
    *out_n = (int)total;
    return total > 0u;
}

/* ---------------- JSON 有界解析（与 daemon schema=1 对应） ---------------- */
static const char *j_ws(const char *p, const char *end)
{
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
        p++;
    return p;
}

static const char *j_find_r(const char *s, const char *end, const char *key)
{
    uint32_t klen = s_len(key);
    if (!s || !end || !klen)
        return 0;
    while (s < end && *s) {
        if (*s == '"') {
            uint32_t i = 0u;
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
    uint32_t o = 0u;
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
                for (k = 0u; k < 4u && p < end && *p; k++)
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

static void parse_job_text(const char *buf, int n, A7cWifiSnap *out)
{
    const char *end = buf + n;
    int32_t v;
    if (j_int_r(buf, end, "seq", &v))
        out->job_seq = (uint32_t)v;
    j_str_r(buf, end, "name", out->job_name, (uint32_t)sizeof out->job_name);
    j_str_r(buf, end, "state", out->job_state, (uint32_t)sizeof out->job_state);
    j_str_r(buf, end, "error", out->job_error, (uint32_t)sizeof out->job_error);
}

int32_t wifi_backend_status(const WifiBackend *be, char *rd, uint32_t rcap,
                            A7cWifiSnap *out)
{
    if (!out)
        return A7C_WIFI_ERR_ARG;
    w_zero(out, (uint32_t)sizeof(*out));
    if (!be || !be->fs)
        return -1;
    int n = 0;
    if (!read_all(be->fs, "/tmp/wifi_shell/state/status", rd, rcap, &n))
        return -1;
    const char *end = rd + n;
    int32_t v;
    uint32_t bv = 0u;
    uint32_t running = 0u;
    int32_t dpid = 0;
    const char *daemon = j_find_r(rd, end, "daemon");
    const char *wifi = j_find_r(rd, end, "wifi");
    if (j_int_r(rd, end, "schema", &v))
        out->schema = (uint32_t)v;
    if (j_int_r(rd, end, "seq", &v))
        out->seq = (uint32_t)v;
    if (daemon) {
        j_bool_r(daemon, end, "running", &running);
        if (running && j_int_r(daemon, end, "pid", &dpid) && dpid > 0 &&
            be->proc && be->proc->alive) {
            if (be->proc->alive(dpid) != 1)
                running = 0u; /* 快照残留：daemon 已不在 */
        }
        if (running)
            out->flags |= A7C_WIFI_FLAG_ONLINE;
    }
    if (wifi) {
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
        j_str_r(wifi, end, "ssid", out->ssid, (uint32_t)sizeof out->ssid);
        j_str_r(wifi, end, "bssid", out->bssid, (uint32_t)sizeof out->bssid);
        j_str_r(wifi, end, "ip", out->ip, (uint32_t)sizeof out->ip);
        j_str_r(wifi, end, "gw", out->gw, (uint32_t)sizeof out->gw);
        j_str_r(wifi, end, "wpa_state", out->wpa_state,
                (uint32_t)sizeof out->wpa_state);
        j_str_r(wifi, end, "operstate", out->operstate,
                (uint32_t)sizeof out->operstate);
    }
    {
        const char *job = j_find_r(rd, end, "job");
        int have_jseq = 0;
        if (job) {
            j_str_r(job, end, "name", out->job_name,
                    (uint32_t)sizeof out->job_name);
            j_str_r(job, end, "state", out->job_state,
                    (uint32_t)sizeof out->job_state);
            j_str_r(job, end, "error", out->job_error,
                    (uint32_t)sizeof out->job_error);
            /* 新后端在 status.job 内附带 jseq（state/job 的 seq），可免读 job 文件；
             * 旧后端无 jseq 时回退读 state/job 保持兼容。 */
            if (j_int_r(job, end, "jseq", &v)) {
                out->job_seq = (uint32_t)v;
                have_jseq = 1;
            }
        }
        if (!have_jseq &&
            read_all(be->fs, "/tmp/wifi_shell/state/job", rd, rcap, &n))
            parse_job_text(rd, n, out);
    }
    return 0;
}

static int flags_secured(const char *flags)
{
    static const char *const k[] = {
        "WPA", "RSN", "SAE", "WEP", "WAPI", "802.1X",
    };
    for (uint32_t i = 0u; i < (uint32_t)(sizeof k / sizeof k[0]); i++) {
        const char *needle = k[i];
        uint32_t nl = s_len(needle);
        for (const char *p = flags; *p; p++) {
            uint32_t j = 0u;
            while (j < nl && p[j] == needle[j])
                j++;
            if (j == nl)
                return 1;
        }
    }
    return 0;
}

int32_t wifi_backend_scan(const WifiBackend *be, char *rd, uint32_t rcap,
                          A7cWifiScan *out)
{
    if (!out)
        return A7C_WIFI_ERR_ARG;
    w_zero(out, (uint32_t)sizeof(*out));
    if (!be || !be->fs)
        return -1;
    int n = 0;
    if (!read_all(be->fs, "/tmp/wifi_shell/state/scan", rd, rcap, &n))
        return -1;
    const char *end = rd + n;
    int32_t v;
    char sb[12];
    const char *res;
    const char *p;
    uint32_t count = 0u;
    w_copy(sb, (uint32_t)sizeof sb, "", 0u);
    if (j_int_r(rd, end, "schema", &v))
        out->schema = (uint32_t)v;
    if (j_int_r(rd, end, "seq", &v))
        out->seq = (uint32_t)v;
    if (j_str_r(rd, end, "state", sb, (uint32_t)sizeof sb) && s_eq(sb, "done"))
        out->state = 1u;
    res = j_find_r(rd, end, "results");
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
            j_str_r(p, oe, "ssid", ent->ssid, (uint32_t)sizeof ent->ssid);
            j_str_r(p, oe, "bssid", ent->bssid, (uint32_t)sizeof ent->bssid);
            if (j_int_r(p, oe, "freq", &iv))
                ent->freq = iv;
            if (j_int_r(p, oe, "signal", &iv))
                ent->signal = iv;
            w_copy(fbuf, (uint32_t)sizeof fbuf, "", 0u);
            j_str_r(p, oe, "flags", fbuf, (uint32_t)sizeof fbuf);
            if (flags_secured(fbuf))
                ent->flags |= A7C_WIFI_SCAN_SECURED;
            count++;
            p = oe + 1;
        }
    }
    out->count = count;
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
    uint32_t o = 0u;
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

static int line_token(const char *line, const char *end, const char *key,
                      const char **vs, const char **ve)
{
    uint32_t klen = s_len(key);
    const char *p = line;
    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t'))
            p++;
        if (p >= end)
            break;
        {
            uint32_t i = 0u;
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

int32_t wifi_backend_profiles(const WifiBackend *be, char *rd, uint32_t rcap,
                              A7cWifiProfiles *out)
{
    if (!out)
        return A7C_WIFI_ERR_ARG;
    w_zero(out, (uint32_t)sizeof(*out));
    if (!be || !be->fs)
        return 0;
    int n = 0;
    if (!read_all(be->fs, "/tmp/wifi_shell/profiles.conf", rd, rcap, &n))
        return 0;
    const char *p = rd;
    const char *end = rd + n;
    uint32_t count = 0u;
    while (p < end && *p && count < A7C_WIFI_MAX_PROFILES) {
        const char *e = p;
        while (e < end && *e && *e != '\n')
            e++;
        if (e > p) {
            const char *vs = 0, *ve = 0;
            if (line_token(p, e, "ssid_hex", &vs, &ve) && ve > vs) {
                A7cWifiProfile *it = &out->items[count];
                int dl = hex_decode_bounded(vs, ve, it->ssid,
                                            (uint32_t)sizeof it->ssid);
                if (dl > 0) {
                    const char *ps = 0, *pe = 0;
                    const char *ks = 0, *ke = 0;
                    it->has_psk =
                        (line_token(p, e, "psk_hex", &ps, &pe) &&
                         pe > ps) ? 1u : 0u;
                    if (line_token(p, e, "key_mgmt", &ks, &ke) && ke > ks) {
                        w_copy(it->key_mgmt, (uint32_t)sizeof it->key_mgmt,
                               ks, (uint32_t)(ke - ks));
                    } else {
                        const char *km = it->has_psk ? "WPA-PSK" : "NONE";
                        w_copy(it->key_mgmt, (uint32_t)sizeof it->key_mgmt,
                               km, s_len(km));
                    }
                    count++;
                }
            }
        }
        p = (e < end && *e) ? e + 1 : e;
    }
    out->count = count;
    return 0;
}

/* ---------------- wifi_shell.conf / 活动端口与绑定位 ---------------- */
static void trim_line(char *s)
{
    uint32_t n = s_len(s);
    while (n > 0u && (s[n - 1u] == '\n' || s[n - 1u] == '\r' ||
                      s[n - 1u] == ' ' || s[n - 1u] == '\t'))
        n--;
    s[n] = 0;
}

static int token_between(const char *line, const char *end, const char *key,
                         const char **vs, const char **ve)
{
    uint32_t klen = s_len(key);
    const char *p = line;
    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t'))
            p++;
        if (p + klen < end && s_starts(p, key) && p[klen] == '=') {
            const char *v = p + klen + 1u;
            const char *e = v;
            while (e < end && *e != ' ' && *e != '\t' && *e != '\r' &&
                   *e != '\n')
                e++;
            *vs = v;
            *ve = e;
            return 1;
        }
        while (p < end && *p != ' ' && *p != '\t')
            p++;
    }
    return 0;
}

int32_t wifi_backend_config(const WifiBackend *be, char *rd, uint32_t rcap,
                            A7cWifiConf *out)
{
    int n;
    const char *p;
    const char *end;
    if (!out)
        return A7C_WIFI_ERR_ARG;
    w_zero(out, (uint32_t)sizeof(*out));
    w_copy(out->port, (uint32_t)sizeof out->port, "7778", 4u);
    w_copy(out->bind, (uint32_t)sizeof out->bind, "0.0.0.0", 7u);
    out->wifi_mgmt = 1u;
    out->shell = 1u;
    out->save_psk = 1u;
    out->auto_reconnect = 0u;
    out->allow_sleep = 1u;
    out->autostart = 0u;
    if (!be || !be->fs)
        return 0;
    if (read_all(be->fs, "/tmp/wifi_shell/wifi_shell.conf", rd, rcap, &n)) {
        p = rd;
        end = rd + n;
        while (p < end && *p) {
            const char *e = p;
            const char *vs = 0;
            const char *ve = 0;
            while (e < end && *e != '\n')
                e++;
            if (token_between(p, e, "port", &vs, &ve) && ve > vs) {
                uint32_t l = (uint32_t)(ve - vs);
                if (l > 0u && l < (uint32_t)sizeof out->port)
                    w_copy(out->port, (uint32_t)sizeof out->port, vs, l);
            }
            if (token_between(p, e, "bind", &vs, &ve) && ve > vs) {
                uint32_t l = (uint32_t)(ve - vs);
                if (l > 0u && l < (uint32_t)sizeof out->bind)
                    w_copy(out->bind, (uint32_t)sizeof out->bind, vs, l);
            }
            if (token_between(p, e, "wifi_mgmt", &vs, &ve) && ve > vs)
                out->wifi_mgmt = (*vs == '1') ? 1u : 0u;
            if (token_between(p, e, "shell", &vs, &ve) && ve > vs)
                out->shell = (*vs == '1') ? 1u : 0u;
            if (token_between(p, e, "save_psk", &vs, &ve) && ve > vs)
                out->save_psk = (*vs == '1') ? 1u : 0u;
            if (token_between(p, e, "auto_reconnect", &vs, &ve) && ve > vs)
                out->auto_reconnect = (*vs == '1') ? 1u : 0u;
            if (token_between(p, e, "allow_sleep", &vs, &ve) && ve > vs)
                out->allow_sleep = (*vs == '1') ? 1u : 0u;
            if (token_between(p, e, "autostart", &vs, &ve) && ve > vs)
                out->autostart = (*vs == '1') ? 1u : 0u;
            p = (e < end && *e) ? e + 1u : e;
        }
    }
    if (read_all(be->fs, "/tmp/wifi_shell/wifi_shell.port", rd, rcap, &n)) {
        char tmp[16];
        uint32_t l = (uint32_t)n;
        if (l >= (uint32_t)sizeof tmp)
            l = (uint32_t)sizeof tmp - 1u;
        w_copy(tmp, (uint32_t)sizeof tmp, rd, l);
        trim_line(tmp);
        if (tmp[0]) {
            w_copy(out->active_port, (uint32_t)sizeof out->active_port,
                   tmp, l);
            out->has_active = 1u;
        }
    }
    if (read_all(be->fs, "/tmp/wifi_shell/wifi_shell.bind", rd, rcap, &n)) {
        char tmp[28];
        uint32_t l = (uint32_t)n;
        if (l >= (uint32_t)sizeof tmp)
            l = (uint32_t)sizeof tmp - 1u;
        w_copy(tmp, (uint32_t)sizeof tmp, rd, l);
        trim_line(tmp);
        if (tmp[0])
            w_copy(out->active_bind, (uint32_t)sizeof out->active_bind,
                   tmp, l);
    }
    if (out->has_active && !out->active_bind[0])
        w_copy(out->active_bind, (uint32_t)sizeof out->active_bind,
               "0.0.0.0", 7u);
    return 0;
}

/* ---------------- 异步命令（IPC 通道 WIFI，非阻塞） ---------------- */
static char *conf_app(char *p, const char *key, const char *val)
{
    while (key && *key)
        *p++ = *key++;
    *p++ = '=';
    while (val && *val)
        *p++ = *val++;
    *p++ = '\n';
    return p;
}

static char *conf_appb(char *p, const char *key, uint32_t on)
{
    while (key && *key)
        *p++ = *key++;
    *p++ = '=';
    *p++ = on ? '1' : '0';
    *p++ = '\n';
    return p;
}

int wifi_backend_write_conf(const WifiBackend *be, char *buf, uint32_t cap,
                            const A7cWifiConf *c, uint32_t autostart)
{
    char *p;
    uint32_t len;
    const char *path = "/tmp/wifi_shell/wifi_shell.conf";
    const char *tmp = "/tmp/wifi_shell/wifi_shell.conf.tmp";
    int n = 0;
    int patched = 0;
    if (!be || !be->fs2 || !be->fs2->write || !be->fs2->mkdir || !buf ||
        !c || cap < 192u)
        return 0;
    /* 已有配置：只改 autostart 行的值（缺失则追加），保留其它键/注释/顺序。 */
    if (be->fs && read_all(be->fs, path, buf, cap, &n) && n > 0) {
        char *line = buf;
        char *end = buf + n;
        while (line < end && *line) {
            char *e = line;
            while (e < end && *e && *e != '\n')
                e++;
            if (e - line >= 10 && s_starts(line, "autostart=")) {
                line[10] = autostart ? '1' : '0';
                patched = 1;
            }
            line = (e < end && *e) ? e + 1 : e;
        }
        len = (uint32_t)n;
        if (!patched) {
            static const char tail[] = "autostart=0\n";
            if (len + (uint32_t)sizeof tail > cap)
                return 0;
            if (len > 0u && buf[len - 1u] != '\n')
                buf[len++] = '\n';
            for (uint32_t i = 0u; i < (uint32_t)sizeof tail - 1u; i++)
                buf[len++] = tail[i];
            buf[len - 2u] = autostart ? '1' : '0';
        }
        buf[len] = 0;
    } else {
        /* 配置文件不存在：按已知键值生成默认配置。 */
        p = buf;
        p = conf_app(p, "port", c->port);
        p = conf_app(p, "bind", c->bind);
        p = conf_appb(p, "wifi_mgmt", c->wifi_mgmt);
        p = conf_appb(p, "shell", c->shell);
        p = conf_appb(p, "save_psk", c->save_psk);
        p = conf_appb(p, "auto_reconnect", c->auto_reconnect);
        p = conf_appb(p, "allow_sleep", c->allow_sleep);
        p = conf_appb(p, "autostart", autostart);
        len = (uint32_t)(p - buf);
        if (len >= cap)
            return 0;
    }
    (void)be->fs2->mkdir("/tmp/wifi_shell");
    (void)be->fs2->mkdir("/tmp/wifi_shell/state");
    if (be->fs2->replace &&
        be->fs2->replace(path, tmp, buf, len) == A7C_UI_FS_OK) {
        /* ok */
    } else if (be->fs2->write(path, buf, len) != A7C_UI_FS_OK) {
        return 0;
    }
    if (be->fs2->sync_dir)
        (void)be->fs2->sync_dir("/tmp/wifi_shell");
    return 1;
}

int32_t wifi_backend_cmd(const WifiBackend *be, const char *cmd)
{
    if (!be || !be->ipc || !be->ipc->send)
        return A7C_WIFI_ERR_DAEMON;
    if (!cmd)
        return A7C_WIFI_ERR_ARG;
    uint32_t n = s_len(cmd);
    if (n == 0u || n > A7C_UI_IPC_MAX_REQ)
        return A7C_WIFI_ERR_ARG;
    int32_t rc = be->ipc->send(A7C_UI_IPC_CH_WIFI, cmd, n);
    if (rc == A7C_UI_IPC_OK)
        return A7C_WIFI_OK;
    if (rc == A7C_UI_IPC_ERR_ARG)
        return A7C_WIFI_ERR_ARG;
    if (rc == A7C_UI_IPC_ERR_DOWN)
        return A7C_WIFI_ERR_DAEMON;
    return A7C_WIFI_ERR_REJECT;
}

void wifi_backend_poll(const WifiBackend *be)
{
    char reply[256];
    uint32_t got = 0u;
    if (!be || !be->ipc || !be->ipc->poll)
        return;
    (void)be->ipc->poll(A7C_UI_IPC_CH_WIFI, reply, (uint32_t)sizeof reply,
                        &got);
}
