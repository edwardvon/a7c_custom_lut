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
#define MAX_DYN_LOOKS     24
#define ZVC_VISIBLE_LOOKS 18u
#define ZVC_LOOK_ID_BYTES 32u
#define ZVC_CATALOG_COMMIT 0x100u
#define ZVC_CATALOG_ABORT  0x101u
#define ZVC_CATALOG_MATCH  0x102u

typedef struct {
    uint32_t slot_idx;      /* 0..23 (maps to sel 1..24) */
    uint32_t grid_enabled;  /* 0 = identity zero grid, 1 = use grid1620 */
    int16_t  matrix[9];
    int16_t  coef[8];
    uint16_t pad0;
    uint32_t gamma96[96];
    uint32_t grid1620[405];
} ZvcLookSlotPacket;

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
} ZvcLiveSnapshot;

enum ZvcHook {
    ZVC_COORD, ZVC_PHOTO_GAMMA, ZVC_PREVIEW_GAMMA, ZVC_GRID, ZVC_HOOK_COUNT
};

/* Hit counters for M5.7: only prove the four sites are reached. */
extern volatile uint32_t zvc_hits[ZVC_HOOK_COUNT];
void zvc_note_hook(unsigned int idx);
void zvc_read_snapshot(ZvcLiveSnapshot *snapshot);

_Static_assert(sizeof(ZvcLookSlotPacket) == 2048, "slot packet size");
_Static_assert(offsetof(ZvcLookSlotPacket, coef) == 26, "slot coef offset");
_Static_assert(offsetof(ZvcLookSlotPacket, gamma96) == 44, "slot gamma offset");
_Static_assert(offsetof(ZvcLookSlotPacket, grid1620) == 428, "slot grid offset");
_Static_assert(sizeof(ZvcLookAdjust) == 6, "adjust layout");
