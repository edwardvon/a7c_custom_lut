/* LUTSEL.7CM 私有面板选择状态（原 src/lut_view_v2/lv_state.h）。
 *
 * 仅 LUTSEL 模块内部使用，不再位于基座 preload/壳契约中：
 *   - magic/version/active 仅作模块自检标记；
 *   - armed 字段不再用于基座路由（基座使用 ui_core/zvc_ui_route.h）。
 * 偏移与大小保持旧布局，供 lut_select.c 既有原生视图逻辑沿用。
 */
#pragma once

#include "../../fl4_kmod/dyn_look.h"

#define LUT_MAGIC 0x4C555432u /* "LUT2"（模块私有状态标记，非基座壳契约） */
#define LUT_VERSION 2u
#define NUM_SLOTS (ZVC_VISIBLE_LOOKS + 1u)
#define ROW_FIELDS 5u /* 行表每行快照 u32 数（U3 定案后锁定） */
#define LV_NAME_SZ 32u /* 槽名 UTF-8 定长槽：最多 31 B 文本 + 结尾 0 */

typedef struct {
    uint32_t magic, version;      /* +0x00 / +0x04 */
    uint32_t active, confirmed;   /* +0x08 / +0x0C */
    uint32_t saved_sel, preview_sel, num_slots, focus_row; /* +0x10..+0x1C */

    ZvcLookAdjust adjust[NUM_SLOTS];       /* +0x20, 6 B × 19 = 114 */
    ZvcLookAdjust saved_adjust[NUM_SLOTS]; /* +0x92 */
    int8_t sharpness[NUM_SLOTS];           /* +0x104 */
    int8_t saved_sharpness[NUM_SLOTS];     /* +0x117 */

    uint32_t last_name_row; /* +0x12C 行名缓存键（焦点|槽<<8） */
    uint32_t rows_patched;  /* +0x130 1 = 原生 19 行已被改成槽位 */

    /* 原生行表快照（进入时一次，退出还原）：每行 5 个 u32（U3 定字段）。 */
    uint32_t orig_rows[NUM_SLOTS][ROW_FIELDS]; /* +0x134, 380 B */
    uint8_t saved_child_count[NUM_SLOTS];      /* +0x2B0 */
    uint32_t snapshot_done;                    /* +0x2C4 首份快照不覆盖 */
    uint32_t title_resid_backup;               /* +0x2C8 U4 标题还原 */
    uint32_t diag[8];                          /* +0x2CC 诊断，不持久化 */
    uint32_t vis_dirty;                        /* +0x2EC 预留（3b 改用 set_vis 过滤） */
    uint32_t last_error;                       /* +0x2F0 最近一次 FD_APPLY 失败码（0=ok） */
    char names[NUM_SLOTS][LV_NAME_SZ];         /* +0x2F4 槽名 UTF-8（首字节 0=未命名） */
    uint32_t armed;                            /* +0x554 旧路由门控字段（保留布局，模块不再读写） */
    uint32_t look_id[NUM_SLOTS];               /* +0x558 槽的稳定 look id（bundle id 的 CRC32；
                                                * 槽 0 = 0；只存不发，留给持久化 ABI） */
} LvState;

_Static_assert(NUM_SLOTS == 19, "native row limit: 1 off + 18 looks");
_Static_assert(ROW_FIELDS == 5, "orig_rows snapshot width");
_Static_assert(sizeof(LvState) == 1444, "LvState must stay 1444 B (756 + 19*32 + 4 + 19*4)");
_Static_assert(sizeof(LvState) <= 2048, "LvState exceeds contract limit");
