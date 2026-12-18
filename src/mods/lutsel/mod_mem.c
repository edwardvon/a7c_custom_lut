/* 模块自带最小内存原语：避免编译器为结构体赋值/清零生成未解析的
 * libc 符号而在模块内产生 PLT（容器门禁禁止 DT_JMPREL）。 */
#include <stdint.h>

__attribute__((visibility("hidden")))
void *memcpy(void *dst, const void *src, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (uint32_t i = 0; i < n; i++)
        d[i] = s[i];
    return dst;
}

__attribute__((visibility("hidden")))
void *memset(void *dst, int c, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    for (uint32_t i = 0; i < n; i++)
        d[i] = (uint8_t)c;
    return dst;
}

__attribute__((visibility("hidden")))
void *memmove(void *dst, const void *src, uint32_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d < s) {
        for (uint32_t i = 0; i < n; i++)
            d[i] = s[i];
    } else {
        for (uint32_t i = n; i > 0u; i--)
            d[i - 1u] = s[i - 1u];
    }
    return dst;
}
