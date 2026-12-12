/* A7C (ILCE-7C) 2.02 kernel module — M5.5 snapshot publish + M5.6 fd channel.
 *
 * The av-cam image is not in any process address space: the loader maps it in
 * the kernel direct map (phys = VA - 0x60000000), so the four sites are
 * patched by dereferencing their kernel VAs from this module.
 *
 * M6.5: the hooks consume the published snapshot (matrix/coef/grid/preview
 * gamma) and fall back to the stock path when sel is 0 or the mask bit is
 * clear.
 *
 * M6.6: publish blends matrix/coef and pre-scales every (look, strength) grid
 * pair, because A7C tasks may hold a published grid pointer across frames.
 * The gamma path stays unblended in the snapshot. The bundle curve and the
 * live A7C ordinates are both 10-bit (runtime evidence: native[95] = 1023),
 * so PREVIEW_GAMMA and PHOTO_GAMMA blend the look curve with a fixed
 * STOCK_GAMMA baseline and apply the tone curve at submit time (M9.6).
 * There is deliberately no cleanup_module, so the module can never be
 * unloaded while a patched branch may still reach its code.
 */
#include <stdint.h>
#include "build/fl4_sites.h"
#include "build/grid_perm.h"
#include "dyn_look.h"

_Static_assert(ZVC_GRID_PERM_COUNT == 405u, "grid permutation must cover 405 nodes");

extern int printk(const char *fmt, ...);
extern int stop_machine(int (*fn)(void *), void *data, const void *cpus);
extern void on_each_cpu(void (*func)(void *), void *info, int wait);
extern unsigned long kallsyms_lookup_name(const char *name);

#define NR_WRITE      4
#define CAP_SYS_ADMIN 21

volatile ZvcLiveSnapshot snapshots[2];
volatile uint32_t generation;
volatile uint32_t zvc_photo_gamma_active;
static volatile uint32_t load_busy;
static ZvcLookAdjust adjust = { 0, 0, 0, 0, 0, 10 };
static uint32_t *syscall_table;
static uint32_t orig_write;
static int (*fn_capable)(int);
static unsigned long (*fn_copy_from_user)(void *, const void *, unsigned long);

/* M6 catalog: a loader stages slots with FD_LOAD, then commits the whole set
 * with CATALOG(digest, COMMIT). Counts are zero until the first commit, so
 * every code path above stays pass-through on a cold boot. */
static ZvcLookSlotPacket catalog[MAX_DYN_LOOKS];
/* v2 LOAD payloads also carry base/Δ1/Δ2; stored per slot for P3 to consume.
 * A v1 LOAD leaves these zeroed, so the 8-item runtime is unchanged. */
static int16_t catalog_coef24[MAX_DYN_LOOKS][24];
static uint8_t catalog_v2[MAX_DYN_LOOKS];
static uint32_t catalog_count, catalog_digest, staging_count, staging_slots;
/* Hot reload: LOAD writes a per-slot shadow, COMMIT copies it into the live
 * catalog. Staging never touches live state, so a failed batch cannot leave a
 * half-written slot behind. */
static ZvcLookSlotPacket24 stage_pkt[MAX_DYN_LOOKS];
static uint8_t stage_v2[MAX_DYN_LOOKS];

/* M6.6 strength-scaled grids. A rendering task may keep the descriptor pointer
 * alive after the next APPLY, so each (look, strength) pair owns its own bank
 * until the next boot; a bank is only built when that pair is first selected. */
#define ZVC_GRID_STRENGTHS 10u
static uint32_t boot_grids[ZVC_VISIBLE_LOOKS][ZVC_GRID_STRENGTHS][405]
                          __attribute__((aligned(16)));
static uint16_t grid_ready[ZVC_VISIBLE_LOOKS];

static inline int scale_s7(int v, int s_q10)
{
    int mag = (v < 0) ? -v : v;
    int sc = (mag * s_q10 + 512) >> 10;
    int res = (v < 0) ? -sc : sc;
    return (res < -64) ? -64 : ((res > 63) ? 63 : res);
}

static void scale_grid_n(uint32_t *dest, const uint32_t *src, int n, int s_q10)
{
    for (int i = 0; i < n; i++) {
        uint32_t w = src[i];
        int a = (int)((w >> 16) & 0x7Fu); if (a >= 64) a -= 128;
        int b = (int)((w >> 8)  & 0x7Fu); if (b >= 64) b -= 128;
        int c = (int)( w        & 0x7Fu); if (c >= 64) c -= 128;
        int as = scale_s7(a, s_q10);
        int bs = scale_s7(b, s_q10);
        int cs = scale_s7(c, s_q10);
        dest[i] = (((uint32_t)(as & 0x7Fu)) << 16) |
                         (((uint32_t)(bs & 0x7Fu)) << 8)  |
                          ((uint32_t)(cs & 0x7Fu));
    }
}

static void scale_grid(uint32_t *dest, const uint32_t *src, int s_q10)
{
    scale_grid_n(dest, src, 405, s_q10);
}

/* Packing-order self-check for grid1620. The host packer stores logical node i
 * at physical word zvc_grid_perm[i] (av-cam 0x927012); this module and the
 * firmware then consume those words in physical order, so scale_grid() must
 * stay index-preserving. Verify the embedded table is a true bijection of
 * 0..404 and that the full-strength path is a verbatim copy, before touching
 * any site: a truncated or corrupt table breaks the logical->physical
 * contract and the module must refuse to load. */
static int grid_perm_selfcheck(void)
{
    uint32_t seen[13]; /* 13 * 32 = 416 bits >= 405 */

    for (unsigned int i = 0; i < 13; i++)
        seen[i] = 0;

    for (unsigned int i = 0; i < ZVC_GRID_PERM_COUNT; i++) {
        uint16_t p = zvc_grid_perm[i];
        if (p >= ZVC_GRID_PERM_COUNT)
            return -1;
        if (seen[p >> 5] & (1u << (p & 31u)))
            return -2;
        seen[p >> 5] |= 1u << (p & 31u);
    }
    /* scale_s7(v, 1024) is the identity, so scale_grid() at full strength must
     * reproduce the physical words verbatim (no reordering, no re-quantizing). */
    {
        /* 每分量按 (v & 0x7f) 打包，-64 就是 0x40；探针值必须是规范编码，
         * 否则 & 0x7f 后重新编码必然与原值不等（0x4040C0 的 0xC0 会变成
         * 0x40），自检会误报。 */
        static const uint32_t probe[4] = { 0x3F3F3Fu, 0x404040u,
                                           0x01017Fu, 0x3F0000u };
        uint32_t got[4];
        scale_grid_n(got, probe, 4, 1024);
        for (unsigned int i = 0; i < 4; i++)
            if (got[i] != probe[i])
                return -3;
    }
    return 0;
}

/* Strength-blended 3x3 matrix and chroma coefs. A missing look degrades to the
 * identity matrix / neutral coefs, so sel 0 and partial masks stay stock. */
static void build_color(volatile ZvcLiveSnapshot *out,
                        const ZvcLookSlotPacket *look, int blend, int saturation)
{
    static const int eye[9] = { 1024, 0, 0, 0, 1024, 0, 0, 0, 1024 };
    static const int weights[3] = { 306, 601, 117 };
    int matrix[9];

    for (unsigned int i = 0; i < 9; i++) {
        int target = look ? (int)look->matrix[i] : eye[i];
        matrix[i] = eye[i] + (((target - eye[i]) * blend + 512) >> 10);
    }
    int gain = 1024 + saturation * 64;
    for (unsigned int row = 0; row < 3; row++) {
        for (unsigned int col = 0; col < 3; col++) {
            int acc = 0;
            for (unsigned int k = 0; k < 3; k++) {
                int mix = ((1024 - gain) * weights[k]) >> 10;
                if (row == k)
                    mix += gain;
                acc += mix * matrix[k * 3 + col];
            }
            out->matrix[row * 3 + col] = (int16_t)((acc + 512) >> 10);
        }
    }
    for (unsigned int i = 0; i < 8; i++) {
        int neutral = (i < 4) ? 0 : 128;
        int target = look ? (int)look->coef[i] : neutral;
        int value = neutral + (((target - neutral) * blend + 512) >> 10);
        if (i >= 4)
            value = (value * (1024 + saturation * 48) + 512) >> 10;
        /* Negative i<4 coefs are legal (loader accepts -256..255), matching the
         * blueprint. Only the upper bound is clamped. */
        out->coef[i] = (int16_t)(value > 255 ? 255 : value);
    }
}

extern void stub_entry(void);
extern void photo_gamma_entry(void);
extern void preview_gamma_entry(void);
extern void grid_adapter_entry(uint8_t *dest, const uint8_t *compact);

static uint8_t grid_patch[ZVC_GRID_LEN];
static uint8_t photo_gamma_patch[ZVC_PHOTO_GAMMA_LEN];
static uint8_t coord_patch[ZVC_COORD_LEN];
static uint8_t pgamma_patch[ZVC_PGAMMA_LEN];

typedef struct {
    const char *name;
    uint32_t va;
    uint32_t len;
    const uint8_t *orig;
    const uint8_t *patch;
} PatchSite;

/* Install order from the blueprint: gamma path first, preview path last. The
 * gamma hook lives on the callee entry, not on a trampoline cave: 0x63e3d488
 * (the old "cave") is reachable code and was corrupted by the first attempt. */
static const PatchSite zvc_sites[] = {
    { "photo_gamma", ZVC_PHOTO_GAMMA_VA, ZVC_PHOTO_GAMMA_LEN, zvc_photo_gamma_orig,
      photo_gamma_patch },
    { "coord",       ZVC_COORD_VA,       ZVC_COORD_LEN,       zvc_coord_orig,  coord_patch },
    { "grid",        ZVC_GRID_VA,        ZVC_GRID_LEN,        zvc_grid_orig,   grid_patch },
    { "pgamma",      ZVC_PGAMMA_VA,      ZVC_PGAMMA_LEN,      zvc_pgamma_orig, pgamma_patch },
};
#define ZVC_SITE_COUNT (sizeof(zvc_sites) / sizeof(zvc_sites[0]))

static int g_fail_site = -1;

static int bytes_equal(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

/* movw r12, #lo | movt r12, #hi | blx/bx r12 | nop   (Thumb-2, 12 bytes) */
static void build_movwt_jump(uint8_t out[12], uint32_t target, int use_blx)
{
    uint16_t lo = (uint16_t)target, hi = (uint16_t)(target >> 16);
    unsigned imm4, i, imm3, imm8;
    imm4 = (lo >> 12) & 0xf; i = (lo >> 11) & 1; imm3 = (lo >> 8) & 7; imm8 = lo & 0xff;
    uint16_t mw1 = 0xf240 | (i << 10) | imm4;
    uint16_t mw2 = (imm3 << 12) | (12 << 8) | imm8;
    imm4 = (hi >> 12) & 0xf; i = (hi >> 11) & 1; imm3 = (hi >> 8) & 7; imm8 = hi & 0xff;
    uint16_t mt1 = 0xf2c0 | (i << 10) | imm4;
    uint16_t mt2 = (imm3 << 12) | (12 << 8) | imm8;
    uint16_t jmp = use_blx ? 0x47e0 : 0x4760; /* blx r12 vs bx r12 */
    uint16_t nop = 0xbf00;
    out[0] = mw1; out[1] = mw1 >> 8;
    out[2] = mw2; out[3] = mw2 >> 8;
    out[4] = mt1; out[5] = mt1 >> 8;
    out[6] = mt2; out[7] = mt2 >> 8;
    out[8] = jmp; out[9] = jmp >> 8;
    out[10] = nop; out[11] = nop >> 8;
}

static void build_all_patches(void)
{
    build_movwt_jump(coord_patch,  (uint32_t)(uintptr_t)&stub_entry, 1);
    build_movwt_jump(grid_patch,   (uint32_t)(uintptr_t)&grid_adapter_entry, 0);
    build_movwt_jump(pgamma_patch, (uint32_t)(uintptr_t)&preview_gamma_entry, 0);
    pgamma_patch[12] = 0x00; pgamma_patch[13] = 0xbf; /* nop to fill 14B */

    /* Function-entry patch: bx (not blx) so the stock LR stays the return
     * address that the displaced push saves. */
    build_movwt_jump(photo_gamma_patch, (uint32_t)(uintptr_t)&photo_gamma_entry, 0);
    photo_gamma_patch[12] = 0x00; photo_gamma_patch[13] = 0xbf;
}

static void flush_line(uint32_t addr)
{
    __asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(addr) : "memory");
}

static void flush_patch_data(void)
{
    /* Byte stores at an unaligned VA (gamma_site at 0x...E2) still land in the
     * same cache lines; clean every touched line, then broadcast the I-cache
     * invalidate before the stopped CPUs are released. */
    for (unsigned int i = 0; i < ZVC_SITE_COUNT; i++) {
        flush_line(zvc_sites[i].va);
        flush_line(zvc_sites[i].va + zvc_sites[i].len - 1);
    }
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
    __asm__ volatile("mcr p15, 0, %0, c7, c1, 0" :: "r"(0) : "memory");
    __asm__ volatile(".inst 0xf57ff04f\n\t.inst 0xf57ff06f" ::: "memory");
}

static void invalidate_instructions(void *arg)
{
    (void)arg;
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 0" :: "r"(0) : "memory");
    __asm__ volatile(".inst 0xf57ff04f\n\t.inst 0xf57ff06f" ::: "memory");
}

static void write_site(const PatchSite *site, const uint8_t *data)
{
    volatile uint8_t *dest = (volatile uint8_t *)(uintptr_t)site->va;
    for (uint32_t i = 0; i < site->len; i++)
        dest[i] = data[i];
}

static int do_patch_all(void *arg)
{
    (void)arg;
    for (unsigned int i = 0; i < ZVC_SITE_COUNT; i++) {
        if (!bytes_equal((const uint8_t *)(uintptr_t)zvc_sites[i].va,
                         zvc_sites[i].orig, zvc_sites[i].len)) {
            g_fail_site = (int)i;
            return -22;
        }
    }

    for (unsigned int i = 0; i < ZVC_SITE_COUNT; i++) {
        write_site(&zvc_sites[i], zvc_sites[i].patch);
        if (bytes_equal((const uint8_t *)(uintptr_t)zvc_sites[i].va,
                        zvc_sites[i].patch, zvc_sites[i].len))
            continue;

        g_fail_site = (int)i;
        for (unsigned int k = i + 1; k-- > 0;)
            write_site(&zvc_sites[k], zvc_sites[k].orig);
        flush_patch_data();
        for (unsigned int j = 0; j < ZVC_SITE_COUNT; j++) {
            if (!bytes_equal((const uint8_t *)(uintptr_t)zvc_sites[j].va,
                             zvc_sites[j].orig, zvc_sites[j].len))
                return 1; /* a branch may still reach module memory: stay loaded */
        }
        return -5;
    }

    flush_patch_data();
    return 0;
}

static inline void data_barrier(void)
{
    __asm__ volatile(".inst 0xf57ff05b" ::: "memory"); /* dmb ish */
}

/* Single-writer seqlock. The payload is double-buffered, so readers never see
 * a torn snapshot: they retry only when the generation moved underneath them. */
static int try_lock_writer(void)
{
    uint32_t old, failed;
    do {
        __asm__ volatile(
            ".arch armv7-a\n"
            "ldrex %0, [%2]\n"
            "cmp %0, #0\n"
            "bne 1f\n"
            "strex %1, %3, [%2]\n"
            "b 2f\n"
            "1: clrex\n"
            "2:\n"
            ".arch armv5te\n"
            : "=&r"(old), "=&r"(failed)
            : "r"(&load_busy), "r"(1u)
            : "cc", "memory");
        if (old)
            return 0;
    } while (failed);
    data_barrier();
    return 1;
}

int zvc_read_snapshot(ZvcLiveSnapshot *snapshot)
{
    for (unsigned int retry = 0; retry < 8u; retry++) {
        uint32_t observed = generation;
        data_barrier();
        uint8_t *dest = (uint8_t *)snapshot;
        const volatile uint8_t *source = (const volatile uint8_t *)&snapshots[observed & 1u];
        for (unsigned int i = 0; i < sizeof(*snapshot); i++)
            dest[i] = source[i];
        data_barrier();
        if (observed == generation)
            return 1;
    }
    return 0;
}

int zvc_read_coord(ZvcCoordSnapshot *snapshot)
{
    for (unsigned int retry = 0; retry < 8u; retry++) {
        uint32_t observed = generation;
        data_barrier();
        const volatile ZvcLiveSnapshot *src = &snapshots[observed & 1u];
        snapshot->generation = observed;
        snapshot->sel = src->sel;
        snapshot->mask = src->mask;
        snapshot->coef_mode = src->coef_mode;
        for (unsigned int i = 0; i < 9; i++)
            snapshot->matrix[i] = src->matrix[i];
        for (unsigned int i = 0; i < 8; i++)
            snapshot->coef[i] = src->coef[i];
        for (unsigned int i = 0; i < 24; i++)
            snapshot->coef24[i] = src->coef24[i];
        data_barrier();
        if (observed == generation)
            return 1;
    }
    return 0;
}

int zvc_read_gamma(ZvcGammaSnapshot *snapshot)
{
    for (unsigned int retry = 0; retry < 8u; retry++) {
        uint32_t observed = generation;
        data_barrier();
        const volatile ZvcLiveSnapshot *src = &snapshots[observed & 1u];
        snapshot->generation = observed;
        snapshot->sel = src->sel;
        snapshot->mask = src->mask;
        for (unsigned int i = 0; i < 96; i++)
            snapshot->gamma[i] = src->gamma[i];
        data_barrier();
        if (observed == generation)
            return 1;
    }
    return 0;
}

int zvc_read_grid(ZvcGridSnapshot *snapshot)
{
    for (unsigned int retry = 0; retry < 8u; retry++) {
        uint32_t observed = generation;
        data_barrier();
        const volatile ZvcLiveSnapshot *src = &snapshots[observed & 1u];
        snapshot->generation = observed;
        snapshot->sel = src->sel;
        snapshot->mask = src->mask;
        snapshot->grid = src->grid;
        data_barrier();
        if (observed == generation)
            return 1;
    }
    return 0;
}

static void publish(uint32_t sel, uint32_t mask)
{
    uint32_t next = generation + 1u;
    volatile ZvcLiveSnapshot *out = &snapshots[next & 1u];
    int low = (int)adjust.contrast - (int)adjust.shadows;
    int high = (int)adjust.contrast + adjust.highlights;
    uint32_t floor = (uint32_t)adjust.fade * 18u;
    unsigned int strength = adjust.strength10;
    int blend = (int)(((uint32_t)strength * 52429u + 256u) >> 9);
    const ZvcLookSlotPacket *look =
        (sel >= 1u && sel <= catalog_count) ? &catalog[sel - 1u] : 0;

    out->generation = next;
    out->sel = look ? sel : 0;
    out->mask = mask;
    zvc_photo_gamma_active = (out->sel && (mask & 4u)) ? 1u : 0u;
    out->strength10 = strength;
    out->restore_grid = 0;
    out->tone_low = low;
    out->tone_high = high;
    out->fade_floor = floor;
    out->pad = 0;

    build_color(out, look, blend, adjust.saturation);

    /* P3: publish the state templates alongside the blended base coef. The
     * hook picks the final 8 coefs; publish never adds a Δ itself, so the
     * reference state stays bit-identical to v1. */
    out->coef_mode = ZVC_COEF_MODE_NONE;
    for (unsigned int i = 0; i < 24; i++)
        out->coef24[i] = 0;
    if (look) {
        unsigned int idx = sel - 1u;
        if (mask & ZVC_MASK_TRIGROUP)
            out->coef_mode = catalog_v2[idx] ? ZVC_COEF_MODE_TRIGROUP
                                             : ZVC_COEF_MODE_NONE;
        else if (mask & ZVC_MASK_ADAPTIVE)
            out->coef_mode = ZVC_COEF_MODE_ADAPTIVE;
        for (unsigned int i = 0; i < 24; i++)
            out->coef24[i] = catalog_coef24[idx][i];
    }

    if (look) {
        if (look->grid_enabled) {
            uint32_t *grid = boot_grids[sel - 1u][strength - 1u];
            uint16_t bit = (uint16_t)(1u << (strength - 1u));
            if (!(grid_ready[sel - 1u] & bit)) {
                scale_grid(grid, look->grid1620, blend);
                grid_ready[sel - 1u] |= bit;
            }
            out->grid = grid;
        } else {
            out->grid = 0;
        }
        /* Publish the final 10-bit curve: blend against STOCK_GAMMA and apply
         * the tone curve once, so hooks only gate, copy, or resample (T5). */
        for (unsigned int i = 0; i < 96; i++)
            out->gamma[i] = look->gamma96[i];
        {
            uint32_t composed[96];
            zvc_compose_gamma10((const ZvcLiveSnapshot *)out, composed);
            for (unsigned int i = 0; i < 96; i++)
                out->gamma[i] = composed[i];
        }
    } else {
        for (unsigned int i = 0; i < 96; i++)
            out->gamma[i] = 0;
        out->grid = 0;
    }
    data_barrier();
    generation = next;
}

/* A loader stages one 2048-byte packet per visible slot, then commits. The
 * buffer comes from privileged userland, so copy it in before validating. */
static long stage_look(const void *buf, unsigned long count)
{
    static ZvcLookSlotPacket24 packet;
    if (!staging_count || !buf)
        return -22;
    if (!fn_copy_from_user)
        return -38;
    const int v2 = count == sizeof(ZvcLookSlotPacket24);
    if (!v2 && count != sizeof(ZvcLookSlotPacket))
        return -22;
    if ((uintptr_t)buf > UINTPTR_MAX - count ||
        fn_copy_from_user(&packet, buf, count))
        return -14;
    if (!v2)
        for (unsigned int i = 0; i < 24; i++)
            packet.coef24[i] = 0;

    ZvcLookSlotPacket *fixed = &packet.fixed;
    uint32_t slot = fixed->slot_idx;
    if (slot >= staging_count || fixed->grid_enabled > 1 || fixed->pad0)
        return -22;
    for (unsigned int i = 0; i < 9; i++)
        if (fixed->matrix[i] < -4096 || fixed->matrix[i] > 4096)
            return -22;
    if (v2) {
        if (!zvc_coef24_valid(packet.coef24))
            return -22;
        /* The v2 entry zeroes the v1 coef field; rebuild the reference-state
         * device coef from the stored base plus the calibrated D_ref. Reject
         * anything that would leave the device domain. */
        for (unsigned int i = 0; i < 8; i++) {
            int v = (int)packet.coef24[i] + (int)zvc_a7c_d_ref[i];
            int low = (i < 4) ? -256 : 0;
            if (v < low || v > 255)
                return -22;
            fixed->coef[i] = (int16_t)v;
        }
    } else {
        for (unsigned int i = 0; i < 8; i++)
            if (fixed->coef[i] < (i < 4 ? -256 : 0) || fixed->coef[i] > 255)
                return -22;
    }
    for (unsigned int i = 0; i < 96; i++)
        if (fixed->gamma96[i] > 1023 ||
            (i && fixed->gamma96[i] < fixed->gamma96[i - 1]))
            return -22;
    for (unsigned int i = 0; i < 405; i++)
        fixed->grid1620[i] &= 0x007F7F7Fu;
    /* Byte-wise volatile copy: the struct assignment can be lowered to an
     * external memcpy, which a module cannot resolve. */
    volatile uint8_t *dst = (volatile uint8_t *)&stage_pkt[slot].fixed;
    const uint8_t *src = (const uint8_t *)fixed;
    for (unsigned int i = 0; i < sizeof(ZvcLookSlotPacket); i++)
        dst[i] = src[i];
    for (unsigned int i = 0; i < 24; i++)
        stage_pkt[slot].coef24[i] = packet.coef24[i];
    stage_v2[slot] = (uint8_t)v2;
    staging_slots |= 1u << slot;
    return 0;
}

static long catalog_control(unsigned long command, uint32_t digest)
{
    if (command == ZVC_CATALOG_MATCH)
        return catalog_count && catalog_digest == digest ? 0 : -22;
    /* A committed set can be replaced: LOAD stages into shadows, COMMIT swaps
     * them in. Only one batch may be staged at a time. */
    if (command == ZVC_CATALOG_ABORT) {
        staging_count = staging_slots = 0;
        return 0;
    }
    if (command == ZVC_CATALOG_COMMIT) {
        if (!staging_count || staging_count > ZVC_VISIBLE_LOOKS ||
            staging_slots != (1u << staging_count) - 1u)
            return -22;
        for (unsigned int i = 0; i < staging_count; i++) {
            volatile uint8_t *dst = (volatile uint8_t *)&catalog[i];
            const uint8_t *src = (const uint8_t *)&stage_pkt[i].fixed;
            for (unsigned int j = 0; j < sizeof(ZvcLookSlotPacket); j++)
                dst[j] = src[j];
            for (unsigned int j = 0; j < 24; j++)
                catalog_coef24[i][j] = stage_pkt[i].coef24[j];
            catalog_v2[i] = stage_v2[i];
        }
        /* Every (look, strength) bank is stale now; publish rebuilds lazily. */
        for (unsigned int i = 0; i < ZVC_VISIBLE_LOOKS; i++)
            grid_ready[i] = 0;
        catalog_count = staging_count;
        catalog_digest = digest;
        staging_count = staging_slots = 0;
        {
            uint32_t sel = snapshots[generation & 1u].sel;
            uint32_t mask = snapshots[generation & 1u].mask;
            if (sel > catalog_count)
                sel = catalog_count;
            publish(sel, mask);
        }
        return 0;
    }
    /* The grid banks are sized for the visible slots; a larger catalog would
     * index boot_grids[] out of bounds in publish(). */
    if (!command || command > ZVC_VISIBLE_LOOKS)
        return -22;
    if (staging_count)
        return -16;
    staging_count = command;
    staging_slots = 0;
    return 0;
}

static long control(unsigned int fd, const void *buf, unsigned long count)
{
    uint32_t sel = snapshots[generation & 1u].sel;
    uint32_t mask = snapshots[generation & 1u].mask;
    uint32_t packed = (uint32_t)(uintptr_t)buf;
    ZvcLookAdjust next = adjust;

    if (!fn_capable || !fn_capable(CAP_SYS_ADMIN))
        return -1;
    if (fd == ZVC_FD_LOAD || fd == ZVC_FD_CATALOG)
        return fd == ZVC_FD_LOAD ? stage_look(buf, count)
                                 : catalog_control(count, packed);

    switch (fd) {
    case ZVC_FD_APPLY:
        if (count > catalog_count || packed >> 28)
            return -22;
        sel = count;
        next = zvc_unpack_adjust(packed);
        break;
    case ZVC_FD_SEL:
        if (count > catalog_count)
            return -22;
        sel = count;
        break;
    case ZVC_FD_MASK:
        if (count > 63 || (count & (ZVC_MASK_ADAPTIVE | ZVC_MASK_TRIGROUP)) ==
                             (ZVC_MASK_ADAPTIVE | ZVC_MASK_TRIGROUP))
            return -22;
        mask = (uint32_t)count;
        break;
    case ZVC_FD_ADJ:
        if (count >> 16)
            return -22;
        if ((count & 255) < 7 || (count & 255) > 25 ||
            ((count >> 8) & 255) < 7 || ((count >> 8) & 255) > 25)
            return -22;
        next.contrast = (int8_t)((int)(count & 255) - 16);
        next.saturation = (int8_t)((int)((count >> 8) & 255) - 16);
        break;
    case ZVC_FD_TONE:
        if ((count & 255) < 7 || (count & 255) > 25 ||
            ((count >> 8) & 255) < 7 || ((count >> 8) & 255) > 25)
            return -22;
        next.highlights = (int8_t)((int)(count & 255) - 16);
        next.shadows = (int8_t)((int)((count >> 8) & 255) - 16);
        next.fade = (uint8_t)((count >> 16) & 255);
        next.strength10 = (uint8_t)((count >> 24) & 255);
        break;
    case ZVC_FD_STAT:
        printk("zvc_fl4: generation=%u sel=%u mask=%x strength=%u "
               "catalog=%u/%08x\n", generation, sel, mask,
               (unsigned int)adjust.strength10, catalog_count, catalog_digest);
        return 0;
    default:
        return -22;
    }
    if (!zvc_adjust_valid(next))
        return -22;
    if (generation == UINT32_MAX)
        return -75;
    adjust = next;
    publish(sel, mask);
    return 0;
}

long zvc_write_hook(unsigned int fd, const void *buf, unsigned long count)
{
    if (fd < ZVC_FD_SEL || fd > ZVC_FD_CATALOG)
        return ((long (*)(unsigned int, const void *, unsigned long))
                (uintptr_t)orig_write)(fd, buf, count);
    if (!try_lock_writer())
        return -16;
    long result = control(fd, buf, count);
    data_barrier();
    load_busy = 0;
    return result;
}

int init_module(void)
{
    int perm_check = grid_perm_selfcheck();
    if (perm_check) {
        printk("zvc_fl4: grid1620 physical-order self-check failed (%d)\n",
               perm_check);
        return -22; /* EINVAL: leave the stock image untouched */
    }

    /* Resolve the control-channel target before touching a single site: if any
     * of these is missing the module must bail out with the stock image intact. */
    fn_capable = (int (*)(int))kallsyms_lookup_name("capable");
    fn_copy_from_user = (unsigned long (*)(void *, const void *, unsigned long))
                        kallsyms_lookup_name("__copy_from_user");
    syscall_table = (uint32_t *)kallsyms_lookup_name("sys_call_table");
    if (!fn_capable || !fn_copy_from_user || !syscall_table ||
        !syscall_table[NR_WRITE])
        return -38; /* ENOSYS */
    {
        unsigned long sys_write = kallsyms_lookup_name("sys_write");
        if (sys_write && syscall_table[NR_WRITE] != (uint32_t)sys_write) {
            printk("zvc_fl4: write slot already hooked, refusing\n");
            return -16; /* EBUSY */
        }
    }
    orig_write = syscall_table[NR_WRITE];

    publish(0, 15);
    build_all_patches();

    int ret = stop_machine(do_patch_all, 0, 0);
    on_each_cpu(invalidate_instructions, 0, 1);

    if (ret) {
        if (g_fail_site >= 0)
            printk("zvc_fl4: site %s failed, status %d\n",
                   zvc_sites[g_fail_site].name, ret);
        else
            printk("zvc_fl4: patch failed, status %d\n", ret);
        return ret < 0 ? ret : 0;
    }

    data_barrier();
    syscall_table[NR_WRITE] = (uint32_t)(uintptr_t)&zvc_write_hook;
    flush_line((uint32_t)(uintptr_t)&syscall_table[NR_WRITE]);
    data_barrier();

    printk("zvc_fl4: M6.6 patched 4/4 sites, fd 0x7e57-0x7e5e, grid perm ok\n");
    return 0;
}
