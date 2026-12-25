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
#define A7C_TITLE_MAX 48u

typedef struct {
    const char *txt;
    const void *owner;
    u8 used;
} A7cTitleEnt;

/* 固定槽位表：回收只清 used 标记，ID 下标不复位/不移动，保证其它模块动态文案 ID 稳定。 */
static A7cTitleEnt g_titles[A7C_TITLE_MAX];
static u32 g_title_count; /* 已使用过的最大槽位高水位 */

/* ================= 钩子节点表 ================= */
/* 2026-12-25 扩容 8→16：boot 守卫（2）+ 会话钩子（LUTSEL VIEW 5 / LCD HUD 2 /
 * WIFI TOUCH 1 / LUTMGR FRAME_PUMP 1 / hub 或命令页 TOUCH 1）峰值可达 11；
 * 各模块仍须成对 add/del，不得依赖常驻占用。 */
#define A7C_HOOK_MAX 16u

typedef struct {
    u32 kind;
    void *fn;
    u32 arg;
    const void *owner;
} A7cHookNode;

static A7cHookNode g_hooks[A7C_HOOK_MAX];
static u32 g_hook_count;
/* 事件线程（EVT 分发）与 UI 线程（enter/leave add/del）共享钩子表：
 * 用极短自旋锁只保护表读写与快照复制，回调一律在锁外执行（允许回调内
 * 再次 add/del 自身钩子，避免递归死锁）。 */
static volatile int g_hook_lock;

static void hooks_lock(void)
{
    while (__sync_lock_test_and_set(&g_hook_lock, 1)) {
        while (g_hook_lock)
            __sync_synchronize();
    }
}

static void hooks_unlock(void)
{
    __sync_synchronize();
    __sync_lock_release(&g_hook_lock);
}

/* ================= 按 owner 的 UI 池分槽 ================= */
typedef struct {
    const A7cUiModule *owner;
    void *ptr;
    u32 bytes;
} A7cPoolSlot;

#define A7C_POOL_OWNERS (A7C_UI_MAX_MODULES + 1u) /* 模块 + 核心命令页伪 owner */
static A7cPoolSlot g_pools[A7C_POOL_OWNERS];
static u32 g_pool_total;

/* ================= 归属上下文 ================= */
static const void *g_load_owner;
static const A7cUiModule *g_load_owner_mod; /* 装载期 token 解析到的已注册模块 */
static const void *g_active_owner;
static const void *g_owner_stack[8];
static u32 g_owner_depth;
static const A7cUiModule *g_current_mod;
static volatile int g_lifecycle_busy;

/* EVT 钩子回调可能运行在输入线程：用独立 dispatch owner + gettid 识别线程，
 * 不写全局 owner 栈，避免与 UI 线程 enter/leave 的归属上下文互相覆盖。 */
static struct {
    volatile long tid;
    const void *volatile owner;
} g_ds;

static long hooks_gettid(void)
{
#if defined(__arm__)
    register uint32_t r7 __asm__("r7") = 224u;
    register uint32_t r0 __asm__("r0") = 0u;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r7) : "memory");
    return (long)r0;
#else
    return 1L;
#endif
}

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
    /* 装载期：a7c_mod_entry 阶段归属镜像 token（供 mod_add 后 retarget）；
     * mod_add 成功后归属已注册模块 m，保证 a7c_mod_init 内注册的文案/钩子
     * 在卸载/回滚时能按模块回收。 */
    if (g_load_owner)
        return g_load_owner_mod ? (const void *)g_load_owner_mod : g_load_owner;
    const void *d = g_ds.owner;
    if (d && hooks_gettid() == g_ds.tid)
        return d;
    return g_active_owner;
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
uint32_t a7c_ui_title_register(const char *txt)
{
    if (!txt)
        return A7C_UI_TITLE_FAIL;
    for (u32 i = 0; i < g_title_count; i++) {
        const A7cTitleEnt *e = &g_titles[i];
        if (e->used && str_eq(e->txt, txt))
            return (u32)ZVC_TXT_COUNT + i;
    }
    u32 slot = g_title_count;
    for (u32 i = 0; i < g_title_count; i++) {
        if (!g_titles[i].used) {
            slot = i;
            break;
        }
    }
    if (slot == g_title_count) {
        if (g_title_count >= A7C_TITLE_MAX)
            return A7C_UI_TITLE_FAIL;
        g_title_count++;
    }
    A7cTitleEnt *e = &g_titles[slot];
    e->txt = txt;
    e->owner = cur_owner();
    e->used = 1u;
    return (u32)ZVC_TXT_COUNT + slot;
}

int a7c_ui_title_valid(uint32_t id)
{
    if (id < (u32)ZVC_TXT_COUNT)
        return 1;
    u32 idx = id - (u32)ZVC_TXT_COUNT;
    return idx < g_title_count && g_titles[idx].used;
}

const char *a7c_ui_text(uint32_t id)
{
    if (id < (u32)ZVC_TXT_COUNT)
        return zvc_sd_lang_text(id);
    u32 idx = id - (u32)ZVC_TXT_COUNT;
    if (idx >= g_title_count || !g_titles[idx].used)
        return "";
    const A7cTitleEnt *e = &g_titles[idx];
    return e->txt ? e->txt : "";
}

static void titles_remove_owner(const void *owner)
{
    for (u32 i = 0; i < g_title_count; i++) {
        A7cTitleEnt *e = &g_titles[i];
        if (!e->used || e->owner != owner)
            continue;
        e->txt = 0;
        e->owner = 0;
        e->used = 0u;
    }
}

static void titles_retarget(const void *from, const void *to)
{
    for (u32 i = 0; i < g_title_count; i++) {
        if (g_titles[i].used && g_titles[i].owner == from)
            g_titles[i].owner = to;
    }
}

/* ---------------- 钩子 ---------------- */
int32_t a7c_ui_hook_add(uint32_t kind, void *fn, uint32_t arg)
{
    if (!fn || kind < A7C_HOOK_EVT_PUSH || kind > A7C_HOOK_TOUCH)
        return -1;
    hooks_lock();
    for (u32 i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].kind == kind && g_hooks[i].fn == fn) {
            g_hooks[i].arg = arg;
            hooks_unlock();
            return 0;
        }
    }
    if (g_hook_count >= A7C_HOOK_MAX) {
        hooks_unlock();
        return -1;
    }
    int need_install = 1;
    for (u32 i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].kind == kind) {
            need_install = 0;
            break;
        }
    }
    hooks_unlock();
    /* 跳板安装涉及 mprotect/写码，放在表锁之外执行（仅首个同类节点安装），
     * 避免输入线程在表锁上自旋等待较长操作。 */
    if (need_install) {
        if (kind == A7C_HOOK_EVT_PUSH) {
            if (a7c_ui_evt_hook_install() != 0)
                return -1;
        } else if (kind == A7C_HOOK_FRAME_PUMP || kind == A7C_HOOK_TOUCH) {
            if (a7c_ui_pump_hook_install() != 0)
                return -1;
        }
    }
    hooks_lock();
    /* 安装期间表可能已被其它线程修改：重新检查去重与容量。 */
    for (u32 i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].kind == kind && g_hooks[i].fn == fn) {
            g_hooks[i].arg = arg;
            hooks_unlock();
            return 0;
        }
    }
    if (g_hook_count >= A7C_HOOK_MAX) {
        hooks_unlock();
        return -1;
    }
    A7cHookNode *n = &g_hooks[g_hook_count++];
    n->kind = kind;
    n->fn = fn;
    n->arg = arg;
    n->owner = cur_owner();
    hooks_unlock();
    return 0;
}

int32_t a7c_ui_hook_del(uint32_t kind, void *fn)
{
    if (!fn)
        return -1;
    /* 必须在模块 owner 上下文内摘除自己的节点；无 owner 上下文拒绝，
     * 避免核心/宿主路径误删其它模块钩子（docs/40-UI与菜单/42）。 */
    const void *me = cur_owner();
    if (!me)
        return -1;
    hooks_lock();
    for (u32 i = 0; i < g_hook_count; i++) {
        A7cHookNode *n = &g_hooks[i];
        if (n->kind != kind || n->fn != fn)
            continue;
        if (n->owner != me) {
            hooks_unlock();
            return -1;
        }
        for (u32 j = i + 1u; j < g_hook_count; j++)
            g_hooks[j - 1u] = g_hooks[j];
        g_hook_count--;
        hooks_unlock();
        return 0;
    }
    hooks_unlock();
    return -1;
}

static void hooks_remove_owner(const void *owner)
{
    hooks_lock();
    u32 w = 0;
    for (u32 i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].owner == owner)
            continue;
        if (w != i)
            g_hooks[w] = g_hooks[i];
        w++;
    }
    g_hook_count = w;
    hooks_unlock();
}

static void hooks_retarget(const void *from, const void *to)
{
    hooks_lock();
    for (u32 i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].owner == from)
            g_hooks[i].owner = to;
    }
    hooks_unlock();
}

int32_t a7c_ui_hooks_evt_dispatch(uint32_t mgr, uint32_t ev, uint32_t flag)
{
    A7cUiHookFn fns[A7C_HOOK_MAX];
    u32 args[A7C_HOOK_MAX];
    const void *owners[A7C_HOOK_MAX];
    u32 n = 0;
    hooks_lock();
    for (u32 i = 0; i < g_hook_count && n < A7C_HOOK_MAX; i++) {
        if (g_hooks[i].kind != A7C_HOOK_EVT_PUSH)
            continue;
        fns[n] = (A7cUiHookFn)g_hooks[i].fn;
        args[n] = g_hooks[i].arg;
        owners[n] = g_hooks[i].owner;
        n++;
    }
    hooks_unlock();
    for (u32 i = 0; i < n; i++) {
        g_ds.tid = hooks_gettid();
        __sync_synchronize();
        g_ds.owner = owners[i];
        int32_t rc = fns[i](mgr, ev, flag, args[i]);
        __sync_synchronize();
        g_ds.owner = 0;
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
    hooks_lock();
    for (u32 i = 0; i < g_hook_count && n < A7C_HOOK_MAX; i++) {
        if (g_hooks[i].kind != A7C_HOOK_FRAME_PUMP)
            continue;
        fns[n] = (A7cUiHookFn)g_hooks[i].fn;
        args[n] = g_hooks[i].arg;
        owners[n] = g_hooks[i].owner;
        n++;
    }
    hooks_unlock();
    for (u32 i = 0; i < n; i++) {
        owner_push(owners[i]);
        (void)fns[i](0u, 0u, 0u, args[i]);
        owner_pop();
    }
}

/* 触摸钩子：是否注册、向当前活跃模块分发（返回 1=消费/停止）。 */
int a7c_ui_hooks_touch_active(void)
{
    int active = 0;
    hooks_lock();
    for (u32 i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].kind == A7C_HOOK_TOUCH) {
            active = 1;
            break;
        }
    }
    hooks_unlock();
    return active;
}

int32_t a7c_ui_hooks_touch_dispatch(const ZvcUiTouchEvent *ev)
{
    if (!ev || !g_current_mod)
        return 0;
    A7cUiTouchFn fns[A7C_HOOK_MAX];
    u32 args[A7C_HOOK_MAX];
    const void *owners[A7C_HOOK_MAX];
    u32 n = 0;
    hooks_lock();
    for (u32 i = 0; i < g_hook_count && n < A7C_HOOK_MAX; i++) {
        if (g_hooks[i].kind != A7C_HOOK_TOUCH)
            continue;
        /* 仅当前活跃模块的节点参与分发；无活跃模块不广播。 */
        if (g_hooks[i].owner != (const void *)g_current_mod)
            continue;
        fns[n] = (A7cUiTouchFn)g_hooks[i].fn;
        args[n] = g_hooks[i].arg;
        owners[n] = g_hooks[i].owner;
        n++;
    }
    hooks_unlock();
    for (u32 i = 0; i < n; i++) {
        owner_push(owners[i]);
        int32_t rc = fns[i](ev, args[i]);
        owner_pop();
        if (rc)
            return rc;
    }
    return 0;
}

/* 原生 view 五站点同步回调（v4）：首个匹配钩子执行并返回其值。
 * 核心只向当前活跃 VIEW 模块（g_current_mod）的钩子分发，模块无需自判 armed；
 * 无活跃模块时一律不派发（enter 失败/退出后残留节点不会误接管原厂视图）。 */
int32_t a7c_ui_hooks_view_call(uint32_t kind, uint32_t a, uint32_t b,
                               uint32_t c, int32_t *out)
{
    if (out)
        *out = 0;
    if (!g_current_mod)
        return 0;
    A7cUiHookFn fn = 0;
    u32 arg = 0u;
    const void *owner = 0;
    hooks_lock();
    for (u32 i = 0; i < g_hook_count; i++) {
        if (g_hooks[i].kind != kind)
            continue;
        if (g_hooks[i].owner != (const void *)g_current_mod)
            continue;
        fn = (A7cUiHookFn)g_hooks[i].fn;
        arg = g_hooks[i].arg;
        owner = g_hooks[i].owner;
        break;
    }
    hooks_unlock();
    if (!fn)
        return 0;
    owner_push(owner);
    int32_t rc = fn(a, b, c, arg);
    owner_pop();
    if (out)
        *out = rc;
    return 1;
}

/* ---------------- UI 池分槽 ---------------- */
void *a7c_ui_pool_get(const A7cUiModule *m, uint32_t bytes)
{
    if (!m || !bytes)
        return 0;
    u32 cap = ZVC_UI_BYTES(m->panel_budget, m->label_budget);
    if (bytes > cap)
        return 0;
    for (u32 i = 0; i < A7C_POOL_OWNERS; i++) {
        A7cPoolSlot *s = &g_pools[i];
        if (s->owner == m)
            return s->bytes >= bytes ? s->ptr : 0;
    }
    if (g_pool_total + bytes >
        ZVC_UI_BYTES(ZVC_UI_MAX_PANELS, ZVC_UI_MAX_LABELS))
        return 0;
    u32 slot = A7C_POOL_OWNERS;
    for (u32 i = 0; i < A7C_POOL_OWNERS; i++) {
        if (!g_pools[i].owner) {
            slot = i;
            break;
        }
    }
    if (slot >= A7C_POOL_OWNERS)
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
    for (u32 i = 0; i < A7C_POOL_OWNERS; i++) {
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

static int32_t dev_protect_image(void *ctx, uint8_t *img, uint32_t span,
                                 const uint8_t *prots, uint32_t pages)
{
    (void)ctx;
    (void)span;
    if (!img || !prots)
        return -1;
    uint32_t base = (uint32_t)(uintptr_t)img;
    for (uint32_t i = 0; i < pages; i++) {
        uint32_t p = prots[i] ? (uint32_t)prots[i] : 1u;
        if (svc6(125L, (long)(base + i * 0x1000u), 0x1000L, (long)p,
                 0L, 0L, 0L) != 0)
            return -1;
    }
    return 0;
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
static int32_t dev_protect_image(void *ctx, uint8_t *img, uint32_t span,
                                 const uint8_t *prots, uint32_t pages)
{
    (void)ctx; (void)img; (void)span; (void)prots; (void)pages;
    return 0;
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

/* 共享 SD 目录扫描缓冲：本文件模块扫描与 host_svc SD.list 共用一份，
 * 避免 ui_core / host_svc 各存一份 find_info + ents（约 5.8 KB BSS）。 */
static uint8_t g_sd_find_info[ZVC_FSYS_FIND_INFO_BYTES]
    __attribute__((aligned(8)));
static ZvcFsysListEntry g_sd_ents[A7C_UI_SD_MAX_LIST] __attribute__((aligned(8)));

int32_t a7c_ui_sd_scan_shared(const char *dir, uint32_t want, uint32_t *count,
                              const ZvcFsysListEntry **ents)
{
    const ZvcFsysApi *api = zvc_a7c_fsys_api();
    if (!api || !zvc_fsys_mounted(api))
        return -2; /* 未挂载/无 Fsys */
    if (!dir || !count || !ents || want == 0u)
        return -1;
    int n = zvc_fsys_list_dir(api, dir, "*", g_sd_find_info, g_sd_ents,
                              (int)A7C_UI_SD_MAX_LIST);
    if (n < 0)
        return -1;
    uint32_t cnt = (uint32_t)n;
    if (cnt > A7C_UI_SD_MAX_LIST)
        cnt = A7C_UI_SD_MAX_LIST;
    if (cnt > want)
        cnt = want;
    *count = cnt;
    *ents = g_sd_ents;
    return 0;
}

int32_t a7c_ui_sd_subdir_exists(const char *parent, const char *want)
{
    const ZvcFsysApi *api = zvc_a7c_fsys_api();
    if (!api || !zvc_fsys_mounted(api))
        return -1;
    if (!parent || !want)
        return -1;
    return zvc_fsys_find_entry(api, parent, want, 1, g_sd_find_info);
}

/* 仅在父目录里确认目标子目录存在，避免对不存在的目录调用 FindFirst
 * （2026-12-17 实机：扫描缺失的 B:/7CM/MODS 导致 im.elf 在 zvc_fsys_list 崩溃）。
 * 使用无输出容量上限的目录项扫描，父目录条目超过扫描上限也不会漏检。
 * 扫描缓冲与 SD 服务 list 共享（a7c_ui_sd_*，省去本文件一份 5.8 KB 静态 BSS）。 */
static int32_t dev_list_mods(void *ctx, A7cModFileEnt *out, uint32_t max)
{
    (void)ctx;
    const ZvcFsysApi *api = zvc_a7c_fsys_api();
    if (!api || !zvc_fsys_mounted(api))
        return -1;
    int pr = a7c_ui_sd_subdir_exists("B:/", "7CM");
    if (pr < 0)
        return -2;
    if (!pr)
        return 0;
    pr = a7c_ui_sd_subdir_exists("B:/7CM", "MODS");
    if (pr < 0)
        return -2;
    if (!pr)
        return 0;
    /* 目录已确认存在；通配保持 "*"（复用已在实机验证的 SD 导入路径），
     * 扩展名由本函数按后缀自行过滤。 */
    uint32_t n = 0u;
    const ZvcFsysListEntry *ents = 0;
    if (a7c_ui_sd_scan_shared(A7C_MOD_DIR, (uint32_t)A7C_MOD_SCAN_LIMIT,
                              &n, &ents) != 0)
        return -2;
    uint32_t lim = max < A7C_MOD_SCAN_LIMIT ? max : (uint32_t)A7C_MOD_SCAN_LIMIT;
    if (lim == 0u)
        return 0;
    /* 直接按 id 升序插入调用方 out[]，只保留最小的 lim 个。 */
    uint32_t cnt = 0u;
    for (uint32_t i = 0; i < n; i++) {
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
        if (cnt >= lim && !id_less(ent.id, out[lim - 1u].id))
            continue;
        u32 j = cnt < lim ? cnt : (lim - 1u);
        while (j > 0u && id_less(ent.id, out[j - 1u].id)) {
            out[j] = out[j - 1u];
            j--;
        }
        out[j] = ent;
        if (cnt < lim)
            cnt++;
    }
    return (int32_t)cnt;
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
    u32 base = p;
    /* 扩展名大小写不敏感过滤；读取优先 .7CM，失败回退 .7cm（docs/40-UI与菜单/42 §5）。 */
    static const char *const suffixes[2] = {".7CM", ".7cm"};
    for (u32 k = 0; k < 2u; k++) {
        p = base;
        const char *suf = suffixes[k];
        for (u32 i = 0; suf[i] && p < ZVC_FSYS_PATH_MAX - 1u; i++)
            path[p++] = suf[i];
        path[p] = 0;
        uint32_t len = 0;
        if (zvc_fsys_read_file(api, path, buf, cap, &len) == ZVC_FSYS_OK)
            return (int32_t)len;
    }
    return -1;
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

static int dev_nh_prot_query(void *ctx, uint32_t va, uint32_t *prot)
{
    (void)ctx;
    return a7c_ui_os_page_prot(va, prot);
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
static int32_t dev_nh_prot_query(void *ctx, uint32_t va, uint32_t *prot)
{
    (void)ctx; (void)va;
    if (prot)
        *prot = 0u;
    return -1;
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
    .mem_prot_query = dev_nh_prot_query,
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
    .protect_image = dev_protect_image,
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
    /* CMD 模块的命令页打开期间 g_cmd_target 指向它（当前模块为命令页伪模块），
     * 也视为忙，防止卸载留下悬空 def 指针。 */
    return (g_current_mod == m || g_active_owner == (const void *)m ||
            a7c_ui_cmd_page_target() == m || g_lifecycle_busy) ? 1 : 0;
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
