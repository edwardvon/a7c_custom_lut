/* Fsys（PrFILE2）文件服务封装 —— SD 卡枚举 / 读 / 写。
 *
 * A7C FW 2.02 的 libInfraFsys.so 导出 GetMountDrives/Open/Read/Write/Flush/
 * Close/FindFirst/FindNext；2026-12-05 与 2026-12-13 反汇编确认 ABI
 * （脚本 tmp/fsys_dis.py、tmp/fsys_dis_va.py）：
 *   Open(path, &handle, flags)  flags&3：0→1（读）；1=读 2=写 3=读写
 *                               |0x04 建立、|0x08 截断、|0x10 追加；
 *                               0x0c（建立+截断）走库内 "w+" 语义
 *   Read(handle, buf, len)      返回字节数，<0 错误
 *   Write(handle, buf, len)     返回写入字节数（= len 才算成功；2026-12-13 实机
 *                               写 32 B 返回 0x20，原先记的「0=成功」已被推翻）
 *   Flush(handle)               0=成功，<0 错误
 *   FindFirst(pattern, attr_mask, dta) / FindNext(dta)：DTA 布局
 *                               +0x00 显示名指针、+0x08/+0x0c 大小低/高 32 位、
 *                               +0x26 属性、+0x4a2 8.3 名；缓冲至少 0x828 B。
 *
 * 与 zvc_sd.c 相同：freestanding，不链接 libc；函数指针由调用方注入。
 * 写只走 Fsys（相机自己的 PrFILE2），不做裸 FAT32 写。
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
#define ZVC_FSYS_LNAME_MAX        64
#define ZVC_FSYS_ATTR_ANY         0x80u
#define ZVC_FSYS_ATTR_VOLUME      0x08u
#define ZVC_FSYS_ATTR_DIR         0x10u

/* Open 标志（flags&3 为访问方式，高位为行为） */
#define ZVC_FSYS_O_RDONLY         0x01
#define ZVC_FSYS_O_WRONLY         0x02
#define ZVC_FSYS_O_RDWR           0x03
#define ZVC_FSYS_O_CREAT          0x04
#define ZVC_FSYS_O_TRUNC          0x08
#define ZVC_FSYS_O_APPEND         0x10
/* 覆盖写：写 + 建立 + 截断（库内映射为 "w+"） */
#define ZVC_FSYS_OPEN_CREATE      (ZVC_FSYS_O_WRONLY | ZVC_FSYS_O_CREAT | ZVC_FSYS_O_TRUNC)

/* FindFirst/FindNext 的 DTA 偏移（A7C 实机取证） */
#define ZVC_FSYS_DTA_NAME_PTR     0x000u
#define ZVC_FSYS_DTA_SIZE_LO      0x008u
#define ZVC_FSYS_DTA_SIZE_HI      0x00cu
#define ZVC_FSYS_DTA_ATTR         0x026u
#define ZVC_FSYS_DTA_S83          0x4a2u
#define ZVC_FSYS_DTA_BYTES        0x828u

#define ZVC_FSYS_WRITE_CHUNK      4096u
#define ZVC_FSYS_LIST_LIMIT       4096

typedef struct {
    uint32_t (*get_mounts)(void);
    int (*open)(const char *path, uint32_t *out_handle, int flags);
    int (*read)(int handle, void *buf, int32_t len);
    int (*close)(int handle);
    int (*find_first)(const char *pattern, uint32_t attr_mask, void *find_info);
    int (*find_next)(void *find_info);
    int (*write)(int handle, const void *buf, int32_t len);  /* 可空（只读调用方） */
    int (*flush)(int handle);                                /* 可空 */
    int (*remove)(const char *path);                         /* 可空；0 = 成功 */
} ZvcFsysApi;

/* 流式写出回调：返回 0 继续，返回非 0 中止拷贝。 */
typedef int (*ZvcFsysSink)(const void *data, uint32_t len, void *ctx);

typedef struct {
    char     name[ZVC_FSYS_NAME_MAX];  /* 8.3 名，不含目录 */
    uint32_t size;                     /* 无 stat 接口，固定 0；由调用方读文件头 */
} ZvcFsysEntry;

typedef struct {
    char     name[ZVC_FSYS_LNAME_MAX]; /* 显示名（LFN），失败回退 8.3 */
    char     short_name[ZVC_FSYS_NAME_MAX]; /* 8.3 名，不含目录 */
    uint64_t size;                     /* DTA 大小低/高 32 位拼合 */
    uint32_t attr;                     /* FAT 属性；ZVC_FSYS_ATTR_DIR 表示目录 */
} ZvcFsysListEntry;

#define ZVC_FSYS_OK       0
#define ZVC_FSYS_EARG    -1
#define ZVC_FSYS_EIO     -2
#define ZVC_FSYS_ENOENT  -3
#define ZVC_FSYS_EFULL   -4
#define ZVC_FSYS_EBIG    -5

/* A7C FW 2.02 libInfraFsys.so 固定地址表；主机编译返回 NULL（测试注入伪表）。 */
const ZvcFsysApi *zvc_a7c_fsys_api(void);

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

/* 按通配枚举（例如目录 "B:/7CM/LUTS" 配通配 "*" + ".BIN"），返回命中数量
 * （可能大于 max，表示 out 被截断）；负 = 参数错误，0 = 无命中或 FindFirst 失败。
 * find_info 由调用方提供 >= 0x828 B。 */
int zvc_fsys_list(const ZvcFsysApi *api, const char *pattern, void *find_info,
                  ZvcFsysListEntry *out, int max);

/* 目录 + 通配的便捷枚举：dir 如 "B:/7CM/LUTS"，glob 如 "*.BIN"（空/NULL 视为 "*"）。 */
int zvc_fsys_list_dir(const ZvcFsysApi *api, const char *dir, const char *glob,
                      void *find_info, ZvcFsysListEntry *out, int max);

/* 在父目录 dir 中按名称查找子项（want_dir!=0 仅匹配目录），遍历全部条目，
 * 不受调用方输出容量限制；返回 1=找到、0=未找到、负=参数错误。
 * find_info 由调用方提供 >= 0x828 B。 */
int zvc_fsys_find_entry(const ZvcFsysApi *api, const char *dir, const char *name,
                        int want_dir, void *find_info);

/* 覆盖写整个文件（建立/截断）。返回 ZVC_FSYS_OK/EIO/EARG；api->flush 可空。 */
int zvc_fsys_write_file(const ZvcFsysApi *api, const char *path,
                        const void *data, uint32_t len);

/* 流式拷贝整个文件：buf 只作中转（512 B 足够），不要求装下整个文件。
 * 用于「SD → /tmp」「SD → 解析器」这类大文件或缓冲受限的场合。
 * sink 返回非 0、或读出错即中止；返回 ZVC_FSYS_OK/EIO/ENOENT/EARG，
 * out_len 为已交给 sink 的字节数（中止时小于文件长度）。 */
int zvc_fsys_copy_file(const ZvcFsysApi *api, const char *path,
                       uint8_t *buf, uint32_t buf_cap,
                       ZvcFsysSink sink, void *ctx, uint32_t *out_len);

/* 删除文件（对应 Fsys_Remove，单参数 path，0 = 成功）。
 * api->remove 为空返回 EARG；库返回负值统一归 EIO（含文件不存在）。 */
int zvc_fsys_remove(const ZvcFsysApi *api, const char *path);

/* 8.3 固定名枚举：dir + "/" + prefix + 4 位序号 + "." + ext。
 * 返回命中的实际数量（可能大于 max，表示 out 被截断），负 = 参数错误。 */
int zvc_fsys_scan_fixed(const ZvcFsysApi *api, const char *dir,
                        const char *prefix, const char *ext,
                        unsigned first, unsigned last,
                        ZvcFsysEntry *out, int max);

#endif
