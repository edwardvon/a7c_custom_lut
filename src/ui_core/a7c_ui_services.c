/* 设备侧核心服务（docs/40-UI与菜单/42 §4/§6）：宿主函数表、动态标题表、按 owner 的
 * UI 池分槽、钩子节点表与统一分发、设备版装载器/配额内存 ops。 */
#include <stddef.h>
#include "ui_internal.h"
#include "a7c_mod_loader.h"
#include "a7c_native_hooks.h"
#include "a7c_ui_arena.h"
#include "zvc_ui_widget.h"
#include "../zvc_lang.h"
#include "../zvc_platform.h"
#include "../sd_import/zvc_fsys.h"
#include "../host_svc/a7c_ui_wifi.h"
#include "../host_svc/a7c_ui_svc.h"

typedef uint8_t u8;
typedef uint32_t u32;

/* ================= 动态标题表 ================= */
#define A7C_TITLE_MAX 32u

typedef struct {
    const char *cn;
    const char *tw;
    const char *en;
    const void *owner;
} A7cTitleEnt;

static A7cTitleEnt g_titles[A7C_TITLE_MAX];
static u32 g_title_count;

/* ================= 钩子节点表 ================= */
#define A7C_HOOK_MAX 8u

typedef struct {
    u32 kind;
    A7cUiHookFn fn;
    u32 arg;
    const void *owner;
} A7cHookNode;

static A7cHookNode g_hooks[A7C_HOOK_MAX];
static u32 g_hook_count;

/* ================= 按 owner 的 UI 池分槽 ================= */
typedef struct {
    const A7cUiModule *owner;
    void *ptr;
    u32 bytes;
} A7cPoolSlot;

static A7cPoolSlot g_pools[A7C_UI_MAX_MODULES];
static u32 g_pool_total;

/* ================= 归属上下文 ================= */
static const void *g_load_owner;
static const A7cUiModule *g_load_owner_mod; /* 装载期 token 解析到的已注册模块 */
static const void *g_active_owner;
static const void *g_owner_stack[8];
static u32 g_owner_depth;
static const A7cUiModule *g_current_mod;
static volatile int g_lifecycle_busy;

static void owner_push(const void *o)
{
    if (g_owner_depth < 8u) {
        g_owner_stack[g_owner_depth] = g_active_owner;
        g_owner_depth++;
    }
    g_active_owner = o;
}

static void owner_pop(void)
{
    if (g_owner_depth) {
        g_owner_depth--;
        g_active_owner = g_owner_stack[g_owner_depth];
    } else {
        g_active_owner = 0;
    }
}

static const void *cur_owner(void)
{
    return g_load_owner ? g_load_owner : g_active_owner;
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

/* ---------------- 标题 ---------------- */
uint32_t a7c_ui_title_register(const char *cn, const char *tw, const char *en)
{
    if (!cn || !tw || !en)
        return A7C_UI_TITLE_FAIL;
    for (u32 i = 0; i < g_title_count; i++) {
        const A7cTitleEnt *e = &g_titles[i];
        if (str_eq(e->cn, cn) && str_eq(e->tw, tw) && str_eq(e->en, en))
            return (u32)ZVC_TXT_COUNT + i;
    }
    if (g_title_count >= A7C_TITLE_MAX)
        return A7C_UI_TITLE_FAIL;
    A7cTitleEnt *e = &g_titles[g_title_count];
    e->cn = cn;
    e->tw = tw;
    e->en = en;
    e->owner = cur_owner();
    return (u32)ZVC_TXT_COUNT + g_title_count++;
}

int a7c_ui_title_valid(uint32_t id)
{
    if (id < (u32)ZVC_TXT_COUNT)
        return 1;
    u32 idx = id - (u32)ZVC_TXT_COUNT;
    return idx < g_title_count;
}

const char *a7c_ui_text(uint32_t id)
{
    if (id < (u32)ZVC_TXT_COUNT)
        return zvc_sd_lang_text(id);
    u32 idx = id - (u32)ZVC_TXT_COUNT;
    if (idx >= g_title_count)
        return "";
    const A7cTitleEnt *e = &g_titles[idx];
    int mode = zvc_lang_mode();
    if (mode == ZVC_LANG_ZH_CN)
        return e->cn ? e->cn : "";
    if (mode == ZVC_LANG_ZH_TW)
        return e->tw ? e->tw : "";
    return e->en ? e->en : "";
}

static void titles_remove_owner(const void *owner)
{
    u32 w = 0;
    for (u32 i = 0; i < g_title_count; i++) {
        if (g_titles[i].owner == owner)
            continue;
        if (w != i)
            g_titles[w] = g_titles[i];
        w++;
    }
    g_title_count = w;
}

static void titles_retarget(const void *from, const void *to)
{
    for (u32 i = 0; i < g_title_count; i++) {
        if (g_titles[i].owner == from)
            g_titles[i].owner = to;
    }
}

/* ---------------- 钩子 ---------------- */
int32_t a7c_ui_hook_add(uint32_t kind, void *fn, uint32_t arg)
{
    if (!fn || kind < A7C_HOOK_EVT_PUSH || kind > A7C_HOOK_VIEW_EXIT)
        return -1;
    A7cUiHookFn cb = (A7cUiHookFn)fn;
    for (u32 i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].kind == kind && g_hooks[i].fn == cb) {
            g_hooks[i].arg = arg;
            return 0;
        }
    }
    if (g_hook_count >= A7C_HOOK_MAX)
        return -1;
    /* 首个同类钩子到达时安装核心唯一跳板；安装失败则拒绝本次注册。 */
    if (kind == A7C_HOOK_EVT_PUSH) {
        if (a7c_ui_evt_hook_install() != 0)
            return -1;
    } else if (kind == A7C_HOOK_FRAME_PUMP) {
        if (a7c_ui_pump_hook_install() != 0)
            return -1;
    }
    A7cHookNode *n = &g_hooks[g_hook_count++];
    n->kind = kind;
    n->fn = cb;
    n->arg = arg;
    n->owner = cur_owner();
    return 0;
}

int32_t a7c_ui_hook_del(uint32_t kind, void *fn)
{
    if (!fn)
        return -1;
    A7cUiHookFn cb = (A7cUiHookFn)fn;
    const void *me = cur_owner();
    for (u32 i = 0; i < g_hook_count; i++) {
        A7cHookNode *n = &g_hooks[i];
        if (n->kind != kind || n->fn != cb)
            continue;
        if (me && n->owner && n->owner != me)
            return -1;
        for (u32 j = i + 1u; j < g_hook_count; j++)
            g_hooks[j - 1u] = g_hooks[j];
        g_hook_count--;
        return 0;
    }
    return -1;
}

static void hooks_remove_owner(const void *owner)
{
    u32 w = 0;
    for (u32 i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].owner == owner)
            continue;
        if (w != i)
            g_hooks[w] = g_hooks[i];
        w++;
    }
    g_hook_count = w;
}

static void hooks_retarget(const void *from, const void *to)
{
    for (u32 i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].owner == from)
            g_hooks[i].owner = to;
    }
}

int32_t a7c_ui_hooks_evt_dispatch(uint32_t mgr, uint32_t ev, uint32_t flag)
{
    A7cUiHookFn fns[A7C_HOOK_MAX];
    u32 args[A7C_HOOK_MAX];
    const void *owners[A7C_HOOK_MAX];
    u32 n = 0;
    for (u32 i = 0; i < g_hook_count && n < A7C_HOOK_MAX; i++) {
        if (g_hooks[i].kind != A7C_HOOK_EVT_PUSH)
            continue;
        fns[n] = g_hooks[i].fn;
        args[n] = g_hooks[i].arg;
        owners[n] = g_hooks[i].owner;
        n++;
    }
    for (u32 i = 0; i < n; i++) {
        owner_push(owners[i]);
        int32_t rc = fns[i](mgr, ev, flag, args[i]);
        owner_pop();
        if (rc)
            return rc;
    }
    return 0;
}

void a7c_ui_hooks_pump_dispatch(void)
{
    A7cUiHookFn fns[A7C_HOOK_MAX];
    u32 args[A7C_HOOK_MAX];
    const void *owners[A7C_HOOK_MAX];
    u32 n = 0;
    for (u32 i = 0; i < g_hook_count && n < A7C_HOOK_MAX; i++) {
        if (g_hooks[i].kind != A7C_HOOK_FRAME_PUMP)
            continue;
        fns[n] = g_hooks[i].fn;
        args[n] = g_hooks[i].arg;
        owners[n] = g_hooks[i].owner;
        n++;
    }
    for (u32 i = 0; i < n; i++) {
        owner_push(owners[i]);
        (void)fns[i](0u, 0u, 0u, args[i]);
        owner_pop();
    }
}

/* 原生 view 五站点同步回调（v4）：首个匹配钩子执行并返回其值。
 * 核心只向当前活跃 VIEW 模块（g_current_mod）的钩子分发，模块无需自判 armed。 */
int32_t a7c_ui_hooks_view_call(uint32_t kind, uint32_t a, uint32_t b,
                               uint32_t c, int32_t *out)
{
    if (out)
        *out = 0;
    for (u32 i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].kind != kind)
            continue;
        if (g_current_mod && g_hooks[i].owner &&
            g_hooks[i].owner != (const void *)g_current_mod)
            continue;
        owner_push(g_hooks[i].owner);
        int32_t rc = g_hooks[i].fn(a, b, c, g_hooks[i].arg);
        owner_pop();
        if (out)
            *out = rc;
        return 1;
    }
    return 0;
}

/* ---------------- UI 池分槽 ---------------- */
void *a7c_ui_pool_get(const A7cUiModule *m, uint32_t bytes)
{
    if (!m || !bytes)
        return 0;
    u32 cap = ZVC_UI_BYTES(m->panel_budget, m->label_budget);
    if (bytes > cap)
        return 0;
    for (u32 i = 0; i < A7C_UI_MAX_MODULES; i++) {
        A7cPoolSlot *s = &g_pools[i];
        if (s->owner == m)
            return s->bytes >= bytes ? s->ptr : 0;
    }
    if (g_pool_total + bytes >
        ZVC_UI_BYTES(ZVC_UI_MAX_PANELS, ZVC_UI_MAX_LABELS))
        return 0;
    u32 slot = A7C_UI_MAX_MODULES;
    for (u32 i = 0; i < A7C_UI_MAX_MODULES; i++) {
        if (!g_pools[i].owner) {
            slot = i;
            break;
        }
    }
    if (slot >= A7C_UI_MAX_MODULES)
        return 0;
    void *p = zvc_ui_pool_alloc(bytes);
    if (!p)
        return 0;
    g_pools[slot].owner = m;
    g_pools[slot].ptr = p;
    g_pools[slot].bytes = bytes;
    g_pool_total += bytes;
    return p;
}

void a7c_ui_pool_release(const A7cUiModule *m)
{
    if (!m)
        return;
    for (u32 i = 0; i < A7C_UI_MAX_MODULES; i++) {
        A7cPoolSlot *s = &g_pools[i];
        if (s->owner != m)
            continue;
        /* libObj 侧无 operator delete 通道：仅释放槽位与配额记账。 */
        g_pool_total -= s->bytes;
        s->owner = 0;
        s->ptr = 0;
        s->bytes = 0;
        return;
    }
}

/* ---------------- 归属/生命周期 ---------------- */
void a7c_ui_owner_enter(const A7cUiModule *m)
{
    owner_push((const void *)m);
}

void a7c_ui_owner_leave(void)
{
    owner_pop();
}

void a7c_ui_enter_begin(const A7cUiModule *m)
{
    owner_push((const void *)m);
    a7c_arena_enter_begin(m);
}

void a7c_ui_enter_end(void)
{
    const A7cUiModule *m = (const A7cUiModule *)g_active_owner;
    if (m)
        a7c_arena_enter_end(m);
    owner_pop();
}

void a7c_ui_leave_scope(const A7cUiModule *m)
{
    a7c_arena_leave(m);
}

void a7c_ui_services_set_current(const A7cUiModule *m)
{
    g_current_mod = m;
}

void a7c_ui_services_set_busy(int busy)
{
    g_lifecycle_busy = busy ? 1 : 0;
}

/* ================= 设备侧平台操作 ================= */
#if defined(__arm__)
static long svc6(long n, long a, long b, long c, long d, long e, long f)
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

static uint32_t dev_map(uint32_t size, int prot)
{
    if (!size)
        return 0;
    size = (size + 0xFFFu) & ~0xFFFu;
    long r = svc6(192L, 0L, (long)size, (long)prot, 0x22L, -1L, 0L);
    if ((uint32_t)r >= 0xFFFFF000u)
        return 0;
    return (uint32_t)r;
}

static void dev_unmap(uint32_t base, uint32_t size)
{
    if (!base)
        return;
    size = (size + 0xFFFu) & ~0xFFFu;
    (void)svc6(91L, (long)base, (long)size, 0L, 0L, 0L, 0L);
}

static void dev_cacheflush(uint32_t start, uint32_t end)
{
    (void)svc6(0x0f0002L, (long)start, (long)end, 0L, 0L, 0L, 0L);
}
#else
static uint32_t dev_map(uint32_t size, int prot)
{
    (void)size;
    (void)prot;
    return 0;
}
static void dev_unmap(uint32_t base, uint32_t size)
{
    (void)base;
    (void)size;
}
static void dev_cacheflush(uint32_t start, uint32_t end)
{
    (void)start;
    (void)end;
}
#endif

/* ---------------- 文件服务 ---------------- */
static int ends_with_7cm(const char *s)
{
    u32 n = 0;
    while (s[n] && n < 63u)
        n++;
    if (n < 4u)
        return 0;
    char c2 = s[n - 2u];
    char c3 = s[n - 1u];
    if (s[n - 4u] != '.' || s[n - 3u] != '7')
        return 0;
    if (c2 != 'c' && c2 != 'C')
        return 0;
    if (c3 != 'm' && c3 != 'M')
        return 0;
    return 1;
}

static void copy_id_strip(char *dst, const char *name)
{
    u32 n = 0;
    while (name[n] && n < 63u)
        n++;
    if (n >= 4u)
        n -= 4u;
    if (n >= A7C_MOD_ID_MAX)
        n = A7C_MOD_ID_MAX - 1u;
    for (u32 i = 0; i < n; i++)
        dst[i] = name[i];
    dst[n] = 0;
}

static int id_less(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a < (unsigned char)*b;
}

static int name_eq_ci(const char *a, const char *lit)
{
    if (!a || !lit)
        return 0;
    while (*lit) {
        char c = *a++;
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 'a' + 'A');
        char l = *lit++;
        if (l >= 'a' && l <= 'z')
            l = (char)(l - 'a' + 'A');
        if (c != l)
            return 0;
    }
    return *a == 0;
}

/* 仅在父目录里确认目标子目录存在，避免对不存在的目录调用 FindFirst
 * （2026-12-17 实机：扫描缺失的 B:/7CM/MODS 导致 im.elf 在 zvc_fsys_list 崩溃）。 */
static int sd_subdir_exists(const ZvcFsysApi *api, const char *dir,
                            const char *want, uint8_t *find_info,
                            ZvcFsysListEntry *ents, uint32_t cap)
{
    int n = zvc_fsys_list_dir(api, dir, "*", find_info, ents, (int)cap);
    if (n < 0)
        return -1;
    int lim = n < (int)cap ? n : (int)cap;
    for (int i = 0; i < lim; i++) {
        const ZvcFsysListEntry *e = &ents[i];
        if (!(e->attr & ZVC_FSYS_ATTR_DIR))
            continue;
        if (name_eq_ci(e->short_name, want) || name_eq_ci(e->name, want))
            return 1;
    }
    return 0;
}

static int32_t dev_list_mods(void *ctx, A7cModFileEnt *out, uint32_t max)
{
    (void)ctx;
    const ZvcFsysApi *api = zvc_a7c_fsys_api();
    if (!api || !zvc_fsys_mounted(api))
        return -1;
    static uint8_t find_info[ZVC_FSYS_FIND_INFO_BYTES]
        __attribute__((aligned(8)));
    static ZvcFsysListEntry ents[A7C_MOD_SCAN_LIMIT]
        __attribute__((aligned(8)));
    int pr = sd_subdir_exists(api, "B:/", "7CM", find_info, ents,
                              A7C_MOD_SCAN_LIMIT);
    if (pr < 0)
        return -2;
    if (!pr)
        return 0;
    pr = sd_subdir_exists(api, "B:/7CM", "MODS", find_info, ents,
                          A7C_MOD_SCAN_LIMIT);
    if (pr < 0)
        return -2;
    if (!pr)
        return 0;
    /* 目录已确认存在；通配保持 "*"（复用已在实机验证的 SD 导入路径），
     * 扩展名由本函数按后缀自行过滤。 */
    int n = zvc_fsys_list_dir(api, A7C_MOD_DIR, "*", find_info, ents,
                              (int)A7C_MOD_SCAN_LIMIT);
    if (n < 0)
        return -2;
    int lim = n < (int)A7C_MOD_SCAN_LIMIT ? n : (int)A7C_MOD_SCAN_LIMIT;
    static A7cModFileEnt sorted[A7C_MOD_SCAN_LIMIT];
    u32 cnt = 0;
    for (int i = 0; i < lim; i++) {
        const ZvcFsysListEntry *e = &ents[i];
        if (e->attr & ZVC_FSYS_ATTR_DIR)
            continue;
        const char *name = e->short_name[0] ? e->short_name : e->name;
        if (!ends_with_7cm(name))
            continue;
        A7cModFileEnt ent;
        copy_id_strip(ent.id, name);
        if (!ent.id[0])
            continue;
        if (e->size > 0xFFFFFFFFull)
            ent.size = 0xFFFFFFFFu;
        else
            ent.size = (u32)e->size;
        /* 按 id 升序插入；截断到 max 个最小的 id。 */
        u32 j = cnt;
        while (j > 0u && id_less(ent.id, sorted[j - 1u].id)) {
            sorted[j] = sorted[j - 1u];
            j--;
        }
        sorted[j] = ent;
        cnt++;
    }
    u32 ret = cnt < max ? cnt : max;
    for (u32 i = 0; i < ret; i++)
        out[i] = sorted[i];
    return (int32_t)ret;
}

static int32_t dev_read_mod(void *ctx, const char *id, uint8_t *buf, uint32_t cap)
{
    (void)ctx;
    const ZvcFsysApi *api = zvc_a7c_fsys_api();
    if (!api || !id || !buf || !cap)
        return -1;
    char path[ZVC_FSYS_PATH_MAX];
    const char *dir = A7C_MOD_DIR "/";
    u32 p = 0;
    while (dir[p] && p < ZVC_FSYS_PATH_MAX - 8u) {
        path[p] = dir[p];
        p++;
    }
    for (u32 i = 0; id[i] && p < ZVC_FSYS_PATH_MAX - 6u; i++)
        path[p++] = id[i];
    const char *suf = ".7CM";
    for (u32 i = 0; suf[i]; i++)
        path[p++] = suf[i];
    path[p] = 0;
    uint32_t len = 0;
    if (zvc_fsys_read_file(api, path, buf, cap, &len) != ZVC_FSYS_OK)
        return -1;
    return (int32_t)len;
}

static uint8_t *dev_map_tmp(void *ctx, uint32_t size)
{
    (void)ctx;
    return (uint8_t *)(uintptr_t)dev_map(size, 3);
}

static void dev_unmap_tmp(void *ctx, uint8_t *p, uint32_t size)
{
    (void)ctx;
    dev_unmap((uint32_t)(uintptr_t)p, size);
}

static uint8_t *dev_map_image(void *ctx, uint32_t span)
{
    (void)ctx;
    return (uint8_t *)(uintptr_t)dev_map(span, 7);
}

static void dev_unmap_image(void *ctx, uint8_t *img, uint32_t span)
{
    (void)ctx;
    dev_unmap((uint32_t)(uintptr_t)img, span);
}

static uint32_t dev_image_base(void *ctx, uint8_t *img)
{
    (void)ctx;
    return (uint32_t)(uintptr_t)img;
}

static void dev_flush_image(void *ctx, uint8_t *img, uint32_t span)
{
    (void)ctx;
    uint32_t base = (uint32_t)(uintptr_t)img;
    dev_cacheflush(base, base + span);
}

static const A7cUiModule *dev_call_entry(void *ctx, uint8_t *img, uint32_t base,
                                         uint32_t entry_vaddr, uint32_t abi)
{
    (void)ctx;
    (void)img;
    if (!entry_vaddr)
        return 0;
#if defined(__arm__)
    const A7cUiHost *hv = a7c_ui_host_view(abi);
    if (!hv)
        return 0;
    uint32_t fn_addr = base + entry_vaddr;
    const A7cUiModule *(*fn)(const A7cUiHost *, uint32_t) =
        (const A7cUiModule *(*)(const A7cUiHost *, uint32_t))(uintptr_t)fn_addr;
    return fn(hv, abi);
#else
    (void)base;
    (void)abi;
    return 0;
#endif
}

static int32_t dev_call_init(void *ctx, uint8_t *img, uint32_t base,
                             uint32_t init_vaddr, uint32_t abi)
{
    (void)ctx;
    (void)img;
    if (!init_vaddr)
        return -1;
#if defined(__arm__)
    if (!a7c_ui_host_view(abi))
        return -1;
    uint32_t fn_addr = base + init_vaddr;
    int32_t (*fn)(void) = (int32_t (*)(void))(uintptr_t)fn_addr;
    return fn();
#else
    (void)base;
    (void)abi;
    return -1;
#endif
}

static uint32_t dev_arena_map(void *ctx, uint32_t size)
{
    (void)ctx;
    return dev_map(size, 3);
}

static void dev_arena_unmap(void *ctx, uint32_t base, uint32_t size)
{
    (void)ctx;
    dev_unmap(base, size);
}

/* ---------------- 声明式原生钩子设备侧 ops ---------------- */
#if defined(__arm__)
static int32_t dev_nh_base_addr(void *ctx, uint32_t base_kind, uint32_t *out)
{
    (void)ctx;
    if (!out)
        return -1;
    if (base_kind == A7C_NHOOK_BASE_ABS) {
        *out = 0u;
        return 0;
    }
    if (base_kind == A7C_NHOOK_BASE_LIBOBJ) {
        *out = zvc_ui_libobj_base();
        return *out ? 0 : -1;
    }
    if (base_kind == A7C_NHOOK_BASE_VIEW) {
        *out = zvc_ui_binding.view_base;
        return *out ? 0 : -1;
    }
    return -1;
}

static int32_t dev_nh_mem_read(void *ctx, uint32_t va, void *buf, uint32_t len)
{
    (void)ctx;
    if (!va || (!buf && len))
        return -1;
    const volatile uint8_t *s = (const volatile uint8_t *)(uintptr_t)va;
    uint8_t *d = (uint8_t *)buf;
    for (uint32_t i = 0; i < len; i++)
        d[i] = s[i];
    return 0;
}

static int32_t dev_nh_mem_write16(void *ctx, uint32_t va, uint16_t v)
{
    (void)ctx;
    if (!va || (va & 1u))
        return -1;
    *(volatile uint16_t *)(uintptr_t)va = v;
    return 0;
}

static int32_t dev_nh_mem_write32(void *ctx, uint32_t va, uint32_t v)
{
    (void)ctx;
    if (!va || (va & 3u))
        return -1;
    *(volatile uint32_t *)(uintptr_t)va = v;
    return 0;
}

static int32_t dev_nh_mem_protect(void *ctx, uint32_t va, uint32_t len,
                                  uint32_t prot)
{
    (void)ctx;
    if (!va || !len)
        return -1;
    long rc = svc6(125L, (long)va, (long)len, (long)prot, 0L, 0L, 0L);
    return rc < 0 ? -1 : 0;
}

static void dev_nh_cacheflush(void *ctx, uint32_t start, uint32_t end)
{
    (void)ctx;
    dev_cacheflush(start, end);
}

static void *dev_nh_alloc_stub(void *ctx, uint32_t bytes)
{
    (void)ctx;
    return (void *)(uintptr_t)dev_map(bytes, 7);
}

static const void *dev_nh_current_owner(void *ctx)
{
    (void)ctx;
    if (g_current_mod)
        return g_current_mod;
    if (g_active_owner)
        return g_active_owner;
    if (g_load_owner)
        return g_load_owner_mod ? (const void *)g_load_owner_mod : g_load_owner;
    return 0;
}
#else
static int32_t dev_nh_base_addr(void *ctx, uint32_t base_kind, uint32_t *out)
{
    (void)ctx;
    if (out)
        *out = 0u;
    return base_kind == A7C_NHOOK_BASE_ABS ? 0 : -1;
}
static int32_t dev_nh_mem_read(void *ctx, uint32_t va, void *buf, uint32_t len)
{
    (void)ctx; (void)va; (void)buf; (void)len;
    return -1;
}
static int32_t dev_nh_mem_write16(void *ctx, uint32_t va, uint16_t v)
{
    (void)ctx; (void)va; (void)v;
    return -1;
}
static int32_t dev_nh_mem_write32(void *ctx, uint32_t va, uint32_t v)
{
    (void)ctx; (void)va; (void)v;
    return -1;
}
static int32_t dev_nh_mem_protect(void *ctx, uint32_t va, uint32_t len,
                                  uint32_t prot)
{
    (void)ctx; (void)va; (void)len; (void)prot;
    return -1;
}
static void dev_nh_cacheflush(void *ctx, uint32_t start, uint32_t end)
{
    (void)ctx; (void)start; (void)end;
}
static void *dev_nh_alloc_stub(void *ctx, uint32_t bytes)
{
    (void)ctx; (void)bytes;
    return 0;
}
static const void *dev_nh_current_owner(void *ctx)
{
    (void)ctx;
    if (g_current_mod)
        return g_current_mod;
    if (g_active_owner)
        return g_active_owner;
    if (g_load_owner)
        return g_load_owner_mod ? (const void *)g_load_owner_mod : g_load_owner;
    return 0;
}
#endif

static const A7cNativeHookOps g_nh_ops = {
    .ctx = 0,
    .base_addr = dev_nh_base_addr,
    .mem_read = dev_nh_mem_read,
    .mem_write16 = dev_nh_mem_write16,
    .mem_write32 = dev_nh_mem_write32,
    .mem_protect = dev_nh_mem_protect,
    .cacheflush = dev_nh_cacheflush,
    .alloc_stub = dev_nh_alloc_stub,
    .current_owner = dev_nh_current_owner,
};

static void dev_owner_begin(void *ctx, const void *token, uint32_t ram_budget);
static void dev_owner_end(void *ctx);
static void dev_owner_rollback(void *ctx, const void *token);
static int32_t dev_mod_add(void *ctx, const void *token, const A7cUiModule *m,
                           uint32_t ram_budget, const char *file_id);
static void dev_mod_page7(void *ctx, const A7cUiModule *m,
                          const A7cPage7Def *def);
static void dev_mod_remove(void *ctx, const A7cUiModule *m);
static int32_t dev_mod_busy(void *ctx, const A7cUiModule *m);
static int32_t dev_mod_hooks(void *ctx, const void *token, const A7cUiModule *m,
                             const A7cNativeHookDef *def, uint32_t base,
                             uint32_t span);
static void dev_mod_hooks_remove(void *ctx, const A7cUiModule *m);
static int32_t dev_mod_cmds(void *ctx, const A7cUiModule *m,
                            const A7cCmdDef *def, uint32_t base, uint32_t span);
static void dev_mod_cmds_remove(void *ctx, const A7cUiModule *m);

static const A7cModOps g_mod_ops = {
    .ctx = 0,
    .list_mods = dev_list_mods,
    .read_mod = dev_read_mod,
    .map_tmp = dev_map_tmp,
    .unmap_tmp = dev_unmap_tmp,
    .map_image = dev_map_image,
    .unmap_image = dev_unmap_image,
    .image_base = dev_image_base,
    .flush_image = dev_flush_image,
    .call_entry = dev_call_entry,
    .call_init = dev_call_init,
    .owner_begin = dev_owner_begin,
    .owner_end = dev_owner_end,
    .owner_rollback = dev_owner_rollback,
    .mod_add = dev_mod_add,
    .mod_page7 = dev_mod_page7,
    .mod_hooks = dev_mod_hooks,
    .mod_hooks_remove = dev_mod_hooks_remove,
    .mod_cmds = dev_mod_cmds,
    .mod_cmds_remove = dev_mod_cmds_remove,
    .mod_remove = dev_mod_remove,
    .mod_busy = dev_mod_busy,
};

static const A7cArenaOps g_arena_ops = {
    .ctx = 0,
    .map = dev_arena_map,
    .unmap = dev_arena_unmap,
};

/* ---------------- 装载归属与注册表衔接 ---------------- */
static void dev_owner_begin(void *ctx, const void *token, uint32_t ram_budget)
{
    (void)ctx;
    (void)ram_budget;
    g_load_owner = token;
}

static void dev_owner_end(void *ctx)
{
    (void)ctx;
    g_load_owner = 0;
    g_load_owner_mod = 0;
}

static void dev_owner_rollback(void *ctx, const void *token)
{
    (void)ctx;
    titles_remove_owner(token);
    hooks_remove_owner(token);
    g_load_owner_mod = 0;
}

static int32_t dev_mod_add(void *ctx, const void *token, const A7cUiModule *m,
                           uint32_t ram_budget, const char *file_id)
{
    (void)ctx;
    (void)file_id;
    int32_t rc = zvc_ui_registry_add(m);
    if (rc != 0)
        return rc;
    if (a7c_arena_register(m, ram_budget) != 0) {
        zvc_ui_registry_remove(m);
        return (int32_t)A7C_MOD_FAIL_NOMEM;
    }
    titles_retarget(token, m);
    hooks_retarget(token, m);
    if (g_load_owner == token)
        g_load_owner_mod = m;
    return 0;
}

static void dev_mod_page7(void *ctx, const A7cUiModule *m,
                          const A7cPage7Def *def)
{
    (void)ctx;
    a7c_ui_page7_register(m, def);
}

static int32_t dev_mod_hooks(void *ctx, const void *token, const A7cUiModule *m,
                             const A7cNativeHookDef *def, uint32_t base,
                             uint32_t span)
{
    (void)ctx;
    (void)token;
    return a7c_native_hooks_install(m, def, base, span);
}

static void dev_mod_hooks_remove(void *ctx, const A7cUiModule *m)
{
    (void)ctx;
    a7c_native_hooks_uninstall(m);
}

static int32_t dev_mod_cmds(void *ctx, const A7cUiModule *m,
                            const A7cCmdDef *def, uint32_t base, uint32_t span)
{
    (void)ctx;
    int32_t rc = a7c_ui_cmd_register(m, def, base, span);
    if (rc != 0)
        return rc;
    if (m->kind == (uint32_t)ZVC_UI_KIND_CMD && a7c_ui_cmd_count(m) > 0u) {
        /* 仅声明命令、未显式导出 a7c_mod_page7 时由核心合成 page7 入口；
         * 模块若导出显式入口，loader 的 mod_page7 随后会覆盖此合成项。 */
        A7cPage7Def p7;
        p7.count = 1u;
        p7.entries[0].title = m->title;
        p7.entries[0].route = 0u;
        p7.entries[0].kind = A7C_PAGE7_KIND_PAGE;
        p7.entries[0].order = m->order;
        a7c_ui_page7_register(m, &p7);
    }
    return 0;
}

static void dev_mod_cmds_remove(void *ctx, const A7cUiModule *m)
{
    (void)ctx;
    a7c_ui_cmd_remove(m);
}

static void dev_mod_remove(void *ctx, const A7cUiModule *m)
{
    (void)ctx;
    if (!m)
        return;
    a7c_native_hooks_uninstall(m);
    a7c_ui_cmd_remove(m);
    a7c_ui_page7_remove(m);
    titles_remove_owner(m);
    hooks_remove_owner(m);
    a7c_ui_pool_release(m);
    a7c_arena_unregister(m);
    zvc_ui_registry_remove(m);
}

static int32_t dev_mod_busy(void *ctx, const A7cUiModule *m)
{
    (void)ctx;
    if (!m)
        return 0;
    return (g_current_mod == m || g_active_owner == (const void *)m ||
            g_lifecycle_busy) ? 1 : 0;
}

/* ================= 宿主函数表 ================= */
static void *host_mem_alloc(uint32_t bytes, uint32_t align)
{
    return a7c_arena_alloc_current(bytes, align);
}

static uint32_t host_mem_used(void)
{
    return a7c_arena_used_current();
}

void *a7c_ui_mem_alloc(uint32_t bytes, uint32_t align)
{
    return host_mem_alloc(bytes, align);
}

uint32_t a7c_ui_mem_used(void)
{
    return host_mem_used();
}

static const A7cUiHost g_host = {
    .struct_size = (uint32_t)sizeof(A7cUiHost),
    .abi = A7C_UI_HOST_ABI,
    .libobj_base = zvc_ui_libobj_base,
    .libobj_addr = zvc_ui_libobj_addr,
    .layer_new = zvc_ui_layer_new,
    .layer_top = zvc_ui_layer_top,
    .layer_active = zvc_ui_layer_active,
    .layer_show = zvc_ui_layer_show,
    .layer_hide = zvc_ui_layer_hide,
    .pool_alloc = zvc_ui_pool_alloc,
    .fbits = zvc_ui_fbits,
    .panel_color = zvc_ui_panel_color,
    .panel_rect_i = zvc_ui_panel_rect_i,
    .panel_rect = zvc_ui_panel_rect,
    .panel_init = zvc_ui_panel_init,
    .panel_init_i = zvc_ui_panel_init_i,
    .label_font = zvc_ui_label_font,
    .label_init = zvc_ui_label_init,
    .label_init_i = zvc_ui_label_init_i,
    .label_text = zvc_ui_label_text,
    .label_attr = zvc_ui_label_attr,
    .view = zvc_ui_view,
    .pool = zvc_ui_pool,
    .launch = zvc_ui_launch,
    .text = a7c_ui_text,
    .title_register = a7c_ui_title_register,
    .mem_alloc = host_mem_alloc,
    .mem_used = host_mem_used,
    .hook_add = a7c_ui_hook_add,
    .hook_del = a7c_ui_hook_del,
    .view_base = a7c_ui_view_base,
    /* v2-v4 业务服务组已废弃：LUT 运行期与包管理迁入 LUTSEL/LUTMGR 模块，
     * 模块只使用 v7 通用服务。字段保留为 NULL 以兼容 v7 结构尺寸。 */
    .lv_reload_bundle = 0,
    .lv_get = 0,
    .lv_set = 0,
    .lv_get_slot = 0,
    .lv_set_slot = 0,
    .pack_list = 0,
    .pack_import_list = 0,
    .pack_activate = 0,
    .pack_import_one = 0,
    .pack_delete = 0,
    .pack_load_state = 0,
    .pack_save_state = 0,
    .pack_sync_state = 0,
    .reopen_menu_tab7 = a7c_ui_reopen_menu_tab7,
    .lv_state_base = 0,
    .service_get = a7c_ui_service_get,
};

_Static_assert(A7C_MOD_HOST_ABI == A7C_UI_HOST_ABI, "parser/host ABI mismatch");
_Static_assert(A7C_MOD_ABI_FLOOR == A7C_UI_HOST_ABI_MIN, "parser/host ABI floor mismatch");
#if defined(__arm__)
_Static_assert(sizeof(A7cUiHost) == A7C_UI_HOST_V7_SIZE, "A7cUiHost ABI size");
_Static_assert(offsetof(A7cUiHost, service_get) == A7C_UI_HOST_V5_SIZE,
               "v7 view prefix");
#endif

/* 核心通用服务：合成 MENU 回第 7 页签（ui_core.c 实现）。 */
int32_t a7c_ui_reopen_menu_tab7(void)
{
    zvc_ui_reopen_menu_tab7();
    return 0;
}

/* 通用 UI 框架查询：viewUnified2 运行期基址（不含 LUT 状态）。 */
uint32_t a7c_ui_view_base(void)
{
    return zvc_ui_binding.view_base;
}

const A7cUiHost *a7c_ui_host(void)
{
    return &g_host;
}

/* v5/v6 只读兼容视图：
 * - v5：v1-v4 前缀 184 B（覆写 struct_size/abi）；
 * - v6：v1-v4 前缀 184 B + 遗留 4 个 wifi 函数指针（ARM 上填 legacy 适配器，
 *   保证未重编的 v6 模块可继续运行）。
 * v7 主表本身已不含 wifi 字段（service_get 位于 184）。 */
static uint32_t g_host_views_built;
__attribute__((aligned(4))) static uint8_t g_host_v5[A7C_UI_HOST_V5_SIZE];
__attribute__((aligned(4))) static uint8_t g_host_v6[A7C_UI_HOST_V6_SIZE];

static void view_put32(uint8_t *d, uint32_t off, uint32_t v)
{
    d[off] = (uint8_t)v;
    d[off + 1u] = (uint8_t)(v >> 8);
    d[off + 2u] = (uint8_t)(v >> 16);
    d[off + 3u] = (uint8_t)(v >> 24);
}

static void host_views_build(void)
{
    if (g_host_views_built)
        return;
    const uint8_t *src = (const uint8_t *)&g_host;
    for (uint32_t i = 0; i < A7C_UI_HOST_V5_SIZE; i++) {
        g_host_v5[i] = src[i];
        g_host_v6[i] = src[i];
    }
    for (uint32_t i = A7C_UI_HOST_V5_SIZE; i < A7C_UI_HOST_V6_SIZE; i++)
        g_host_v6[i] = 0u;
    a7c_ui_wifi_fill_v6_view(g_host_v6);
    view_put32(g_host_v5, 0u, A7C_UI_HOST_V5_SIZE);
    view_put32(g_host_v5, 4u, 5u);
    view_put32(g_host_v6, 0u, A7C_UI_HOST_V6_SIZE);
    view_put32(g_host_v6, 4u, 6u);
    g_host_views_built = 1u;
}

const A7cUiHost *a7c_ui_host_view(uint32_t abi)
{
    if (abi == A7C_UI_HOST_ABI)
        return &g_host;
    host_views_build();
    if (abi == 6u)
        return (const A7cUiHost *)(const void *)g_host_v6;
    if (abi == 5u)
        return (const A7cUiHost *)(const void *)g_host_v5;
    return 0;
}

void a7c_ui_services_init(void)
{
    static u32 inited;
    if (inited)
        return;
    inited = 1u;
    a7c_mod_loader_set_ops(&g_mod_ops);
    a7c_native_hooks_set_ops(&g_nh_ops);
    a7c_arena_set_ops(&g_arena_ops);
}
