#include "lcd_a7c.h"

#define A7C_PAGE_OFF 0xF3445u /* 0xF3445000 >> 12 */

#define A7C_REG_MATRIX0 0x300u
#define A7C_REG_LATCH   0x358u
#define A7C_REG_CURVE0  0x400u
#define A7C_CURVE_STRIDE 0x50u
#define A7C_CURVE_WORDS  17u /* 34 u16 = 33 点 + 1 pad */

/* raw ARM EABI syscall（freestanding preload 无 libc）。 */
static long a7c_sys(long nr, long a, long b, long c, long d, long e, long f)
{
    register long r0 __asm__("r0") = a;
    register long r1 __asm__("r1") = b;
    register long r2 __asm__("r2") = c;
    register long r3 __asm__("r3") = d;
    register long r4 __asm__("r4") = e;
    register long r5 __asm__("r5") = f;
    register long r7 __asm__("r7") = nr;
    __asm__ volatile("svc #0"
                     : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7)
                     : "memory");
    return r0;
}

/* 0 = 未尝试，1 = 只读，2 = 可写，3 = 不可用。 */
static int g_a7c_state;
static uintptr_t g_a7c_base;
static uint32_t g_a7c_words[6];
static uint32_t g_a7c_curve[3][A7C_CURVE_WORDS];
static uint32_t g_a7c_latch;
/* 最近一次成功写入的期望值，用于检测显示模式切换后页内寄存器被原厂重置。 */
static uint32_t g_a7c_applied_words[6];
static uint32_t g_a7c_applied_curve[3][A7C_CURVE_WORDS];
static uint8_t g_a7c_applied_valid;

static volatile uint32_t *a7c_reg(uint32_t off)
{
    return (volatile uint32_t *)(g_a7c_base + off);
}

int zvc_lcd_a7c_open(void)
{
    if (g_a7c_state) {
        if (g_a7c_state == 2)
            return ZVC_LCD_A7C_OPEN_RW;
        if (g_a7c_state == 1)
            return ZVC_LCD_A7C_OPEN_RO;
        return ZVC_LCD_A7C_OPEN_FAIL;
    }
    static const char devmem[] = "/dev/mem";
    long fd = a7c_sys(5, (long)(uintptr_t)devmem, 0x101002L, 0, 0, 0, 0);
    int ro = 0;
    if (fd < 0) {
        /* O_RDWR|O_SYNC 失败时退回只读，至少能够读状态，不做写入。 */
        fd = a7c_sys(5, (long)(uintptr_t)devmem, 0x101000L, 0, 0, 0, 0);
        ro = 1;
    }
    if (fd < 0) {
        g_a7c_state = 3;
        return ZVC_LCD_A7C_OPEN_FAIL;
    }
    long p = a7c_sys(192 /*mmap2*/, 0, 0x1000, ro ? 1 : 3, 1 /*MAP_SHARED*/,
                     fd, (long)A7C_PAGE_OFF);
    a7c_sys(6 /*close*/, fd, 0, 0, 0, 0, 0);
    if (p < 0 || (uint32_t)(uintptr_t)p >= 0xFFFFF000u) {
        g_a7c_state = 3;
        return ZVC_LCD_A7C_OPEN_FAIL;
    }
    g_a7c_base = (uintptr_t)p;
    /* 与 ScreenCal 一致的页有效性检查：0x300&0x304&0x314 全 1 视为无效。 */
    if ((*a7c_reg(A7C_REG_MATRIX0) & *a7c_reg(A7C_REG_MATRIX0 + 4) &
         *a7c_reg(A7C_REG_MATRIX0 + 0x14)) == 0xFFFFFFFFu) {
        a7c_sys(91 /*munmap*/, p, 0x1000, 0, 0, 0, 0);
        g_a7c_base = 0;
        g_a7c_state = 3;
        return ZVC_LCD_A7C_OPEN_FAIL;
    }
    for (unsigned i = 0; i < 6u; ++i)
        g_a7c_words[i] = *a7c_reg(A7C_REG_MATRIX0 + i * 4u);
    for (unsigned ch = 0; ch < 3u; ++ch)
        for (unsigned i = 0; i < A7C_CURVE_WORDS; ++i)
            g_a7c_curve[ch][i] = *a7c_reg(A7C_REG_CURVE0 + ch * A7C_CURVE_STRIDE + i * 4u);
    g_a7c_latch = *a7c_reg(A7C_REG_LATCH);
    g_a7c_state = ro ? 1 : 2;
    return ro ? ZVC_LCD_A7C_OPEN_RO : ZVC_LCD_A7C_OPEN_RW;
}

/* 11-bit 有符号（-1024..1023）two's complement 打包。 */
static uint32_t a7c_m11(int16_t v)
{
    int x = v;
    if (x < -1024)
        x = -1024;
    if (x > 1023)
        x = 1023;
    return (uint32_t)x & 0x7ffu;
}

int zvc_lcd_a7c_apply(const ZvcLcdTables *tables)
{
    if (g_a7c_state != 2)
        return -1;
    const int16_t (*m)[3] = tables->matrix;
    /* 9 个 11-bit 参数按 ScreenCal 的非顺序 lane 映射；高 5 位保留模板。 */
    uint32_t w[6];
    w[0] = (g_a7c_words[0] & 0xf800f800u) | (a7c_m11(m[0][0]) << 16) | a7c_m11(m[1][0]);
    w[1] = (g_a7c_words[1] & 0xf800f800u) | (a7c_m11(m[2][0]) << 16) | a7c_m11(m[0][1]);
    w[2] = (g_a7c_words[2] & 0xf800f800u) | (a7c_m11(m[1][1]) << 16) | a7c_m11(m[2][1]);
    w[3] = (g_a7c_words[3] & 0xf800f800u) | (a7c_m11(m[0][2]) << 16) | a7c_m11(m[1][2]);
    w[4] = (g_a7c_words[4] & ~0x7ffu) | a7c_m11(m[2][2]);
    w[5] = g_a7c_words[5] | 1u;

    __sync_synchronize();
    for (unsigned i = 0; i < 6u; ++i)
        *a7c_reg(A7C_REG_MATRIX0 + i * 4u) = w[i];
    for (unsigned ch = 0; ch < 3u; ++ch) {
        volatile uint32_t *block = a7c_reg(A7C_REG_CURVE0 + ch * A7C_CURVE_STRIDE);
        for (unsigned i = 0; i < A7C_CURVE_WORDS; ++i) {
            uint32_t lo, hi;
            if (i < 16u) {
                lo = (uint32_t)tables->curve[ch][2u * i] & 0xffffu;
                hi = (uint32_t)tables->curve[ch][2u * i + 1u] & 0xffffu;
            } else {
                lo = (uint32_t)tables->curve[ch][ZVC_LCD_POINTS - 1] & 0xffffu;
                hi = g_a7c_curve[ch][A7C_CURVE_WORDS - 1] >> 16; /* 保留原 pad */
            }
            block[i] = lo | (hi << 16);
        }
    }
    *a7c_reg(A7C_REG_LATCH) = g_a7c_latch;
    __sync_synchronize();
    /* 以写回后的实际读回值作为比对基线，规避硬件对保留位/未用位的裁剪。 */
    for (unsigned i = 0; i < 4u; ++i)
        g_a7c_applied_words[i] =
            *a7c_reg(A7C_REG_MATRIX0 + i * 4u) & 0x07ff07ffu;
    g_a7c_applied_words[4] = *a7c_reg(A7C_REG_MATRIX0 + 4u * 4u) & 0x7ffu;
    for (unsigned ch = 0; ch < 3u; ++ch) {
        volatile uint32_t *block = a7c_reg(A7C_REG_CURVE0 + ch * A7C_CURVE_STRIDE);
        for (unsigned i = 0; i < 16u; ++i)
            g_a7c_applied_curve[ch][i] = block[i];
        g_a7c_applied_curve[ch][16] = block[16] & 0xffffu;
    }
    g_a7c_applied_valid = 1u;
    return 0;
}

/* 显示页寄存器是否被相机重初始化（例如回放/取景切换）覆盖了校准值。 */
int zvc_lcd_a7c_needs_reapply(void)
{
    if (g_a7c_state != 2 || !g_a7c_applied_valid)
        return 0;
    /* 只比对校准有效载荷位：矩阵高 5 位模板/触发位（0x314）可能被硬件
     * 改写或自清，曲线第 17 字的高 16 位是保留 pad，均不能参与比对。 */
    for (unsigned i = 0; i < 4u; ++i) {
        uint32_t cur = *a7c_reg(A7C_REG_MATRIX0 + i * 4u) & 0x07ff07ffu;
        if (cur != g_a7c_applied_words[i])
            return 1;
    }
    {
        uint32_t cur = *a7c_reg(A7C_REG_MATRIX0 + 4u * 4u) & 0x7ffu;
        if (cur != g_a7c_applied_words[4])
            return 1;
    }
    for (unsigned ch = 0; ch < 3u; ++ch) {
        volatile uint32_t *block = a7c_reg(A7C_REG_CURVE0 + ch * A7C_CURVE_STRIDE);
        for (unsigned i = 0; i < 16u; ++i) {
            if (block[i] != g_a7c_applied_curve[ch][i])
                return 1;
        }
        if ((block[16] & 0xffffu) != g_a7c_applied_curve[ch][16])
            return 1;
    }
    return 0;
}

void zvc_lcd_a7c_restore(void)
{
    if (g_a7c_state != 2)
        return;
    g_a7c_applied_valid = 0u;
    __sync_synchronize();
    for (unsigned i = 0; i < 6u; ++i)
        *a7c_reg(A7C_REG_MATRIX0 + i * 4u) = g_a7c_words[i];
    for (unsigned ch = 0; ch < 3u; ++ch)
        for (unsigned i = 0; i < A7C_CURVE_WORDS; ++i)
            *a7c_reg(A7C_REG_CURVE0 + ch * A7C_CURVE_STRIDE + i * 4u) = g_a7c_curve[ch][i];
    *a7c_reg(A7C_REG_LATCH) = g_a7c_latch;
    __sync_synchronize();
}
