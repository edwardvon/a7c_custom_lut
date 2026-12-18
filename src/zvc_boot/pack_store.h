/* A7C 多包存储（移植自 ZV-E10 v0.4.1 pack_store.h）。
 *
 * 磁盘布局：LUT 数据统一位于 /setting/a7c/：
 *   /setting/a7c/packs/<name>.bin（方案 A 只保留当前活动包缓存/机身老包）、
 *   /setting/a7c/last-sd-lut（活动包名）、/setting/a7c/look_adj.bin（按 recipe
 *   CRC 索引的微调/锐度记忆）、/setting/a7c/pack_sel.bin（按包指纹索引的选中槽）。
 * 插件载荷仍安装在 /setting/zvc/；旧数据目录由安装器迁移到 /setting/a7c/。
 * 差异：A7C LvState ABI 固定 1444 B，不扩展 32 B id / 32 B recipe CRC 表，
 * 因此 zvc_* 记忆函数改为接收 ZvcPackView；旧 a7c_looks.bin 与 a7c.cfg v1
 * 仍可迁移（zvc_prepare_pack / zvc_migrate_legacy_cfg）。
 */
#pragma once

#include <stdint.h>

#include "look_bundle.h"

#define ZVC_PACK_LIMIT 18u
#define ZVC_DATA_DIR "/setting/a7c"
#define ZVC_PACK_DIR "/setting/a7c/packs"
#define ZVC_ACTIVE_PATH "/setting/a7c/last-sd-lut"
#define ZVC_ADJ_PATH "/setting/a7c/look_adj.bin"
#define ZVC_ADJ_TMP "/setting/a7c/look_adj.tmp"
#define ZVC_SEL_PATH "/setting/a7c/pack_sel.bin"
#define ZVC_SEL_TMP "/setting/a7c/pack_sel.tmp"
#define ZVC_CFG_PATH "/setting/a7c/a7c.cfg"
#define ZVC_CFG_TMP_PATH "/setting/a7c/a7c.cfg.new"
#define ZVC_IMPORT_DIR "/setting/a7c/import"
#define ZVC_LOOK_TMP "/setting/a7c/a7c_looks.tmp"
#define ZVC_PACK_NAME_BYTES 256u
#define ZVC_PACK_FILE_BYTES (ZVC_PACK_NAME_BYTES + 5u)
#define ZVC_PACK_PATH_BYTES 512u
#define ZVC_ADJ_MAX 256u
#define ZVC_SHARPNESS_NATIVE 127

/* Sharpness domain kept by the A7C panel (wider than upstream's -5..+5). */
static inline int zvc_sharpness_valid(int v)
{
    return (v >= -9 && v <= 9) || v == ZVC_SHARPNESS_NATIVE;
}

typedef struct {
    uint32_t num_slots;
    uint32_t pack_fingerprint;
    uint32_t look_id[BUNDLE_SLOTS];
    uint32_t look_crc[BUNDLE_SLOTS];
    ZvcLookAdjust adjust[BUNDLE_SLOTS];
    ZvcLookAdjust saved_adjust[BUNDLE_SLOTS];
    int8_t sharpness[BUNDLE_SLOTS];
    int8_t saved_sharpness[BUNDLE_SLOTS];
    uint32_t saved_sel;
} ZvcPackView;

#ifdef ZVC_PACK_HOST
long zvc_host_pack_call(long n, intptr_t a, intptr_t b, intptr_t c,
                        intptr_t d, intptr_t e);
static inline long pack_call(long n, intptr_t a, intptr_t b, intptr_t c,
                             intptr_t d, intptr_t e)
{
    return zvc_host_pack_call(n, a, b, c, d, e);
}
#else
static inline long pack_call(long nr, long a0, long a1, long a2, long a3, long a4)
{
    register long r0 __asm__("r0") = a0;
    register long r1 __asm__("r1") = a1;
    register long r2 __asm__("r2") = a2;
    register long r3 __asm__("r3") = a3;
    register long r4 __asm__("r4") = a4;
    register long r7 __asm__("r7") = nr;
    __asm__ volatile("svc 0"
                     : "+r"(r0)
                     : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r7)
                     : "memory");
    return r0;
}
#endif
#define CALL(n, a, b, c) pack_call(n, (intptr_t)(a), (intptr_t)(b), (intptr_t)(c), 0, 0)

#ifndef O_RDONLY
#define O_RDONLY 0
#define O_WRONLY 1
#define O_CREAT 0100
#define O_TRUNC 01000
#define O_APPEND 02000
/* ARM 32 位内核 fcntl.h 的值（asm-generic 的 0200000/0400000 在 ARM 上是
 * O_DIRECT/O_LARGEFILE，用在这里会让 open(目录) 返回 -EINVAL）。 */
#define O_DIRECTORY 040000
#define O_NOFOLLOW 0100000
#endif
#define ZVC_O_WRITE (O_WRONLY | O_CREAT | O_TRUNC)
#define ZVC_O_DIRECTORY (O_RDONLY | O_DIRECTORY)
#define ZVC_O_READ (O_RDONLY | O_NOFOLLOW)

int zvc_read_all(long fd, uint8_t *buf, uint32_t limit);
int zvc_read_file(const char *path, uint8_t *buf, uint32_t limit);
long zvc_open_relative(long dir, const char *name);
int zvc_read_pack(long dir, const char *name, uint8_t *buf);
int zvc_write_pack(const char *name, const void *bytes, uint32_t size);
int zvc_delete_pack(const char *name);
int zvc_validate_pack(const uint8_t *bytes, int size);
int zvc_pack_name_valid(const char *name);
int zvc_pack_compare(const char *a, const char *b);
uint32_t zvc_name_length(const char *s);
int zvc_walk_dir(long dir, const char *skip,
                 int (*visit)(long, const char *, void *), void *arg);
int zvc_walk_packs(int (*visit)(long, const char *, void *), void *arg);

int zvc_active_name(char *name);
int zvc_write_active_name(const char *name);
int zvc_clear_active_name(void);
const char *zvc_current_pack_label(void);
int zvc_sync_directory(const char *path);
int zvc_replace_file(const char *path, const char *tmp, const void *bytes,
                     uint32_t size);
int zvc_prepare_pack(void);
long zvc_open_active_pack(void);
int zvc_load_active_pack(ZvcPackView *view, ZvcBundleMeta *meta);

void zvc_view_from_meta(ZvcPackView *view, const ZvcBundleMeta *meta,
                        uint32_t fingerprint);
int zvc_restore_adjustments(ZvcPackView *view, uint32_t legacy_matches,
                            int touch);
int zvc_remember_adjustments(const ZvcPackView *view, uint32_t selected);
int zvc_recall_pack_selection(const ZvcPackView *view);
int zvc_remember_pack_selection(const ZvcPackView *view);
int zvc_remember_pack_switch(const ZvcPackView *old, const ZvcPackView *now);
int zvc_migrate_legacy_cfg(ZvcPackView *view);
