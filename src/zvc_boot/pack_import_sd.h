/* SD 卡原始扫描源：通过相机 Fsys（libInfraFsys.so，盘符 B:）直接枚举
 * B:/7CM/LUTS/<name>.bin，不依赖 Linux 挂载（A7C 常规态固件对 SD 块设备断电）。
 * 方案 A 中 SD 是 LUT 包库；/setting/a7c/import 仅作 Wi-Fi/USB 临时收件箱。
 */
#ifndef ZVC_PACK_IMPORT_SD_H
#define ZVC_PACK_IMPORT_SD_H

#include "pack_import.h"
#include "../sd_import/zvc_fsys.h"

#define ZVC_IMPORT_SD_DIR     "B:/7CM/LUTS"
#define ZVC_IMPORT_SD_ENTRIES ZVC_IMPORT_ITEMS

typedef struct {
    ZvcFsysListEntry entries[ZVC_IMPORT_SD_ENTRIES];
    uint8_t find_info[ZVC_FSYS_FIND_INFO_BYTES];
    char dir[ZVC_FSYS_PATH_MAX];
    const ZvcFsysApi *api;
} ZvcImportSdCtx;

void zvc_import_sd_source(ZvcImportSdCtx *ctx, const ZvcFsysApi *api,
                          const char *dir, ZvcImportSource *out);

/* A7C FW 2.02 libInfraFsys.so 固定地址表；主机编译返回 NULL（测试注入伪表）。 */
const ZvcFsysApi *zvc_a7c_fsys_api(void);

/* 方案 A：SD 包库（B:/7CM/LUTS/<name>.bin）直接读写/删除。
 * 返回 0 成功；ZVC_FSYS_ENOENT 表示文件不存在；其它负值为 Fsys 错误。
 * read_pack 读取整个包到 buf（cap >= BUNDLE_MAX），*out_len 为字节数。 */
int zvc_sd_pack_exists(const ZvcFsysApi *api, const char *dir, const char *name);
int zvc_sd_read_pack(const ZvcFsysApi *api, const char *dir, const char *name,
                     uint8_t *buf, uint32_t cap, uint32_t *out_len);
int zvc_sd_write_pack(const ZvcFsysApi *api, const char *dir, const char *name,
                      const uint8_t *bytes, uint32_t len);
int zvc_sd_remove_pack(const ZvcFsysApi *api, const char *dir, const char *name);

/* 组合源：先扫/先读 first（SD），失败或不存在时回退 second（内部暂存）。 */
typedef struct {
    ZvcImportSource first;
    ZvcImportSource second;
} ZvcImportPairCtx;

void zvc_import_pair_source(ZvcImportPairCtx *ctx,
                            const ZvcImportSource *first,
                            const ZvcImportSource *second,
                            ZvcImportSource *out);

#endif
