#include "lcd_cal.h"

/* 与 zvc_guard.h 相同的 freestanding CRC32（随模块自包含，不依赖 zvc_boot）。 */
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

static int profile_valid(const ZvcLcdProfile *profile)
{
    for (unsigned i = 0; i < ZVC_LCD_CONTROLS; ++i)
        if (profile->value[i] < -30 || profile->value[i] > 30)
            return 0;
    return 1;
}

void zvc_lcd_reset(ZvcLcdSettings *settings)
{
    for (unsigned level = 0; level < ZVC_LCD_LEVELS; ++level)
        for (unsigned i = 0; i < ZVC_LCD_CONTROLS; ++i)
            settings->profile[level].value[i] = 0;
}

int zvc_lcd_preset(ZvcLcdSettings *settings, unsigned preset, unsigned target)
{
    static const ZvcLcdProfile presets[ZVC_LCD_PRESETS] = {
        {{0, 0, 0, 0, 0, 0, 0, 0}},
        {{4, 10, 2, 3, -1, 1, -4, 0}},
        {{8, 6, 3, 4, -2, 2, -2, -2}},
        {{2, 6, 5, 12, -5, 1, -3, 0}},
    };
    if (preset >= ZVC_LCD_PRESETS || target > ZVC_LCD_ALL)
        return -1;
    for (unsigned level = 0; level < ZVC_LCD_LEVELS; ++level)
        if (target == level || target == ZVC_LCD_ALL)
            settings->profile[level] = presets[preset];
    return 0;
}

int zvc_lcd_sync(ZvcLcdSettings *settings, unsigned source)
{
    if (source >= ZVC_LCD_LEVELS || !profile_valid(&settings->profile[source]))
        return -1;
    for (unsigned level = 0; level < ZVC_LCD_LEVELS; ++level)
        settings->profile[level] = settings->profile[source];
    return 0;
}

/* Q27 arithmetic keeps calibration independent of the caller's VFP state. */
enum { LCD_FRAC = 27, LCD_ONE = 1 << LCD_FRAC, LCD_LN2 = 93032640 };

static int32_t fixed_mul(int32_t a, int32_t b)
{
    return (int32_t)(((int64_t)a * b + LCD_ONE / 2) >> LCD_FRAC);
}

static int32_t fixed_ratio(int32_t numerator, uint32_t denominator)
{
    uint32_t rem = numerator < 0 ? (uint32_t)-numerator : (uint32_t)numerator;
    uint32_t quotient = 0;
    for (unsigned bit = 0; bit < LCD_FRAC; ++bit) {
        rem <<= 1;
        quotient <<= 1;
        if (rem >= denominator) {
            rem -= denominator;
            ++quotient;
        }
    }
    quotient += (rem << 1) >= denominator;
    return numerator < 0 ? -(int32_t)quotient : (int32_t)quotient;
}

/* log(x) = 2 atanh((x - 1)/(x + 1)). Binary range reduction gives
 * |z| <= 1/5 and confines the exponential series to [-1/8, 1/8]. */
static int32_t gamma_power(int32_t x, int32_t exponent)
{
    if (x <= 0 || x >= LCD_ONE || exponent == LCD_ONE)
        return x;
    int32_t log_scale = 0;
    while (x < 3 * LCD_ONE / 4) {
        x *= 2;
        log_scale -= LCD_LN2;
    }
    int32_t z = fixed_ratio(x - LCD_ONE, x + LCD_ONE);
    int32_t zz = fixed_mul(z, z);
    int32_t series = LCD_ONE / 13;
    series = LCD_ONE / 11 + fixed_mul(zz, series);
    series = LCD_ONE / 9 + fixed_mul(zz, series);
    series = LCD_ONE / 7 + fixed_mul(zz, series);
    series = LCD_ONE / 5 + fixed_mul(zz, series);
    series = LCD_ONE / 3 + fixed_mul(zz, series);
    int32_t log_mantissa = fixed_mul(z, LCD_ONE + fixed_mul(zz, series));
    int32_t power = fixed_mul(exponent, log_scale + 2 * log_mantissa);
    unsigned squares = 0;
    while (power < -LCD_ONE / 8) {
        power /= 2;
        ++squares;
    }
    series = LCD_ONE / 120 + fixed_mul(power, LCD_ONE / 720);
    series = LCD_ONE / 24 + fixed_mul(power, series);
    series = LCD_ONE / 6 + fixed_mul(power, series);
    series = LCD_ONE / 2 + fixed_mul(power, series);
    series = LCD_ONE + fixed_mul(power, series);
    int32_t result = LCD_ONE + fixed_mul(power, series);
    for (unsigned i = 0; i < squares; ++i)
        result = fixed_mul(result, result);
    return result;
}

static const int luma[3] = {2, 5, 1};

static void exchange(int16_t matrix[3][3], unsigned a, unsigned b, int amount)
{
    matrix[a][a] -= luma[b] * amount;
    matrix[a][b] += luma[b] * amount;
    matrix[b][a] += luma[a] * amount;
    matrix[b][b] -= luma[a] * amount;
}

int zvc_lcd_render(const ZvcLcdProfile *profile, ZvcLcdTables *tables)
{
    if (!profile_valid(profile))
        return -1;
    const int8_t *v = profile->value;
    /* Exact neutral white and luma (2:5:1) in quantized Q2.9, including
     * after the pairwise chroma exchanges. Gray stays gray at Matrix A. */
    for (unsigned row = 0; row < 3; ++row)
        for (unsigned col = 0; col < 3; ++col)
            tables->matrix[row][col] = (row == col ? 512 + 8 * v[ZVC_LCD_SATURATION] : 0)
                                    - luma[col] * v[ZVC_LCD_SATURATION];
    exchange(tables->matrix, 0, 2, v[ZVC_LCD_TEMPERATURE]);
    exchange(tables->matrix, 0, 1, v[ZVC_LCD_TINT] / 2);
    exchange(tables->matrix, 1, 2, -v[ZVC_LCD_TINT] / 2);

    /* The per-channel midtone offsets keep black and white fixed. The
     * temperature and tint terms have zero weighted luma on a gray input. */
    int channel[3] = {
        v[ZVC_LCD_TEMPERATURE] + v[ZVC_LCD_TINT],
        -v[ZVC_LCD_TINT],
        -2 * v[ZVC_LCD_TEMPERATURE] + 3 * v[ZVC_LCD_TINT],
    };
    for (unsigned point = 0; point < ZVC_LCD_POINTS; ++point) {
        int32_t x = point == 32 ? LCD_ONE : fixed_ratio(point * 64, 2047);
        /* Cubic S curve with fixed endpoints and bounded positive slope. */
        int32_t envelope = fixed_mul(x, LCD_ONE - x);
        int32_t s_curve = fixed_mul(envelope, 2 * x - LCD_ONE);
        int32_t contrast = x + fixed_mul(v[ZVC_LCD_CONTRAST] * (LCD_ONE / 40), s_curve);
        int32_t gamma = gamma_power(contrast, LCD_ONE + v[ZVC_LCD_GAMMA] * (LCD_ONE / 80));
        int32_t midtone = fixed_mul(gamma, LCD_ONE - gamma);
        for (unsigned c = 0; c < 3; ++c) {
            int32_t gain = (channel[c] + v[ZVC_LCD_RED + c]) * (LCD_ONE / 240);
            int32_t y = gamma + fixed_mul(gain, midtone);
            tables->curve[c][point] = y <= 0 ? 0 : y >= LCD_ONE ? 2047 :
                (uint16_t)(((int64_t)y * 2047 + LCD_ONE / 2) >> LCD_FRAC);
        }
    }
    return 0;
}

static int settings_valid(const ZvcLcdSettings *settings)
{
    if (settings->enabled > 1 || settings->active >= ZVC_LCD_LEVELS)
        return 0;
    for (unsigned i = 0; i < ZVC_LCD_LEVELS; ++i)
        if (!profile_valid(&settings->profile[i]))
            return 0;
    return 1;
}

int zvc_lcd_decode(ZvcLcdSettings *settings, const uint8_t *bytes, unsigned size)
{
    uint32_t crc = size == ZVC_LCD_FILE_BYTES ? zvc_crc32(bytes, size - 4) : 0;
    if (size == ZVC_LCD_FILE_BYTES && bytes[0] == 'Z' && bytes[1] == 'L' &&
        bytes[2] == 'C' && bytes[3] == 'D' && (bytes[4] == 2 || (bytes[4] == 1 && !bytes[6])) &&
        !bytes[7] &&
        bytes[56] == (uint8_t)crc && bytes[57] == (uint8_t)(crc >> 8) &&
        bytes[58] == (uint8_t)(crc >> 16) && bytes[59] == (uint8_t)(crc >> 24)) {
        settings->enabled = bytes[5];
        settings->active = bytes[4] == 1 ? 2 : bytes[6];
        for (unsigned level = 0; level < ZVC_LCD_LEVELS; ++level)
            for (unsigned i = 0; i < ZVC_LCD_CONTROLS; ++i)
                settings->profile[level].value[i] = (int8_t)bytes[8 + level * ZVC_LCD_CONTROLS + i];
        if (settings_valid(settings))
            return 0;
    }
    settings->enabled = 0;
    settings->active = 2;
    zvc_lcd_reset(settings);
    return -1;
}

int zvc_lcd_encode(const ZvcLcdSettings *settings, uint8_t bytes[ZVC_LCD_FILE_BYTES])
{
    if (!settings_valid(settings))
        return -1;
    bytes[0] = 'Z';
    bytes[1] = 'L';
    bytes[2] = 'C';
    bytes[3] = 'D';
    bytes[4] = 2;
    bytes[5] = settings->enabled;
    bytes[6] = settings->active;
    bytes[7] = 0;
    for (unsigned level = 0; level < ZVC_LCD_LEVELS; ++level)
        for (unsigned i = 0; i < ZVC_LCD_CONTROLS; ++i)
            bytes[8 + level * ZVC_LCD_CONTROLS + i] = (uint8_t)settings->profile[level].value[i];
    uint32_t crc = zvc_crc32(bytes, ZVC_LCD_FILE_BYTES - 4);
    for (unsigned i = 0; i < 4; ++i)
        bytes[56 + i] = (uint8_t)(crc >> (8 * i));
    return 0;
}
