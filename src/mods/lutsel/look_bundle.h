/* A7C 版 ZVLOOK01 包解析与校验（移植自 ZV-E10 v0.4.1 look_bundle.h）。
 *
 * 与蓝本保持同一磁盘格式：20 B 头 + N 条 2204 B v2 条目 + 4 B 外 CRC。
 * 差异：A7C 的 LvState 只保存 u32 look_id（bundle 32 B id 的 CRC32）与
 * 31 B 短名，不保存 32 B 原始 id / 32 B recipe CRC 表；因此本头文件把解析
 * 结果放在独立的 ZvcBundleMeta（每槽 32 B 短名、u32 look_id、u32 recipe_crc、
 * ZvcLookAdjust），由调用方在加载时写回 LvState 或 pack_store。
 * v1（2156 B 条目）与 v2（2204 B 条目）都直接解析：boot / reload / 模块
 * 的槽包路径本就同时支持两种条目宽度；v1 条目没有 coef24 区，跳过该项
 * 校验并检查 v1 coef 的模块合法区间。
 */
#pragma once

#include "../../fl4_kmod/dyn_look.h"

#define ZVC_LOOK_PATH "/setting/a7c/a7c_looks.bin"
#define BUNDLE_HEADER 20u
#define BUNDLE_ENTRY 2156u
#define BUNDLE_ENTRY_V2 2204u
#define ZVC_BUNDLE_NEEDS_24 (-93)
#define BUNDLE_MAX (BUNDLE_HEADER + ZVC_VISIBLE_LOOKS * BUNDLE_ENTRY_V2 + 4u)
#define BUNDLE_SLOTS (ZVC_VISIBLE_LOOKS + 1u)

typedef struct {
    uint32_t count;
    uint32_t bytes;
    uint32_t digest;
    uint32_t crc;
    char name[BUNDLE_SLOTS][32];
    char code[BUNDLE_SLOTS][5];
    char idstr[BUNDLE_SLOTS][32]; /* look id 原文（EXIF XMP/UserComment 用） */
    uint32_t id[BUNDLE_SLOTS];
    uint32_t recipe_crc[BUNDLE_SLOTS];
    ZvcLookAdjust adjust[BUNDLE_SLOTS];
} ZvcBundleMeta;

/* 2-4 字符短码（与蓝本 ZV-E10 zvi_make_lut_code 同一套表/回退规则）。 */
void zvc_make_look_code(const char *look_id, char out[5]);

static inline void zvc_copy(void *dst, const void *src, uint32_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    for (uint32_t i = 0; i < n; i++)
        d[i] = s[i];
}

static inline int zvc_bytes_equal(const void *a, const void *b, uint32_t n)
{
    const uint8_t *x = a, *y = b;
    for (uint32_t i = 0; i < n; i++)
        if (x[i] != y[i])
            return 0;
    return 1;
}

static inline uint32_t zvc_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 |
           (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline uint32_t zvc_crc32_extend(uint32_t crc, const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = ~crc;
    for (uint32_t i = 0; i < len; i++) {
        c ^= p[i];
        for (uint32_t j = 0; j < 8u; j++)
            c = (c >> 1) ^ ((0u - (c & 1u)) & 0xedb88320u);
    }
    return ~c;
}

static inline uint32_t zvc_crc32(const void *data, uint32_t len)
{
    return zvc_crc32_extend(0, data, len);
}

static inline void zvc_zero(void *dst, uint32_t n)
{
    uint8_t *d = dst;
    for (uint32_t i = 0; i < n; i++)
        d[i] = 0;
}

static inline int zvc_entry_text(const uint8_t *src, uint32_t size, char *short_name)
{
    uint32_t i = 0, used = 0;
    while (i < size && src[i]) {
        uint8_t first = src[i];
        uint32_t n = first >= 0x20 && first < 0x7f ? 1 :
                     first >= 0xc2 && first <= 0xdf ? 2 :
                     first >= 0xe0 && first <= 0xef ? 3 :
                     first >= 0xf0 && first <= 0xf4 ? 4 : 0;
        if (!n || i + n >= size)
            return -22;
        for (uint32_t j = 1; j < n; j++)
            if ((src[i + j] & 0xc0u) != 0x80u)
                return -22;
        if ((first == 0xe0 && src[i + 1] < 0xa0) ||
            (first == 0xed && src[i + 1] >= 0xa0) ||
            (first == 0xf0 && src[i + 1] < 0x90) ||
            (first == 0xf4 && src[i + 1] >= 0x90))
            return -22;
        if (short_name && i + n <= 31) {
            zvc_copy(short_name + i, src + i, n);
            used = i + n;
        }
        i += n;
    }
    if (!i || i == size)
        return -22;
    if (short_name)
        short_name[used] = 0;
    for (; i < size; i++)
        if (src[i])
            return -22;
    return 0;
}

static inline uint32_t zvc_bundle_stride(const uint8_t *header, uint32_t size)
{
    if (size < BUNDLE_HEADER + 4u || size > BUNDLE_MAX ||
        !zvc_bytes_equal(header, "ZVLOOK01", 8))
        return 0;
    uint32_t version = zvc_le32(header + 8);
    uint32_t count = zvc_le32(header + 12);
    uint32_t stride = zvc_le32(header + 16);
    if (!count || count > ZVC_VISIBLE_LOOKS ||
        !((version == 1 && stride == BUNDLE_ENTRY) ||
          (version == 2 && stride == BUNDLE_ENTRY_V2)) ||
        size != BUNDLE_HEADER + count * stride + 4u)
        return 0;
    return stride;
}

/* Call after validation. CRC-sealed entries have a fixed CRC residue, so
 * omit the per-entry checksums and outer checksum from the fingerprint. */
static inline uint32_t zvc_bundle_fingerprint(const uint8_t *bytes)
{
    uint32_t stride = zvc_le32(bytes + 16);
    uint32_t count = zvc_le32(bytes + 12);
    uint32_t crc = zvc_crc32(bytes, BUNDLE_HEADER);
    bytes += BUNDLE_HEADER;
    for (uint32_t i = 0; i < count; i++, bytes += stride)
        crc = zvc_crc32_extend(crc, bytes, stride - 4);
    return crc;
}

/* 只解析/校验包元数据，不写任何全局状态。成功返回 0。 */
static inline int zvc_parse_bundle_meta(const uint8_t *bytes, int size,
                                        ZvcBundleMeta *meta)
{
    if (!meta)
        return -22;
    zvc_zero(meta, sizeof(*meta));
    uint32_t stride = zvc_bundle_stride(bytes, (uint32_t)size);
    if (!stride)
        return -22;
    uint32_t count = zvc_le32(bytes + 12);
    uint32_t digest = zvc_le32(bytes + size - 4);
    if (zvc_crc32(bytes, (uint32_t)size - 4) != digest)
        return -22;

    int is_v2 = stride == BUNDLE_ENTRY_V2;
    meta->count = count;
    meta->bytes = (uint32_t)size;
    meta->digest = digest;
    meta->crc = zvc_crc32(bytes, (uint32_t)size);
    meta->adjust[0].strength10 = 10;
    for (uint32_t i = 1; i <= count; i++) {
        const uint8_t *e = bytes + BUNDLE_HEADER + (i - 1) * stride;
        uint32_t flags = zvc_le32(e + 100);
        uint32_t look_crc = zvc_crc32(e, stride - 4);
        if (look_crc != zvc_le32(e + stride - 4) ||
            zvc_entry_text(e + 32, 64, meta->name[i]) ||
            !zvc_le32(e + 96) || flags > 3u || e[110] || e[111] || e[130] || e[131])
            return -22;
        if (is_v2 && !(flags & 2u))
            return -22;
        meta->recipe_crc[i] = look_crc;
        meta->id[i] = zvc_crc32(e, ZVC_LOOK_ID_BYTES);
        {
            char idbuf[33];
            zvc_copy(idbuf, e, 32);
            idbuf[32] = 0;
            zvc_make_look_code(idbuf, meta->code[i]);
            zvc_copy(meta->idstr[i], idbuf, 32);
            meta->idstr[i][31] = 0;
        }
        for (uint32_t j = 1; j < i; j++)
            if (meta->id[j] == meta->id[i])
                return -22;
        ZvcLookAdjust a = {(int8_t)e[104], (int8_t)e[107], (int8_t)e[105],
                           (int8_t)e[106], e[108], e[109]};
        if (!zvc_adjust_valid(a))
            return -22;
        meta->adjust[i] = a;
        for (uint32_t j = 0; j < 9; j++) {
            int v = (int16_t)(e[112 + 2 * j] | (e[113 + 2 * j] << 8));
            if (v < -4096 || v > 4096)
                return -22;
        }
        if (is_v2) {
            for (uint32_t j = 0; j < 8; j++) {
                const uint8_t *raw = e + BUNDLE_ENTRY_V2 - 52u;
                int base = (int16_t)(raw[2 * j] | raw[2 * j + 1] << 8);
                int low = j < 4 ? -32640 : -32768;
                int high = j < 4 ? 32640 : 32512;
                for (uint32_t group = 0; group < 3; group++) {
                    uint32_t at = 16 * group + 2 * j;
                    int v = base + (group ? (int16_t)(raw[at] | raw[at + 1] << 8) : 0);
                    if (v < low || v > high)
                        return -22;
                }
            }
        } else {
            for (uint32_t j = 0; j < 8; j++) {
                int v = (int16_t)(e[132 + 2 * j] | e[133 + 2 * j] << 8);
                int low = j < 4 ? -256 : 0;
                if (v < low || v > 255)
                    return -22;
            }
        }
        uint32_t prev = 0;
        for (uint32_t j = 0; j < 96; j++) {
            uint32_t v = zvc_le32(e + 148 + 4 * j);
            if (v > 1023 || (j && v < prev))
                return -22;
            prev = v;
        }
        int grid_enabled = (int)(flags & 1u);
        for (uint32_t j = 0; j < 405; j++) {
            uint32_t v = zvc_le32(e + 532 + 4 * j);
            if ((v & ~0x007f7f7fu) || (!grid_enabled && v))
                return -22;
        }
    }
    return 0;
}
