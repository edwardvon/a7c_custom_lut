/* A7C 延迟加载器（shell-v2，Thumb freestanding）。
 *
 * 背景：im.elf 在 /etc 挂载前启动，/etc/ld.so.preload 不会把它带进来，
 * preload 的通用路由状态与逻辑本体无法由动态链接器映射进 im.elf。zvc_boot
 * 把五个 function cell 指向这里的 wrapper，并把暂存的 32 B binding /
 * 36 B 通用路由状态（ZvcUiRouteState）写进 cave；首次调用时：
 *   1. mprotect 薄壳所在页为 RWX（写 lv_ctl / 清 staged armed）；
 *   2. mmap2(PBASE, span, RWX, PRIVATE|ANON|FIXED, -1, 0)；
 *   3. open /setting/zvc/libzvc_preload.so，按 PT_LOAD 段拷贝文件镜像；
 *   4. 对 R_ARM_RELATIVE 逐项 += PBASE；
 *   5. 把暂存 binding/路由状态拷贝到 live 地址；
 *   6. 进入就绪态；每次调用前把 staged armed 同步到 live armed。
 * 任何失败都保持原厂行为（返回兜底值），不阻塞 UI 线程。
 */
#include "lv_loader_cfg.h"

typedef unsigned int u32;
typedef int i32;
typedef unsigned char u8;

extern u32 lv_ctl;
extern u8 lv_stage_bind[LV_BIND_SIZE];
extern u8 lv_stage_state[LV_ROUTE_SIZE];
extern u8 lv_shell_start[];
extern u8 __blob_end[];

#define SYS_OPEN     5
#define SYS_CLOSE    6
#define SYS_MUNMAP   91
#define SYS_MPROTECT 125
#define SYS_PREAD64  180
#define SYS_MMAP2    192

#define PAGE_SZ      0x1000u
#define PROT_RWX     7u
#define MAP_FIXED_ANON_PRIV 0x32u

static long sc6(long n, long a, long b, long c, long d, long e, long f)
{
    register long r7 __asm__("r7") = n;
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r5 __asm__("r5") = f;
    __asm__ volatile("svc 0" : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7)
                     : "memory");
    return r0;
}

static long pread64_(long fd, void *buf, u32 n, u32 off)
{
    register long r7 __asm__("r7") = SYS_PREAD64;
    register long r0 __asm__("r0") = fd;
    register long r1 __asm__("r1") = (long)buf;
    register long r2 __asm__("r2") = (long)n;
    register long r3 __asm__("r3") = 0;
    register long r4 __asm__("r4") = (long)off;
    register long r5 __asm__("r5") = 0;
    __asm__ volatile("svc 0" : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7)
                     : "memory");
    return r0;
}

static void copy_bytes(volatile u8 *dst, const volatile u8 *src, u32 n)
{
    for (u32 i = 0; i < n; i++)
        dst[i] = src[i];
}

static int lv_fail(long fd, int mapped)
{
    if (fd >= 0)
        sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);
    if (mapped)
        sc6(SYS_MUNMAP, (long)LV_DEF_BASE, (long)LV_DEF_SPAN, 0, 0, 0, 0);
    lv_ctl = 3u;
    return -1;
}

/* page7 shim 按 P7Cfg.panel_state_va 往暂存路由状态的 armed 位写 1；每次进入
 * wrapper 时把它转交给 live 并清 0，避免 exit 清 live 后被陈旧值重新武装。 */
static void sync_armed(void)
{
    volatile u32 *staged = (volatile u32 *)(lv_stage_state + LV_ARMED_OFF);
    u32 v = *staged;
    /* 3 是面板退出后「重开菜单并落第 7 页签」的请求，由 page7 shim 的
     * set_root 钩子自己消费（其 P7Cfg.panel_state_va 指向暂存 armed）；这里不能
     * 提前搬进 live，否则中间任何钩子调用都会把请求吞掉。 */
    if (v == 3u)
        return;
    if (v != 0u) {
        *(volatile u32 *)(unsigned long)(LV_DEF_BASE + LV_LIVE_ROUTE_OFF + LV_ARMED_OFF) = v;
        *staged = 0u;
    }
}

static int ensure_ready(void)
{
    u32 st = lv_ctl;
    if (st == 2u)
        return 0;
    if (st != 0u)
        return -1;

    u32 start = ((u32)(unsigned long)lv_shell_start) & ~(PAGE_SZ - 1u);
    u32 end = ((u32)(unsigned long)__blob_end + PAGE_SZ - 1u) & ~(PAGE_SZ - 1u);
    if (sc6(SYS_MPROTECT, (long)start, (long)(end - start), PROT_RWX, 0, 0, 0))
        return -1;
    lv_ctl = 1u;

    long m = sc6(SYS_MMAP2, (long)LV_DEF_BASE, (long)LV_DEF_SPAN, PROT_RWX,
                 MAP_FIXED_ANON_PRIV, -1, 0);
    if ((u32)(unsigned long)m != LV_DEF_BASE)
        return lv_fail(-1, 0);

    long fd = sc6(SYS_OPEN, (long)LV_PRELOAD_PATH, 0, 0, 0, 0, 0);
    if (fd < 0)
        return lv_fail(-1, 1);

    for (u32 i = 0; i < LV_LOAD_SEG_COUNT; i++) {
        const LvLoadSeg *s = &lv_load_segs[i];
        u32 done = 0;
        while (done < s->filesz) {
            long n = pread64_(fd, (void *)(unsigned long)(LV_DEF_BASE + s->vaddr + done),
                              s->filesz - done, s->foff + done);
            if (n <= 0)
                return lv_fail(fd, 1);
            done += (u32)n;
        }
    }
    sc6(SYS_CLOSE, fd, 0, 0, 0, 0, 0);

    for (u32 i = 0; i < LV_RELOC_COUNT; i++) {
        volatile u32 *cell = (volatile u32 *)(unsigned long)(LV_DEF_BASE + lv_reloc_offs[i]);
        *cell += LV_DEF_BASE;
    }

    copy_bytes((volatile u8 *)(unsigned long)(LV_DEF_BASE + LV_LIVE_BIND_OFF),
               (const volatile u8 *)lv_stage_bind, LV_BIND_SIZE);
    copy_bytes((volatile u8 *)(unsigned long)(LV_DEF_BASE + LV_LIVE_ROUTE_OFF),
               (const volatile u8 *)lv_stage_state, LV_ROUTE_SIZE);

    /* 刚由 pread64 写入的代码页必须显式清 D-cache / 失效 I-cache：Cortex-A9
     * D/I 分离，未同步时首次取指可能读到零页/旧行（2026-12-17 实机：进入 hub
     * 首次调用 zvc_fsys_list_dir 取到清零指令行，PC 落入错误的 NOP 滑行）。
     * 0x0f0002 = ARM __ARM_NR_cacheflush(start, end, flags)。 */
    (void)sc6(0x0f0002L, (long)LV_DEF_BASE,
              (long)(LV_DEF_BASE + LV_DEF_SPAN), 0L, 0L, 0L, 0L);

    lv_ctl = 2u;
    sync_armed();
    return 0;
}

typedef int (*LvActionFn)(u32, u32, u32);
typedef void (*LvExitFn)(u32);
typedef i32 (*LvCursorFn)(u32, i32, i32);
typedef u32 (*LvSetvisFn)(u32, i32, u32);
typedef int (*LvRenderFn)(u32);
struct ZvcPage7Item;
typedef const struct ZvcPage7Item *(*LvP7EntriesFn)(u32 *);

#define LV_PTR(off) ((unsigned long)(LV_DEF_BASE + (unsigned long)(off)))

int lv_wrap_on_action(u32 view, u32 action, u32 param)
{
    if (ensure_ready() != 0)
        return 0;
    sync_armed();
    return ((LvActionFn)LV_PTR(LV_FN_ON_ACTION))(view, action, param);
}

void lv_wrap_on_exit(u32 view)
{
    if (ensure_ready() != 0)
        return;
    sync_armed();
    ((LvExitFn)LV_PTR(LV_FN_ON_EXIT))(view);
}

i32 lv_wrap_on_cursor(u32 view, i32 value, i32 item)
{
    if (ensure_ready() != 0)
        return -1;
    sync_armed();
    return ((LvCursorFn)LV_PTR(LV_FN_ON_CURSOR))(view, value, item);
}

u32 lv_wrap_on_setvis(u32 view, i32 row, u32 on)
{
    if (ensure_ready() != 0)
        return on;
    sync_armed();
    return ((LvSetvisFn)LV_PTR(LV_FN_ON_SETVIS))(view, row, on);
}

int lv_wrap_on_render(u32 view)
{
    if (ensure_ready() != 0)
        return 0;
    sync_armed();
    return ((LvRenderFn)LV_PTR(LV_FN_ON_RENDER))(view);
}

const struct ZvcPage7Item *lv_wrap_page7_entries(u32 *count)
{
    if (ensure_ready() != 0) {
        if (count)
            *count = 0u;
        return 0;
    }
    sync_armed();
    return ((LvP7EntriesFn)LV_PTR(LV_FN_PAGE7_ENTRIES))(count);
}
