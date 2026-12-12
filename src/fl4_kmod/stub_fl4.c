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

/* P3 three-group templates (device domain). Δx = native(state) - reference_t;
 * calibrated under tungsten / shade in tools/look/a7c_calibration.json. */
static const int16_t a7c_delta1[8] = { 12, -12, 20, 2, -5, 12, -7, 4 };
static const int16_t a7c_delta2[8] = { -21, 37, -66, 41, -3, -13, 19, 3 };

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

/* Matrix (mask&1) and coef (mask&2), using the A7C context graph:
 * b3 = *(B+0xc) holds the 9x3 matrix at +0x50 (row-major) and the chroma
 * coefs at +0x36; the transposed copy lives at *(*(B))+0xae and the mirror
 * copy at *(B+8)+0x6a. Gates are the same as the ZV-E10 blueprint. */
void stub_coord_c(uint32_t C, uint32_t B)
{
    ZvcCoordSnapshot live;
    if (!B || !zvc_read_coord(&live))
        return;

    uint32_t b3 = *(volatile uint32_t *)(uintptr_t)(B + 0x0c);
    if (!b3)
        return;

    if (!live.sel) {
        /* T8.3: call 2 of the coordinator (0x63b1626c) rewrites b3+0x36
         * before this site (call 6), so this is the current frame's
         * state-driven coefficients. Keep them as the adaptive reference. */
        for (unsigned int i = 0; i < 8; i++) {
            uint16_t v = *(volatile uint16_t *)(uintptr_t)(b3 + 0x36 + 2u * i);
            native_coef_ref[i] = v;
        }
        native_coef_ref_valid = 1;
        return;
    }

    if (live.mask & 1u) {
        copy_out(b3 + 0x50, live.matrix, 9);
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
                 * frame's native coefs. The reference state (drift 0) wins by
                 * default, so base+d_ref stays bit-identical to v1. */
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
static uint32_t photo_warp[96];

/* Below base ISO the camera keeps the exposure pull inside the native tone
 * curve, and the still path consumes that curve directly (live view applies
 * its gain elsewhere, which is why only stills drift with ISO).  Replacing the
 * curve with the look drops the pull, so re-anchor the look on the camera's own
 * table: q = stock^-1(native(x)), out = look(q).  At the ISO-100 reference the
 * native table equals stock_gamma10 point by point (09 §6), so q == i and the
 * output is bit-identical to the un-warped curve. */
static int warp_to_native(uint32_t out[96], const uint32_t look[96],
                          const uint32_t native[96])
{
    int changed = 0;
    uint32_t prev = 0;
    unsigned int j = 0;

    for (unsigned int i = 0; i < 96u; i++) {
        uint32_t y = native[i] > 1023u ? 1023u : native[i];
        uint32_t q; /* 1/16 sample position on the stock curve */

        if (y <= stock_gamma10[0]) {
            q = 0;
        } else if (y >= stock_gamma10[95]) {
            q = 95u << 4;
        } else {
            while (j + 1u < 96u && stock_gamma10[j + 1u] < y)
                j++;
            uint32_t y0 = stock_gamma10[j], y1 = stock_gamma10[j + 1u];
            if (y <= y0) {
                q = j << 4;
            } else if (y >= y1) {
                q = (j + 1u) << 4;
            } else {
                uint32_t dy = y1 - y0;
                q = (j << 4) + udiv32((y - y0) * 16u + (dy >> 1), dy);
            }
        }
        if (q != (i << 4))
            changed = 1;

        unsigned int i0 = q >> 4, f = q & 15u;
        uint32_t lo = look[i0];
        uint32_t hi = look[i0 < 95u ? i0 + 1u : i0];
        uint32_t v = lo + (((hi - lo) * f + 8u) >> 4);

        if (v < prev)
            v = prev;
        if (v > 1023u)
            v = 1023u;
        out[i] = v;
        prev = v;
    }
    return changed;
}

const uint32_t *photo_gamma_curve(const uint32_t *native, const uint32_t *segment)
{
    ZvcGammaSnapshot live;
    if (!native || !zvc_read_gamma(&live) || !live.sel ||
        !(live.mask & 4u))
        return native;
    if (known_segments(segment)) {
        for (unsigned int i = 0; i < 96; i++)
            photo_curve[i] = live.gamma[i];
    } else {
        if (!resample_gamma(photo_curve, live.gamma, segment)) {
            /* Invalid axis metadata: keep the native curve, as the reference does. */
            return native;
        }
    }
    if (!warp_to_native(photo_warp, photo_curve, native))
        return photo_curve;
    return photo_warp;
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

/* Function-entry replacement: replay the stock prologue and body. When a look
 * with a grid is active, point the adapter at the module's packed 1620-byte
 * grid; otherwise keep the native descriptor so stock behaviour is untouched. */
void grid_adapter_entry(uint8_t *dest, const uint8_t *compact)
{
    if (!dest || !compact)
        return;

    ZvcGridSnapshot live;
    int ok = zvc_read_grid(&live);

    volatile uint8_t *d = dest;
    for (unsigned int i = 0; i < 18; i++)
        d[i] = compact[0x99 + i];

    uint32_t pointer = (uint32_t)compact[0xac] | (uint32_t)compact[0xad] << 8 |
                       (uint32_t)compact[0xae] << 16 | (uint32_t)compact[0xaf] << 24;
    uint8_t enabled = compact[0xb0];
    if (ok && live.sel && (live.mask & 8u) && live.grid) {
        pointer = (uint32_t)(uintptr_t)live.grid;
        enabled = 1;
    }
    *(volatile uint32_t *)(dest + 0x14) = pointer;
    dest[0x18] = enabled;
}

/* The composed 96 ordinates replace the native preview curve when the mask
 * bit is set; the stock memcpy is skipped in that case. */
void preview_gamma_copy(uint32_t *dest, const uint32_t *native)
{
    ZvcGammaSnapshot live;
    if (!dest || !native)
        return;

    if (zvc_read_gamma(&live) && live.sel && (live.mask & 4u)) {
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
