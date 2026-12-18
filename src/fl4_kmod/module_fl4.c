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
/* M1: 网格曾下发过的粘性标记；配合 stub 的 ZERO_GRID 冲刷 ISP 残留。 */
volatile uint32_t zvc_grid_was_selected;
/* M1: 双静态网格 bank 的发布序号，每次切换 bank 递增。 */
volatile uint32_t zvc_grid_publish_seq;
/* M1: EC Gamma 四槽轮转记录（与上游 v0.4.1 同布局）。 */
volatile ZvcEcGammaRecord zvc_ec_gamma_std[ZVC_EC_GAMMA_SLOTS];
volatile ZvcEcGammaRecord zvc_ec_gamma_g0s1[ZVC_EC_GAMMA_SLOTS];
volatile uint32_t zvc_ec_gamma_state __attribute__((aligned(4)));
volatile uint32_t zvc_ec_gamma_guards[ZVC_EC_GAMMA_SLOTS];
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
static uint32_t catalog_count, catalog_digest, catalog_empty, staging_count, staging_slots;
/* M1 热目录协议（对齐上游 v0.4.1）：
 *  - 初始提交（COMMIT / 空目录 EMPTY）封存当前目录后不可再走初始协议；
 *  - HOT_BEGIN 用旧 digest 校验后在 staging 中装新目录，
 *    HOT_SELECT 选定要发布的槽与微调，HOT_COMMIT 一次性切换 catalog。
 * A7C 仍把 LOAD 写进 shadow（stage_pkt），COMMIT/HOT_COMMIT 时才拷入 catalog。 */
static uint32_t hot_staging, hot_prepared, hot_selection;
static ZvcLookAdjust hot_adjust;
/* Hot reload: LOAD writes a per-slot shadow, COMMIT copies it into the live
 * catalog. Staging never touches live state, so a failed batch cannot leave a
 * half-written slot behind. */
static ZvcLookSlotPacket24 stage_pkt[MAX_DYN_LOOKS];
static uint8_t stage_v2[MAX_DYN_LOOKS];

/* M1 strength-scaled grids: two static banks selected by grid_bank_active.
 * A COMMIT/HOT_COMMIT clears grid_ready on the inactive bank, bumps
 * zvc_grid_publish_seq and flips the active bank before publish(), so the
 * previous snapshot keeps pointing at an intact bank (no in-place rewrite
 * tearing window) and no vmalloc/-28 allocation failure exists. A bank is
 * built lazily per (look, strength). */
#define ZVC_GRID_STRENGTHS 10u
typedef uint32_t ZvcGridRow[ZVC_GRID_STRENGTHS][405];
static ZvcGridRow grid_banks[2][MAX_DYN_LOOKS] __attribute__((aligned(16)));
static uint16_t grid_ready[2][MAX_DYN_LOOKS];
static volatile uint32_t grid_bank_active;
const uint32_t ZERO_GRID_1620[405] __attribute__((aligned(16))) = { 0u };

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
extern void coord_entry_stub(void);
extern void photo_gamma_entry(void);
extern void preview_gamma_entry(void);
extern void ec_gamma_entry(void);
extern void ec_gamma_return(void);
extern void grid_adapter_entry(uint8_t *dest, const uint8_t *compact);
/* Repoint the live grid descriptor on a selection change (the adapter itself
 * only runs on a native style rebuild). Defined in stub_fl4.c. */
extern void zvc_grid_sync(uint32_t sel, uint32_t grid_ptr, uint32_t mask);
/* 关闭 look 时把协调器采到的原厂矩阵/色度写回（见 stub_fl4.c）。 */
extern void zvc_restore_native_color(void);

static uint8_t grid_patch[ZVC_GRID_LEN];
static uint8_t photo_gamma_patch[ZVC_PHOTO_GAMMA_LEN];
static uint8_t coord_patch[ZVC_COORD_LEN];
static uint8_t coord_entry_patch[ZVC_COORD_ENTRY_LEN];
static uint8_t pgamma_patch[ZVC_PGAMMA_LEN];
static uint8_t ec_gamma_patch[ZVC_EC_GAMMA_LEN];
static uint8_t ec_return_patch[ZVC_EC_RETURN_LEN];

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
    { "ec_return",   ZVC_EC_RETURN_VA,   ZVC_EC_RETURN_LEN,   zvc_ec_return_orig,
      ec_return_patch },
    { "ec_gamma",    ZVC_EC_GAMMA_VA,    ZVC_EC_GAMMA_LEN,    zvc_ec_gamma_orig,
      ec_gamma_patch },
    { "pgamma",      ZVC_PGAMMA_VA,      ZVC_PGAMMA_LEN,      zvc_pgamma_orig, pgamma_patch },
    { "coord_entry", ZVC_COORD_ENTRY_VA, ZVC_COORD_ENTRY_LEN, zvc_coord_entry_orig,
      coord_entry_patch },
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

/* ldr.w pc, [pc, #0] | literal (Thumb-2, 8 bytes): full replacement for the
 * EC Gamma return epilogue (upstream build_literal_jump). */
static void build_literal_jump(uint8_t out[8], uint32_t target)
{
    out[0] = 0xdf; out[1] = 0xf8; out[2] = 0x00; out[3] = 0xf0;
    for (unsigned int i = 0; i < 4; i++)
        out[4 + i] = (uint8_t)(target >> (8u * i));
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

    /* M1 EC Gamma: 12B mid-function hook (bx, resume computed in stub) and 8B
     * return epilogue replacement via literal jump. */
    build_movwt_jump(ec_gamma_patch, (uint32_t)(uintptr_t)&ec_gamma_entry, 0);
    build_literal_jump(ec_return_patch, (uint32_t)(uintptr_t)&ec_gamma_return);

    /* M1 style immunity: coordinator entry 0x63dfd1d8 is a function entry, so
     * jump with bx (not blx) to keep the stock caller LR intact. */
    build_movwt_jump(coord_entry_patch, (uint32_t)(uintptr_t)&coord_entry_stub, 0);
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

/* The control lock serializes writers. Reserve before changing a catalog or
 * adjustments, since a suspended EC reader can keep a slot pinned. Mirrors
 * upstream v0.4.1 reserve_gamma_slot (4-slot rotation, low byte guard). */
static int reserve_gamma_slot(uint32_t sel, uint32_t mask)
{
    if (!sel || !(mask & 4u))
        return 0;
    uint32_t state = zvc_ec_gamma_state;
    unsigned int current = (state >> 1) & (ZVC_EC_GAMMA_SLOTS - 1u);
    for (unsigned int i = 1; i <= ZVC_EC_GAMMA_SLOTS; i++) {
        unsigned int slot = (current + i) & (ZVC_EC_GAMMA_SLOTS - 1u);
        if ((state & 1u) && slot == current)
            continue;
        uint32_t guard, failed;
        __asm__ volatile(
            ".arch armv7-a\n"
            "ldrex %0, [%2]\n"
            "tst %0, #255\n"
            "bne 1f\n"
            "strex %1, %3, [%2]\n"
            "b 2f\n"
            "1: clrex\n"
            "mov %1, #1\n"
            "2:\n"
            ".arch armv5te\n"
            : "=&r"(guard), "=&r"(failed)
            : "r"(&zvc_ec_gamma_guards[slot]), "r"(0u) : "cc", "memory");
        if (!failed) {
            data_barrier();
            return (int)slot;
        }
    }
    return -16;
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

int zvc_read_chroma_snapshot(ZvcChromaSnapshot *out)
{
    for (unsigned int retry = 0; retry < 8u; retry++) {
        uint32_t observed = generation;
        data_barrier();
        const volatile ZvcLiveSnapshot *src = &snapshots[observed & 1u];
        out->coord.generation = observed;
        out->coord.sel = src->sel;
        out->coord.mask = src->mask;
        out->coord.coef_mode = src->coef_mode;
        for (unsigned int i = 0; i < 9; i++)
            out->coord.matrix[i] = src->matrix[i];
        for (unsigned int i = 0; i < 8; i++)
            out->coord.coef[i] = src->coef[i];
        for (unsigned int i = 0; i < 24; i++)
            out->coord.coef24[i] = src->coef24[i];
        out->applied = observed;
        out->strength10 = src->strength10;
        out->saturation = src->saturation;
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

static void publish(uint32_t sel, uint32_t mask, unsigned int gamma_slot)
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
    out->chroma_mode = ZVC_CHROMA_FIXED;
    out->saturation = (int8_t)adjust.saturation;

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
        if ((mask & 2u) && catalog_v2[idx])
            out->chroma_mode = ZVC_CHROMA_FULL;
        for (unsigned int i = 0; i < 24; i++)
            out->coef24[i] = catalog_coef24[idx][i];
    }

    if (look) {
        if (look->grid_enabled) {
            uint32_t bank = grid_bank_active;
            if (bank > 1u)
                bank = 0;
            uint32_t *grid = grid_banks[bank][sel - 1u][strength - 1u];
            uint16_t bit = (uint16_t)(1u << (strength - 1u));
            if (!(grid_ready[bank][sel - 1u] & bit)) {
                scale_grid(grid, look->grid1620, blend);
                grid_ready[bank][sel - 1u] |= bit;
            }
            if (mask & 8u)
                zvc_grid_was_selected = 1u;
            out->grid = grid;
        } else {
            out->grid = ZERO_GRID_1620;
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
        out->grid = ZERO_GRID_1620;
    }
    /* M1 EC Gamma: publish std / g0s1 12-bit records on the reserved slot,
     * then atomically advertise slot + active + style bits via state. */
    {
        uint32_t gamma_state = next << 8;
        if (out->sel && (mask & 4u)) {
            static const uint32_t exps_std[9]  = { 2u, 2u, 3u, 4u, 4u, 4u, 4u, 3u, 3u };
            static const uint32_t exps_g0s1[9] = { 2u, 2u, 3u, 4u, 4u, 4u, 3u, 3u, 4u };
            uint32_t gamma10[96], g0s1_y[96];
            for (unsigned int i = 0; i < 96; i++)
                gamma10[i] = out->gamma[i];
            int g0s1_ok = zvc_resample_gamma_g0s1(g0s1_y, gamma10);
            volatile ZvcEcGammaRecord *rstd  = &zvc_ec_gamma_std[gamma_slot];
            volatile ZvcEcGammaRecord *rg0s1 = &zvc_ec_gamma_g0s1[gamma_slot];
            for (unsigned int i = 0; i < 96; i++) {
                rstd->y[i]  = gamma10[i] << 6;
                rg0s1->y[i] = (g0s1_ok ? g0s1_y[i] : gamma10[i]) << 6;
            }
            for (unsigned int i = 0; i < 9; i++) {
                rstd->exps[i]  = exps_std[i];
                rg0s1->exps[i] = exps_g0s1[i];
            }
            rstd->bit_depth = 12u;  rstd->gamma_id = 0u;
            rstd->sub_flag = 1u;    rstd->tail_flag = 1u;
            rg0s1->bit_depth = 12u; rg0s1->gamma_id = 0u;
            rg0s1->sub_flag = 0u;   rg0s1->tail_flag = 1u;
            data_barrier();
            zvc_ec_gamma_guards[gamma_slot] = gamma_state;
            gamma_state |= (gamma_slot << 1) | 1u;
        }
        if (out->sel)
            gamma_state |= ZVC_STYLE_STD_ACTIVE;
        data_barrier();
        zvc_ec_gamma_state = gamma_state;
    }
    data_barrier();
    generation = next;

    /* sel 0 时协调器不再被状态事件触发，没人刷新 b3+0x50 / *(*(B))+0xae /
     * b3+0x36 / *(B+8)+0x6a，取景器就沿用上一个 look 的色彩；这里把关闭前
     * 采到的原厂值写回去。 */
    if (!out->sel)
        zvc_restore_native_color();

    /* Repoint the live preview grid descriptor now that the new selection is
     * published, so committing "off" (or switching looks) updates the preview
     * without waiting for a native style rebuild. out->grid is ZERO_GRID_1620
     * when sel==0 or the look has no grid; the stub falls back to zero grid
     * when the native descriptor has no enabled grid and one was selected. */
    zvc_grid_sync(out->sel, (uint32_t)(uintptr_t)out->grid, mask);
}

/* A loader stages one 2048-byte packet per visible slot, then commits. The
 * buffer comes from privileged userland, so copy it in before validating. */
static long stage_look(const void *buf, unsigned long count)
{
    static ZvcLookSlotPacket24 packet;
    if (!staging_count || hot_prepared || !buf)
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
         * device coef from the stored base plus REFERENCE_T (upstream form).
         * Reject anything that would leave the device domain. */
        for (unsigned int i = 0; i < 8; i++) {
            int v = (int)packet.coef24[i] + (int)zvc_a7c_reference_t[i];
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

static void clear_staging(void)
{
    staging_count = staging_slots = 0;
    hot_staging = hot_prepared = 0;
    hot_selection = 0;
    hot_adjust = (ZvcLookAdjust){ 0, 0, 0, 0, 0, 10 };
}

/* M1: 双静态网格 bank 切换。清空非活跃 bank 的 ready 位，递增发布序号并
 * 在 barrier 下翻转 active；旧快照仍指向旧 bank，内容不被就地改写。 */
static void grid_bank_switch(void)
{
    uint32_t next = (grid_bank_active == 1u) ? 0u : 1u;
    for (unsigned int i = 0; i < MAX_DYN_LOOKS; i++)
        grid_ready[next][i] = 0;
    data_barrier();
    zvc_grid_publish_seq++;
    data_barrier();
    grid_bank_active = next;
    data_barrier();
}

static void catalog_copy_staged(void)
{
    for (unsigned int i = 0; i < staging_count; i++) {
        volatile uint8_t *dst = (volatile uint8_t *)&catalog[i];
        const uint8_t *src = (const uint8_t *)&stage_pkt[i].fixed;
        for (unsigned int j = 0; j < sizeof(ZvcLookSlotPacket); j++)
            dst[j] = src[j];
        for (unsigned int j = 0; j < 24; j++)
            catalog_coef24[i][j] = stage_pkt[i].coef24[j];
        catalog_v2[i] = stage_v2[i];
    }
}

/* M1 hot catalog protocol (upstream v0.4.1).  A7C stages into shadows and
 * copies them at HOT_COMMIT; grid banks are static (no vmalloc/-28). */
static long hot_catalog_control(unsigned long command, uint32_t arg)
{
    if (command > ZVC_CATALOG_HOT_BEGIN &&
        command <= ZVC_CATALOG_HOT_BEGIN + ZVC_VISIBLE_LOOKS) {
        if (staging_count)
            return -16;
        if (!((catalog_count || catalog_empty) && catalog_digest == arg))
            return -22;
        uint32_t count = (uint32_t)(command - ZVC_CATALOG_HOT_BEGIN);
        if (!count || count > ZVC_VISIBLE_LOOKS)
            return -22;
        staging_count = count;
        staging_slots = 0;
        hot_staging = 1;
        hot_prepared = 0;
        hot_selection = 0;
        hot_adjust = (ZvcLookAdjust){ 0, 0, 0, 0, 0, 10 };
        return 0;
    }
    if (!hot_staging)
        return -22;
    if (command == ZVC_CATALOG_HOT_ABORT) {
        clear_staging();
        return 0;
    }
    if (command >= ZVC_CATALOG_HOT_SELECT &&
        command <= ZVC_CATALOG_HOT_SELECT + staging_count) {
        if (hot_prepared ||
            staging_slots != (1u << staging_count) - 1u ||
            (arg >> 28))
            return -22;
        ZvcLookAdjust a = zvc_unpack_adjust(arg);
        if (!zvc_adjust_valid(a))
            return -22;
        hot_selection = (uint32_t)(command - ZVC_CATALOG_HOT_SELECT);
        hot_adjust = a;
        hot_prepared = 1;
        return 0;
    }
    if (command != ZVC_CATALOG_HOT_COMMIT || !hot_prepared)
        return -22;
    if (generation >= ZVC_EC_GAMMA_GENERATION_MAX)
        return -75;
    {
        uint32_t sel = hot_selection;
        uint32_t mask = snapshots[generation & 1u].mask;
        int gamma_slot = reserve_gamma_slot(sel, mask);
        if (gamma_slot < 0)
            return (long)gamma_slot;
        grid_bank_switch();
        catalog_copy_staged();
        catalog_count = staging_count;
        catalog_digest = arg;
        catalog_empty = 0;
        adjust = hot_adjust;
        clear_staging();
        publish(sel, mask, (unsigned int)gamma_slot);
    }
    return 0;
}

static long catalog_control(unsigned long command, uint32_t digest)
{
    if (command > ZVC_CATALOG_HOT_BEGIN)
        return hot_catalog_control(command, digest);
    if (command == ZVC_CATALOG_MATCH)
        return (catalog_count || catalog_empty) && catalog_digest == digest
                   ? 0 : -22;
    /* M1: 初始目录一旦提交即封存（对齐上游）。后续更新走 hot 协议。 */
    if (catalog_count || catalog_empty)
        return -16;
    if (command == ZVC_CATALOG_EMPTY) {
        if (staging_count)
            return -16;
        catalog_digest = digest;
        catalog_empty = 1;
        return 0;
    }
    if (command == ZVC_CATALOG_ABORT) {
        staging_count = staging_slots = 0;
        return 0;
    }
    if (command == ZVC_CATALOG_COMMIT) {
        if (!staging_count || staging_count > MAX_DYN_LOOKS ||
            staging_slots != (1u << staging_count) - 1u)
            return -22;
        grid_bank_switch();
        catalog_copy_staged();
        catalog_count = staging_count;
        catalog_digest = digest;
        catalog_empty = 0;
        staging_count = staging_slots = 0;
        return 0;
    }
    if (!command || command > MAX_DYN_LOOKS)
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
    if (hot_staging && fd != ZVC_FD_STAT)
        return -16;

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
        if (count == ZVC_STAT_DIGEST)
            return (long)catalog_digest;
        if (count == ZVC_STAT_SEALED)
            return catalog_count ? 2 : (catalog_empty ? 1 : 0);
        if (count == ZVC_STAT_PAUSED)
            return (long)zvc_paused_read();
        printk("zvc_fl4: generation=%u sel=%u mask=%x strength=%u "
               "catalog=%u/%08x hot=%u\n", generation, sel, mask,
               (unsigned int)adjust.strength10, catalog_count, catalog_digest,
               hot_staging);
        return 0;
    default:
        return -22;
    }
    if (!zvc_adjust_valid(next))
        return -22;
    if (generation >= ZVC_EC_GAMMA_GENERATION_MAX)
        return -75;
    {
        int gamma_slot = reserve_gamma_slot(sel, mask);
        if (gamma_slot < 0)
            return (long)gamma_slot;
        adjust = next;
        publish(sel, mask, (unsigned int)gamma_slot);
    }
    return 0;
}

long zvc_write_hook(unsigned int fd, const void *buf, unsigned long count)
{
    if (fd < ZVC_FD_SEL || fd > ZVC_FD_CATALOG)
        return ((long (*)(unsigned int, const void *, unsigned long))
                (uintptr_t)orig_write)(fd, buf, count);
    if (fd == ZVC_FD_STAT && count == ZVC_STAT_PAUSED)
        return (long)zvc_paused_read();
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

    publish(0, 15, 0);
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

    printk("zvc_fl4: M1 patched 6/6 sites (incl. EC gamma), fd 0x7e57-0x7e5e, grid bank/perm ok\n");
    return 0;
}
