/* A7C（ILCE-7C FW2.02）LCD 校准硬件后端。
 *
 * 仅做 /dev/mem 页 0xF3445000 的映射、模板快照与寄存器打包写入（RAM，
 * 断电/重启即恢复，不碰 flash）。寄存器语义来自对社区 ScreenCal.mod
 * v2.2.3（A7C FW2.03 适配版）的反汇编，见 docs/70-跨机型与上游/28 #16。
 */
#pragma once

#include <stdint.h>
#include "lcd_cal.h"

enum {
    ZVC_LCD_A7C_OPEN_RW = 0,
    ZVC_LCD_A7C_OPEN_RO = 1,
    ZVC_LCD_A7C_OPEN_FAIL = -1,
};

/* 映射并快照当前页。返回 OPEN_RW/OPEN_RO/OPEN_FAIL；重复调用复用首次结果。 */
int zvc_lcd_a7c_open(void);

/* 按 A7C 打包格式写入矩阵 + 三通道曲线 + 0x358 锁存值；需 RW。 */
int zvc_lcd_a7c_apply(const ZvcLcdTables *tables);

/* 把首次快照原样写回（恢复原厂）。 */
void zvc_lcd_a7c_restore(void);

/* 检测页内寄存器是否被相机重置偏离最近一次应用值（需已 apply）。 */
int zvc_lcd_a7c_needs_reapply(void);
