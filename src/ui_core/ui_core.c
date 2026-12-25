/* 统一自绘菜单核心：路由分派、生命周期、关闭宿主视图与回第 7 页签。
 *
 * 路由/入口（zvc_ui_route_state.armed）：
 *   0 原厂透传；
 *   2 统一菜单 hub（溢出兜底）；3 退出后重开菜单（page7 shim 消费）；
 *   0x10+ page7 动态入口 token（核心分配，映射到模块+route+kind）。
 * 核心只理解 page7 token 与模块 kind，不包含具体模块（含 LUT 选择）的业务规则。
 */
#include "ui_internal.h"
#include "a7c_mod_loader.h"
#include "a7c_native_hooks.h"
#include "zvc_ui_widget.h"
#include "../zvc_lang.h"
#include "../zvc_platform.h"

/* 原生事件投递（与旧 lut_view.c 中 reopen_menu_tab7 同一链）。
 * 2.02 偏移：g_pEvtMgr 槽 libObj+0x148D218（2.03 为 +0x148D210）；
 * Event::Event(ev,id,type,prio) libObj+0x8A02E8|1；EventManager::push
 * libObj+0x8A1894|1；operator new libObj+0x108C41；MENU 按下 0x150100F2。 */
#define FN_OBJ_NEW        (zvc_ui_libobj_addr(0x108C41u))
#define FN_EVT_CTOR       (zvc_ui_libobj_addr(0x8A02E8u) | 1u)
#define FN_EVT_PUSH       (zvc_ui_libobj_addr(0x8A1894u) | 1u)
#define EVT_MGR_SLOT_202  0x148D218u
#define EVT_MGR_SLOT_203  0x148D210u
#define EVT_KEY_MENU_DOWN 0x150100F2u
#define EVT_KEY_UP_DOWN   0x15010052u
#define ARMED_REOPEN_TAB7 3u

/* 返回 hub 时拦截 MENU：EventManager::push 入口（libObj+0x8A1894）自装
 * 跳板（ui_evt_hook.S，与 lcd_hud_hook.S 同站点同字节）。核心在 hub 首次
 * 进入（必先于任何模块进入）时安装；lcd_hud 之后装同一站点会失败，但其
 * evt 行为由本钩子统一委托 lcd_hud_evt_hook 保持，pump/host 不受影响。
 * 输入线程只置挂起并投递合成 UP 事件，控件切换在 UI 线程 action 完成。 */
#define EVT_PUSH_OFF    0x8A1894u
#define EVT_PUSH_RESUME 0x8A189Cu
static const uint8_t k_evt_push_orig[12] = {
    0x2du, 0xe9u, 0xf0u, 0x41u, 0x84u, 0xb0u,
    0x04u, 0x46u, 0x02u, 0xafu, 0x08u, 0x46u
};
#define EVT_KEY_MENU_MASK 0xFFFFFFF0u

#define PUMP_OFF    0x8A6CC4u
#define PUMP_RESUME 0x8A6CCCu
static const uint8_t k_pump_orig[8] = {
    0x2du, 0xe9u, 0xf0u, 0x41u, 0x04u, 0x46u, 0x21u, 0x4du
};

extern void zvc_ui_evt_resume_set(uint32_t resume);
extern uint32_t zvc_ui_evt_tramp_va(void);
extern void zvc_ui_pump_resume_set(uint32_t resume);
extern uint32_t zvc_ui_pump_tramp_va(void);

static ZvcUi g_ui;
static volatile uint32_t g_evt_state;   /* 0 未装 / 1 已装 / 2 失败 */
static uint8_t g_boot_autoload_done;
static uint8_t g_boot_autoload_wait;

static long ui_sys3(long n, long a, long b, long c);

/* 进程名检测：仅在 im.elf 内安装早期帧泵跳板（其他进程不需要）。 */
static int ui_is_im_elf(void)
{
    static const char path[] = "/proc/self/comm";
    char b[16];
    long fd = ui_sys3(5L, (long)(uintptr_t)path, 0L, 0L);
    if (fd < 0)
        return 0;
    long n = ui_sys3(3L, fd, (long)(uintptr_t)b, 15L);
    ui_sys3(6L, fd, 0L, 0L);
    return n >= 6 && b[0] == 'i' && b[1] == 'm' && b[2] == '.' &&
           b[3] == 'e' && b[4] == 'l' && b[5] == 'f';
}

/* 由 preload DT_INIT 末尾调用：等待 zvc_boot 写入 libObj 基址后安装帧泵
 * 跳板；首帧由 zvc_ui_pump_hook 自动装载 boot 模块（校准生效 hook）。 */
void zvc_ui_boot_early(void)
{
    static uint8_t tried;
    if (tried)
        return;
    tried = 1u;
    if (!ui_is_im_elf())
        return;
    for (long i = 0; i < 1000 && zvc_ui_binding.libobj_base == 0u; i++) {
        struct {
            long sec;
            long nsec;
        } ts = { 0, 2000000L };
        (void)ui_sys3(162L, (long)(uintptr_t)&ts, 0L, 0L); /* nanosleep */
    }
    if (zvc_ui_binding.libobj_base == 0u)
        return;
    a7c_ui_services_init();
    (void)a7c_ui_pump_hook_install();
}

/* page7 动态入口表（v5）：模块成功加载后登记其 a7c_mod_page7；
 * 核心分配运行期 token（A7C_P7_TOKEN_BASE 起），汇总排序后直接输出入口；
 * 仅当入口数超过 A7C_P7_DIRECT_MAX 时以「功能菜单」hub 作为末行兜底。 */
#define A7C_P7_MAX_ITEMS (A7C_UI_MAX_MODULES * A7C_PAGE7_MAX_ENTRIES + 1u)
#define A7C_P7_TOKEN_BASE 0x10u
#define A7C_P7_DIRECT_MAX 3u

typedef struct {
    const A7cUiModule *owner;
    uint32_t count;
    A7cPage7Entry entries[A7C_PAGE7_MAX_ENTRIES];
} A7cP7Slot;

/* 固定槽位：模块卸载仅清空 owner，不移位其它槽位，保证其余模块 token 稳定。 */
static A7cP7Slot g_p7_slots[A7C_UI_MAX_MODULES];
static ZvcPage7Item g_p7_items[A7C_P7_MAX_ITEMS];

static uint32_t p7_token_of(uint32_t slot, uint32_t idx)
{
    return A7C_P7_TOKEN_BASE + slot * A7C_PAGE7_MAX_ENTRIES + idx;
}

/* 显式字段复制，避免 freestanding 构建生成 memcpy 外部依赖。 */
static void p7_copy_entry(A7cPage7Entry *d, const A7cPage7Entry *s)
{
    d->title = s->title;
    d->route = s->route;
    d->kind = s->kind;
    d->order = s->order;
}

static const A7cUiModule *p7_token_lookup(uint32_t token, A7cPage7Entry *out)
{
    if (token < A7C_P7_TOKEN_BASE)
        return 0;
    uint32_t off = token - A7C_P7_TOKEN_BASE;
    uint32_t si = off / A7C_PAGE7_MAX_ENTRIES;
    uint32_t ei = off % A7C_PAGE7_MAX_ENTRIES;
    if (si >= A7C_UI_MAX_MODULES)
        return 0;
    const A7cP7Slot *slot = &g_p7_slots[si];
    if (!slot->owner || ei >= slot->count)
        return 0;
    if (out)
        p7_copy_entry(out, &slot->entries[ei]);
    return slot->owner;
}

int a7c_ui_module_hub_visible(const A7cUiModule *m)
{
    if (!m)
        return 0;
    int has_p7 = 0;
    int has_page = 0;
    for (uint32_t i = 0; i < A7C_UI_MAX_MODULES; i++) {
        const A7cP7Slot *s = &g_p7_slots[i];
        if (!s->owner || s->owner != m)
            continue;
        for (uint32_t k = 0; k < s->count; k++) {
            has_p7 = 1;
            if (s->entries[k].kind == A7C_PAGE7_KIND_PAGE)
                has_page = 1;
        }
    }
    /* 仅含钩子的命令型模块（无命令项）不进 hub。 */
    if (m->kind == (uint32_t)ZVC_UI_KIND_CMD && a7c_ui_cmd_count(m) == 0u)
        return 0;
    /* VIEW-only 入口模块不进 hub；无 page7 声明的模块保持旧行为可见。 */
    return !(has_p7 && !has_page);
}

void a7c_ui_page7_register(const A7cUiModule *m, const A7cPage7Def *def)
{
    if (!m || !def)
        return;
    a7c_ui_page7_remove(m);
    if (def->count == 0u || def->count > A7C_PAGE7_MAX_ENTRIES)
        return;
    A7cP7Slot *slot = 0;
    for (uint32_t i = 0; i < A7C_UI_MAX_MODULES; i++) {
        if (!g_p7_slots[i].owner) {
            slot = &g_p7_slots[i];
            break;
        }
    }
    if (!slot)
        return;
    slot->owner = m;
    slot->count = 0u;
    for (uint32_t i = 0; i < def->count; i++) {
        const A7cPage7Entry *e = &def->entries[i];
        if (e->kind > A7C_PAGE7_KIND_VIEW || !a7c_ui_title_valid(e->title))
            continue;
        p7_copy_entry(&slot->entries[slot->count], e);
        slot->count++;
    }
    if (!slot->count)
        slot->owner = 0;
}

void a7c_ui_page7_remove(const A7cUiModule *m)
{
    if (!m)
        return;
    for (uint32_t i = 0; i < A7C_UI_MAX_MODULES; i++) {
        if (g_p7_slots[i].owner == m) {
            g_p7_slots[i].owner = 0;
            g_p7_slots[i].count = 0u;
            return;
        }
    }
}

typedef struct {
    A7cPage7Entry entry;
    const A7cUiModule *owner;
    uint32_t token;
} A7cP7Sort;

static int p7_owner_less(const A7cUiModule *a, const A7cUiModule *b)
{
    const char *x = a && a->id ? a->id : "";
    const char *y = b && b->id ? b->id : "";
    while (*x && *x == *y) {
        x++;
        y++;
    }
    return (unsigned char)*x < (unsigned char)*y;
}

const ZvcPage7Item *zvc_ui_page7_entries(uint32_t *count)
{
    if (count)
        *count = 0u;
    a7c_ui_registry_init();
    /* 本函数仅在菜单打开/set_root 重查入口时被调用（开机装配不会查询）：
     * 先保证声明 boot 策略的模块（LUTSEL 初始化/FL4/面板）就绪，再加载
     * on_demand 模块，避免冷开机首次打开菜单只看到 boot 入口、第二次才补全。 */
    (void)a7c_ui_modules_ensure_boot();
    (void)a7c_ui_modules_ensure_loaded();
    static A7cP7Sort tmp[A7C_UI_MAX_MODULES * A7C_PAGE7_MAX_ENTRIES];
    uint32_t n = 0;
    for (uint32_t i = 0; i < A7C_UI_MAX_MODULES; i++) {
        const A7cP7Slot *slot = &g_p7_slots[i];
        if (!slot->owner || !slot->count)
            continue;
        for (uint32_t k = 0; k < slot->count; k++) {
            if (n >= (uint32_t)(sizeof(tmp) / sizeof(tmp[0])))
                break;
            A7cP7Sort it;
            p7_copy_entry(&it.entry, &slot->entries[k]);
            it.owner = slot->owner;
            it.token = p7_token_of(i, k);
            uint32_t j = n;
            while (j > 0u &&
                   (tmp[j - 1u].entry.order > it.entry.order ||
                    (tmp[j - 1u].entry.order == it.entry.order &&
                     p7_owner_less(it.owner, tmp[j - 1u].owner)))) {
                p7_copy_entry(&tmp[j].entry, &tmp[j - 1u].entry);
                tmp[j].owner = tmp[j - 1u].owner;
                tmp[j].token = tmp[j - 1u].token;
                j--;
            }
            p7_copy_entry(&tmp[j].entry, &it.entry);
            tmp[j].owner = it.owner;
            tmp[j].token = it.token;
            n++;
        }
    }
    uint32_t out = 0;
    if (n > A7C_P7_DIRECT_MAX) {
        /* 超出直列容量：显示前 DIRECT_MAX-1 条 +「更多功能」进入 hub。 */
        for (uint32_t i = 0; i + 1u < A7C_P7_DIRECT_MAX && i < n; i++) {
            g_p7_items[out].label = a7c_ui_text(tmp[i].entry.title);
            g_p7_items[out].armed = tmp[i].token;
            out++;
        }
        if (out < A7C_P7_MAX_ITEMS) {
            g_p7_items[out].label = a7c_ui_text(ZVC_TXT_HUB_TITLE);
            g_p7_items[out].armed = ZVC_MOD_HUB_ROUTE;
            out++;
        }
    } else {
        for (uint32_t i = 0; i < n && out < A7C_P7_MAX_ITEMS; i++) {
            g_p7_items[out].label = a7c_ui_text(tmp[i].entry.title);
            g_p7_items[out].armed = tmp[i].token;
            out++;
        }
        /* 无入口时仍保留第 7 页签：有模块则显示 hub 兜底入口；无模块（SD 无
         * 7CM 文件/全部加载失败）只显示一行不可操作的提示（armed=0）。 */
        if (out == 0u && out < A7C_P7_MAX_ITEMS) {
            if (a7c_mod_loaded_count() > 0u) {
                g_p7_items[out].label = a7c_ui_text(ZVC_TXT_HUB_TITLE);
                g_p7_items[out].armed = ZVC_MOD_HUB_ROUTE;
            } else {
                g_p7_items[out].label = a7c_ui_text(ZVC_TXT_NO_MODULES);
                g_p7_items[out].armed = 0u;
            }
            out++;
        }
    }
    if (count)
        *count = out;
    return g_p7_items;
}
static volatile uint32_t g_pump_state;  /* 0 未装 / 1 已装 / 2 失败 */
static volatile uint32_t g_pending_hub; /* 输入线程置位，UI 线程 action 消费 */
static volatile uint32_t g_self_push;   /* 自合成事件只入队，不拦截不委托 */
static volatile uint32_t g_menu_cons;   /* 已消费 MENU 按下，待消费配对释放 */

static int ptr_ok(uint32_t p)
{
    return p >= 0x00100000u && p < 0x80000000u && (p & 3u) == 0u;
}

/* 非 hub 的 PAGE 模块（核心只认 kind，不出现具体模块符号）。 */
static int is_nonhub_page(const A7cUiModule *m)
{
    return m && m != &zvc_mod_hub &&
           m->kind == (uint32_t)ZVC_UI_KIND_PAGE;
}

static long ui_sys3(long n, long a, long b, long c)
{
    register uint32_t r0 __asm__("r0") = (uint32_t)a;
    register uint32_t r1 __asm__("r1") = (uint32_t)b;
    register uint32_t r2 __asm__("r2") = (uint32_t)c;
    register uint32_t r7 __asm__("r7") = (uint32_t)n;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
    return (long)r0;
}

static void ui_cacheflush(uint32_t start, uint32_t end)
{
    (void)ui_sys3(0x0f0002L, (long)start, (long)end, 0L);
}

int32_t a7c_ui_evt_hook_install(void)
{
    if (g_evt_state == 1u)
        return 0;
    if (g_evt_state == 2u)
        return -1;
    uint32_t va = zvc_ui_libobj_addr(EVT_PUSH_OFF);
    if (!va) {
        g_evt_state = 2u;
        return -1;
    }
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)va;
    for (uint32_t i = 0; i < 12u; i++) {
        if (p[i] != k_evt_push_orig[i]) {
            g_evt_state = 2u;
            return -1;
        }
    }
    uint32_t page = va & ~0xFFFu;
    if (a7c_native_hooks_reserve(A7C_NHOOK_BASE_LIBOBJ, EVT_PUSH_OFF, 12u) !=
        A7C_NHOOK_OK) {
        g_evt_state = 2u;
        return -1;
    }
    if (ui_sys3(125L, (long)page, 0x1000L, 7L) != 0) {
        g_evt_state = 2u;
        return -1;
    }
    zvc_ui_evt_resume_set(zvc_ui_libobj_addr(EVT_PUSH_RESUME) | 1u);
    uint32_t tramp = zvc_ui_evt_tramp_va();
    __sync_synchronize();
    volatile uint8_t *q = (volatile uint8_t *)(uintptr_t)va;
    q[0] = 0xDFu;
    q[1] = 0xF8u;
    q[2] = 0x00u;
    q[3] = 0xF0u;
    q[4] = (uint8_t)(tramp & 0xFFu);
    q[5] = (uint8_t)((tramp >> 8) & 0xFFu);
    q[6] = (uint8_t)((tramp >> 16) & 0xFFu);
    q[7] = (uint8_t)((tramp >> 24) & 0xFFu);
    __sync_synchronize();
    ui_cacheflush(page, page + 0x1000u);
    (void)ui_sys3(125L, (long)page, 0x1000L, 5L);
    g_evt_state = 1u;
    return 0;
}

int32_t a7c_ui_pump_hook_install(void)
{
    if (g_pump_state == 1u)
        return 0;
    if (g_pump_state == 2u)
        return -1;
    uint32_t va = zvc_ui_libobj_addr(PUMP_OFF);
    if (!va) {
        g_pump_state = 2u;
        return -1;
    }
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)va;
    for (uint32_t i = 0; i < 8u; i++) {
        if (p[i] != k_pump_orig[i]) {
            g_pump_state = 2u;
            return -1;
        }
    }
    uint32_t page = va & ~0xFFFu;
    if (a7c_native_hooks_reserve(A7C_NHOOK_BASE_LIBOBJ, PUMP_OFF, 8u) !=
        A7C_NHOOK_OK) {
        g_pump_state = 2u;
        return -1;
    }
    if (ui_sys3(125L, (long)page, 0x1000L, 7L) != 0) {
        g_pump_state = 2u;
        return -1;
    }
    zvc_ui_pump_resume_set(zvc_ui_libobj_addr(PUMP_RESUME) | 1u);
    uint32_t tramp = zvc_ui_pump_tramp_va();
    __sync_synchronize();
    volatile uint8_t *q = (volatile uint8_t *)(uintptr_t)va;
    q[0] = 0xDFu;
    q[1] = 0xF8u;
    q[2] = 0x00u;
    q[3] = 0xF0u;
    q[4] = (uint8_t)(tramp & 0xFFu);
    q[5] = (uint8_t)((tramp >> 8) & 0xFFu);
    q[6] = (uint8_t)((tramp >> 16) & 0xFFu);
    q[7] = (uint8_t)((tramp >> 24) & 0xFFu);
    __sync_synchronize();
    ui_cacheflush(page, page + 0x1000u);
    (void)ui_sys3(125L, (long)page, 0x1000L, 5L);
    g_pump_state = 1u;
    return 0;
}

/* 触摸屏按帧归一化：TOUCH 服务原始状态 -> DOWN/MOVE/UP/CANCEL 事件。
 * 仅当有模块注册 A7C_HOOK_TOUCH 时轮询；其余情况完全不触碰触摸硬件，
 * 保证原厂触摸对焦/快门/回放手势不受影响（docs/40-UI与菜单/51）。 */
static struct {
    uint8_t active;
    int16_t sx, sy;
    int16_t lx, ly;
} g_touch;

static int32_t touch_abs_diff(int16_t a, int16_t b)
{
    int32_t d = (int32_t)a - (int32_t)b;
    return d < 0 ? -d : d;
}

static void touch_emit(uint32_t phase, int16_t x, int16_t y,
                       int16_t sx, int16_t sy)
{
    ZvcUiTouchEvent ev;
    ev.phase = phase;
    ev.x = x;
    ev.y = y;
    ev.sx = sx;
    ev.sy = sy;
    ev.flags = (touch_abs_diff(x, sx) > A7C_UI_TOUCH_TAP_SLOP ||
                touch_abs_diff(y, sy) > A7C_UI_TOUCH_TAP_SLOP)
                   ? ZVC_UI_TOUCH_FLAG_MOVED : 0u;
    (void)a7c_ui_hooks_touch_dispatch(&ev);
}

static void touch_cancel(void)
{
    if (!g_touch.active)
        return;
    int16_t lx = g_touch.lx, ly = g_touch.ly;
    int16_t sx = g_touch.sx, sy = g_touch.sy;
    g_touch.active = 0u;
    touch_emit(ZVC_UI_TOUCH_CANCEL, lx, ly, sx, sy);
}

void a7c_ui_touch_pump(void)
{
    /* 仅当处于自绘模块会话（armed 为 page7 token/hub 且 g_ui.mod 活跃）且存在
     * TOUCH 钩子时才轮询触摸硬件；原厂取景/回放/退出瞬态不读触摸，避免抢占。 */
    uint32_t armed = zvc_ui_route_state.armed;
    if (!g_ui.mod || armed == 0u || armed == 3u ||
        !a7c_ui_hooks_touch_active()) {
        g_touch.active = 0u;
        return;
    }
    const A7cUiService *svc = a7c_ui_service_get(A7C_UI_SVC_TOUCH, 1u);
    if (!svc || svc->version < 1u || svc->size < A7C_UI_SVC_SIZE ||
        svc->reserved != 0u || !svc->vt) {
        touch_cancel();
        return;
    }
    const A7cUiTouchVt *vt = (const A7cUiTouchVt *)svc->vt;
    A7cUiTouchRaw raw;
    raw.x = -1;
    raw.y = -1;
    raw.down = 0u;
    raw.reserved = 0u;
    int32_t rc = vt->poll ? vt->poll(&raw) : A7C_UI_TOUCH_ERR_UNAVAIL;
    if (rc != A7C_UI_TOUCH_OK) {
        touch_cancel();
        return;
    }
    int valid = raw.x >= 0 && raw.x < (int16_t)A7C_UI_TOUCH_MAX_X &&
                raw.y >= 0 && raw.y < (int16_t)A7C_UI_TOUCH_MAX_Y;
    if (raw.down) {
        if (!valid) {
            touch_cancel();
            return;
        }
        if (!g_touch.active) {
            g_touch.active = 1u;
            g_touch.sx = raw.x;
            g_touch.sy = raw.y;
            g_touch.lx = raw.x;
            g_touch.ly = raw.y;
            touch_emit(ZVC_UI_TOUCH_DOWN, raw.x, raw.y, raw.x, raw.y);
        } else if (raw.x != g_touch.lx || raw.y != g_touch.ly) {
            g_touch.lx = raw.x;
            g_touch.ly = raw.y;
            touch_emit(ZVC_UI_TOUCH_MOVE, raw.x, raw.y,
                       g_touch.sx, g_touch.sy);
        }
    } else if (g_touch.active) {
        int16_t ux = valid ? raw.x : g_touch.lx;
        int16_t uy = valid ? raw.y : g_touch.ly;
        int16_t sx = g_touch.sx, sy = g_touch.sy;
        g_touch.active = 0u;
        g_touch.lx = ux;
        g_touch.ly = uy;
        touch_emit(ZVC_UI_TOUCH_UP, ux, uy, sx, sy);
    }
}

/* 首帧自启 boot 策略模块：SD/硬件尚未就绪时每 30 帧重试，成功后只执行一次。 */
static void ui_boot_autoload_pump(void)
{
    if (g_boot_autoload_done)
        return;
    if (g_boot_autoload_wait) {
        g_boot_autoload_wait--;
        return;
    }
    a7c_ui_registry_init();
    if (a7c_ui_modules_ensure_boot() == 0u) {
        g_boot_autoload_done = 1u;
        return;
    }
    g_boot_autoload_wait = 30u;
}

/* 由 ui_evt_hook.S 泵跳板调用（UI 线程）：分发 FRAME_PUMP 钩子节点并轮询触摸。 */
void zvc_ui_pump_hook(void)
{
    if (g_self_push)
        return;
    ui_boot_autoload_pump();
    a7c_ui_hooks_pump_dispatch();
    a7c_ui_touch_pump();
}

static int push_evt_key(uint32_t id)
{
    if (!zvc_ui_libobj_base())
        return 0;
    uint32_t mgr = *(volatile uint32_t *)(zvc_ui_libobj_addr(EVT_MGR_SLOT_202));
    if (!ptr_ok(mgr))
        mgr = *(volatile uint32_t *)(zvc_ui_libobj_addr(EVT_MGR_SLOT_203));
    if (!ptr_ok(mgr))
        return 0;
    void *ev = ((void *(*)(uint32_t))FN_OBJ_NEW)(16u);
    if (!ev)
        return 0;
    ((void (*)(void *, uint32_t, uint32_t, uint32_t))FN_EVT_CTOR)(ev, id, 4u, 1u);
    g_self_push = 1u;
    __sync_synchronize();
    ((void (*)(uint32_t, void *, uint32_t))FN_EVT_PUSH)(mgr, ev, 1u);
    __sync_synchronize();
    g_self_push = 0u;
    return 1;
}

static int push_menu_key(void)
{
    return push_evt_key(EVT_KEY_MENU_DOWN);
}

/* 事件线程入口（由 ui_evt_hook.S 跳板调用）：返回 1 消费、0 放行。
 * 仅当 armed=2（hub 兜底）且当前为非 hub PAGE 模块时接管 MENU（按下/重复+
 * 配对释放），置挂起并投递合成 UP 事件唤醒 UI 线程；其余一律委托已注册钩子。 */
int32_t zvc_ui_evt_hook(uint32_t mgr, uint32_t ev, uint32_t flag)
{
    if (g_self_push)
        return 0;
    if (ev) {
        uint32_t id = *(volatile uint32_t *)(uintptr_t)(ev + 4u);
        if (id && (id & 0xFFFF0000u) == 0x15010000u &&
            (id & EVT_KEY_MENU_MASK) == (EVT_KEY_MENU_DOWN & EVT_KEY_MENU_MASK)) {
            uint32_t lo = id & 0xFu;
            if (lo == 1u) {
                if (g_menu_cons) {
                    g_menu_cons = 0u;
                    return 1;
                }
            } else if ((lo == 2u || lo == 4u) &&
                       zvc_ui_route_state.armed == ZVC_MOD_HUB_ROUTE &&
                       is_nonhub_page(g_ui.mod)) {
                g_menu_cons = 1u;
                if (!g_pending_hub) {
                    g_pending_hub = 1u;
                    (void)push_evt_key(EVT_KEY_UP_DOWN);
                }
                return 1;
            }
        }
    }
    return a7c_ui_hooks_evt_dispatch(mgr, ev, flag);
}

void zvc_ui_reopen_menu_tab7(void)
{
    uint32_t staged = zvc_ui_binding.stage_route;
    zvc_ui_route_state.armed = 0u;
    if (staged >= 0x00100000u && staged < 0x80000000u) {
        uint32_t off = (uint32_t)((uintptr_t)&zvc_ui_route_state.armed - (uintptr_t)&zvc_ui_route_state);
        *(volatile uint32_t *)(staged + off) = ARMED_REOPEN_TAB7;
    } else {
        zvc_ui_route_state.armed = ARMED_REOPEN_TAB7;
    }
    (void)push_menu_key();
}

uint32_t zvc_ui_view(const ZvcUi *ui)
{
    return ui ? ui->view : 0u;
}

void *zvc_ui_pool(ZvcUi *ui, uint32_t bytes)
{
    if (!ui || !ui->mod || !bytes)
        return 0;
    const A7cUiModule *m = ui->mod;
    void *p = a7c_ui_pool_get(m, bytes);
    if (!p)
        return 0;
    ui->pool = p;
    ui->pool_owner = m;
    ui->pool_bytes = bytes;
    return p;
}

static int32_t ui_launch_route(ZvcUi *ui, const A7cUiModule *mod, uint32_t route)
{
    a7c_ui_registry_init();
    if (!ui || !mod || mod->struct_size != (uint32_t)sizeof(A7cUiModule))
        return 0;
    int is_cmd = 0;
    if (mod->kind == (uint32_t)ZVC_UI_KIND_CMD) {
        /* 命令型模块由核心通用命令页接管渲染与交互。 */
        if (a7c_ui_cmd_activate(mod) != 0)
            return 0;
        mod = a7c_ui_cmd_page_module();
        is_cmd = 1;
    }
    if (!mod || !mod->enter) {
        if (is_cmd)
            (void)a7c_ui_cmd_activate(0);
        return 0;
    }
    const A7cUiModule *prev = ui->mod;
    g_pending_hub = 0u;
    ui->mod = mod;
    a7c_ui_services_set_current(mod);
    a7c_ui_services_set_busy(1);
    a7c_ui_enter_begin(mod);
    int32_t er = mod->enter(ui, route);
    a7c_ui_enter_end();
    if (er == 0) {
        /* 命令页 enter 失败时清目标，避免 dev_mod_busy 永久占用该模块。 */
        if (is_cmd)
            (void)a7c_ui_cmd_activate(0);
        a7c_ui_pool_release(mod);
        a7c_ui_leave_scope(mod);
        ui->mod = prev;
        a7c_ui_services_set_current(prev);
        a7c_ui_services_set_busy(0);
        return 0;
    }
    if (mod->draw) {
        a7c_ui_owner_enter(mod);
        mod->draw(ui);
        a7c_ui_owner_leave();
    }
    if (mod->kind == (uint32_t)ZVC_UI_KIND_HUD) {
        /* HUD 模块不常驻 view 0x20：投递合成 MENU 事件让固件自然关闭宿主
         * 视图，evt hook 在 host=1 时放行该事件。 */
        if (!push_menu_key()) {
            if (mod->leave) {
                a7c_ui_owner_enter(mod);
                (void)mod->leave(ui);
                a7c_ui_owner_leave();
            }
            a7c_ui_pool_release(mod);
            a7c_ui_leave_scope(mod);
            ui->mod = prev;
            a7c_ui_services_set_current(prev);
            a7c_ui_services_set_busy(0);
            return 0;
        }
    }
    a7c_ui_services_set_busy(0);
    return 1;
}

int32_t zvc_ui_launch(ZvcUi *ui, const A7cUiModule *mod)
{
    return ui_launch_route(ui, mod, 0u);
}

static int ui_view_active(void)
{
    A7cPage7Entry ent;
    const A7cUiModule *m = p7_token_lookup(zvc_ui_route_state.armed, &ent);
    return m && ent.kind == A7C_PAGE7_KIND_VIEW;
}

uint32_t zvc_ui_on_setvis(uint32_t view, int32_t row, uint32_t on)
{
    if (!ui_view_active())
        return on;
    int32_t out = (int32_t)on;
    if (a7c_ui_hooks_view_call(A7C_HOOK_VIEW_SETVIS, view, (uint32_t)row,
                               on, &out))
        return (uint32_t)out;
    return on;
}

int32_t zvc_ui_on_cursor(uint32_t view, int32_t value, int32_t item)
{
    if (!ui_view_active())
        return -1;
    int32_t out = -1;
    if (a7c_ui_hooks_view_call(A7C_HOOK_VIEW_CURSOR, view, (uint32_t)value,
                               (uint32_t)item, &out))
        return out;
    return -1;
}

int32_t zvc_ui_on_render(uint32_t view)
{
    uint32_t armed = zvc_ui_route_state.armed;
    if (ui_view_active()) {
        int32_t out = 0;
        if (a7c_ui_hooks_view_call(A7C_HOOK_VIEW_RENDER, view, 0u, 0u, &out))
            return out;
        return 0;
    }
    if (armed < 2u || armed == 3u || !g_ui.mod)
        return 0;
    /* 自绘层覆盖宿主页；render 内不改任何控件属性。 */
    zvc_ui_route_state.diag[0]++;
    return 1;
}

static int ui_key_from_raw(uint32_t raw, ZvcUiKey *key)
{
    /* 使用 if 链避免编译器生成带 PREL32 重定位的跳转表。 */
    if (raw == 20u) *key = ZVC_UI_KEY_UP;
    else if (raw == 21u) *key = ZVC_UI_KEY_DOWN;
    else if (raw == 6u) *key = ZVC_UI_KEY_LEFT;
    else if (raw == 5u) *key = ZVC_UI_KEY_RIGHT;
    else if (raw == 1u) *key = ZVC_UI_KEY_OK;
    else if (raw == 10u) *key = ZVC_UI_KEY_DIAL;
    else if (raw == 15u || raw == 17u) *key = ZVC_UI_KEY_REFRESH_PASS;
    else if (raw == 16u) *key = ZVC_UI_KEY_REFRESH;
    else return 0;
    return 1;
}

static const A7cUiModule *direct_view_enter(uint32_t view, const A7cUiModule *m,
                                            uint32_t route)
{
    if (!m || !m->enter)
        return 0;
    if (g_ui.mod)
        return g_ui.mod;
    g_ui.view = view;
    g_ui.mod = m;
    a7c_ui_services_set_current(m);
    a7c_ui_services_set_busy(1);
    a7c_ui_enter_begin(m);
    int32_t er = m->enter(&g_ui, route);
    a7c_ui_enter_end();
    if (er == 0) {
        a7c_ui_pool_release(m);
        a7c_ui_leave_scope(m);
        g_ui.mod = 0;
        g_ui.view = 0;
        a7c_ui_services_set_current(0);
        a7c_ui_services_set_busy(0);
        return 0;
    }
    a7c_ui_services_set_busy(0);
    return m;
}

int32_t zvc_ui_on_action(uint32_t view, uint32_t raw)
{
    uint32_t armed = zvc_ui_route_state.armed;
    if (armed < 2u || armed == 3u)
        return 0;
    a7c_ui_registry_init();

    if (armed == ZVC_MOD_HUB_ROUTE) {
        /* 原 hub 兼容路径（溢出兜底 / 旧构建）：沿用既有流程。 */
        if (raw != 0u && g_pending_hub) {
            /* 输入线程拦截 MENU 后投递的合成 UP 事件到达：在 UI 线程安全
             * 上下文退出当前模块并切回 hub（view 0x20 保持打开），消费该键。 */
            g_pending_hub = 0u;
            if (is_nonhub_page(g_ui.mod)) {
                const A7cUiModule *cur = g_ui.mod;
                a7c_ui_services_set_busy(1);
                if (cur->leave) {
                    a7c_ui_owner_enter(cur);
                    (void)cur->leave(&g_ui);
                    a7c_ui_owner_leave();
                }
                a7c_ui_leave_scope(cur);
                g_ui.view = view;
                g_ui.mod = &zvc_mod_hub;
                a7c_ui_services_set_current(&zvc_mod_hub);
                a7c_ui_enter_begin(&zvc_mod_hub);
                int32_t er = zvc_mod_hub.enter(&g_ui, armed);
                a7c_ui_enter_end();
                if (er == 0) {
                    g_ui.mod = 0;
                    a7c_ui_services_set_current(0);
                } else if (zvc_mod_hub.draw) {
                    a7c_ui_owner_enter(&zvc_mod_hub);
                    zvc_mod_hub.draw(&g_ui);
                    a7c_ui_owner_leave();
                }
                a7c_ui_services_set_busy(0);
            }
            return 1;
        }
        if (raw == 0u) {
            if (g_ui.mod)
                return 0;
            (void)a7c_ui_modules_ensure_loaded();
            const A7cUiModule *m = zvc_ui_find_route(armed);
            if (!m || !m->enter)
                return 0;
            g_ui.view = view;
            g_ui.mod = m;
            a7c_ui_services_set_current(m);
            if (m == &zvc_mod_hub)
                (void)a7c_ui_evt_hook_install();
            a7c_ui_services_set_busy(1);
            a7c_ui_enter_begin(m);
            int32_t er = m->enter(&g_ui, armed);
            a7c_ui_enter_end();
            if (er == 0) {
                a7c_ui_pool_release(m);
                a7c_ui_leave_scope(m);
                g_ui.mod = 0;
                g_ui.view = 0;
                a7c_ui_services_set_current(0);
                a7c_ui_services_set_busy(0);
                return 0;
            }
            if (m->draw) {
                a7c_ui_owner_enter(m);
                m->draw(&g_ui);
                a7c_ui_owner_leave();
            }
            if (zvc_ui_route_needs_host_close(m->kind, armed,
                                              m == &zvc_mod_hub)) {
                /* 非 0 armed 路由进入的 PAGE 模块：投递合成 MENU 关闭宿主
                 * 视图，模块以自绘层继续驻留。 */
                if (!push_menu_key()) {
                    if (m->leave) {
                        a7c_ui_owner_enter(m);
                        (void)m->leave(&g_ui);
                        a7c_ui_owner_leave();
                    }
                    a7c_ui_pool_release(m);
                    a7c_ui_leave_scope(m);
                    g_ui.mod = 0;
                    g_ui.view = 0;
                    a7c_ui_services_set_current(0);
                    a7c_ui_services_set_busy(0);
                    return 0;
                }
            }
            a7c_ui_services_set_busy(0);
            return 0; /* 交回原生 action 0 完成布局 */
        }
        if (!g_ui.mod || !g_ui.mod->action)
            return 0;
        g_ui.view = view;
        ZvcUiKey key;
        if (!ui_key_from_raw(raw, &key))
            return 0;
        const A7cUiModule *am = g_ui.mod;
        a7c_ui_owner_enter(am);
        a7c_ui_services_set_busy(1);
        int32_t arc = am->action(&g_ui, key);
        a7c_ui_services_set_busy(0);
        a7c_ui_owner_leave();
        return arc;
    }

    /* v5：page7 直接入口 token 分发。 */
    A7cPage7Entry ent;
    const A7cUiModule *owner = p7_token_lookup(armed, &ent);
    if (!owner)
        return 0;
    if (raw == 0u) {
        if (g_ui.mod)
            return 0;
        if (ent.kind == A7C_PAGE7_KIND_VIEW) {
            if (!direct_view_enter(view, owner, ent.route))
                return 0;
            int32_t out = 0;
            (void)a7c_ui_hooks_view_call(A7C_HOOK_VIEW_ACTION, view, 0u, 0u,
                                         &out);
            return 0; /* 交回原生 action 0 完成布局 */
        }
        g_ui.view = view;
        (void)ui_launch_route(&g_ui, owner, ent.route);
        return 0; /* 交回原生 action 0 完成布局 */
    }
    if (ent.kind == A7C_PAGE7_KIND_VIEW) {
        int32_t out = 0;
        if (!a7c_ui_hooks_view_call(A7C_HOOK_VIEW_ACTION, view, raw, 0u,
                                    &out))
            return 0;
        return out;
    }
    if (!g_ui.mod || !g_ui.mod->action)
        return 0;
    g_ui.view = view;
    ZvcUiKey key;
    if (!ui_key_from_raw(raw, &key))
        return 0;
    const A7cUiModule *am = g_ui.mod;
    a7c_ui_owner_enter(am);
    a7c_ui_services_set_busy(1);
    int32_t arc = am->action(&g_ui, key);
    a7c_ui_services_set_busy(0);
    a7c_ui_owner_leave();
    return arc;
}

void zvc_ui_on_exit(uint32_t view)
{
    uint32_t armed = zvc_ui_route_state.armed;
    if (armed == 0u || armed == 3u)
        return;
    A7cPage7Entry ent;
    const A7cUiModule *owner = 0;
    int is_view = 0;
    if (armed != ZVC_MOD_HUB_ROUTE) {
        owner = p7_token_lookup(armed, &ent);
        if (owner && ent.kind == A7C_PAGE7_KIND_VIEW)
            is_view = 1;
    }
    if (is_view) {
        const A7cUiModule *m1 = g_ui.mod;
        int32_t out = 0;
        int32_t lrc = (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7;
        (void)a7c_ui_hooks_view_call(A7C_HOOK_VIEW_EXIT, view, 0u, 0u, &out);
        if (m1) {
            if (m1->leave) {
                a7c_ui_services_set_busy(1);
                a7c_ui_owner_enter(m1);
                lrc = m1->leave(&g_ui);
                a7c_ui_owner_leave();
                a7c_ui_services_set_busy(0);
            }
            a7c_ui_leave_scope(m1);
            a7c_ui_services_set_current(0);
            g_ui.mod = 0;
            g_ui.view = 0;
        }
        g_pending_hub = 0u;
        g_menu_cons = 0u;
        zvc_ui_route_state.armed = 0u;
        /* 模块返回 CLOSE_TO_VIEW 表示视图已由原生关闭、要求停在取景/回放：
         * 不再合成 MENU 重开菜单；其余按既有约定统一回第 7 页签。 */
        if (lrc != (int32_t)ZVC_UI_LEAVE_CLOSE_TO_VIEW)
            zvc_ui_reopen_menu_tab7();
        return;
    }
    if (armed < 2u)
        return;
    const A7cUiModule *mod = g_ui.mod;
    int32_t rc = (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7;
    if (mod && mod->leave) {
        a7c_ui_owner_enter(mod);
        a7c_ui_services_set_busy(1);
        rc = mod->leave(&g_ui);
        a7c_ui_services_set_busy(0);
        a7c_ui_owner_leave();
    }
    if (mod)
        a7c_ui_leave_scope(mod);
    a7c_ui_services_set_current(0);
    g_ui.mod = 0;
    g_ui.view = 0;
    zvc_ui_route_state.armed = 0u;
    g_pending_hub = 0u;
    g_menu_cons = 0u;
    /* CLOSE_TO_HUB(3) 为历史遗留值，语义与 CLOSE_TO_TAB7 一致：统一回第 7 页签。 */
    if (rc == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_TAB7 ||
        rc == (int32_t)ZVC_UI_LEAVE_CLOSE_TO_HUB)
        zvc_ui_reopen_menu_tab7();
}
