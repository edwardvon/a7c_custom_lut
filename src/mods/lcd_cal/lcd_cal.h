/* LCD 校准通用引擎（移植自上游 ZV-E10-Custom-LUT v0.4.1 lcd_cal.h）。
 *
 * 与平台无关：只做 8 轴 profile -> Q2.9 矩阵 + 3×33 曲线，以及
 * lcd_cal.bin 60B wire 格式编解码。A7C 硬件写入见 lcd_a7c.h。
 */
#pragma once

#include <stdint.h>

enum {
    ZVC_LCD_LEVELS = 6,
    ZVC_LCD_ALL = ZVC_LCD_LEVELS,
    ZVC_LCD_POINTS = 33,
    ZVC_LCD_FILE_BYTES = 60,
};

enum ZvcLcdControl {
    ZVC_LCD_TEMPERATURE, ZVC_LCD_TINT, ZVC_LCD_SATURATION, ZVC_LCD_CONTRAST,
    ZVC_LCD_GAMMA, ZVC_LCD_RED, ZVC_LCD_GREEN, ZVC_LCD_BLUE, ZVC_LCD_CONTROLS,
};

enum ZvcLcdPreset {
    ZVC_LCD_FACTORY, ZVC_LCD_CLEAR, ZVC_LCD_WARM, ZVC_LCD_OUTDOOR, ZVC_LCD_PRESETS,
};

typedef struct {
    int8_t value[ZVC_LCD_CONTROLS];
} ZvcLcdProfile;

typedef struct {
    uint8_t enabled;
    ZvcLcdProfile profile[ZVC_LCD_LEVELS];
    uint8_t active;
} ZvcLcdSettings;

typedef struct {
    int16_t matrix[3][3];
    uint16_t curve[3][ZVC_LCD_POINTS];
} ZvcLcdTables;

/* Reset the six profiles while preserving the user's master switch. */
void zvc_lcd_reset(ZvcLcdSettings *settings);
int zvc_lcd_preset(ZvcLcdSettings *settings, unsigned preset, unsigned target);
int zvc_lcd_sync(ZvcLcdSettings *settings, unsigned source);
int zvc_lcd_render(const ZvcLcdProfile *profile, ZvcLcdTables *tables);

/* lcd_cal.bin wire format. Decoding failure clears the switch and profiles. */
int zvc_lcd_decode(ZvcLcdSettings *settings, const uint8_t *bytes, unsigned size);
int zvc_lcd_encode(const ZvcLcdSettings *settings, uint8_t bytes[ZVC_LCD_FILE_BYTES]);
