/* Fsys（PrFILE2）只读文件服务封装 —— 第 7 页 .mod 扫描的 SD 后端。
 *
 * A7C FW 2.02 的 libInfraFsys.so 导出 GetMountDrives/Open/Read/Close/
 * FindFirst/FindNext；2026-12-05 反汇编确认 ABI（脚本 tmp/fsys_probe/fsys_dis.py）：
 *   Open(path, &handle, flags)   flags=0 内部按读模式
 *   Read(handle, buf, len)       返回字节数，<0 错误
 *
 * 与 zvc_sd.c 相同：freestanding，不链接 libc；函数指针由调用方注入。
 * 仅实现读；Write/WriteDirectFile 不在本模块范围。
 */
#ifndef ZVC_FSYS_H
#define ZVC_FSYS_H

#include <stdint.h>

/* 与 ZV-E10 一致：bit1 = SD（B:） */
#define ZVC_FSYS_DRIVE_B_BIT      0x02u
/* FindFirst 要求的最小 find_info 缓冲（库内会先 memset 该长度） */
#define ZVC_FSYS_FIND_INFO_BYTES  0x828u
#define ZVC_FSYS_PATH_MAX         80
#define ZVC_FSYS_NAME_MAX         16
#define ZVC_FSYS_ATTR_ANY         0x80u

typedef struct {
    uint32_t (*get_mounts)(void);
    int (*open)(const char *path, uint32_t *out_handle, int flags);
    int (*read)(int handle, void *buf, int32_t len);
    int (*close)(int handle);
    int (*find_first)(const char *pattern, uint32_t attr_mask, void *find_info);
    int (*find_next)(void *find_info);
} ZvcFsysApi;

typedef struct {
    char     name[ZVC_FSYS_NAME_MAX];  /* 8.3 名，不含目录 */
    uint32_t size;                     /* 无 stat 接口，固定 0；由调用方读文件头 */
} ZvcFsysEntry;

#define ZVC_FSYS_OK       0
#define ZVC_FSYS_EARG    -1
#define ZVC_FSYS_EIO     -2
#define ZVC_FSYS_ENOENT  -3
#define ZVC_FSYS_EFULL   -4
#define ZVC_FSYS_EBIG    -5

/* 1 = B:（SD）已挂载 */
int zvc_fsys_mounted(const ZvcFsysApi *api);

/* 1 = 可打开，0 = 不存在/打不开，负 = 参数错误 */
int zvc_fsys_exists(const ZvcFsysApi *api, const char *path);

/* 读整个文件；返回 ZVC_FSYS_OK/EIO/ENOENT/EFULL/EARG，out_len 为实际字节数 */
int zvc_fsys_read_file(const ZvcFsysApi *api, const char *path,
                       void *buf, uint32_t cap, uint32_t *out_len);

/* 通配存在性探测。find_info 布局未验证，只取返回码，不解析内容。
 * 调用方需提供 >= ZVC_FSYS_FIND_INFO_BYTES 的缓冲。1/0/负。 */
int zvc_fsys_find_probe(const ZvcFsysApi *api, const char *pattern, void *find_info);

/* 8.3 固定名枚举：dir + "/" + prefix + 4 位序号 + "." + ext。
 * 返回命中的实际数量（可能大于 max，表示 out 被截断），负 = 参数错误。 */
int zvc_fsys_scan_fixed(const ZvcFsysApi *api, const char *dir,
                        const char *prefix, const char *ext,
                        unsigned first, unsigned last,
                        ZvcFsysEntry *out, int max);

#endif
