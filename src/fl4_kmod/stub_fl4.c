/* A7C hooks for the M5.4 sites, wired to consume the M6.5 live snapshot.
 *
 * Every hook replays the instructions it displaced, then either returns to the
 * stock continuation or tail-jumps to the stock target. Each hook samples the
 * published snapshot; COORD, GRID, PREVIEW_GAMMA and PHOTO_GAMMA apply the
 * selected recipe when sel != 0 and the mask bit is set.
 *
 * M9.6 (runtime evidence 2026-12-01): the curve handed to the gamma hook is a
 * 10-bit table (native[0..3] = 15,30,47,63; native[95] = 1023), not the 16-bit
 * domain assumed by M6.6. The composed curve therefore follows the blueprint
 * exactly: blend the bundle gamma against STOCK_GAMMA in 10-bit, apply
 * highlights/shadows/fade in 10-bit, and write 0..1023 ordinates. Tables that
 * are not a monotonic 0..1023 ramp are passed through untouched. Photo gamma
 * entry mapping: r0 = ordinates, r1 = segment, r2 = ctx (the byte at ctx+0x7c8
 * only picks the instance slot); the consumer at 0x63d26564 copies 0x180 B
 * immediately, so a module-static curve is safe.
 */
#include <stdint.h>
#include "build/fl4_sites.h"
#include "dyn_look.h"

extern int printk(const char *fmt, ...);

/* PP/PE 让位：与上游 v0.4.1 zvc_should_bypass 同语义，非零即暂停 look 覆写。 */
static inline int zvc_should_bypass(void)
{
    return zvc_paused_read() != 0u;
}

/* ec_gamma_entry 汇编门禁的调用目标：bl 相对调用不占字面量池（加字面量会
 * 把该函数的 pool 顶出 +-4KB 范围）。 */
int zvc_paused_peek(void) __attribute__((noinline));
int zvc_paused_peek(void)
{
    return zvc_should_bypass();
}

/* COORD: the site's 12B are bl #0x63dfd95e | mov r0,r5 | mov r1,r4 |
 * pop.w {r4,r5,r6,lr}; the stock code tail-jumps at site+0xC. */
#define COORD_CALL   0x63dfd95fu
#define COORD_TAIL   0x63b17a31u
/* PGAMMA: resume after the displaced add.w, i.e. just past the stock
 * blx memcpy at site+0xE; bit0 selects Thumb. */
#define PGAMMA_RESUME 0x63e2f25fu
/* Photo gamma: hook this callee's entry instead of the 4-byte b.w site, so no
 * trampoline cave is needed. Stock prologue (14B) is
 *   push {r0-r6,lr} / mov r6,r0 / mov r0,r2 / mov r5,r1 / mov r4,r2 /
 *   bl 0x63da9932
 * and the stock flow resumes at 0x63c43786 with "mov r1,r0". */
#define PHOTO_GAMMA_ENTRY  0x63c43778u
#define PHOTO_GAMMA_CALL   0x63da9933u
#define PHOTO_GAMMA_RESUME 0x63c43787u
_Static_assert(ZVC_PHOTO_GAMMA_VA == PHOTO_GAMMA_ENTRY,
               "photo gamma hook drifted from src/sites/av-cam-sites.tsv");
_Static_assert(ZVC_PHOTO_GAMMA_LEN == 14u,
               "photo gamma prologue length drifted from src/sites/av-cam-sites.tsv");
/* M1 EC Gamma: A7C av-cam.bin has the upstream EC Gamma function byte-for-byte.
 * Patch site/resume addresses are relative to the A7C image base 0x635c6000. */
#define EC_GAMMA_RESUME 0x63bf4917u
_Static_assert(ZVC_EC_GAMMA_VA == 0x63bf490au,
               "EC gamma hook drifted from src/sites/av-cam-sites.tsv");
_Static_assert(ZVC_EC_GAMMA_LEN == 12u,
               "EC gamma hook length drifted from src/sites/av-cam-sites.tsv");
_Static_assert(ZVC_EC_RETURN_VA == 0x63bf4d20u,
               "EC return hook drifted from src/sites/av-cam-sites.tsv");
_Static_assert(ZVC_EC_RETURN_LEN == 8u,
               "EC return hook length drifted from src/sites/av-cam-sites.tsv");

/* Diagnostic pins written by ec_gamma_entry (parity with upstream). */
volatile uint32_t zvc_last_sampled[4];

static inline void st16(uint32_t a, uint16_t v)
{
    *(volatile uint16_t *)(uintptr_t)a = v;
}

static inline uint8_t ld8(uint32_t a)
{
    return *(volatile uint8_t *)(uintptr_t)a;
}

static void copy_out(uint32_t dst, const int16_t *src, int n)
{
    for (int i = 0; i < n; i++)
        st16(dst + (uint32_t)(2 * i), (uint16_t)src[i]);
}

/* T8.3: native chroma coefs captured while sel==0, frozen once a look is
 * active. Used by T8.4 to apply (native - ref) on top of the look coefs. */
static uint16_t native_coef_ref[8];
static int native_coef_ref_valid;

/* 实测（2026-12-14 dmesg）：协调器其实每帧都进来（约 60 Hz），而且在两套
 * 上下文之间交替（b3=64459120 / 64457ea0）。但它只在「状态变化」时写矩阵，
 * 所以 look 一关，就没有任何人把 b3+0x50（9 元矩阵）、*(*(B))+0xae（转置副本）、
 * *(B+8)+0x6a（镜像色度）刷回原厂值，取景器一直沿用上一个 look 的颜色，直到
 * 原厂风格变化触发重建。这里按上下文分槽保存原厂值，publish(sel=0) 时逐槽写回。
 * （b3+0x36 由协调器第 2 次调用每帧重写，仍然一并存/写，代价可以忽略。） */
#define ZVC_NC_CTX 4

typedef struct {
    uint32_t b3, t, b2;
    int16_t matrix[9];   /* b3+0x50 的原厂矩阵 */
    int16_t chroma[8];   /* b3+0x36 的原厂色度 */
    int16_t wrote[9];    /* 我们最后写进 b3+0x50 的 look 矩阵 */
    uint8_t mirror;
    uint8_t valid;
    uint8_t wrote_valid;
} ZvcNativeCtx;

static ZvcNativeCtx nc[ZVC_NC_CTX];
static unsigned int nc_count;

static ZvcNativeCtx *nc_slot(uint32_t b3)
{
    for (unsigned int i = 0; i < nc_count; i++)
        if (nc[i].b3 == b3)
            return &nc[i];
    if (nc_count >= ZVC_NC_CTX)
        return 0;
    ZvcNativeCtx *c = &nc[nc_count++];
    for (unsigned int i = 0; i < 9; i++) {
        c->matrix[i] = 0;
        c->wrote[i] = 0;
    }
    for (unsigned int i = 0; i < 8; i++)
        c->chroma[i] = 0;
    c->b3 = b3;
    c->t = 0;
    c->b2 = 0;
    c->mirror = 0;
    c->valid = 0;
    c->wrote_valid = 0;
    return c;
}

/* 只在 sel==0 时调用：任何情况下都不会把我们自己写进去的 look 值当原厂值。 */
static void capture_native_color(uint32_t C, uint32_t B, uint32_t b3)
{
    int16_t m[9];

    for (unsigned int i = 0; i < 9; i++)
        m[i] = (int16_t)*(volatile uint16_t *)(uintptr_t)(b3 + 0x50 + 2u * i);
    /* 启动早期的上下文可能还没有矩阵（全 0）。那种值写回去只会把取景器弄黑。 */
    if (!m[0] && !m[4] && !m[8])
        return;

    ZvcNativeCtx *c = nc_slot(b3);
    if (!c)
        return;
    uint32_t b0 = *(volatile uint32_t *)(uintptr_t)B;
    uint32_t S = C ? *(volatile uint32_t *)(uintptr_t)C : 0;
    int first = !c->valid;

    c->t = b0 ? *(volatile uint32_t *)(uintptr_t)b0 : 0;
    c->b2 = *(volatile uint32_t *)(uintptr_t)(B + 0x08);
    for (unsigned int i = 0; i < 9; i++)
        c->matrix[i] = m[i];
    for (unsigned int i = 0; i < 8; i++) {
        uint16_t v = *(volatile uint16_t *)(uintptr_t)(b3 + 0x36 + 2u * i);
        c->chroma[i] = (int16_t)v;
        native_coef_ref[i] = v;
    }
    native_coef_ref_valid = 1;
    c->mirror = (uint8_t)(S && ld8(S + 3) && ld8(S + 1));
    c->valid = 1;
    if (first)
        /* 每个上下文只打一行，作为事后只读核对的锚点。 */
        printk("zvc: ctx b3=%08x t=%08x b2=%08x m=%d/%d/%d c=%d\n",
               c->b3, c->t, c->b2,
               (int)m[0], (int)m[4], (int)m[8], (int)c->chroma[0]);
}

/* Called from publish() when the selection becomes "off". */
void zvc_restore_native_color(void)
{
    static const uint8_t tidx[9] = { 0, 3, 6, 1, 4, 7, 2, 5, 8 };

    for (unsigned int k = 0; k < nc_count; k++) {
        ZvcNativeCtx *c = &nc[k];
        if (!c->valid)
            continue;
        /* 原厂已经重建过这段（值不再是我们写的），说明取景器已经拿到原厂色；
         * 再写一遍既没必要，也可能写到已经换掉的上下文上。 */
        if (c->wrote_valid) {
            unsigned int i;
            for (i = 0; i < 9; i++)
                if (*(volatile uint16_t *)(uintptr_t)(c->b3 + 0x50 + 2u * i) !=
                    (uint16_t)c->wrote[i])
                    break;
            if (i < 9)
                continue;
        }
        copy_out(c->b3 + 0x50, c->matrix, 9);
        if (c->t) {
            for (int i = 0; i < 9; i++)
                st16(c->t + 0xae + (uint32_t)(2 * i), (uint16_t)c->matrix[tidx[i]]);
        }
        copy_out(c->b3 + 0x36, c->chroma, 8);
        if (c->b2 && c->mirror)
            copy_out(c->b2 + 0x6a, c->chroma, 8);
        c->wrote_valid = 0;
        /* 只读自证：写回后的实际值，事后从 dmesg 核对，不靠肉眼判断取景器。 */
        printk("zvc: color b3=%08x t=%08x b2=%08x post=%d/%d/%d c=%d/%d\n",
               c->b3, c->t, c->b2,
               (int)(int16_t)*(volatile uint16_t *)(uintptr_t)(c->b3 + 0x50),
               (int)(int16_t)*(volatile uint16_t *)(uintptr_t)(c->b3 + 0x54),
               (int)(int16_t)*(volatile uint16_t *)(uintptr_t)(c->b3 + 0x58),
               (int)c->chroma[0], (int)c->chroma[4]);
    }
}

/* 10-bit ordinates (0..1023), identical to the blueprint. */
static const uint32_t stock_gamma10[96] = {
    15u, 30u, 47u, 63u, 80u, 97u, 113u, 129u, 145u, 160u, 174u, 188u,
    201u, 214u, 226u, 239u, 250u, 262u, 273u, 285u, 296u, 307u, 318u, 329u,
    340u, 351u, 361u, 372u, 383u, 393u, 403u, 413u, 431u, 448u, 464u, 479u,
    493u, 506u, 518u, 531u, 542u, 554u, 565u, 577u, 588u, 599u, 609u, 620u,
    640u, 658u, 675u, 691u, 706u, 720u, 734u, 746u, 758u, 769u, 779u, 788u,
    797u, 806u, 814u, 821u, 850u, 877u, 898u, 914u, 929u, 942u, 953u, 961u,
    972u, 982u, 989u, 996u, 1003u, 1009u, 1016u, 1023u, 1023u, 1023u, 1023u, 1023u,
    1023u, 1023u, 1023u, 1023u, 1023u, 1023u, 1023u, 1023u, 1023u, 1023u, 1023u, 1023u,
};

static uint32_t tone10(uint32_t x, int low, int high, uint32_t floor10)
{
    if (x > 1023u)
        x = 1023u;
    int xi = (int)x;
    int y = xi < 471
        ? xi - ((low * ((xi * (471 - xi)) >> 8)) >> 4)
        : xi + ((high * (((xi - 471) * (1023 - xi)) >> 8)) >> 4);
    if (y < 0)
        y = 0;
    else if (y > 1023)
        y = 1023;
    uint32_t n = (uint32_t)y * (1023u - floor10) + 511u;
    return floor10 + ((n + 1u + (n >> 10)) >> 10);
}

/* Recipe curves are authored on the blueprint's FL_SEG 96-point basis, but
 * A7C's own preview/photo descriptors carry six different 9-segment axes
 * (offline check 2026-12-02: none equals FL_SEG). Resample the composed curve
 * onto the caller's axis instead of feeding it the wrong input abscissa. */
static const uint32_t fl_seg[9] = { 2u, 2u, 4u, 3u, 4u, 4u, 3u, 4u, 3u };

static int known_segments(const uint32_t *segment)
{
    if (!segment)
        return 0;
    for (unsigned int i = 0; i < 9; i++)
        if (segment[i] != fl_seg[i])
            return 0;
    return 1;
}

static int build_gamma_axis(const uint32_t *segment, uint16_t x[96])
{
    static const uint8_t order[9] = { 0, 1, 3, 2, 5, 4, 7, 6, 8 };
    static const uint16_t start[9] = { 0, 32, 64, 128, 256, 512, 1024, 2048, 4096 };
    static const uint16_t width[9] = { 32, 32, 64, 128, 256, 512, 1024, 2048, 4096 };
    if (!segment)
        return 0;
    unsigned int pos = 0;
    for (unsigned int k = 0; k < 9; k++) {
        uint32_t e = segment[order[k]];
        if (e > 5u)
            return 0;
        unsigned int n = 1u << e;
        if (pos + n > 96u)
            return 0;
        unsigned int step = width[k] >> e;
        for (unsigned int j = 0; j < n; j++) {
            unsigned int v = start[k] + step * (j + 1u);
            x[pos++] = (uint16_t)(v > 8191u ? 8191u : v);
        }
    }
    return pos == 96u;
}

static uint32_t udiv32(uint32_t num, uint32_t den)
{
    uint32_t q = 0, r = 0;
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((num >> i) & 1u);
        if (r >= den) {
            r -= den;
            q |= 1u << i;
        }
    }
    return q;
}

static int resample_gamma(uint32_t dst_y[96], const uint32_t src_y[96],
                          const uint32_t *dst_seg)
{
    uint16_t src_x[96], dst_x[96];
    if (!build_gamma_axis(fl_seg, src_x) || !build_gamma_axis(dst_seg, dst_x))
        return 0;
    unsigned int j = 0;
    uint32_t prev = 0;
    for (unsigned int i = 0; i < 96u; i++) {
        uint32_t x = dst_x[i];
        uint32_t y;
        while (j + 1u < 96u && src_x[j] < x)
            j++;
        if (x <= src_x[0]) {
            y = src_y[0];
        } else if (x >= src_x[95]) {
            y = src_y[95];
        } else if (src_x[j] == x) {
            y = src_y[j];
        } else {
            uint32_t x0 = src_x[j - 1u], x1 = src_x[j];
            uint32_t y0 = src_y[j - 1u], y1 = src_y[j];
            uint32_t dx = x1 - x0;
            y = dx ? (y0 + udiv32((y1 - y0) * (x - x0) + (dx >> 1), dx)) : y1;
        }
        if (y < prev)
            y = prev;
        if (y > 1023u)
            y = 1023u;
        dst_y[i] = y;
        prev = y;
    }
    return 1;
}

int zvc_resample_gamma_g0s1(uint32_t dst_y[96], const uint32_t src_y[96])
{
    static const uint32_t G0S1_SEG[9] = { 2u, 2u, 4u, 3u, 4u, 4u, 3u, 3u, 4u };
    return resample_gamma(dst_y, src_y, G0S1_SEG);
}

/* M1 EC Gamma hook at 0x63BF490A (A7C mirror of upstream 0x63BE0182,
 * FUN_63BE0148 -> A7C FUN 0x63BF48D0). Same displaced instruction layout:
 * r4+0x631/0x633/0x635/0x639/0x636, r5+0x3e3c, sp+32/36.
 * Zero net stack delta; replays the original 5 instructions last so the CPSR
 * Z flag for the beq.w at resume 0x63BF4916 is preserved.
 * PP/PE guard calls zvc_paused_peek() (reads A7C state fields 0x644B62E8 /
 * 0x644B6244; same nonzero-means-pause semantics as upstream). */
__attribute__((naked, noinline)) void ec_gamma_entry(void)
{
    __asm__ volatile(
        "push {r0-r3, r12, lr}\n"
        "bl   zvc_paused_peek\n"
        "cmp  r0, #0\n"
        "pop  {r0-r3, r12, lr}\n"
        "bne  1f\n"
        "ldrb r0, [r4, #0x631]\n"
        "ldrb r1, [r4, #0x633]\n"
        "orr  r0, r0, r1\n"
        "ldrb r1, [r4, #0x635]\n"
        "orrs r0, r0, r1\n"
        "bne  1f\n"
        "ldrb r0, [r4, #0x639]\n"
        "cmp  r0, #8\n"
        "bhi  1f\n"
        "ldr  r1, =0x1fb\n"
        "mov  r1, r1, lsr r0\n"
        "tst  r1, #1\n"
        "beq  1f\n"
        "ldrb r1, [r4, #0x636]\n"
        "cmp  r1, #1\n"
        "bhi  1f\n"
        "cmp  r0, #0\n"
        "cmpeq r1, #1\n"
        "ldreq r0, =zvc_ec_gamma_g0s1\n"
        "ldrne r0, =zvc_ec_gamma_std\n"
        "ldr  r2, =zvc_ec_gamma_state\n"
        "ldr  r2, [r2]\n"
        ".inst 0xf57ff05b\n"
        "tst  r2, #1\n"
        "beq  1f\n"
        "and  r3, r2, #6\n"
        "ldr  ip, =zvc_ec_gamma_guards\n"
        "add  ip, ip, r3, lsl #1\n"
        /* A stale state cannot pin a recycled slot: compare its token inside
         * the same exclusive transaction that increments the reader count. */
        ".arch armv7-a\n"
        "2: ldrex r1, [ip]\n"
        "eor  r3, r1, r2\n"
        "lsrs r3, r3, #8\n"
        "bne  3f\n"
        "and  r3, r1, #255\n"
        "cmp  r3, #255\n"
        "beq  3f\n"
        "add  r1, r1, #1\n"
        "strex r3, r1, [ip]\n"
        "cmp  r3, #0\n"
        "bne  2b\n"
        ".arch armv5te\n"
        ".inst 0xf57ff05b\n"
        /* Use the same settings byte for the stock branch and the pin. The
         * forced override can replace r6, so it must keep the stock pointer. */
        "ldr  r3, =0x3e3c\n"
        "ldr  r1, [r5, r3]\n"
        "ldrb r3, [r1]\n"
        "str  r1, [sp, #36]\n"
        "cmp  r3, #0\n"
        "ldrne r1, [sp, #32]\n"
        "cmpne r3, r1\n"
        "bne  4f\n"
        "cmp  r3, #0\n"
        "bne  5f\n"
        "4:\n"
        "ldr  ip, =zvc_last_sampled\n"
        "mov  r1, r2, lsr #8\n"
        "str  r1, [ip, #4]\n"
        "str  r1, [ip, #8]\n"
        "and  r2, r2, #6\n"
        "mov  r2, r2, lsr #1\n"
        "ldr  r1, =436\n"
        "mla  r6, r1, r2, r0\n"
        "b    6f\n"
        ".arch armv7-a\n"
        "3: clrex\n"
        "b    1f\n"
        "5: ldrex r1, [ip]\n"
        "sub  r1, r1, #1\n"
        "strex r2, r1, [ip]\n"
        "cmp  r2, #0\n"
        "bne  5b\n"
        ".arch armv5te\n"
        "6: ldr r2, [sp, #36]\n"
        "mov  r1, r8\n"
        "b    7f\n"
        "1:\n"
        "mov  r1, r8\n"
        "ldr  r3, =0x3e3c\n"
        "ldr  r2, [r5, r3]\n"
        "ldrb r3, [r2, #0]\n"
        "str  r2, [sp, #36]\n"
        "7: cmp r3, #0\n"
        "ldr  ip, =0x63bf4917\n"
        "bx   ip\n"
        ".ltorg\n"
    );
}

/* The native function keeps r6 through its final read, so the selected
 * record identifies the pin even when a reader was suspended across writes.
 * Replaces the 8B EC epilogue at 0x63BF4D20 via literal jump. */
__attribute__((naked, noinline)) void ec_gamma_return(void)
{
    __asm__ volatile(
        "mrs  ip, cpsr\n"
        "ldr  r0, =zvc_ec_gamma_std\n"
        "sub  r1, r6, r0\n"
        "ldr  r2, =1744\n"
        "cmp  r1, r2\n"
        "blo  1f\n"
        "ldr  r0, =zvc_ec_gamma_g0s1\n"
        "sub  r1, r6, r0\n"
        "cmp  r1, r2\n"
        "bhs  4f\n"
        "1: ldr r0, =zvc_ec_gamma_guards\n"
        "ldr  r2, =436\n"
        "2: subs r1, r1, r2\n"
        "addhs r0, r0, #4\n"
        "bhs  2b\n"
        ".inst 0xf57ff05b\n"
        ".arch armv7-a\n"
        "3: ldrex r1, [r0]\n"
        "sub  r1, r1, #1\n"
        "strex r2, r1, [r0]\n"
        "cmp  r2, #0\n"
        "bne  3b\n"
        ".arch armv5te\n"
        "4: mov r0, r8\n"
        "msr  cpsr_f, ip\n"
        "add  sp, sp, #156\n"
        "ldmia sp!, {r4-r11, pc}\n"
    );
}

/* Runs once per publish (T5); hooks no longer recompose. */
void zvc_compose_gamma10(const ZvcLiveSnapshot *live, uint32_t *out)
{
    int blend = (int)(((uint32_t)live->strength10 * 52429u + 256u) >> 9);
    uint32_t prev = 0;

    for (unsigned int i = 0; i < 96; i++) {
        int target = (int)live->gamma[i];
        if (target > 1023)
            target = 1023;
        int x = (int)stock_gamma10[i] +
                (((target - (int)stock_gamma10[i]) * blend + 512) >> 10);
        if (x < 0)
            x = 0;
        uint32_t y = tone10((uint32_t)x, live->tone_low, live->tone_high,
                            live->fade_floor);
        if (y < prev)
            y = prev;
        out[i] = y;
        prev = y;
    }
}

/* P3 three-group templates (device domain). Δx = native(state) - reference_t.
 * 与上游静态包一致，look 包里的 Δ1/Δ2 全 0，这里也保持 0：三组选择恒落到
 * 参考态，选择逻辑保留给将来重新标定用。 */
static const int16_t a7c_delta1[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
static const int16_t a7c_delta2[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };

/* A template must beat the reference by this much (L1, summed over 8 coefs)
 * before it is selected, so small ISO/scene drift at the reference state does
 * not flip a Δ on. */
#define ZVC_TRIGROUP_MARGIN 16

/* Nearest calibrated Δ to the live native vector, or NULL for the reference.
 * b3+0x36 already holds this frame's committed state coefs at the hook. */
static const int16_t *a7c_pick_delta(uint32_t b3)
{
    int d0 = 0, d1 = 0, d2 = 0;

    for (unsigned int i = 0; i < 8; i++) {
        int drift = (int)(int16_t)*(volatile uint16_t *)
                        (uintptr_t)(b3 + 0x36 + 2u * i) -
                    (int)zvc_a7c_reference_t[i];
        int a = drift < 0 ? -drift : drift;
        int b = drift - (int)a7c_delta1[i];
        int c = drift - (int)a7c_delta2[i];
        d0 += a;
        d1 += b < 0 ? -b : b;
        d2 += c < 0 ? -c : c;
    }
    if (d1 + ZVC_TRIGROUP_MARGIN < d0 && d1 <= d2)
        return a7c_delta1;
    if (d2 + ZVC_TRIGROUP_MARGIN < d0 && d2 < d1)
        return a7c_delta2;
    return 0;
}

void zvc_grid_refresh(void);

/* Matrix (mask&1) and coef (mask&2), using the A7C context graph:
 * b3 = *(B+0xc) holds the 9x3 matrix at +0x50 (row-major) and the chroma
 * coefs at +0x36; the transposed copy lives at *(*(B))+0xae and the mirror
 * copy at *(B+8)+0x6a. Gates are the same as the ZV-E10 blueprint. */
void stub_coord_c(uint32_t C, uint32_t B)
{
    /* Cheap per-frame safety net: also covers bypass exit and adapter/publish
     * races; no-op while the descriptors already match the published grid. */
    zvc_grid_refresh();

    ZvcCoordSnapshot live;
    if (!B || zvc_should_bypass() || !zvc_read_coord(&live))
        return;

    uint32_t b3 = *(volatile uint32_t *)(uintptr_t)(B + 0x0c);
    if (!b3)
        return;

    if (!live.sel) {
        /* T8.3: call 2 of the coordinator (0x63b1626c) rewrites b3+0x36
         * before this site (call 6), so this is the current frame's
         * state-driven coefficients. Keep them as the adaptive reference.
         * 同一份采样也作为「关闭 look 时写回原厂色」的缓存：只在这里采，
         * 任何情况下都不会把我们自己写进去的 look 值当成原厂值。 */
        capture_native_color(C, B, b3);
        return;
    }

    if (live.mask & 1u) {
        copy_out(b3 + 0x50, live.matrix, 9);
        ZvcNativeCtx *ctx = nc_slot(b3);
        if (ctx) {
            for (unsigned int i = 0; i < 9; i++)
                ctx->wrote[i] = live.matrix[i];
            ctx->wrote_valid = 1;
        }
        uint32_t b0 = *(volatile uint32_t *)(uintptr_t)B;
        uint32_t t = b0 ? *(volatile uint32_t *)(uintptr_t)b0 : 0;
        if (t) {
            static const uint8_t tidx[9] = { 0, 3, 6, 1, 4, 7, 2, 5, 8 };
            for (int i = 0; i < 9; i++)
                st16(t + 0xae + (uint32_t)(2 * i),
                     (uint16_t)live.matrix[tidx[i]]);
        }
    }

    if (live.mask & 2u) {
        uint32_t S = C ? *(volatile uint32_t *)(uintptr_t)C : 0;
        if (S && ld8(S + 0x4e) == 0 && ld8(S + 0xc4) == 0) {
            int16_t stateful[8];
            const int16_t *out = live.coef;
            if (live.coef_mode == ZVC_COEF_MODE_TRIGROUP) {
                /* P3: pick the calibrated Δ whose template is closest to this
                 * frame's native coefs. Both templates are 0 (upstream form),
                 * so the reference state always wins and live.coef stays
                 * bit-identical to v1. */
                const int16_t *delta = a7c_pick_delta(b3);
                if (delta) {
                    for (int i = 0; i < 8; i++) {
                        int v = (int)live.coef[i] + (int)delta[i];
                        int low = (i < 4) ? -256 : 0;
                        stateful[i] = (int16_t)(v < low ? low
                                                        : (v > 255 ? 255 : v));
                    }
                    out = stateful;
                }
            } else if (live.coef_mode == ZVC_COEF_MODE_ADAPTIVE &&
                       native_coef_ref_valid) {
                for (int i = 0; i < 8; i++) {
                    int native = (int)(int16_t)*(volatile uint16_t *)
                        (uintptr_t)(b3 + 0x36 + 2u * (unsigned int)i);
                    int v = (int)live.coef[i] + native -
                            (int)(int16_t)native_coef_ref[i];
                    stateful[i] = (int16_t)(v < -255 ? -255 : (v > 255 ? 255 : v));
                }
                out = stateful;
            } else if (live.coef_mode == ZVC_COEF_MODE_ADAPTIVE &&
                       !native_coef_ref_valid) {
                /* No sel==0 frame since boot: anchor at the first active frame. */
                for (int i = 0; i < 8; i++)
                    native_coef_ref[i] = *(volatile uint16_t *)
                        (uintptr_t)(b3 + 0x36 + 2u * (unsigned int)i);
                native_coef_ref_valid = 1;
            }
            copy_out(b3 + 0x36, out, 8);
            if (ld8(S + 3) != 0 && ld8(S + 1) != 0) {
                uint32_t b2 = *(volatile uint32_t *)(uintptr_t)(B + 0x08);
                if (b2)
                    copy_out(b2 + 0x6a, out, 8);
            }
        }
    }
}

/* M1 style immunity: coordinator entry 0x63dfd1d8 runs before Stage1. While a
 * look is active (ZVC_STYLE_STD_ACTIVE and no PP/PE pause), clear the native
 * creative style code S+0x2c so Stage1 takes its default Standard branch and
 * downstream Stage2-6 rebuild standard descriptors instead of B&W/Sepia ones.
 * The 12B entry patch jumps with bx (LR intact); replay the displaced push and
 * movs, call the stock Stage1, then resume at 0x63dfd1e5 (mov r1,r4). */
#define COORD_ENTRY_STAGE1 0x63b18715u
#define COORD_ENTRY_RESUME 0x63dfd1e5u
__attribute__((noinline)) void style_std_force_c(uint32_t C)
{
    if (!C || !(zvc_ec_gamma_state & ZVC_STYLE_STD_ACTIVE) || zvc_should_bypass())
        return;
    uint32_t S = *(volatile uint32_t *)(uintptr_t)C;
    if (S)
        *(volatile uint8_t *)(uintptr_t)(S + 0x2c) = 0;
}

__attribute__((naked, noinline)) void coord_entry_stub(void)
{
    __asm__ volatile(
        "push {r4,r5,r6,lr}\n"
        "mov  r5, r0\n"
        "mov  r4, r1\n"
        "mov  r0, r5\n"
        "bl   style_std_force_c\n"
        "mov  r0, r5\n"
        "mov  r1, r4\n"
        "ldr  r12, =0x63b18715\n"
        "blx  r12\n"
        "mov  r0, r5\n"
        "mov  r1, r4\n"
        "ldr  r12, =0x63dfd1e5\n"
        "bx   r12\n"
    );
}

__attribute__((naked, noinline)) void stub_entry(void)
{
    __asm__ volatile(
        "push {r0-r3,r12,lr}\n"
        "ldr  r12, =0x63dfd95f\n"
        "blx  r12\n"
        "ldr  r0, [sp, #0]\n"
        "ldr  r1, [sp, #4]\n"
        "bl   stub_coord_c\n"
        "pop  {r0-r3,r12,lr}\n"
        "mov  r0, r5\n"
        "mov  r1, r4\n"
        "ldmia sp!, {r4,r5,r6,lr}\n"
        "ldr  r12, =0x63b17a31\n"
        "bx   r12\n"
    );
}

/* Photo submit runs on the capture path; the consumer copies the curve before
 * returning, so one module-static staging buffer is enough. */
static uint32_t photo_curve[96];

/* Match the community A7C fl4 path: photo gamma returns the published curve
 * resampled to the caller's segment axis.  Do not re-anchor/invert through the
 * native table here: that mixed segment-index ordinates with FL_SEG-index
 * inverse positions whenever segment != fl_seg, distorting JPEG tone/color. */
const uint32_t *photo_gamma_curve(const uint32_t *native, const uint32_t *segment)
{
    ZvcGammaSnapshot live;
    if (!native || zvc_should_bypass() || !zvc_read_gamma(&live) || !live.sel ||
        !(live.mask & 4u))
        return native;
    if (known_segments(segment)) {
        for (unsigned int i = 0; i < 96; i++)
            photo_curve[i] = live.gamma[i];
        return photo_curve;
    }
    if (!resample_gamma(photo_curve, live.gamma, segment)) {
        /* Invalid axis metadata: keep the native curve, as the reference does. */
        return native;
    }
    return photo_curve;
}

/* Replay the stock prologue, then swap r6 (ordinates) for the composed curve
 * before the stock body stores it into its stack slot for 0x63d26564. */
__attribute__((naked, noinline)) void photo_gamma_entry(void)
{
    __asm__ volatile(
        "ldr ip, =zvc_photo_gamma_active\n"
        "ldr ip, [ip]\n"
        "cmp ip, #0\n"
        "bne 1f\n"
        /* Inactive: replay the stock prologue, skip the C call. The site is
         * the function entry, so jumping back to 0x63c43778 would recurse. */
        "push {r0-r6, lr}\n"
        "mov r6, r0\n"
        "mov r0, r2\n"
        "mov r5, r1\n"
        "mov r4, r2\n"
        "ldr r12, =0x63da9933\n"
        "blx r12\n"
        "ldr ip, =0x63c43787\n"
        "bx ip\n"
        "1:\n"
        "push {r0-r6, lr}\n"
        "mov r6, r0\n"
        "mov r0, r2\n"
        "mov r5, r1\n"
        "mov r4, r2\n"
        "ldr r12, =0x63da9933\n"
        "blx r12\n"
        "push {r0, r1}\n"
        "mov r0, r6\n"
        "mov r1, r5\n"
        "bl photo_gamma_curve\n"
        "mov r6, r0\n"
        "pop {r0, r1}\n"
        "ldr r12, =0x63c43787\n"
        "bx r12\n"
    );
}

/* The grid adapter only runs on a native style / colour-context rebuild, not
 * every frame, and it is entered from seven rebuild paths that each own their
 * own descriptor. When the panel commits a new selection (including "off")
 * without a native change, the adapter is never re-run, so every live
 * descriptor would keep pointing at the previous look's grid. Remember all of
 * them (bounded) and let publish() repoint the whole set; remembering only the
 * last one left the other six on the look's grid. */
/* There are 7 rebuild call sites, and the camera can instantiate more than one
 * live context set (the coordinator alternates two contexts every frame); 8
 * slots fills before all descriptors are seen, leaving the overflow descriptors
 * stuck on whichever look grid they were built with.  Keep room for all live
 * instances and log once if the bound is ever exceeded. */
#define ZVC_GRID_DESTS 32
static uint8_t *g_grid_dest[ZVC_GRID_DESTS];       /* descriptor written by adapter */
static uint32_t g_grid_native_ptr[ZVC_GRID_DESTS]; /* native ptr from compact[0xac]  */
static uint8_t g_grid_native_en[ZVC_GRID_DESTS];   /* native enable from compact[0xb0] */
static uint32_t g_grid_written[ZVC_GRID_DESTS];    /* installed value at dest+0x14 */
static unsigned int g_grid_dest_count;
static int g_grid_full_logged;

static int grid_slot(uint8_t *dest)
{
    for (unsigned int i = 0; i < g_grid_dest_count; i++)
        if (g_grid_dest[i] == dest)
            return (int)i;
    return -1;
}

/* Called from publish() after the snapshot (out->sel / out->grid) is committed.
 * Once a custom look grid has been selected, native descriptors that carry no
 * grid of their own fall back to the shared zero grid so pixels left over from
 * the previous look can never be consumed (grid residue cleanup). */
void zvc_grid_sync(uint32_t sel, uint32_t grid_ptr, uint32_t mask)
{
    int use_look = (sel && grid_ptr && (mask & 8u) && !zvc_should_bypass());

    for (unsigned int i = 0; i < g_grid_dest_count; i++) {
        uint8_t *dest = g_grid_dest[i];
        /* If the camera rebuilt this descriptor since the adapter last ran, the
         * value at dest+0x14 no longer matches what we installed: leave it. */
        if (*(volatile uint32_t *)(dest + 0x14) != g_grid_written[i])
            continue;
        int zero_fallback = zvc_grid_was_selected &&
                            (!g_grid_native_ptr[i] || !g_grid_native_en[i]);
        uint32_t want = use_look ? grid_ptr
                                 : (zero_fallback
                                        ? (uint32_t)(uintptr_t)ZERO_GRID_1620
                                        : g_grid_native_ptr[i]);
        uint8_t en = use_look ? 1u : (zero_fallback ? 1u : g_grid_native_en[i]);
        if (want != g_grid_written[i] || dest[0x18] != en)
            /* 只读自证：每次真正重指都留一行，事后可从 dmesg 核对描述符数量。 */
            printk("zvc: grid%u dest=%08x %08x->%08x en=%u\n",
                   i, *(uint32_t *)(uintptr_t)&dest, g_grid_written[i], want, en);
        *(volatile uint32_t *)(dest + 0x14) = want;
        dest[0x18] = en;
        g_grid_written[i] = want;
    }
}

/* Coordinator entry runs every frame in each live context.  Re-run the cheap
 * descriptor sync here so a publish that raced with the adapter, or a PP/PE
 * bypass exiting without another control write, cannot leave a descriptor on
 * the previous look's grid.  Stable state performs no stores and no prints. */
void zvc_grid_refresh(void)
{
    ZvcGridSnapshot live;
    if (!zvc_read_grid(&live))
        return;
    zvc_grid_sync(live.sel,
                  live.sel ? (uint32_t)(uintptr_t)live.grid : 0u,
                  live.mask);
}

/* Function-entry replacement: replay the stock prologue and body. When a look
 * with a grid is active, point the adapter at the module's packed 1620-byte
 * grid; otherwise keep the native descriptor so stock behaviour is untouched. */
void grid_adapter_entry(uint8_t *dest, const uint8_t *compact)
{
    if (!dest || !compact)
        return;

    volatile uint8_t *d = dest;
    for (unsigned int i = 0; i < 18; i++)
        d[i] = compact[0x99 + i];

    uint32_t native_ptr = (uint32_t)compact[0xac] | (uint32_t)compact[0xad] << 8 |
                          (uint32_t)compact[0xae] << 16 | (uint32_t)compact[0xaf] << 24;
    uint8_t native_en = compact[0xb0];

    /* If publish() advances the snapshot while we are here, do not leave the
     * old look's grid in the descriptor: re-read and write the newer snapshot. */
    for (unsigned int attempt = 0; attempt < 2u; attempt++) {
        ZvcGridSnapshot live;
        int ok = zvc_read_grid(&live);
        uint32_t pointer = native_ptr;
        uint8_t enabled = native_en;
        int bypass = zvc_should_bypass();
        if (ok && !bypass && live.sel && (live.mask & 8u) && live.grid) {
            pointer = (uint32_t)(uintptr_t)live.grid;
            enabled = 1;
        } else if (zvc_grid_was_selected && (!native_ptr || !native_en)) {
            pointer = (uint32_t)(uintptr_t)ZERO_GRID_1620;
            enabled = 1;
        }
        *(volatile uint32_t *)(dest + 0x14) = pointer;
        dest[0x18] = enabled;

        /* Remember this descriptor so publish()/coordinator can repoint it on a
         * selection change without waiting for another native rebuild. */
        int slot = grid_slot(dest);
        int fresh = 0;
        if (slot < 0) {
            if (g_grid_dest_count >= ZVC_GRID_DESTS) {
                if (!g_grid_full_logged) {
                    g_grid_full_logged = 1;
                    printk("zvc: grid cache full (%u), dest=%08x untracked\n",
                           (unsigned int)ZVC_GRID_DESTS,
                           *(uint32_t *)(uintptr_t)&dest);
                }
                return;
            }
            slot = (int)g_grid_dest_count++;
            g_grid_dest[slot] = dest;
            fresh = 1;
        }
        g_grid_native_ptr[slot] = native_ptr;
        g_grid_native_en[slot] = native_en;
        g_grid_written[slot] = pointer;
        if (fresh)
            printk("zvc: grid-new %d dest=%08x nat=%08x en=%u\n",
                   slot, *(uint32_t *)(uintptr_t)&dest, native_ptr, native_en);
        if (!ok || live.generation == generation)
            break;
    }
}

/* The composed 96 ordinates replace the native preview curve when the mask
 * bit is set; the stock memcpy is skipped in that case. */
void preview_gamma_copy(uint32_t *dest, const uint32_t *native)
{
    ZvcGammaSnapshot live;
    if (!dest || !native)
        return;

    if (!zvc_should_bypass() && zvc_read_gamma(&live) && live.sel &&
        (live.mask & 4u)) {
        /* The stock descriptor holds the 96-point curve at +0x180 bytes and
         * its 9-segment axis right after it (verified at 0x63e2f25e). */
        const uint32_t *segment = native + 96;
        if (known_segments(segment)) {
            for (unsigned int i = 0; i < 96; i++)
                dest[i] = live.gamma[i];
            return;
        }
        if (resample_gamma(dest, live.gamma, segment))
            return;
    }
    volatile uint32_t *d = dest;
    for (unsigned int i = 0; i < 96; i++)
        d[i] = native[i];
}

__attribute__((naked, noinline)) void preview_gamma_entry(void)
{
    __asm__ volatile(
        "str r0, [r7, #0x424]\n"
        "push {r0, r1, r2, r3, r12, lr}\n"
        "add r0, r7, #0x27c\n"
        "mov r1, r4\n"
        "bl preview_gamma_copy\n"
        "pop {r0, r1, r2, r3, r12, lr}\n"
        "ldr r12, =0x63e2f25f\n"
        "bx r12\n"
    );
}
