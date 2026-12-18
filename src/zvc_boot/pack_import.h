/* A7C 离线包导入引擎（从 ZV-E10 v0.4.1 sd_update.c 的导入内核抽取）。
 *
 * 导入来源抽象为 ZvcImportSource（目录、SD 挂载点或 Wi-Fi 暂存区均可接入），
 * 写入/激活目标抽象为 ZvcImportSink。引擎负责：扫描过滤 + 自然排序、容量
 * 上限（18 个有效包）、写盘 + 激活失败回滚（恢复旧包与旧活动名）。
 * 目录源 zvc_import_dir_source() 直接复用 pack_store 的目录系统调用，
 * 供 B:/7CM/LUTS、/setting/a7c/import 等目录使用。
 */
#pragma once

#include "pack_store.h"

#define ZVC_IMPORT_ITEMS 32u
#define ZVC_IMPORT_FULL (-122)
#define ZVC_IMPORT_IO (-117)

typedef struct {
    char name[ZVC_PACK_NAME_BYTES];
    uint32_t size;
    uint32_t digest;
    uint32_t fingerprint;
} ZvcImportItem;

typedef struct {
    uint8_t probe[BUNDLE_MAX];
    uint8_t current[BUNDLE_MAX];
    uint8_t prior[BUNDLE_MAX];
} ZvcImportWorkspace;

typedef struct {
    void *ctx;
    int (*list)(void *ctx, int (*visit)(void *v, const char *name, uint32_t size),
                void *v);
    int (*read)(void *ctx, const char *name, uint8_t *buf, uint32_t limit);
} ZvcImportSource;

typedef struct {
    void *ctx;
    int (*stored_count)(void *ctx);
    int (*read_stored)(void *ctx, const char *name, uint8_t *buf, uint32_t limit);
    int (*write_stored)(void *ctx, const char *name, const uint8_t *bytes,
                        uint32_t size);
    int (*delete_stored)(void *ctx, const char *name);
    int (*sync_store)(void *ctx);
    int (*get_active)(void *ctx, char *name);
    int (*set_active)(void *ctx, const char *name);
    int (*activate)(void *ctx, const char *name);
} ZvcImportSink;

/* ---- 通用目录源 ---- */
typedef struct {
    char dir[ZVC_PACK_PATH_BYTES];
} ZvcImportDirCtx;
void zvc_import_dir_source(ZvcImportDirCtx *ctx, const char *dir,
                           ZvcImportSource *out);

/* ---- 引擎 ---- */
int zvc_import_scan(const ZvcImportSource *src, ZvcImportWorkspace *ws,
                    ZvcImportItem *items, uint32_t cap, uint32_t *out_count);
int zvc_import_one(const ZvcImportSource *src, const ZvcImportSink *sink,
                   ZvcImportWorkspace *ws, const char *name, int make_active);
int zvc_import_batch(const ZvcImportSource *src, const ZvcImportSink *sink,
                     ZvcImportWorkspace *ws, const uint32_t *indices,
                     uint32_t count, int make_active, uint32_t *out_done);
int zvc_import_activate_stored(const ZvcImportSink *sink,
                               ZvcImportWorkspace *ws, const char *name);

/* ---- 默认持久化 sink（/setting/a7c/packs） ---- */
typedef struct {
    ZvcImportWorkspace *ws;
    int (*activate)(void *ctx, const char *name);
    void *activate_ctx;
} ZvcImportPackSink;
void zvc_import_pack_sink_init(ZvcImportSink *sink, ZvcImportPackSink *ctx,
                               ZvcImportWorkspace *ws,
                               int (*activate)(void *ctx, const char *name),
                               void *activate_ctx);
