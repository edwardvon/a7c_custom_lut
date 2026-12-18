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
#define ZVC_CATALOG_EMPTY  0x103u
/* M1 hot catalog protocol (upstream v0.4.1):
 *   0x200+n  HOT_BEGIN  arg = old digest, n = new slot count (1..ZVC_VISIBLE_LOOKS)
 *   0x240+s  HOT_SELECT arg = packed ZvcLookAdjust, s = 0 (OFF) or 1..staging_count
 *   0x260    HOT_COMMIT arg = new digest
 *   0x261    HOT_ABORT */
#define ZVC_CATALOG_HOT_BEGIN  0x200u
#define ZVC_CATALOG_HOT_SELECT 0x240u
#define ZVC_CATALOG_HOT_COMMIT 0x260u
#define ZVC_CATALOG_HOT_ABORT  0x261u

/* STAT fd return values (write(FD_STAT, buf, count)).  count==1 is the upstream
 * PAUSED ABI; 2/3 are A7C read-only queries used by the hot-reload client
 * because /setting/a7c/a7c_looks.bin is overwritten in place before reload. */
#define ZVC_PAUSED_PP 1u
#define ZVC_PAUSED_PE 2u

/* A7C PP/PE 状态字段（参数单例 0x644B6150；离线定位 + 真机只读采样验证，
 * 见 docs/70-跨机型与上游/28）：PP_Mode = +0x198，picture_effect = +0xf4。A7C 菜单没有
 * Picture Effect，PE 字段仅作防御性保留。非零即让位（暂停 look 覆写）。 */
#define ZVC_PP_MODE_VA 0x644B62E8u
#define ZVC_PE_MODE_VA 0x644B6244u

static inline uint32_t zvc_paused_read(void)
{
    uint32_t flags = 0;
    if (*(volatile uint32_t *)(uintptr_t)ZVC_PP_MODE_VA != 0u)
        flags |= ZVC_PAUSED_PP;
    if (*(volatile uint32_t *)(uintptr_t)ZVC_PE_MODE_VA != 0u)
        flags |= ZVC_PAUSED_PE;
    return flags;
}
#define ZVC_STAT_PAUSED 1u
#define ZVC_STAT_DIGEST 2u
#define ZVC_STAT_SEALED 3u

/* Mask bits: 1 matrix, 2 coef, 4 gamma, 8 grid, 0x10 adaptive coef (T8.4),
 * 0x20 three-group coef (P3). Adaptive and three-group are mutually exclusive:
 * both add state correction to the look coef, so stacking them double-corrects
 * (docs/30-色彩与训练/19 X3). */
#define ZVC_MASK_ADAPTIVE  0x10u
#define ZVC_MASK_TRIGROUP  0x20u

/* P3: how the coord hook derives the final 8 coefs. */
#define ZVC_COEF_MODE_NONE     0u  /* plain look coef */
#define ZVC_COEF_MODE_ADAPTIVE 1u  /* look + (native - ref), continuous */
#define ZVC_COEF_MODE_TRIGROUP 2u  /* base / +Δ1 / +Δ2 by live native state */

/* Chroma snapshot mode (upstream naming). A7C 没有 FL24 站点，
 * ZVC_HAS_CHROMA_READER=0：chroma_mode 只作为快照状态标记，实际色度仍由
 * coord hook 消费 8 项 base/Δ 表。 */
#define ZVC_CHROMA_FIXED 1u
#define ZVC_CHROMA_FULL  2u
#define ZVC_HAS_CHROMA_READER 0

/* v2 参考向量：沿用上游 ZV-E10（tools/zve10_look_schema.py REFERENCE_T），
 * 设备域、对 R_{+1} 不变。条目 coef24[:8] = 有效 coef - reference_t，
 * stage_look 里 effective = coef24[:8] + reference_t。与
 * tools/look/a7c_calibration.json 逐字节一致（tools/test_look_v2.py 守护）。 */
static const int16_t zvc_a7c_reference_t[8] =
    { -32, -32, -32, -32, 128, 128, 128, 128 };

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
    /* 与上游同偏移（66/67）：chroma_mode + 有符号饱和度。 */
    uint8_t chroma_mode;
    int8_t saturation;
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

/* M1 色度快照（A7C 版）。上游把 coef24 放在独立的 160B 布局里供 FL24 汇编读取；
 * A7C 没有 FL24 站点（ZVC_HAS_CHROMA_READER=0），因此沿用含 coef24 的
 * ZvcCoordSnapshot，外加发布时的强度/饱和度。 */
typedef struct {
    ZvcCoordSnapshot coord;
    volatile uint32_t applied;
    uint32_t strength10;
    int32_t saturation;
} ZvcChromaSnapshot;

typedef struct {
    uint32_t generation, sel, mask;
    const uint32_t *grid;
} ZvcGridSnapshot;

/* M1 EC Gamma 记录（与上游 v0.4.1 同布局，436 B）。A7C av-cam.bin 中 EC Gamma
 * 函数与上游逐字节一致，静态记录（0x63ebf344 起）也是同一 436B 布局；模块按
 * 四槽轮转发布 std / g0s1 两条 12-bit 曲线供 EC 路径消费。 */
typedef struct {
    uint32_t y[96];
    uint32_t exps[9];
    uint32_t bit_depth;
    uint32_t gamma_id;
    uint32_t sub_flag;
    uint32_t tail_flag;
} ZvcEcGammaRecord;
_Static_assert(sizeof(ZvcEcGammaRecord) == 436, "EC Gamma record size");

#define ZVC_EC_GAMMA_SLOTS 4
#define ZVC_STYLE_STD_ACTIVE 8
#define ZVC_EC_GAMMA_GENERATION_MAX 0xffffffu

extern volatile ZvcEcGammaRecord zvc_ec_gamma_std[ZVC_EC_GAMMA_SLOTS];
extern volatile ZvcEcGammaRecord zvc_ec_gamma_g0s1[ZVC_EC_GAMMA_SLOTS];
extern volatile uint32_t zvc_ec_gamma_state;
extern volatile uint32_t zvc_ec_gamma_guards[ZVC_EC_GAMMA_SLOTS];
int zvc_resample_gamma_g0s1(uint32_t dst_y[96], const uint32_t src_y[96]);

/* Exported for the zero-stack preview entry (T7). */
extern volatile uint32_t generation;
extern volatile ZvcLiveSnapshot snapshots[2];
extern volatile uint32_t zvc_photo_gamma_active;
extern volatile uint32_t zvc_grid_was_selected;
extern volatile uint32_t zvc_grid_publish_seq;
extern const uint32_t ZERO_GRID_1620[405];
/* All readers are seqlock-protected and give up after 8 retries (0 = stale). */
int zvc_read_snapshot(ZvcLiveSnapshot *snapshot);
int zvc_read_coord(ZvcCoordSnapshot *snapshot);
int zvc_read_gamma(ZvcGammaSnapshot *snapshot);
int zvc_read_grid(ZvcGridSnapshot *snapshot);
int zvc_read_chroma_snapshot(ZvcChromaSnapshot *out);
/* Final 10-bit curve (blend + tone), computed once per publish (T5). */
void zvc_compose_gamma10(const ZvcLiveSnapshot *live, uint32_t *out);

#ifndef ZVC_PACK_HOST
/* 以下为 ARM 目标侧布局断言；主机离线单测（ZVC_PACK_HOST）下指针宽度不同，
 * 跳过这些检查，避免影响仅使用 ZvcLookAdjust/常量定义的数据层测试。 */
_Static_assert(offsetof(ZvcLiveSnapshot, gamma) == 68, "gamma offset for preview asm");
_Static_assert(sizeof(ZvcLiveSnapshot) == 508, "snapshot stride for preview asm");
_Static_assert(sizeof(ZvcCoordSnapshot) == 100, "coord snapshot size");
_Static_assert(offsetof(ZvcChromaSnapshot, applied) == 100, "chroma applied offset");
_Static_assert(offsetof(ZvcChromaSnapshot, strength10) == 104, "chroma strength offset");
_Static_assert(offsetof(ZvcChromaSnapshot, saturation) == 108, "chroma saturation offset");
_Static_assert(sizeof(ZvcChromaSnapshot) == 112, "chroma snapshot size");
_Static_assert(sizeof(ZvcGammaSnapshot) == 396, "gamma snapshot size");
_Static_assert(sizeof(ZvcGridSnapshot) == 16, "grid snapshot size");
_Static_assert(sizeof(ZvcLookSlotPacket) == 2048, "slot packet size");
_Static_assert(offsetof(ZvcLookSlotPacket, coef) == 26, "slot coef offset");
_Static_assert(offsetof(ZvcLookSlotPacket, gamma96) == 44, "slot gamma offset");
_Static_assert(offsetof(ZvcLookSlotPacket, grid1620) == 428, "slot grid offset");
_Static_assert(offsetof(ZvcLookSlotPacket24, coef24) == 2048, "v2 coef24 offset");
_Static_assert(sizeof(ZvcLookSlotPacket24) == 2096, "v2 slot packet size");
_Static_assert(sizeof(ZvcLookAdjust) == 6, "adjust layout");
#endif /* !ZVC_PACK_HOST */
