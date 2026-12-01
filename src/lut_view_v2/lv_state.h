/* M8 v2 面板共享状态（LUT2）。
 *
 * 硬契约（M7 菜单 payload / 安装器硬编码，破坏即不匹配）：
 *   - 偏移 0 = magic 0x4C555432（"LUT2"）；
 *   - 偏移 +8 = active 字（manifest active_word_va = blob_va+8）；
 *   - 总大小 <= 2048 B（本版实测 1444 B = 756 B 字段 + 19×32 B 槽名表
 *     + 4 B armed + 19×4 B look_id）。
 *
 * 阶段对照：
 *   阶段 2（当前）：全部字段声明但只做透传，active 恒 0，不写原生表。
 *   阶段 3：action 0 快照 orig_rows / saved_child_count 后重建 19 行。
 */
#pragma once

#include "../fl4_kmod/dyn_look.h"

#define LUT_MAGIC 0x4C555432u /* "LUT2" */
#define LUT_VERSION 2u
#define NUM_SLOTS (ZVC_VISIBLE_LOOKS + 1u)
#define ROW_FIELDS 5u /* 行表每行快照 u32 数（U3 定案后锁定） */
#define LV_NAME_SZ 32u /* 槽名 UTF-8 定长槽：最多 31 B 文本 + 结尾 0 */

typedef struct {
    uint32_t magic, version;      /* +0x00 / +0x04 */
    uint32_t active, confirmed;   /* +0x08 契约 / +0x0C */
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
    uint32_t armed;                            /* +0x554 入口门控：1 = 自定义「微调量」已布防 */
    uint32_t look_id[NUM_SLOTS];               /* +0x558 槽的稳定 look id（bundle id 的 CRC32；
                                                * 槽 0 = 0；只存不发，留给持久化 ABI） */
} LvState;

_Static_assert(NUM_SLOTS == 19, "native row limit: 1 off + 18 looks");
_Static_assert(ROW_FIELDS == 5, "orig_rows snapshot width");
_Static_assert(offsetof(LvState, magic) == 0x00, "magic must be blob offset 0");
_Static_assert(offsetof(LvState, active) == 0x08, "active must be blob offset 8");
_Static_assert(offsetof(LvState, adjust) == 0x20, "adjust offset");
_Static_assert(offsetof(LvState, preview_sel) == 0x14, "preview_sel offset");
_Static_assert(offsetof(LvState, focus_row) == 0x1C, "focus_row offset");
_Static_assert(offsetof(LvState, saved_adjust) == 0x92, "saved_adjust offset");
_Static_assert(offsetof(LvState, sharpness) == 0x104, "sharpness offset");
_Static_assert(offsetof(LvState, saved_sharpness) == 0x117, "saved_sharpness offset");
_Static_assert(offsetof(LvState, last_name_row) == 0x12C, "last_name_row offset");
_Static_assert(offsetof(LvState, rows_patched) == 0x130, "rows_patched offset");
_Static_assert(offsetof(LvState, orig_rows) == 0x134, "orig_rows offset");
_Static_assert(offsetof(LvState, saved_child_count) == 0x2B0, "child_count offset");
_Static_assert(offsetof(LvState, snapshot_done) == 0x2C4, "snapshot_done offset");
_Static_assert(offsetof(LvState, title_resid_backup) == 0x2C8, "title offset");
_Static_assert(offsetof(LvState, vis_dirty) == 0x2EC, "vis_dirty offset");
_Static_assert(offsetof(LvState, last_error) == 0x2F0, "last_error offset");
_Static_assert(offsetof(LvState, names) == 0x2F4, "names offset");
_Static_assert(offsetof(LvState, armed) == 0x554, "armed offset");
_Static_assert(offsetof(LvState, look_id) == 0x558, "look_id offset");
_Static_assert(sizeof(((LvState *)0)->look_id) == NUM_SLOTS * 4u, "look_id width");
_Static_assert(sizeof(LvState) == 1444, "LvState must stay 1444 B (756 + 19*32 + 4 + 19*4)");
_Static_assert(sizeof(LvState) <= 2048, "LvState exceeds contract limit");
