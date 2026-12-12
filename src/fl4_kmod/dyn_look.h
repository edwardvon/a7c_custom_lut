/* Live snapshot + fd control ABI shared by zvc_fl4.ko and its userland writer.
 *
 * M5.5 publishes a double-buffered snapshot behind a seqlock (generation is
 * odd/even tagged by the buffer index); M5.6 routes write(2) on the reserved
 * fd range into the module. M6 adds the catalog (LOAD/APPLY/CATALOG) with the
 * same 2048-byte slot packet as the ZVLOOK01 bundle; the hooks stay
 * pass-through until M8 consumes the snapshot.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#define ZVC_FD_SEL     0x7E57u
#define ZVC_FD_MASK    0x7E58u
#define ZVC_FD_STAT    0x7E59u
#define ZVC_FD_ADJ     0x7E5Au
#define ZVC_FD_TONE    0x7E5Bu
#define ZVC_FD_LOAD    0x7E5Cu
#define ZVC_FD_APPLY   0x7E5Du
#define ZVC_FD_CATALOG 0x7E5Eu

/* M6 catalog: 18 visible looks, slot packet is the bundle's 2156-byte entry
 * minus the 108-byte identity/adjustment tail. */
#define MAX_DYN_LOOKS     24  /* slot-packet array capacity; COMMIT caps at visible */
#define ZVC_VISIBLE_LOOKS 18u
#define ZVC_LOOK_ID_BYTES 32u
#define ZVC_CATALOG_COMMIT 0x100u
#define ZVC_CATALOG_ABORT  0x101u
#define ZVC_CATALOG_MATCH  0x102u

/* Mask bits: 1 matrix, 2 coef, 4 gamma, 8 grid, 0x10 adaptive coef (T8.4),
 * 0x20 three-group coef (P3). Adaptive and three-group are mutually exclusive:
 * both add state correction to the look coef, so stacking them double-corrects
 * (docs/19 X3). */
#define ZVC_MASK_ADAPTIVE  0x10u
#define ZVC_MASK_TRIGROUP  0x20u

/* P3: how the coord hook derives the final 8 coefs. */
#define ZVC_COEF_MODE_NONE     0u  /* plain look coef */
#define ZVC_COEF_MODE_ADAPTIVE 1u  /* look + (native - ref), continuous */
#define ZVC_COEF_MODE_TRIGROUP 2u  /* base / +Δ1 / +Δ2 by live native state */

/* A7C P2 calibration, device domain (post R_{+1}); keep byte-for-byte in sync
 * with tools/look/a7c_calibration.json (guarded by tools/test_look_v2.py).
 * reference_t is the native vector at Standard/PP off/AWB/ISO100; d_ref is
 * reference_t - neutral. v2 stored base + d_ref reproduces the v1 device coef. */
static const int16_t zvc_a7c_reference_t[8] =
    { -64, -95, -82, -58, 96, 118, 134, 92 };
static const int16_t zvc_a7c_d_ref[8] =
    { -64, -95, -82, -58, -32, -10, 6, -36 };

typedef struct {
    uint32_t slot_idx;      /* 0..17 (maps to sel 1..18) */
    uint32_t grid_enabled;  /* 0 = identity zero grid, 1 = use grid1620 */
    int16_t  matrix[9];
    int16_t  coef[8];
    uint16_t pad0;
    uint32_t gamma96[96];
    uint32_t grid1620[405];
} ZvcLookSlotPacket;

/* v2 (2204 B entry) carries 24 int16 chroma coefficients as
 * base[8] + delta1[8] + delta2[8].  The wire packet appends them after the
 * unchanged 2048-byte v1 packet, so the v1 LOAD path stays byte-identical. */
typedef struct {
    ZvcLookSlotPacket fixed;
    int16_t coef24[24];
} ZvcLookSlotPacket24;

/* Endpoint rule shared with tools/look/look_schema.py: base / base+Δ1 / base+Δ2
 * must survive the camera correction without int16 overflow.  The first four
 * entries keep +/-256 of headroom; the unsigned four can only go down. */
static inline int zvc_coef24_valid(const int16_t *coef24)
{
    for (unsigned int i = 0; i < 8; i++) {
        int base = coef24[i];
        int low = (i < 4) ? -32640 : -32768;
        int high = (i < 4) ? 32640 : 32512;
        if (base < low || base > high)
            return 0;
        if (base + coef24[8 + i] < low || base + coef24[8 + i] > high)
            return 0;
        if (base + coef24[16 + i] < low || base + coef24[16 + i] > high)
            return 0;
    }
    return 1;
}

typedef struct {
    int8_t contrast, saturation, highlights, shadows;
    uint8_t fade, strength10;
} ZvcLookAdjust;

static inline int zvc_adjust_valid(ZvcLookAdjust a)
{
    return a.contrast >= -9 && a.contrast <= 9 &&
           a.saturation >= -9 && a.saturation <= 9 &&
           a.highlights >= -9 && a.highlights <= 9 &&
           a.shadows >= -9 && a.shadows <= 9 &&
           a.fade <= 9 && a.strength10 >= 1 && a.strength10 <= 10;
}

/* Packed scalar in the write buffer argument. FD_APPLY never dereferences it. */
static inline uint32_t zvc_pack_adjust(ZvcLookAdjust a)
{
    return (uint32_t)(a.contrast + 9) | (uint32_t)(a.saturation + 9) << 5 |
           (uint32_t)(a.highlights + 9) << 10 | (uint32_t)(a.shadows + 9) << 15 |
           (uint32_t)a.fade << 20 | (uint32_t)a.strength10 << 24;
}

static inline ZvcLookAdjust zvc_unpack_adjust(uint32_t bits)
{
    return (ZvcLookAdjust) {
        (int8_t)((int)(bits & 31u) - 9),
        (int8_t)((int)((bits >> 5) & 31u) - 9),
        (int8_t)((int)((bits >> 10) & 31u) - 9),
        (int8_t)((int)((bits >> 15) & 31u) - 9),
        (uint8_t)((bits >> 20) & 15u),
        (uint8_t)((bits >> 24) & 15u),
    };
}

typedef struct {
    uint32_t generation, sel, mask, strength10, restore_grid;
    int32_t tone_low, tone_high;
    uint32_t fade_floor;
    int16_t matrix[9], coef[8];
    uint16_t pad;
    uint32_t gamma[96];
    const uint32_t *grid;
    /* P3: v2 base/Δ1/Δ2 (device domain, as stored) and the selected mode. */
    int16_t coef24[24];
    uint32_t coef_mode;
} ZvcLiveSnapshot;

/* Narrow per-hook views (T6): the coord and grid hooks no longer drag the
 * 384-byte gamma table through the seqlock copy. */
typedef struct {
    uint32_t generation, sel, mask, coef_mode;
    int16_t matrix[9], coef[8];
    int16_t coef24[24];
} ZvcCoordSnapshot;

typedef struct {
    uint32_t generation, sel, mask;
    uint32_t gamma[96];
} ZvcGammaSnapshot;

typedef struct {
    uint32_t generation, sel, mask;
    const uint32_t *grid;
} ZvcGridSnapshot;

/* Exported for the zero-stack preview entry (T7). */
extern volatile uint32_t generation;
extern volatile ZvcLiveSnapshot snapshots[2];
extern volatile uint32_t zvc_photo_gamma_active;
/* All readers are seqlock-protected and give up after 8 retries (0 = stale). */
int zvc_read_snapshot(ZvcLiveSnapshot *snapshot);
int zvc_read_coord(ZvcCoordSnapshot *snapshot);
int zvc_read_gamma(ZvcGammaSnapshot *snapshot);
int zvc_read_grid(ZvcGridSnapshot *snapshot);
/* Final 10-bit curve (blend + tone), computed once per publish (T5). */
void zvc_compose_gamma10(const ZvcLiveSnapshot *live, uint32_t *out);

_Static_assert(offsetof(ZvcLiveSnapshot, gamma) == 68, "gamma offset for preview asm");
_Static_assert(sizeof(ZvcLiveSnapshot) == 508, "snapshot stride for preview asm");
_Static_assert(sizeof(ZvcCoordSnapshot) == 100, "coord snapshot size");
_Static_assert(sizeof(ZvcGammaSnapshot) == 396, "gamma snapshot size");
_Static_assert(sizeof(ZvcGridSnapshot) == 16, "grid snapshot size");
_Static_assert(sizeof(ZvcLookSlotPacket) == 2048, "slot packet size");
_Static_assert(offsetof(ZvcLookSlotPacket, coef) == 26, "slot coef offset");
_Static_assert(offsetof(ZvcLookSlotPacket, gamma96) == 44, "slot gamma offset");
_Static_assert(offsetof(ZvcLookSlotPacket, grid1620) == 428, "slot grid offset");
_Static_assert(offsetof(ZvcLookSlotPacket24, coef24) == 2048, "v2 coef24 offset");
_Static_assert(sizeof(ZvcLookSlotPacket24) == 2096, "v2 slot packet size");
_Static_assert(sizeof(ZvcLookAdjust) == 6, "adjust layout");
