/* LUTMGR Wi-Fi 网页管理（临时 HTTP/JSON 服务）。
 *
 * 生命周期：由 PHONELINK「手机直连」会话开启后监听 7790，FRAME_PUMP 每帧非阻塞
 * 推进；会话停止/空闲超时/重启即停（不常驻）。只访问 SD：
 *   B:/7CM/LUTS/  读/写/删 LUT 包
 *   B:/7CM/WEB/   只读固定白名单 INDEX.HTM / APP.JS / STYLE.CSS；
 *                 CONFIG.TXT 读写 6 位静态口令（首次生成落盘，手动刷新更新）
 * 唯一触达 /setting/a7c 的路径是删除活动包时复用 mgr_delete 语义。
 * 网络能力经通用 Host 服务 A7C_UI_SVC_NET（非阻塞 socket 原语），模块不直接做 I/O。
 */
#include <stdint.h>
#include <stddef.h>
#include "phonelink_internal.h"
#include "look_bundle.h"

typedef uint8_t u8;
typedef uint32_t u32;
typedef int32_t i32;

#define LW_DIR_LUTS "B:/7CM/LUTS"
#define LW_DIR_WEB  "B:/7CM/WEB"
#define LW_TOKEN_FILE "B:/7CM/WEB/CONFIG.TXT"
#define LW_WEB_INDEX "INDEX.HTM"
#define LW_WEB_APP   "APP.JS"
#define LW_WEB_CSS   "STYLE.CSS"

#define LW_MAX_BODY    65536u
#define LW_HDR_CAP     4096u
#define LW_OUT_CAP     4096u
#define LW_WORK_BYTES  (LW_MAX_BODY + LW_HDR_CAP + LW_OUT_CAP)
#define LW_BODY_START  512u /* 完整响应体在 out 中的起始偏移（头 ≤512） */
#define LW_MAX_PACKS   24u
#define LW_MAX_ENTRIES 32u
#define LW_BODY_CHUNK  8192u
#define LW_IDLE_MS     15000u
#define LW_TOKEN_LEN   6u
#define LW_AUTH_MAX_FAIL 5u
#define LW_AUTH_COOLDOWN_MS 10000u

/* HTTP 方法 */
enum { M_BAD = 0, M_GET, M_PUT, M_DELETE, M_OPTIONS };
/* 连接状态 */
enum { CS_LISTEN = 0, CS_REQ, CS_BODY, CS_SEND };
/* 生成器类型 */
enum { GK_NONE = 0, GK_PACK_LIST, GK_PACK_ONE };

#define LW_CORS \
    "Access-Control-Allow-Origin: *\r\n" \
    "Access-Control-Allow-Headers: X-Cam-Token, Content-Type\r\n" \
    "Access-Control-Allow-Methods: GET, PUT, DELETE, OPTIONS\r\n" \
    "Access-Control-Max-Age: 600\r\n"

typedef struct {
    char file[64]; /* SD 目录中的实际文件名（保留大小写） */
    u32 size;
} LwPackEnt;

typedef struct {
    u8 *ws;
    u8 *hdr;
    u8 *out;

    i32 lfd;
    i32 fd;
    u32 active;
    u32 cstate;
    u32 last_ms;
    u32 last_ip_ms;
    u32 last_act_ms; /* 最近一次连接/请求活动时间，供 PHONELINK 会话续期 */
    char ip[16];
    char token[10];

    /* 请求解析 */
    u32 hdr_len;
    u32 hdr_end;
    u32 method;
    u32 content_len;
    u32 body_got;
    u32 overwrite;
    u32 te_flag;
    char path[256];
    char req_token[16];
    char put_name[60];

    /* 整段直发（静态资源体） */
    u32 wb_len;
    u32 wb_sent;

    /* 输出缓冲 */
    u32 out_len;
    u32 out_pos;

    /* JSON 生成器 */
    u32 gk;
    u32 ph;
    u32 pi;
    u32 pph;
    u32 plook;
    u32 pobj_done;
    u32 gen_done;
    u32 gen_wrap;
    u32 gen_overwritten;
    u32 budget;

    /* 当前包元数据/状态 */
    u32 po_valid;
    u32 po_version;
    u32 po_count;
    u32 po_size;
    u32 po_stride;
    u32 po_active;
    const char *po_err;
    char po_name[60];

    char active_name[64];
    u32 truncated;
    u32 npacks;
    LwPackEnt packs[LW_MAX_PACKS];
    ZvcBundleMeta meta;

    u32 auth_fail;
    u32 auth_block_until;
} LwCtx;

static LwCtx g_lw;
static A7cUiSdEnt g_dents[LW_MAX_ENTRIES];
static const A7cUiNetVt *g_net;
static const A7cUiTimeVt *g_time;
static const A7cUiFsV2Vt *g_fs;
static const A7cUiSdVt *g_sd;
static const A7cUiMemVt *g_mem;
static u32 g_rng = 0x2545F491u;
static u32 g_dirty;
static char g_saved_token[10];
static u32 g_saved_token_valid;


/* ---------------- 基础工具 ---------------- */
static void lw_zero(void *dst, u32 n)
{
    u8 *d = (u8 *)dst;
    for (u32 i = 0; i < n; i++)
        d[i] = 0;
}

static void lw_copy(char *dst, u32 cap, const char *src)
{
    u32 i = 0u;
    if (!dst || !cap)
        return;
    if (src) {
        while (src[i] && i + 1u < cap) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = 0;
}

static u32 lw_len(const char *s)
{
    u32 n = 0u;
    while (s && s[n])
        n++;
    return n;
}

static int lw_eq(const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static char lw_lc(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static int lw_ci_eq(const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    while (*a && *b) {
        if (lw_lc(*a) != lw_lc(*b))
            return 0;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static int lw_ci_eqn2(const char *a, const char *b, u32 n)
{
    for (u32 i = 0; i < n; i++)
        if (lw_lc(a[i]) != lw_lc(b[i]))
            return 0;
    return 1;
}

static int lw_pref(const char *s, const char *p)
{
    while (*p) {
        if (*s++ != *p++)
            return 0;
    }
    return 1;
}

static int lw_eqn(const u8 *p, u32 n, const char *lit)
{
    u32 i = 0u;
    for (; i < n && lit[i]; i++)
        if (p[i] != (u8)lit[i])
            return 0;
    return i == n && lit[i] == 0;
}

static int lw_ci_eqn(const u8 *p, u32 n, const char *lit)
{
    u32 i = 0u;
    for (; i < n && lit[i]; i++)
        if (lw_lc((char)p[i]) != lw_lc(lit[i]))
            return 0;
    return i == n && lit[i] == 0;
}

static int lw_ci_cmp(const char *a, const char *b)
{
    while (*a && *b) {
        char x = lw_lc(*a), y = lw_lc(*b);
        if (x != y)
            return x < y ? -1 : 1;
        a++;
        b++;
    }
    if (*a)
        return 1;
    if (*b)
        return -1;
    return 0;
}

/* 路径拼接：dir + '/' + name（name 可 NULL）。 */
static int lw_join(char *dst, u32 cap, const char *dir, const char *name)
{
    u32 n = 0u;
    u32 dl = lw_len(dir);
    for (u32 i = 0; i < dl; i++) {
        if (n + 1u >= cap)
            return -1;
        dst[n++] = dir[i];
    }
    if (name) {
        if (n + 1u >= cap)
            return -1;
        dst[n++] = '/';
        u32 i = 0u;
        while (name[i]) {
            if (n + 1u >= cap)
                return -1;
            dst[n++] = name[i++];
        }
    }
    dst[n] = 0;
    return 0;
}

/* ---------------- 输出缓冲写入（LwW） ---------------- */
typedef struct {
    u8 *p;
    u32 n;
    u32 cap;
} LwW;

static void w_init(LwW *w, u8 *p, u32 cap)
{
    w->p = p;
    w->n = 0u;
    w->cap = cap;
}

static void w_c(LwW *w, char ch)
{
    if (w->n < w->cap)
        w->p[w->n++] = (u8)ch;
}

static void w_s(LwW *w, const char *s)
{
    while (s && *s)
        w_c(w, *s++);
}

static void w_u(LwW *w, u32 v)
{
    char t[12];
    u32 n = 0u;
    if (!v)
        t[n++] = '0';
    while (v) {
        t[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n)
        w_c(w, t[--n]);
}

static void w_i(LwW *w, i32 v)
{
    if (v < 0) {
        w_c(w, '-');
        w_u(w, (u32)(-v));
    } else {
        w_u(w, (u32)v);
    }
}

static void w_esc(LwW *w, const char *s)
{
    static const char hex[] = "0123456789abcdef";
    while (s && *s) {
        u8 ch = (u8)*s++;
        if (ch == '"' || ch == '\\') {
            w_c(w, '\\');
            w_c(w, (char)ch);
        } else if (ch < 0x20u) {
            w_s(w, "\\u00");
            w_c(w, hex[ch >> 4]);
            w_c(w, hex[ch & 15u]);
        } else {
            w_c(w, (char)ch);
        }
    }
}

static void w_hex8(LwW *w, u32 v)
{
    static const char hex[] = "0123456789abcdef";
    for (int shift = 28; shift >= 0; shift -= 4)
        w_c(w, hex[(v >> shift) & 15u]);
}

static u32 lw_ob_free(const LwCtx *c)
{
    return c->out_len < LW_OUT_CAP ? LW_OUT_CAP - c->out_len : 0u;
}

/* ---------------- 时间/随机 ---------------- */
static u32 lw_now(void)
{
    return g_time ? g_time->uptime_ms() : 0u;
}

static u32 lw_rng_next(void)
{
    u32 x = g_rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_rng = x;
    return x;
}

/* 生成 6 位口令（内存态）；持久化由 lw_token_save_sd 写入 SD CONFIG.TXT。 */
static void lw_token_make(void)
{
    static const char alpha[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    u32 now = lw_now();
    u32 seed = now * 2654435761u;
    seed ^= (u32)(uintptr_t)&g_lw * 2246822519u;
    if (g_time && g_time->wall_epoch_s)
        seed ^= g_time->wall_epoch_s() * 3266489917u;
    g_rng ^= seed;
    char tmp[LW_TOKEN_LEN + 1u];
    for (u32 attempt = 0u; attempt < 4u; attempt++) {
        for (u32 i = 0u; i < LW_TOKEN_LEN; i++)
            tmp[i] = alpha[lw_rng_next() & 31u];
        tmp[LW_TOKEN_LEN] = 0;
        if (!g_saved_token_valid || !lw_eq(tmp, g_saved_token))
            break;
        seed = seed * 1664525u + 1013904223u;
        g_rng ^= seed;
    }
    for (u32 i = 0u; i <= LW_TOKEN_LEN; i++)
        g_saved_token[i] = tmp[i];
    g_saved_token_valid = 1u;
}

static int lw_token_char(char c, char *up)
{
    if (c >= 'a' && c <= 'z')
        c = (char)(c - 'a' + 'A');
    if (c >= 'A' && c <= 'Z') {
        if (c == 'I' || c == 'O')
            return 0;
        *up = c;
        return 1;
    }
    if (c >= '2' && c <= '9') {
        *up = c;
        return 1;
    }
    return 0;
}

/* 解析 CFG 文本：支持 `token=XXXXXX` 或裸 `XXXXXX`，忽略空白/其它字符。 */
static int lw_token_parse(const char *buf, u32 len, char out[LW_TOKEN_LEN + 1u])
{
    u32 run = 0u;
    char tmp[LW_TOKEN_LEN + 1u];
    for (u32 i = 0u; i < len; i++) {
        char up;
        if (lw_token_char(buf[i], &up)) {
            if (run < LW_TOKEN_LEN)
                tmp[run] = up;
            run++;
        } else {
            if (run == LW_TOKEN_LEN) {
                for (u32 k = 0u; k < LW_TOKEN_LEN; k++)
                    out[k] = tmp[k];
                out[LW_TOKEN_LEN] = 0;
                return 1;
            }
            run = 0u;
        }
    }
    if (run == LW_TOKEN_LEN) {
        for (u32 k = 0u; k < LW_TOKEN_LEN; k++)
            out[k] = tmp[k];
        out[LW_TOKEN_LEN] = 0;
        return 1;
    }
    return 0;
}

static int lw_token_load_sd(void)
{
    if (!g_sd || !g_sd->mounted || !g_sd->mounted() || !g_sd->read)
        return 0;
    char buf[96];
    u32 got = 0u;
    i32 rc = g_sd->read(LW_TOKEN_FILE, 0u, buf, (u32)sizeof(buf), &got);
    if (rc != A7C_UI_SD_OK || got == 0u || got > (u32)sizeof(buf))
        return 0;
    char tok[LW_TOKEN_LEN + 1u];
    if (!lw_token_parse(buf, got, tok))
        return 0;
    for (u32 i = 0u; i < LW_TOKEN_LEN; i++)
        g_saved_token[i] = tok[i];
    g_saved_token[LW_TOKEN_LEN] = 0;
    g_saved_token_valid = 1u;
    return 1;
}

static int lw_token_save_sd(void)
{
    if (!g_sd || !g_sd->mounted || !g_sd->mounted() || !g_sd->write)
        return 0;
    char buf[24];
    char *p = buf;
    *p++ = 't';
    *p++ = 'o';
    *p++ = 'k';
    *p++ = 'e';
    *p++ = 'n';
    *p++ = '=';
    for (u32 i = 0u; i < LW_TOKEN_LEN; i++) {
        if (!g_saved_token[i])
            return 0;
        *p++ = g_saved_token[i];
    }
    *p++ = '\n';
    u32 len = (u32)(p - buf);
    if (g_sd->write(LW_TOKEN_FILE, buf, len) != A7C_UI_SD_OK)
        return 0;
    if (!g_sd->read)
        return 0;
    char chk[24];
    u32 got = 0u;
    if (g_sd->read(LW_TOKEN_FILE, 0u, chk, (u32)sizeof(chk), &got) != A7C_UI_SD_OK ||
        got != len)
        return 0;
    for (u32 i = 0u; i < len; i++)
        if (chk[i] != buf[i])
            return 0;
    return 1;
}

/* ---------------- HTTP 响应拼装 ---------------- */
static const char *lw_reason(u32 st)
{
    switch (st) {
    case 200: return "OK";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 404: return "Not Found";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 422: return "Unprocessable Entity";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    default: return "Error";
    }
}

/* 生成响应头（含 Content-Length）。 */
static u32 lw_build_head(LwW *w, u32 st, const char *ctype, u32 blen, int cors)
{
    w_s(w, "HTTP/1.1 ");
    w_u(w, st);
    w_c(w, ' ');
    w_s(w, lw_reason(st));
    w_s(w, "\r\nContent-Type: ");
    w_s(w, ctype);
    w_s(w, "\r\nContent-Length: ");
    w_u(w, blen);
    w_s(w, "\r\nConnection: close\r\nCache-Control: no-cache\r\n");
    if (cors)
        w_s(w, LW_CORS);
    w_s(w, "\r\n");
    return w->n;
}

/* 生成无 Content-Length 的头（连接关闭定界，用于流式 JSON）。 */
static u32 lw_build_head_nolen(LwW *w, u32 st, const char *ctype, int cors)
{
    w_s(w, "HTTP/1.1 ");
    w_u(w, st);
    w_c(w, ' ');
    w_s(w, lw_reason(st));
    w_s(w, "\r\nContent-Type: ");
    w_s(w, ctype);
    w_s(w, "\r\nConnection: close\r\nCache-Control: no-cache\r\n");
    if (cors)
        w_s(w, LW_CORS);
    w_s(w, "\r\n");
    return w->n;
}

/* 完整响应：调用方已把 body 写在 out[LW_BODY_START..] 共 blen 字节。 */
static void lw_resp_finish(LwCtx *c, u32 st, const char *ctype, u32 blen, int cors)
{
    if (blen > LW_OUT_CAP - LW_BODY_START)
        blen = LW_OUT_CAP - LW_BODY_START;
    LwW hw;
    w_init(&hw, c->out, LW_BODY_START);
    u32 hlen = lw_build_head(&hw, st, ctype, blen, cors);
    if (hlen < LW_BODY_START && blen) {
        for (u32 i = blen; i > 0u; i--)
            c->out[hlen + i - 1u] = c->out[LW_BODY_START + i - 1u];
    }
    c->out_len = hlen + blen;
    c->out_pos = 0u;
    c->wb_len = 0u;
    c->wb_sent = 0u;
    c->gk = GK_NONE;
    c->gen_done = 1u;
    c->cstate = CS_SEND;
}

static void lw_err(LwCtx *c, u32 st, const char *code, const char *msg)
{
    LwW w;
    w_init(&w, c->out + LW_BODY_START, LW_OUT_CAP - LW_BODY_START);
    w_s(&w, "{\"ok\":false,\"error\":\"");
    w_esc(&w, code);
    w_s(&w, "\",\"message\":\"");
    w_esc(&w, msg);
    w_s(&w, "\"}");
    lw_resp_finish(c, st, "application/json; charset=utf-8", w.n, 1);
}

static void lw_resp_204(LwCtx *c, int cors)
{
    lw_resp_finish(c, 204, "application/json; charset=utf-8", 0u, cors);
}

/* ---------------- 关闭连接 ---------------- */
static void lw_close_conn(LwCtx *c)
{
    if (g_net && g_net->close_fd && c->fd >= 0)
        (void)g_net->close_fd(c->fd);
    c->fd = -1;
    c->cstate = CS_LISTEN;
    c->hdr_len = 0u;
    c->hdr_end = 0u;
    c->method = M_BAD;
    c->content_len = 0u;
    c->body_got = 0u;
    c->overwrite = 0u;
    c->te_flag = 0u;
    c->path[0] = 0;
    c->req_token[0] = 0;
    c->put_name[0] = 0;
    c->gk = GK_NONE;
    c->gen_done = 1u;
    c->wb_len = 0u;
    c->wb_sent = 0u;
    c->out_len = 0u;
    c->out_pos = 0u;
    c->last_ms = lw_now();
}

/* ---------------- SD 目录与包查找 ---------------- */
static int lw_sd_list(const char *dir, u32 cap, u32 *count)
{
    if (!g_sd || !g_sd->mounted || !g_sd->mounted() || !g_sd->list)
        return -1;
    *count = 0u;
    i32 rc = g_sd->list(dir, g_dents, cap, count);
    if (rc != A7C_UI_SD_OK)
        return -1;
    if (*count > cap)
        *count = cap;
    return 0;
}

/* 提取目录项 stem（.bin 大小写不敏感）；合法返回 1 并写长度。 */
static int lw_entry_stem(const char *file, u32 *stem_len)
{
    u32 n = lw_len(file);
    if (n <= 4u || n >= A7C_UI_SD_MAX_NAME)
        return 0;
    if (file[n - 4u] != '.')
        return 0;
    if (lw_lc(file[n - 3u]) != 'b' || lw_lc(file[n - 2u]) != 'i' ||
        lw_lc(file[n - 1u]) != 'n')
        return 0;
    u32 sl = n - 4u;
    if (sl == 0u || sl > 56u || file[0] == '.')
        return 0;
    for (u32 i = 0; i < sl; i++) {
        u8 ch = (u8)file[i];
        if (ch < 0x20u || ch == 0x7fu || ch == '/' || ch == '\\')
            return 0;
    }
    *stem_len = sl;
    return 1;
}

/* 网页上传的严格包名规则（stem，不含 .bin）：ASCII 仅 [A-Za-z0-9._-]，
 * 非 ASCII 必须是合法 UTF-8（允许中文等，拒绝控制字符/代理区/过长编码），
 * 总字节数 1..56，不以 '.' 开头/结尾。 */
static u32 lw_utf8_name_len(const char *name)
{
    if (!name || !name[0])
        return 0u;
    const u8 *p = (const u8 *)name;
    u32 n = 0u;
    while (p[n]) {
        u8 c = p[n];
        if (c < 0x80u) {
            int ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                     (c >= '0' && c <= '9') || c == '.' || c == '_' ||
                     c == '-';
            if (!ok)
                return 0u;
            n++;
            continue;
        }
        u32 need = 0u;
        u32 cp = 0u;
        if (c >= 0xC2u && c <= 0xDFu) {
            need = 1u;
            cp = (u32)(c & 0x1Fu);
        } else if (c >= 0xE0u && c <= 0xEFu) {
            need = 2u;
            cp = (u32)(c & 0x0Fu);
        } else if (c >= 0xF0u && c <= 0xF4u) {
            need = 3u;
            cp = (u32)(c & 0x07u);
        } else {
            return 0u;
        }
        for (u32 k = 1u; k <= need; k++) {
            u8 cc = p[n + k];
            if ((cc & 0xC0u) != 0x80u)
                return 0u;
            cp = (cp << 6) | (u32)(cc & 0x3Fu);
        }
        if ((need == 1u && cp < 0x80u) ||
            (need == 2u && (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu))) ||
            (need == 3u && (cp < 0x10000u || cp > 0x10FFFFu)))
            return 0u;
        if (cp >= 0x80u && cp <= 0x9Fu)
            return 0u; /* C1 控制字符 */
        n += need + 1u;
    }
    return n;
}

static int lw_web_name_ok(const char *name)
{
    u32 n = lw_utf8_name_len(name);
    if (n == 0u || n > 56u || name[0] == '.' || name[n - 1u] == '.')
        return 0;
    return 1;
}

/* 在 B:/7CM/LUTS 中按 stem（大小写不敏感）查找包；命中则返回 canonical stem/path/size。 */
static int lw_pack_find(const char *name, char *stem_out, u32 stem_cap,
                        char *path_out, u32 path_cap, u32 *size_out)
{
    u32 nl = lw_len(name);
    if (!nl || nl > 56u)
        return 0;
    u32 n = 0u;
    if (lw_sd_list(LW_DIR_LUTS, LW_MAX_ENTRIES, &n) != 0)
        return 0;
    for (u32 i = 0; i < n; i++) {
        if (g_dents[i].is_dir)
            continue;
        u32 sl = 0u;
        if (!lw_entry_stem(g_dents[i].name, &sl) || sl != nl)
            continue;
        if (!lw_ci_eqn2(g_dents[i].name, name, nl))
            continue;
        if (sl >= stem_cap || lw_join(path_out, path_cap, LW_DIR_LUTS,
                                      g_dents[i].name) != 0)
            return 0;
        for (u32 k = 0; k < sl; k++)
            stem_out[k] = g_dents[i].name[k];
        stem_out[sl] = 0;
        if (size_out)
            *size_out = g_dents[i].size;
        return 1;
    }
    return 0;
}

static u32 lw_count_packs(void)
{
    u32 n = 0u;
    if (lw_sd_list(LW_DIR_LUTS, LW_MAX_ENTRIES, &n) != 0)
        return 0u;
    u32 cnt = 0u;
    for (u32 i = 0; i < n; i++) {
        if (g_dents[i].is_dir)
            continue;
        u32 sl = 0u;
        if (!lw_entry_stem(g_dents[i].name, &sl))
            continue;
        int dup = 0;
        for (u32 j = 0; j < i; j++) {
            if (g_dents[j].is_dir)
                continue;
            u32 jl = 0u;
            if (!lw_entry_stem(g_dents[j].name, &jl) || jl != sl)
                continue;
            if (lw_ci_eqn2(g_dents[i].name, g_dents[j].name, sl)) {
                dup = 1;
                break;
            }
        }
        if (!dup) {
            cnt++;
            if (cnt >= A7C_PACK_LIMIT)
                return cnt;
        }
    }
    return cnt;
}

static void lw_collect_packs(LwCtx *c)
{
    c->npacks = 0u;
    c->truncated = 0u;
    u32 n = 0u;
    if (lw_sd_list(LW_DIR_LUTS, LW_MAX_ENTRIES, &n) != 0)
        return;
    for (u32 i = 0; i < n; i++) {
        if (g_dents[i].is_dir)
            continue;
        u32 sl = 0u;
        if (!lw_entry_stem(g_dents[i].name, &sl))
            continue;
        int dup = 0;
        for (u32 k = 0; k < c->npacks; k++) {
            u32 kl = 0u;
            if (!lw_entry_stem(c->packs[k].file, &kl) || kl != sl)
                continue;
            if (lw_ci_eqn2(g_dents[i].name, c->packs[k].file, sl)) {
                dup = 1;
                break;
            }
        }
        if (dup)
            continue;
        if (c->npacks >= LW_MAX_PACKS) {
            c->truncated = 1u;
            continue;
        }
        lw_copy(c->packs[c->npacks].file, sizeof(c->packs[c->npacks].file),
                g_dents[i].name);
        c->packs[c->npacks].size = g_dents[i].size;
        c->npacks++;
    }
    for (u32 i = 1u; i < c->npacks; i++) {
        LwPackEnt key = c->packs[i];
        u32 j = i;
        while (j > 0u && lw_ci_cmp(c->packs[j - 1u].file, key.file) > 0) {
            c->packs[j] = c->packs[j - 1u];
            j--;
        }
        c->packs[j] = key;
    }
}

static int lw_web_find(const char *want, char *file_out, u32 cap, u32 *size_out)
{
    u32 n = 0u;
    if (lw_sd_list(LW_DIR_WEB, LW_MAX_ENTRIES, &n) != 0)
        return 0;
    for (u32 i = 0; i < n; i++) {
        if (g_dents[i].is_dir)
            continue;
        if (!lw_ci_eq(g_dents[i].name, want))
            continue;
        lw_copy(file_out, cap, g_dents[i].name);
        if (size_out)
            *size_out = g_dents[i].size;
        return 1;
    }
    return 0;
}

/* ---------------- 包校验（复用 look_bundle.h 规则，给出可读原因） ---------------- */
static const char *lw_explain(const u8 *b, u32 len, ZvcBundleMeta *meta)
{
    if (len < BUNDLE_HEADER + 4u)
        return "too_short";
    if (!zvc_bytes_equal(b, "ZVLOOK01", 8u))
        return "bad_magic";
    u32 ver = zvc_le32(b + 8u);
    u32 cnt = zvc_le32(b + 12u);
    u32 stride = zvc_le32(b + 16u);
    if (ver != 1u && ver != 2u)
        return "bad_version";
    if (cnt == 0u || cnt > ZVC_VISIBLE_LOOKS)
        return "bad_count";
    if (!((ver == 1u && stride == BUNDLE_ENTRY) ||
          (ver == 2u && stride == BUNDLE_ENTRY_V2)))
        return "bad_entry_size";
    if (len != BUNDLE_HEADER + cnt * stride + 4u)
        return "bad_length";
    if (zvc_crc32(b, len - 4u) != zvc_le32(b + len - 4u))
        return "bundle_crc";
    if (zvc_parse_bundle_meta(b, (int)len, meta) != 0)
        return "entry_invalid";
    return 0;
}

/* 从 SD 读取指定路径并解析校验，填 po_* / meta。 */
static void lw_prepare_pack_path(LwCtx *c, const char *path)
{
    c->po_valid = 0u;
    c->po_version = 0u;
    c->po_count = 0u;
    c->po_stride = 0u;
    c->po_err = "sd_io";
    u32 len = 0u;
    if (!g_sd || !g_sd->read || !g_sd->mounted || !g_sd->mounted())
        return;
    i32 rc = g_sd->read(path, 0u, c->ws, BUNDLE_MAX, &len);
    if (rc != A7C_UI_SD_OK || len == 0u) {
        c->po_err = "sd_io";
        return;
    }
    c->po_size = len;
    u32 ver = zvc_le32(c->ws + 8u);
    const char *err = lw_explain(c->ws, len, &c->meta);
    if (err) {
        c->po_err = err;
        return;
    }
    c->po_valid = 1u;
    c->po_version = ver;
    c->po_stride = zvc_le32(c->ws + 16u);
    c->po_count = c->meta.count;
}

static void lw_prepare_pack_file(LwCtx *c, const char *file)
{
    char path[160];
    if (lw_join(path, sizeof(path), LW_DIR_LUTS, file) != 0) {
        c->po_valid = 0u;
        c->po_err = "bad_name";
        return;
    }
    lw_prepare_pack_path(c, path);
}

/* ---------------- JSON 生成器 ---------------- */
/* 单条 look 元数据（调用方保证 out 余量 ≥ 420）。 */
static void lw_emit_look(LwCtx *c)
{
    LwW w;
    w_init(&w, c->out + c->out_len, LW_OUT_CAP - c->out_len);
    u32 i = c->plook;
    ZvcLookAdjust a = c->meta.adjust[i];
    w_s(&w, "{\"index\":");
    w_u(&w, i);
    w_s(&w, ",\"id\":\"");
    w_hex8(&w, c->meta.id[i]);
    w_c(&w, '"');
    w_s(&w, ",\"code\":\"");
    w_esc(&w, c->meta.code[i]);
    w_c(&w, '"');
    w_s(&w, ",\"name\":\"");
    w_esc(&w, c->meta.name[i]);
    w_c(&w, '"');
    w_s(&w, ",\"adjust\":{\"contrast\":");
    w_i(&w, a.contrast);
    w_s(&w, ",\"saturation\":");
    w_i(&w, a.saturation);
    w_s(&w, ",\"highlights\":");
    w_i(&w, a.highlights);
    w_s(&w, ",\"shadows\":");
    w_i(&w, a.shadows);
    w_s(&w, ",\"fade\":");
    w_u(&w, a.fade);
    w_s(&w, ",\"strength10\":");
    w_u(&w, a.strength10);
    w_c(&w, '}');
    const u8 *e = c->ws + BUNDLE_HEADER + (i - 1u) * c->po_stride;
    u32 fl = zvc_le32(e + 100u);
    w_s(&w, ",\"grid\":");
    w_s(&w, (fl & 1u) ? "true" : "false");
    w_s(&w, ",\"coef24\":");
    w_s(&w, (fl & 2u) ? "true" : "false");
    w_s(&w, ",\"v2\":");
    w_s(&w, (c->po_version == 2u) ? "true" : "false");
    w_c(&w, '}');
    c->out_len += w.n;
}

/* 单个包对象：0=需先 flush 腾空间，1=有进展/已完成（pobj_done）。 */
static int lw_pobj_step(LwCtx *c)
{
    if (c->pobj_done)
        return 1;
    if (c->pph == 0u) {
        if (lw_ob_free(c) < 460u)
            return 0;
        LwW w;
        w_init(&w, c->out + c->out_len, LW_OUT_CAP - c->out_len);
        w_s(&w, "{\"name\":\"");
        w_esc(&w, c->po_name);
        w_s(&w, "\",\"size\":");
        w_u(&w, c->po_size);
        w_s(&w, ",\"valid\":");
        w_s(&w, c->po_valid ? "true" : "false");
        if (c->po_valid) {
            w_s(&w, ",\"version\":");
            w_u(&w, c->po_version);
            w_s(&w, ",\"count\":");
            w_u(&w, c->po_count);
            w_s(&w, ",\"active\":");
            w_s(&w, c->po_active ? "true" : "false");
            w_s(&w, ",\"looks\":[");
            c->pph = 1u;
            c->plook = 1u;
        } else {
            w_s(&w, ",\"error\":\"");
            w_esc(&w, c->po_err ? c->po_err : "bad_pack");
            w_s(&w, "\"}");
            c->pobj_done = 1u;
        }
        c->out_len += w.n;
        return 1;
    }
    if (c->pph == 1u) {
        if (c->plook > c->po_count) {
            if (lw_ob_free(c) < 8u)
                return 0;
            LwW w;
            w_init(&w, c->out + c->out_len, LW_OUT_CAP - c->out_len);
            w_s(&w, "]}");
            c->out_len += w.n;
            c->pobj_done = 1u;
            return 1;
        }
        if (lw_ob_free(c) < 460u)
            return 0;
        if (c->plook > 1u) {
            LwW w;
            w_init(&w, c->out + c->out_len, LW_OUT_CAP - c->out_len);
            w_c(&w, ',');
            c->out_len += w.n;
        }
        lw_emit_look(c);
        c->plook++;
        return 1;
    }
    c->pobj_done = 1u;
    return 1;
}

static int lw_gen_step(LwCtx *c)
{
    if (c->gk == GK_PACK_LIST) {
        if (c->ph == 0u) {
            if (lw_ob_free(c) < 760u)
                return 0;
            LwW w;
            w_init(&w, c->out + c->out_len, LW_OUT_CAP - c->out_len);
            lw_build_head_nolen(&w, 200u, "application/json; charset=utf-8", 1);
            w_s(&w, "{\"ok\":true,\"sd_mounted\":true,\"dir\":\"B:/7CM/LUTS\",\"active\":\"");
            w_esc(&w, c->active_name);
            w_s(&w, "\",\"truncated\":");
            w_s(&w, c->truncated ? "true" : "false");
            w_s(&w, ",\"packs\":[");
            c->out_len += w.n;
            c->ph = 1u;
            c->pi = 0u;
            return 1;
        }
        if (c->ph == 1u) {
            if (c->pi >= c->npacks) {
                if (lw_ob_free(c) < 8u)
                    return 0;
                LwW w;
                w_init(&w, c->out + c->out_len, LW_OUT_CAP - c->out_len);
                w_s(&w, "]}");
                c->out_len += w.n;
                c->gen_done = 1u;
                return 1;
            }
            if (lw_ob_free(c) < 4u)
                return 0;
            if (c->pi > 0u) {
                LwW w;
                w_init(&w, c->out + c->out_len, LW_OUT_CAP - c->out_len);
                w_c(&w, ',');
                c->out_len += w.n;
            }
            LwPackEnt *pe = &c->packs[c->pi];
            u32 sl = 0u;
            c->po_name[0] = 0;
            if (lw_entry_stem(pe->file, &sl) && sl < sizeof(c->po_name)) {
                for (u32 k = 0; k < sl; k++)
                    c->po_name[k] = pe->file[k];
                c->po_name[sl] = 0;
            }
            c->po_active = lw_eq(c->active_name, c->po_name) ? 1u : 0u;
            c->po_size = pe->size;
            lw_prepare_pack_file(c, pe->file);
            c->pph = 0u;
            c->plook = 0u;
            c->pobj_done = 0u;
            c->ph = 2u;
            return 1;
        }
        if (c->ph == 2u) {
            if (c->pobj_done) {
                c->pi++;
                c->ph = 1u;
                return 1;
            }
            return lw_pobj_step(c);
        }
        c->gen_done = 1u;
        return 1;
    }
    if (c->gk == GK_PACK_ONE) {
        if (c->ph == 0u) {
            if (lw_ob_free(c) < 560u)
                return 0;
            LwW w;
            w_init(&w, c->out + c->out_len, LW_OUT_CAP - c->out_len);
            lw_build_head_nolen(&w, 200u, "application/json; charset=utf-8", 1);
            if (c->gen_wrap) {
                w_s(&w, "{\"ok\":true,\"overwritten\":");
                w_s(&w, c->gen_overwritten ? "true" : "false");
                w_s(&w, ",\"pack\":");
            } else {
                w_s(&w, "{\"ok\":true,\"pack\":");
            }
            c->out_len += w.n;
            c->ph = 1u;
            return 1;
        }
        if (c->ph == 1u) {
            if (!c->pobj_done) {
                int r = lw_pobj_step(c);
                if (r == 0)
                    return 0;
                if (!c->pobj_done)
                    return 1;
            }
            c->ph = 2u;
            return 1;
        }
        if (c->ph == 2u) {
            if (lw_ob_free(c) < 4u)
                return 0;
            LwW w;
            w_init(&w, c->out + c->out_len, LW_OUT_CAP - c->out_len);
            w_c(&w, '}');
            c->out_len += w.n;
            c->gen_done = 1u;
            return 1;
        }
        c->gen_done = 1u;
        return 1;
    }
    c->gen_done = 1u;
    return 1;
}

/* ---------------- 各 API 处理 ---------------- */
static void lw_handle_info(LwCtx *c)
{
    int mounted = (g_sd && g_sd->mounted && g_sd->mounted()) ? 1 : 0;
    int assets = 0;
    if (mounted) {
        u32 n = 0u;
        if (lw_sd_list(LW_DIR_WEB, LW_MAX_ENTRIES, &n) == 0) {
            int f1 = 0, f2 = 0, f3 = 0;
            for (u32 i = 0; i < n; i++) {
                if (g_dents[i].is_dir)
                    continue;
                if (lw_ci_eq(g_dents[i].name, LW_WEB_INDEX))
                    f1 = 1;
                else if (lw_ci_eq(g_dents[i].name, LW_WEB_APP))
                    f2 = 1;
                else if (lw_ci_eq(g_dents[i].name, LW_WEB_CSS))
                    f3 = 1;
            }
            assets = (f1 && f2 && f3) ? 1 : 0;
        }
    }
    LwW w;
    w_init(&w, c->out + LW_BODY_START, LW_OUT_CAP - LW_BODY_START);
    w_s(&w, "{\"ok\":true,\"sd_mounted\":");
    w_s(&w, mounted ? "true" : "false");
    w_s(&w, ",\"dir\":\"B:/7CM/LUTS\",\"web_dir\":\"B:/7CM/WEB\",\"port\":");
    w_u(&w, LUT_WEB_PORT);
    w_s(&w, ",\"version\":1,\"web_assets\":");
    w_s(&w, assets ? "true" : "false");
    w_s(&w, ",\"token_required\":true}");
    lw_resp_finish(c, 200u, "application/json; charset=utf-8", w.n, 1);
}

static void lw_serve_asset(LwCtx *c, const char *asset)
{
    if (!g_sd || !g_sd->mounted || !g_sd->mounted()) {
        lw_err(c, 503u, "sd_not_mounted", "SD card not mounted");
        return;
    }
    char file[64];
    u32 size = 0u;
    if (!lw_web_find(asset, file, sizeof(file), &size)) {
        lw_err(c, 404u, "not_found",
               "web asset missing: copy web/ files to SD B:/7CM/WEB/");
        return;
    }
    if (size == 0u || size > LW_MAX_BODY) {
        lw_err(c, 413u, "too_large", "web asset too large");
        return;
    }
    char path[160];
    if (lw_join(path, sizeof(path), LW_DIR_WEB, file) != 0) {
        lw_err(c, 500u, "sd_io", "bad asset path");
        return;
    }
    u32 got = 0u;
    i32 rc = g_sd->read ? g_sd->read(path, 0u, c->ws, size, &got)
                        : A7C_UI_SD_ERR_IO;
    if (rc != A7C_UI_SD_OK || got != size) {
        lw_err(c, 500u, "sd_io", "web asset read failed");
        return;
    }
    const char *ctype = "application/octet-stream";
    if (lw_ci_eq(asset, LW_WEB_INDEX))
        ctype = "text/html; charset=utf-8";
    else if (lw_ci_eq(asset, LW_WEB_APP))
        ctype = "application/javascript; charset=utf-8";
    else if (lw_ci_eq(asset, LW_WEB_CSS))
        ctype = "text/css; charset=utf-8";
    LwW w;
    w_init(&w, c->out, LW_BODY_START);
    u32 hlen = lw_build_head(&w, 200u, ctype, got, 0);
    c->out_len = hlen;
    c->out_pos = 0u;
    c->wb_len = got;
    c->wb_sent = 0u;
    c->gk = GK_NONE;
    c->gen_done = 1u;
    c->cstate = CS_SEND;
    c->last_ms = lw_now();
}

static void lw_handle_packs_list(LwCtx *c)
{
    if (!g_sd || !g_sd->mounted || !g_sd->mounted()) {
        lw_err(c, 503u, "sd_not_mounted", "SD card not mounted");
        return;
    }
    lw_zero(c->active_name, (u32)sizeof(c->active_name));
    (void)mgr_active_name(c->active_name, (u32)sizeof(c->active_name));
    lw_collect_packs(c);
    c->gk = GK_PACK_LIST;
    c->ph = 0u;
    c->pi = 0u;
    c->pph = 0u;
    c->plook = 0u;
    c->pobj_done = 0u;
    c->gen_done = 0u;
    c->out_len = 0u;
    c->out_pos = 0u;
    c->wb_len = 0u;
    c->wb_sent = 0u;
    c->cstate = CS_SEND;
    c->last_ms = lw_now();
}

static void lw_handle_pack_one(LwCtx *c, const char *name)
{
    if (mgr_name_check(name) != 0) {
        lw_err(c, 400u, "bad_name", "invalid pack name");
        return;
    }
    if (!g_sd || !g_sd->mounted || !g_sd->mounted()) {
        lw_err(c, 503u, "sd_not_mounted", "SD card not mounted");
        return;
    }
    char stem[60], path[160];
    u32 sz = 0u;
    if (!lw_pack_find(name, stem, sizeof(stem), path, sizeof(path), &sz)) {
        lw_err(c, 404u, "not_found", "pack not found on SD");
        return;
    }
    lw_copy(c->po_name, sizeof(c->po_name), stem);
    lw_zero(c->active_name, (u32)sizeof(c->active_name));
    (void)mgr_active_name(c->active_name, (u32)sizeof(c->active_name));
    c->po_active = lw_eq(c->active_name, stem) ? 1u : 0u;
    c->po_size = sz;
    lw_prepare_pack_path(c, path);
    c->gk = GK_PACK_ONE;
    c->gen_wrap = 0u;
    c->gen_overwritten = 0u;
    c->ph = 0u;
    c->pph = 0u;
    c->plook = 0u;
    c->pobj_done = 0u;
    c->gen_done = 0u;
    c->out_len = 0u;
    c->out_pos = 0u;
    c->wb_len = 0u;
    c->wb_sent = 0u;
    c->cstate = CS_SEND;
    c->last_ms = lw_now();
}

static void lw_handle_pack_delete(LwCtx *c, const char *name)
{
    if (mgr_name_check(name) != 0) {
        lw_err(c, 400u, "bad_name", "invalid pack name");
        return;
    }
    if (!g_sd || !g_sd->mounted || !g_sd->mounted()) {
        lw_err(c, 503u, "sd_not_mounted", "SD card not mounted");
        return;
    }
    char stem[60], path[160];
    u32 sz = 0u;
    if (!lw_pack_find(name, stem, sizeof(stem), path, sizeof(path), &sz)) {
        lw_err(c, 404u, "not_found", "pack not found on SD");
        return;
    }
    char before[64];
    lw_zero(before, (u32)sizeof(before));
    (void)mgr_active_name(before, (u32)sizeof(before));
    int was_active = lw_eq(before, stem) ? 1 : 0;
    i32 fb = 0;
    i32 rc = mgr_delete(stem, &fb);
    if (rc != 0) {
        if (rc == -22)
            lw_err(c, 400u, "bad_name", "invalid pack name");
        else
            lw_err(c, 500u, "sd_io", "delete failed");
        return;
    }
    char after[64];
    lw_zero(after, (u32)sizeof(after));
    (void)mgr_active_name(after, (u32)sizeof(after));
    LwW w;
    w_init(&w, c->out + LW_BODY_START, LW_OUT_CAP - LW_BODY_START);
    w_s(&w, "{\"ok\":true,\"deleted\":\"");
    w_esc(&w, stem);
    w_s(&w, "\",\"was_active\":");
    w_s(&w, was_active ? "true" : "false");
    w_s(&w, ",\"fallback\":\"");
    if (was_active)
        w_esc(&w, after);
    w_s(&w, "\",\"fallback_ok\":");
    w_s(&w, (fb < 0) ? "false" : "true");
    w_s(&w, ",\"cache_removed\":true}");
    lw_resp_finish(c, 200u, "application/json; charset=utf-8", w.n, 1);
    g_dirty = 1u;
}

/* 上传体收齐：校验 → 落盘 → 回读 CRC 复核 → 响应元数据。 */
static void lw_process_upload(LwCtx *c)
{
    u32 len = c->content_len;
    const char *name = c->put_name;
    const char *err = lw_explain(c->ws, len, &c->meta);
    if (err) {
        lw_err(c, 422u, "bad_pack", err);
        return;
    }
    if (!g_sd || !g_sd->mounted || !g_sd->mounted()) {
        lw_err(c, 503u, "sd_not_mounted", "SD card not mounted");
        return;
    }
    char stem[60], path[160];
    u32 sz = 0u;
    int exists = lw_pack_find(name, stem, sizeof(stem), path, sizeof(path), &sz);
    if (exists && !c->overwrite) {
        lw_err(c, 409u, "exists", "pack exists; use ?overwrite=1");
        return;
    }
    if (!exists) {
        if (lw_count_packs() >= A7C_PACK_LIMIT) {
            lw_err(c, 409u, "too_many", "pack limit 18 reached");
            return;
        }
        /* path = B:/7CM/LUTS/<name>.bin */
        u32 n = 0u;
        const char *dir = LW_DIR_LUTS;
        while (dir[n]) {
            path[n] = dir[n];
            n++;
        }
        path[n++] = '/';
        u32 nl = lw_len(name);
        if (n + nl + 5u >= sizeof(path)) {
            lw_err(c, 400u, "bad_name", "path too long");
            return;
        }
        for (u32 i = 0; i < nl; i++)
            path[n++] = name[i];
        path[n++] = '.';
        path[n++] = 'b';
        path[n++] = 'i';
        path[n++] = 'n';
        path[n] = 0;
    }
    u32 ver = zvc_le32(c->ws + 8u);
    u32 stride = zvc_le32(c->ws + 16u);
    u32 cnt = c->meta.count;
    u32 crc = zvc_crc32(c->ws, len);
    if (!g_sd->write) {
        lw_err(c, 500u, "sd_io", "SD write unavailable");
        return;
    }
    i32 rc = g_sd->write(path, c->ws, len);
    if (rc != A7C_UI_SD_OK) {
        if (rc == A7C_UI_SD_ERR_NOTMOUNT)
            lw_err(c, 503u, "sd_not_mounted", "SD card not mounted");
        else
            lw_err(c, 500u, "sd_io", "SD write failed");
        return;
    }
    /* 回读复核（覆盖工作区；成功时内容与上传体一致，可继续用于元数据输出） */
    u32 rlen = 0u;
    rc = g_sd->read ? g_sd->read(path, 0u, c->ws, len, &rlen)
                    : A7C_UI_SD_ERR_IO;
    if (rc != A7C_UI_SD_OK || rlen != len ||
        zvc_crc32(c->ws, rlen) != crc) {
        if (g_sd->remove)
            (void)g_sd->remove(path);
        lw_err(c, 500u, "sd_io", "verify failed; file removed");
        return;
    }
    lw_copy(c->po_name, sizeof(c->po_name), name);
    lw_zero(c->active_name, (u32)sizeof(c->active_name));
    (void)mgr_active_name(c->active_name, (u32)sizeof(c->active_name));
    c->po_active = lw_eq(c->active_name, name) ? 1u : 0u;
    c->po_size = len;
    c->po_version = ver;
    c->po_stride = stride;
    c->po_count = cnt;
    c->po_valid = 1u;
    c->po_err = 0;
    c->gk = GK_PACK_ONE;
    c->gen_wrap = 1u;
    c->gen_overwritten = exists ? 1u : 0u;
    c->ph = 0u;
    c->pph = 0u;
    c->plook = 0u;
    c->pobj_done = 0u;
    c->gen_done = 0u;
    c->out_len = 0u;
    c->out_pos = 0u;
    c->wb_len = 0u;
    c->wb_sent = 0u;
    c->cstate = CS_SEND;
    c->last_ms = lw_now();
    g_dirty = 1u;
}

static void lw_handle_put_begin(LwCtx *c, const char *name, u32 total,
                                u32 hend)
{
    if (!lw_web_name_ok(name)) {
        lw_err(c, 400u, "bad_name",
               "name must be 1..56 UTF-8 bytes ([A-Za-z0-9._-] or valid UTF-8), no leading/trailing dot");
        return;
    }
    if (c->content_len > LW_MAX_BODY) {
        lw_err(c, 413u, "too_large", "body exceeds 64 KiB");
        return;
    }
    lw_copy(c->put_name, sizeof(c->put_name), name);
    c->body_got = 0u;
    u32 left = total > hend ? total - hend : 0u;
    if (left > 0u) {
        u32 take = left;
        if (take > c->content_len)
            take = c->content_len;
        if (take > LW_MAX_BODY)
            take = LW_MAX_BODY;
        const u8 *src = c->hdr + hend;
        for (u32 i = 0; i < take; i++)
            c->ws[i] = src[i];
        c->body_got = take;
    }
    if (c->body_got >= c->content_len) {
        lw_process_upload(c);
        return;
    }
    c->cstate = CS_BODY;
    c->last_ms = lw_now();
}

/* ---------------- 请求解析/路由 ---------------- */
static int lw_hexval(char ch)
{
    if (ch >= '0' && ch <= '9')
        return ch - '0';
    if (ch >= 'a' && ch <= 'f')
        return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F')
        return ch - 'A' + 10;
    return -1;
}

/* 找请求头结束位置（\r\n\r\n 或 \n\n），返回结束偏移（含空行），0=未找到。 */
static u32 lw_find_hdr_end(const u8 *b, u32 n)
{
    for (u32 i = 0; i < n; i++) {
        if (b[i] != '\n')
            continue;
        if (i + 1u < n && b[i + 1u] == '\n')
            return i + 2u;
        if (i + 2u < n && b[i + 1u] == '\r' && b[i + 2u] == '\n')
            return i + 3u;
    }
    return 0u;
}

static int lw_path_bad(const char *p)
{
    if (!p || p[0] != '/')
        return 1;
    u32 i = 0u;
    while (p[i]) {
        if (p[i] != '/')
            return 1;
        i++;
        if (!p[i])
            break;
        u32 s = i;
        while (p[i] && p[i] != '/')
            i++;
        u32 l = i - s;
        if (l == 1u && p[s] == '.')
            return 1;
        if (l == 2u && p[s] == '.' && p[s + 1u] == '.')
            return 1;
    }
    return 0;
}

static int lw_query_overwrite(const u8 *q, u32 qlen)
{
    u32 i = 0u;
    while (i < qlen) {
        u32 s = i;
        while (i < qlen && q[i] != '&')
            i++;
        u32 l = i - s;
        if (l == 11u && lw_eqn(q + s, 11u, "overwrite=1"))
            return 1;
        i++;
    }
    return 0;
}

static int lw_has_slash(const char *s)
{
    while (s && *s) {
        if (*s == '/')
            return 1;
        s++;
    }
    return 0;
}

static void lw_dispatch(LwCtx *c)
{
    const char *p = c->path;
    if (c->method == M_GET) {
        const char *asset = 0;
        if (lw_eq(p, "/") || lw_eq(p, "/index.html") ||
            lw_eq(p, "/index.htm"))
            asset = LW_WEB_INDEX;
        else if (lw_eq(p, "/app.js"))
            asset = LW_WEB_APP;
        else if (lw_eq(p, "/style.css"))
            asset = LW_WEB_CSS;
        else if (lw_eq(p, "/favicon.ico")) {
            lw_resp_204(c, 0);
            return;
        }
        if (asset) {
            lw_serve_asset(c, asset);
            return;
        }
    } else if (lw_eq(p, "/") || lw_eq(p, "/index.html") ||
               lw_eq(p, "/index.htm") || lw_eq(p, "/app.js") ||
               lw_eq(p, "/style.css") || lw_eq(p, "/favicon.ico")) {
        lw_err(c, 501u, "unsupported", "method not supported");
        return;
    }
    if (!lw_pref(p, "/api/v1/")) {
        lw_err(c, 404u, "not_found", "no such resource");
        return;
    }
    if (c->method == M_OPTIONS) {
        lw_resp_204(c, 1);
        return;
    }
    /* 鉴权与限速 */
    u32 now = lw_now();
    if (c->auth_block_until && (i32)(now - c->auth_block_until) < 0) {
        lw_err(c, 401u, "bad_token", "too many attempts; retry later");
        return;
    }
    if (!lw_eq(c->req_token, c->token)) {
        c->auth_fail++;
        if (c->auth_fail >= LW_AUTH_MAX_FAIL) {
            c->auth_fail = 0u;
            c->auth_block_until = now + LW_AUTH_COOLDOWN_MS;
        }
        lw_err(c, 401u, "bad_token", "missing or invalid X-Cam-Token");
        return;
    }
    c->auth_fail = 0u;

    const char *rel = p + 8u; /* after "/api/v1/" */
    if (lw_eq(rel, "info")) {
        if (c->method != M_GET) {
            lw_err(c, 501u, "unsupported", "method not supported");
            return;
        }
        lw_handle_info(c);
        return;
    }
    if (lw_eq(rel, "packs")) {
        if (c->method != M_GET) {
            lw_err(c, 501u, "unsupported", "method not supported");
            return;
        }
        lw_handle_packs_list(c);
        return;
    }
    if (lw_pref(rel, "packs/")) {
        const char *name = rel + 6u;
        if (!name[0] || lw_has_slash(name)) {
            lw_err(c, 400u, "bad_name", "invalid pack name");
            return;
        }
        if (c->method == M_GET) {
            lw_handle_pack_one(c, name);
            return;
        }
        if (c->method == M_DELETE) {
            lw_handle_pack_delete(c, name);
            return;
        }
        if (c->method == M_PUT) {
            lw_handle_put_begin(c, name, c->hdr_len, c->hdr_end);
            return;
        }
        lw_err(c, 501u, "unsupported", "method not supported");
        return;
    }
    lw_err(c, 404u, "not_found", "unknown api");
}

/* 解析请求头（hdr[0..hend) 已收齐）；失败时已写入错误响应。 */
static void lw_parse_route(LwCtx *c)
{
    const u8 *h = c->hdr;
    u32 hend = c->hdr_end;
    /* 第一行 */
    u32 i = 0u;
    while (i < hend && h[i] != '\n')
        i++;
    if (i >= hend) {
        lw_err(c, 400u, "bad_request", "bad request line");
        return;
    }
    u32 llen = i;
    if (llen && h[llen - 1u] == '\r')
        llen--;
    if (llen == 0u) {
        lw_err(c, 400u, "bad_request", "empty request line");
        return;
    }
    u32 sp1 = 0u;
    while (sp1 < llen && h[sp1] != ' ')
        sp1++;
    if (sp1 == 0u || sp1 >= llen) {
        lw_err(c, 400u, "bad_request", "bad method");
        return;
    }
    u32 method = M_BAD;
    if (lw_eqn(h, sp1, "GET"))
        method = M_GET;
    else if (lw_eqn(h, sp1, "PUT"))
        method = M_PUT;
    else if (lw_eqn(h, sp1, "DELETE"))
        method = M_DELETE;
    else if (lw_eqn(h, sp1, "OPTIONS"))
        method = M_OPTIONS;
    u32 t0 = sp1 + 1u;
    u32 sp2 = t0;
    while (sp2 < llen && h[sp2] != ' ')
        sp2++;
    if (sp2 == t0 || sp2 >= llen) {
        lw_err(c, 400u, "bad_request", "bad target");
        return;
    }
    u32 v0 = sp2 + 1u;
    if (llen < v0 + 8u || !(h[v0] == 'H' && h[v0 + 1u] == 'T' &&
                            h[v0 + 2u] == 'T' && h[v0 + 3u] == 'P' &&
                            h[v0 + 4u] == '/' && h[v0 + 5u] == '1' &&
                            h[v0 + 6u] == '.')) {
        lw_err(c, 400u, "bad_request", "bad http version");
        return;
    }
    /* target -> path + query */
    const u8 *tp = h + t0;
    u32 tlen = sp2 - t0;
    u32 plen = tlen;
    const u8 *q = 0;
    u32 qlen = 0u;
    for (u32 k = 0; k < tlen; k++) {
        if (tp[k] == '?') {
            plen = k;
            q = tp + k + 1u;
            qlen = tlen - k - 1u;
            break;
        }
    }
    if (plen == 0u || plen >= sizeof(c->path)) {
        lw_err(c, 400u, "bad_request", "target too long");
        return;
    }
    u32 olen = 0u;
    for (u32 k = 0; k < plen;) {
        u8 ch = tp[k];
        if (ch == '%') {
            if (k + 2u >= plen) {
                lw_err(c, 400u, "bad_request", "bad percent encoding");
                return;
            }
            int hi = lw_hexval((char)tp[k + 1u]);
            int lo = lw_hexval((char)tp[k + 2u]);
            if (hi < 0 || lo < 0) {
                lw_err(c, 400u, "bad_request", "bad percent encoding");
                return;
            }
            ch = (u8)((hi << 4) | lo);
            k += 3u;
        } else {
            k++;
        }
        if (ch < 0x20u || ch == 0x7fu || ch == '\\') {
            lw_err(c, 400u, "bad_request", "bad target char");
            return;
        }
        c->path[olen++] = (char)ch;
    }
    c->path[olen] = 0;
    if (lw_path_bad(c->path)) {
        lw_err(c, 400u, "bad_request", "path not allowed");
        return;
    }
    c->overwrite = q ? (u32)lw_query_overwrite(q, qlen) : 0u;

    /* headers */
    c->content_len = 0u;
    c->req_token[0] = 0;
    c->te_flag = 0u;
    u32 pos = i + 1u;
    while (pos < hend) {
        u32 j = pos;
        while (j < hend && h[j] != '\n')
            j++;
        if (j >= hend)
            break;
        u32 ll = j - pos;
        if (ll && h[pos + ll - 1u] == '\r')
            ll--;
        if (ll == 0u)
            break;
        const u8 *lp = h + pos;
        u32 colon = 0u;
        while (colon < ll && lp[colon] != ':')
            colon++;
        if (colon == 0u || colon >= ll) {
            lw_err(c, 400u, "bad_request", "bad header");
            return;
        }
        u32 nl = colon;
        while (nl > 0u && lp[nl - 1u] == ' ')
            nl--;
        u32 vs = colon + 1u;
        while (vs < ll && (lp[vs] == ' ' || lp[vs] == '\t'))
            vs++;
        u32 ve = ll;
        while (ve > vs && (lp[ve - 1u] == ' ' || lp[ve - 1u] == '\t'))
            ve--;
        const u8 *val = lp + vs;
        u32 vl = ve - vs;
        if (lw_ci_eqn(lp, nl, "content-length")) {
            if (vl == 0u) {
                lw_err(c, 400u, "bad_request", "bad content-length");
                return;
            }
            u32 v = 0u;
            for (u32 k = 0; k < vl; k++) {
                char ch = (char)val[k];
                if (ch < '0' || ch > '9') {
                    lw_err(c, 400u, "bad_request", "bad content-length");
                    return;
                }
                if (v <= 70000u)
                    v = v * 10u + (u32)(ch - '0');
            }
            c->content_len = v;
        } else if (lw_ci_eqn(lp, nl, "x-cam-token")) {
            u32 cp = vl;
            if (cp >= sizeof(c->req_token))
                cp = sizeof(c->req_token) - 1u;
            for (u32 k = 0; k < cp; k++)
                c->req_token[k] = (char)val[k];
            c->req_token[cp] = 0;
        } else if (lw_ci_eqn(lp, nl, "transfer-encoding")) {
            c->te_flag = 1u;
        }
        pos = j + 1u;
    }
    if (method == M_BAD) {
        lw_err(c, 501u, "unsupported", "method not supported");
        return;
    }
    if (c->te_flag) {
        lw_err(c, 501u, "unsupported", "Transfer-Encoding not supported");
        return;
    }
    if (method != M_PUT && c->content_len != 0u) {
        lw_err(c, 400u, "bad_request", "request body not supported");
        return;
    }
    c->method = method;
    lw_dispatch(c);
}

/* ---------------- 分片推进 ---------------- */
static void lw_step_req(LwCtx *c, u32 now)
{
    for (u32 iter = 0u; iter < 4u; iter++) {
        u32 hend = lw_find_hdr_end(c->hdr, c->hdr_len);
        if (hend == 0u) {
            if (c->hdr_len >= LW_HDR_CAP - 1u) {
                lw_err(c, 400u, "bad_request", "header too large");
                return;
            }
            i32 n = g_net->recv(c->fd, c->hdr + c->hdr_len,
                                LW_HDR_CAP - 1u - c->hdr_len);
            if (n > 0) {
                c->hdr_len += (u32)n;
                c->last_ms = now;
                continue;
            }
            if (n == A7C_UI_NET_AGAIN)
                return;
            lw_close_conn(c);
            return;
        }
        c->hdr_end = hend;
        lw_parse_route(c);
        return;
    }
}

static void lw_step_body(LwCtx *c, u32 now)
{
    for (u32 iter = 0u; iter < 4u; iter++) {
        if (c->body_got >= c->content_len) {
            lw_process_upload(c);
            return;
        }
        u32 want = c->content_len - c->body_got;
        if (want > LW_BODY_CHUNK)
            want = LW_BODY_CHUNK;
        i32 n = g_net->recv(c->fd, c->ws + c->body_got, want);
        if (n > 0) {
            c->body_got += (u32)n;
            c->last_ms = now;
            continue;
        }
        if (n == A7C_UI_NET_AGAIN)
            return;
        lw_close_conn(c);
        return;
    }
}

static void lw_step_send(LwCtx *c, u32 now)
{
    for (u32 iter = 0u; iter < 8u; iter++) {
        if (c->out_pos < c->out_len) {
            u32 rem = c->out_len - c->out_pos;
            i32 n = g_net->send(c->fd, c->out + c->out_pos, rem);
            if (n > 0) {
                c->out_pos += (u32)n;
                c->last_ms = now;
                continue;
            }
            if (n == A7C_UI_NET_AGAIN)
                return;
            lw_close_conn(c);
            return;
        }
        if (c->wb_len > 0u) {
            if (c->wb_sent >= c->wb_len) {
                lw_close_conn(c);
                return;
            }
            u32 rem = c->wb_len - c->wb_sent;
            if (rem > 16384u)
                rem = 16384u;
            i32 n = g_net->send(c->fd, c->ws + c->wb_sent, rem);
            if (n > 0) {
                c->wb_sent += (u32)n;
                c->last_ms = now;
                continue;
            }
            if (n == A7C_UI_NET_AGAIN)
                return;
            lw_close_conn(c);
            return;
        }
        if (c->gk != GK_NONE) {
            if (c->gen_done) {
                lw_close_conn(c);
                return;
            }
            if (c->budget == 0u)
                return;
            c->out_len = 0u;
            c->out_pos = 0u;
            int r = lw_gen_step(c);
            c->budget--;
            if (r < 0) {
                lw_close_conn(c);
                return;
            }
            if (c->out_len == 0u) {
                if (c->gen_done) {
                    lw_close_conn(c);
                    return;
                }
                return;
            }
            continue;
        }
        lw_close_conn(c);
        return;
    }
}

static void lw_refresh_ip(LwCtx *c)
{
    char b[16];
    b[0] = 0;
    if (g_net && g_net->local_ip && g_net->local_ip(b, (u32)sizeof(b)) == 1)
        lw_copy(c->ip, sizeof(c->ip), b);
    else
        c->ip[0] = 0;
}

/* ---------------- 对外接口 ---------------- */
int32_t lut_web_start(char *ip_out, uint32_t ip_cap, char *token_out,
                      uint32_t token_cap)
{
    LwCtx *c = &g_lw;
    if (c->active) {
        lw_copy(ip_out, ip_cap, c->ip);
        lw_copy(token_out, token_cap, c->token);
        return LUT_WEB_OK;
    }
    g_fs = mgr_fs_vt();
    g_sd = mgr_sd_vt();
    g_mem = mgr_mem_vt();
    if (!g_fs || !g_sd || !g_mem)
        return LUT_WEB_ERR_SERVICE;
    const A7cUiService *sn = a7c_ui_service_get(A7C_UI_SVC_NET, 1u);
    if (!sn || sn->version < 1u || sn->size < A7C_UI_SVC_SIZE || !sn->vt)
        return LUT_WEB_ERR_SERVICE;
    g_net = (const A7cUiNetVt *)sn->vt;
    const A7cUiService *stm = a7c_ui_service_get(A7C_UI_SVC_TIME, 1u);
    if (!stm || stm->version < 1u || stm->size < A7C_UI_SVC_SIZE || !stm->vt)
        return LUT_WEB_ERR_SERVICE;
    g_time = (const A7cUiTimeVt *)stm->vt;
    if (!g_mem->workspace_alloc || !g_mem->workspace_free)
        return LUT_WEB_ERR_SERVICE;
    u8 *ws = (u8 *)g_mem->workspace_alloc(LW_WORK_BYTES);
    if (!ws)
        return LUT_WEB_ERR_NOMEM;
    lw_zero(c, (u32)sizeof(*c));
    c->ws = ws;
    c->hdr = ws + LW_MAX_BODY;
    c->out = ws + LW_MAX_BODY + LW_HDR_CAP;
    c->lfd = g_net->listen_tcp(LUT_WEB_PORT);
    if (c->lfd < 0) {
        i32 lr = c->lfd;
        g_mem->workspace_free(ws, LW_WORK_BYTES);
        lw_zero(c, (u32)sizeof(*c));
        c->lfd = -1;
        c->fd = -1;
        return lr == A7C_UI_NET_ERR_INUSE ? LUT_WEB_ERR_INUSE
                                          : LUT_WEB_ERR_LISTEN;
    }
    c->fd = -1;
    c->active = 1u;
    c->cstate = CS_LISTEN;
    u32 now = lw_now();
    c->last_ms = now;
    c->last_ip_ms = now;
    c->last_act_ms = now;
    if (!lw_token_load_sd()) {
        if (!g_saved_token_valid)
            lw_token_make();
        (void)lw_token_save_sd();
    }
    lw_copy(c->token, (u32)sizeof(c->token), g_saved_token);
    lw_refresh_ip(c);
    lw_copy(ip_out, ip_cap, c->ip);
    lw_copy(token_out, token_cap, c->token);
    return LUT_WEB_OK;
}

void lut_web_stop(void)
{
    LwCtx *c = &g_lw;
    if (c->fd >= 0) {
        if (g_net && g_net->close_fd)
            (void)g_net->close_fd(c->fd);
        c->fd = -1;
    }
    if (c->lfd >= 0) {
        if (g_net && g_net->close_fd)
            (void)g_net->close_fd(c->lfd);
        c->lfd = -1;
    }
    if (c->ws && g_mem && g_mem->workspace_free)
        g_mem->workspace_free(c->ws, LW_WORK_BYTES);
    c->ws = 0;
    c->hdr = 0;
    c->out = 0;
    c->active = 0u;
    c->cstate = CS_LISTEN;
    c->gk = GK_NONE;
    c->gen_done = 1u;
    c->wb_len = 0u;
    c->wb_sent = 0u;
    c->out_len = 0u;
    c->out_pos = 0u;
    c->auth_fail = 0u;
    c->auth_block_until = 0u;
    c->ip[0] = 0;
    c->token[0] = 0;
}

void lut_web_pump(void)
{
    LwCtx *c = &g_lw;
    if (!c->active || !g_net)
        return;
    u32 now = lw_now();
    if (c->cstate == CS_LISTEN) {
        if ((i32)(now - c->last_ip_ms) >= 1000) {
            c->last_ip_ms = now;
            lw_refresh_ip(c);
        }
        i32 fd = g_net->accept(c->lfd);
        if (fd >= 0) {
            c->fd = fd;
            c->cstate = CS_REQ;
            c->hdr_len = 0u;
            c->last_ms = now;
            c->last_act_ms = now;
            c->gk = GK_NONE;
            c->gen_done = 1u;
            c->wb_len = 0u;
            c->wb_sent = 0u;
            c->out_len = 0u;
            c->out_pos = 0u;
        }
        return;
    }
    if ((i32)(now - c->last_ms) > LW_IDLE_MS) {
        lw_close_conn(c);
        return;
    }
    c->last_act_ms = now; /* 连接活跃期间持续续期（上传/发送可跨多帧） */
    c->budget = 3u;
    if (c->cstate == CS_REQ)
        lw_step_req(c, now);
    else if (c->cstate == CS_BODY)
        lw_step_body(c, now);
    else if (c->cstate == CS_SEND)
        lw_step_send(c, now);
}

uint32_t lut_web_state(void)
{
    if (!g_lw.active)
        return 0u;
    return g_lw.fd >= 0 ? 2u : 1u;
}

uint32_t lut_web_take_dirty(void)
{
    u32 d = g_dirty;
    g_dirty = 0u;
    return d;
}

const char *lut_web_ip(void)
{
    return g_lw.ip;
}

const char *lut_web_token(void)
{
    return g_lw.token;
}

uint32_t lut_web_last_activity_ms(void)
{
    return g_lw.last_act_ms;
}

int32_t lut_web_peek_token(char *out, uint32_t cap)
{
    if (!out || !cap)
        return -1;
    out[0] = 0;
    if (g_lw.active) {
        lw_copy(out, cap, g_lw.token);
        return g_lw.token[0] ? 1 : 0;
    }
    g_sd = mgr_sd_vt();
    if (!g_sd || !g_sd->mounted || !g_sd->mounted())
        return 0;
    if (!lw_token_load_sd())
        return 0;
    lw_copy(out, cap, g_saved_token);
    return out[0] ? 1 : 0;
}

void lut_web_refresh_token(void)
{
    char old[10];
    u32 had = g_saved_token_valid;
    if (had)
        lw_copy(old, (u32)sizeof(old), g_saved_token);
    lw_token_make();
    if (!lw_token_save_sd() && had)
        lw_copy(g_saved_token, (u32)sizeof(g_saved_token), old);
    if (g_lw.active) {
        lw_copy(g_lw.token, (u32)sizeof(g_lw.token), g_saved_token);
        g_lw.auth_fail = 0u;
        g_lw.auth_block_until = 0u;
    }
}
