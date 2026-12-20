/* E01/E02：微调持久化 ABI（A7C v1）。
 *
 * 面板每次「确定」后把 19 槽的 adjust/sharpness 与选中槽写进
 * /setting/a7c/a7c.cfg；下次上电进入自定义「微调量」时按 look_id 逐槽
 * 读回。写盘走「临时文件 + fsync + rename + fsync(dir)」原子替换，
 * 失败保留旧文件并让面板报错。
 *
 * 与 ZV-E10 蓝本的差异：A7C 的 LvState 用 u32 look_id（bundle id 的
 * CRC32）而不是 32 B 字符串 id，槽 0 恒 0（关闭）；因此这里按 u32 id
 * 对齐。boot 注入的 flash blob 是裸构建（没有 look_id），所以运行期
 * id 缺失时按槽位回退，保证冷启动也能恢复。magic 用
 * "ZVCA" 与蓝本的 "ZVCC" 区分，残留蓝本 cfg 会因 magic 不符被安全丢弃。
 *
 * 本头文件只依赖 dyn_look.h，可同时被面板 blob 与 boot 模块包含。
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

#include "fl4_kmod/dyn_look.h"

#define ZVC_CFG_MAGIC   0x4143565Au /* "ZVCA" */
#define ZVC_CFG_VERSION 1u
#define ZVC_CFG_SLOTS   (ZVC_VISIBLE_LOOKS + 1u) /* 19：槽 0 = 关闭 */

/* 10 B 载荷 + 2 B 对齐填充（结构体按 u32 对齐），故 sizeof == 12。 */
typedef struct {
    uint32_t id;          /* LvState.look_id（槽 0 = 0） */
    ZvcLookAdjust adjust; /* 6 B */
    uint8_t pad[2];
} ZvcCfgLook;             /* 12 B */

typedef struct {
    uint32_t magic, version;
    uint32_t selected_id;            /* 上次提交槽的 look_id（0 = 关闭） */
    uint32_t count;                  /* 有效条目数 <= ZVC_CFG_SLOTS */
    ZvcCfgLook looks[ZVC_CFG_SLOTS]; /* 228 B */
    int8_t sharpness[ZVC_CFG_SLOTS]; /* 19 B */
    uint8_t sel_slot;                /* 保存时选中的槽号 0..18 */
    uint32_t crc32;
} ZvcConfigState;

_Static_assert(sizeof(ZvcCfgLook) == 12, "cfg look entry ABI");
_Static_assert(offsetof(ZvcConfigState, looks) == 16, "cfg looks offset");
_Static_assert(offsetof(ZvcConfigState, sharpness) == 244, "cfg sharpness offset");
_Static_assert(offsetof(ZvcConfigState, crc32) == 264, "cfg CRC offset");
_Static_assert(sizeof(ZvcConfigState) == 268, "cfg ABI");

static inline uint32_t zvc_cfg_crc32(const void *data, uint32_t len)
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

static inline void zvc_cfg_zero(ZvcConfigState *c)
{
    uint8_t *p = (uint8_t *)c;
    for (uint32_t i = 0; i < (uint32_t)sizeof(*c); i++)
        p[i] = 0;
}

static inline void zvc_cfg_seal(ZvcConfigState *c)
{
    c->magic = ZVC_CFG_MAGIC;
    c->version = ZVC_CFG_VERSION;
    c->crc32 = zvc_cfg_crc32(c, (uint32_t)(sizeof(*c) - sizeof(uint32_t)));
}

static inline int zvc_cfg_valid(const ZvcConfigState *c)
{
    if (c->magic != ZVC_CFG_MAGIC || c->version != ZVC_CFG_VERSION)
        return 0;
    if (c->count > ZVC_CFG_SLOTS)
        return 0;
    return c->crc32 == zvc_cfg_crc32(c, (uint32_t)(sizeof(*c) - sizeof(uint32_t)));
}

static inline int zvc_cfg_lookup(const ZvcConfigState *c, uint32_t id)
{
    for (uint32_t i = 0; i < c->count && i < ZVC_CFG_SLOTS; i++)
        if (c->looks[i].id == id)
            return (int)i;
    return -1;
}

/* 从当前槽表编码出一份带 CRC 的配置（不改入参）。 */
static inline void zvc_cfg_encode(ZvcConfigState *c, const uint32_t *ids,
                                  const ZvcLookAdjust *adj, const int8_t *sharp,
                                  uint32_t n, uint32_t sel)
{
    zvc_cfg_zero(c);
    if (n > ZVC_CFG_SLOTS)
        n = ZVC_CFG_SLOTS;
    c->count = n;
    for (uint32_t i = 0; i < n; i++) {
        c->looks[i].id = ids[i];
        c->looks[i].adjust = adj[i];
        c->sharpness[i] = sharp[i];
    }
    if (sel < n)
        c->selected_id = ids[sel];
    c->sel_slot = (uint8_t)(sel < n ? sel : 0u);
    zvc_cfg_seal(c);
}

/* 把 cfg 逐槽映射回当前槽表：优先按 look_id 匹配；运行期 id 为 0（flash 裸
 * blob）时按槽位回退，保证冷启动恢复。返回匹配槽数；*out_sel = 恢复的选中槽
 * （找不到则 0 = 关闭）。 */
static inline uint32_t zvc_cfg_apply(const ZvcConfigState *c, const uint32_t *ids,
                                     uint32_t n, ZvcLookAdjust *adj,
                                     int8_t *sharp, uint32_t *out_sel)
{
    uint32_t matched = 0;
    if (n > ZVC_CFG_SLOTS)
        n = ZVC_CFG_SLOTS;
    for (uint32_t i = 0; i < n; i++) {
        int j;
        if (i > 0u && ids[i] == 0u) {
            /* 未分配 id：按槽位回退（cfg 槽序与当前槽序一致时才安全）。 */
            if (i >= c->count)
                continue;
            j = (int)i;
        } else {
            j = zvc_cfg_lookup(c, ids[i]);
        }
        if (j < 0 || !zvc_adjust_valid(c->looks[j].adjust))
            continue;
        adj[i] = c->looks[j].adjust;
        /* 锐度：-9..+9 为面板旧值域，127 = 跟随原厂（槽 0 同时存原厂基线）。 */
        if ((c->sharpness[j] >= -9 && c->sharpness[j] <= 9) ||
            c->sharpness[j] == 127)
            sharp[i] = c->sharpness[j];
        matched++;
    }
    /* 选中槽：优先按 look_id；仅当前槽表缺少 look_id（冷启动裸 blob，
     * ids[sel_slot] == 0）时才允许按保存槽号回退，切到其它包（look_id 不同）
     * 时回落到 0（关闭），避免把新包同槽位的无关 look 当作旧选中项。 */
    uint32_t sel = 0;
    if (c->selected_id != 0u) {
        for (uint32_t i = 0; i < n; i++)
            if (ids[i] == c->selected_id) {
                sel = i;
                *out_sel = sel;
                return matched;
            }
    }
    if (c->sel_slot < n && ids[c->sel_slot] == 0u)
        sel = c->sel_slot;
    *out_sel = sel;
    return matched;
}
