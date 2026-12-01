/* Freestanding CRC32 / BootGuard for the A7C (ILCE-7C) zvc_boot.
 *
 * Follows the ZV-E10 blueprint layout byte-for-byte:
 *   28-byte guard, pending_cnt >= 2 fuse, last_stage rollback marker.
 * Kept free of any project-specific look/config types so M4 can build and
 * self-test before M6/M7/M8 payloads exist.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

#define ZVC_GUARD_MAGIC_0 0x4743565Au /* "ZVCG" */
#define ZVC_GUARD_MAGIC_1 0x31304452u /* "RD01" */
#define ZVC_GUARD_MAX_PENDING 2u      /* Trip the fuse after 2 unfinished boots */

typedef struct {
    uint32_t magic0;
    uint32_t magic1;
    uint32_t version;
    uint32_t pending_cnt;
    uint32_t disabled;
    uint32_t last_stage;
    uint32_t crc32;
} ZvcBootGuard;

_Static_assert(sizeof(ZvcBootGuard) == 28, "boot guard ABI");

static inline uint32_t zvc_crc32(const void *data, uint32_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = ~0u;
    for (uint32_t i = 0; i < len; i++) {
        c ^= p[i];
        for (uint32_t j = 0; j < 8u; j++)
            c = (c >> 1) ^ ((0u - (c & 1u)) & 0xedb88320u);
    }
    return ~c;
}

static inline void zvc_guard_init(ZvcBootGuard *g)
{
    g->magic0 = ZVC_GUARD_MAGIC_0;
    g->magic1 = ZVC_GUARD_MAGIC_1;
    g->version = 1u;
    g->pending_cnt = 0u;
    g->disabled = 0u;
    g->last_stage = 0u;
    g->crc32 = zvc_crc32(g, (uint32_t)(sizeof(*g) - sizeof(uint32_t)));
}

static inline void zvc_guard_seal(ZvcBootGuard *g)
{
    g->magic0 = ZVC_GUARD_MAGIC_0;
    g->magic1 = ZVC_GUARD_MAGIC_1;
    g->version = 1u;
    g->crc32 = zvc_crc32(g, (uint32_t)(sizeof(*g) - sizeof(uint32_t)));
}

static inline int zvc_guard_valid(const ZvcBootGuard *g)
{
    if (g->magic0 != ZVC_GUARD_MAGIC_0 || g->magic1 != ZVC_GUARD_MAGIC_1 || g->version != 1u)
        return 0;
    return g->crc32 == zvc_crc32(g, (uint32_t)(sizeof(*g) - sizeof(uint32_t)));
}

/* A corrupted or missing guard is treated as "no record" and resets cleanly. */
static inline int zvc_guard_should_skip(const ZvcBootGuard *g)
{
    if (!zvc_guard_valid(g))
        return 0;
    if (g->disabled != 0u)
        return 1;
    if (g->pending_cnt >= ZVC_GUARD_MAX_PENDING)
        return 1;
    return 0;
}
