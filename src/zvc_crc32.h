/* 通用 CRC32（IEEE 802.3，反射多项式 0xedb88320）。
 *
 * 基座模块解析器与离线包工具共用；LUT 包格式头 look_bundle.h 也引用本头，
 * 避免基座 UI 编译单元为了 CRC 依赖 LUT 业务头。 */
#pragma once

#include <stdint.h>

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
