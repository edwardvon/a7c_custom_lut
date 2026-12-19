/* `.7CM` 容器与 ELF32 ARM 模块解析/校验/重定位（docs/40-UI与菜单/42 §5、§6.3）。
 *
 * 本模块纯逻辑、无平台依赖、无全局状态：输入整文件缓冲，输出镜像计划；
 * 装载器（a7c_mod_loader.c）负责 mmap/munmap/cacheflush/入口调用，主机
 * 单测可直接喂入真实夹具与畸形样本。
 */
#pragma once

#include <stdint.h>
#include "a7c_ui_mod.h"

/* 装载器常量（docs/40-UI与菜单/42 §6.1）。 */
#define A7C_MOD_MAX_FILE       (96u * 1024u)
#define A7C_MOD_MAX_SPAN       (128u * 1024u)
#define A7C_MOD_MAX_LOADED     8u
#define A7C_MOD_TOTAL_SPAN     (384u * 1024u)
#define A7C_MOD_MAX_ARENA_MOD  (24u * 1024u)
#define A7C_MOD_TOTAL_ARENA    (96u * 1024u)
#define A7C_MOD_SCAN_LIMIT     32u
#define A7C_MOD_DIR            "B:/7CM/MODS"

#define A7C_MOD_HOST_ABI       7u   /* == A7C_UI_HOST_ABI (a7c_ui_mod.h) */
#define A7C_MOD_ABI_FLOOR      5u   /* 支持的最低 Host 视图 ABI */
#define A7C_MOD_HDR_SIZE       48u
#define A7C_MOD_MAX_SEGS       4u
#define A7C_MOD_MAX_RELOCS     4096u
#define A7C_MOD_FLAG_BOOT      0x1u /* 容器 flags bit0：boot 加载策略 */
#define A7C_MOD_FLAG_MASK      0x1u

/* 失败原因码（诊断/单测；0 = 成功）。 */
enum {
    A7C_MOD_OK             = 0,
    A7C_MOD_FAIL_NOTMOUNT  = 1,  /* SD 未挂载 */
    A7C_MOD_FAIL_LIST       = 2,  /* 目录枚举失败 */
    A7C_MOD_FAIL_TOOBIG     = 3,  /* 文件超限 */
    A7C_MOD_FAIL_READ       = 4,  /* 读文件失败 */
    A7C_MOD_FAIL_HEADER     = 5,  /* 容器头/CRC/ABI/ram_budget 拒 */
    A7C_MOD_FAIL_ELF        = 6,  /* ELF 约束非法 */
    A7C_MOD_FAIL_RELOC      = 7,  /* 重定位非法 */
    A7C_MOD_FAIL_NOENTRY    = 8,  /* 缺 a7c_mod_entry */
    A7C_MOD_FAIL_REJECTED   = 9,  /* 入口返回 NULL / 拒绝 host */
    A7C_MOD_FAIL_DESC       = 10, /* 描述符非法 */
    A7C_MOD_FAIL_NOMEM      = 11, /* 映射失败/超配额 */
    A7C_MOD_FAIL_DUP        = 12, /* 重复 id 或 route */
    A7C_MOD_FAIL_ABI        = 13, /* 容器声明的 Host 视图 ABI 不受支持 */
    A7C_MOD_FAIL_HOOK       = 14, /* a7c_mod_hooks 校验或安装失败 */
    A7C_MOD_FAIL_CMD        = 15, /* a7c_mod_cmds 校验或注册失败 */
    A7C_MOD_FAIL_COUNT      = 16
};

typedef struct A7cModSeg {
    uint32_t vaddr;
    uint32_t offset; /* 相对载荷起点 */
    uint32_t filesz;
    uint32_t memsz;
    uint32_t flags;
} A7cModSeg;

typedef struct A7cModPlan {
    uint32_t host_abi;      /* 容器声明的 Host 视图 ABI（5..7） */
    uint32_t ram_budget;
    uint32_t flags;         /* 容器 flags（bit0=BOOT，见 A7C_MOD_FLAG_*） */
    uint32_t payload_off;   /* 恒 48 */
    uint32_t payload_size;
    uint32_t entry_vaddr;   /* 含 Thumb 位（st_value 原值） */
    uint32_t init_vaddr;    /* 可选 a7c_mod_init 函数地址（0=未声明） */
    uint32_t span;          /* 页对齐镜像跨度 */
    uint32_t seg_count;
    A7cModSeg segs[A7C_MOD_MAX_SEGS];
    uint32_t reloc_off;     /* 文件内绝对偏移（指向首条 Elf32_Rel） */
    uint32_t reloc_count;
    uint32_t page7_vaddr;   /* 可选 a7c_mod_page7 对象地址（0=未声明） */
    uint32_t hooks_vaddr;   /* 可选 a7c_mod_hooks 对象地址（0=未声明） */
    uint32_t hooks_count;   /* 校验通过的 hook 条数（1..A7C_NHOOK_MAX） */
    uint32_t cmds_vaddr;    /* 可选 a7c_mod_cmds 对象地址（0=未声明） */
    uint32_t cmds_count;    /* 校验通过的命令条数（1..A7C_CMD_MAX_ITEMS） */
} A7cModPlan;

/* 解析并完整校验一个 .7CM 文件。成功返回 A7C_MOD_OK (0) 并填 *plan；
 * 失败返回上述原因码（5/6/7/8 等），不修改调用方资源。 */
uint32_t a7c_mod_parse_file(const uint8_t *buf, uint32_t len, A7cModPlan *plan);

/* 把载荷各 PT_LOAD 拷贝进已映射镜像（image 对应虚拟基址 base_addr），
 * memsz-filesz 清零，再执行全部 R_ARM_RELATIVE 重定位。image 至少 span 字节。 */
void a7c_mod_build_image(const uint8_t *file, const A7cModPlan *plan,
                         uint8_t *image, uint32_t base_addr);
