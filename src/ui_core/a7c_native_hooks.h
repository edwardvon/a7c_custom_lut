/* 声明式原生代码钩子管理器（2026-12-18）：核心统一持有钩子表、冲突检查、
 * 原字节门禁、Thumb 跳转/回放桩写入、回滚与卸载还原。
 *
 * 平台无关：内存读写/改权限/刷缓存/回放桩页/当前模块归属全部由 A7cNativeHookOps
 * 注入；设备侧在 a7c_ui_services.c 实现，主机单测注入 fake ops。
 */
#pragma once

#include <stdint.h>
#include "a7c_ui_mod.h"

typedef struct A7cNativeHookOps {
    void *ctx;
    /* 解析 base_kind：ABS 返回 *out_base=0；AVCAM 当前宿主不支持返回负值。 */
    int32_t (*base_addr)(void *ctx, uint32_t base_kind, uint32_t *out_base);
    int32_t (*mem_read)(void *ctx, uint32_t va, void *buf, uint32_t len);
    int32_t (*mem_write16)(void *ctx, uint32_t va, uint16_t v);
    int32_t (*mem_write32)(void *ctx, uint32_t va, uint32_t v);
    /* prot 使用 mprotect 语义（3=RW，5=R-X，7=RWX）。 */
    int32_t (*mem_protect)(void *ctx, uint32_t va, uint32_t len, uint32_t prot);
    void (*cacheflush)(void *ctx, uint32_t start, uint32_t end);
    /* 分配一次 RWX 回放桩页（至少 4096 B）；返回页基址（页对齐）或 0。 */
    void *(*alloc_stub)(void *ctx, uint32_t bytes);
    /* 当前上下文所属模块（HOOK 服务按本站归属解析 index）。 */
    const void *(*current_owner)(void *ctx);
    /* 可选：查询目标页当前保护位（1=R 2=W 4=X），供临时改权限后精确恢复；
     * 返回 0 成功写 *prot，负值失败（此时回退按 mode 推断：代码=R-X、数据=RW）。 */
    int32_t (*mem_prot_query)(void *ctx, uint32_t va, uint32_t *prot);
} A7cNativeHookOps;

typedef struct A7cNativeHookDiag {
    uint32_t installed;         /* 当前已安装钩子条数（含运行期停用） */
    uint32_t modules;           /* 当前持有钩子的模块数 */
    uint32_t rejects;           /* 安装拒绝次数 */
    int32_t last_error;         /* 最近一次失败原因（A7C_NHOOK_ERR_*） */
    uint32_t uninstall_skipped; /* 卸载时目标已被外部改写而未还原的次数 */
    uint32_t enable_ops;        /* 运行期 enable/disable 成功次数 */
} A7cNativeHookDiag;

void a7c_native_hooks_set_ops(const A7cNativeHookOps *ops);
void a7c_native_hooks_reset(void);

/* 核心自有站点保留（与模块钩子冲突检查）：在写核心跳转前调用；冲突返回负值。 */
int32_t a7c_native_hooks_reserve(uint32_t base_kind, uint32_t offset, uint32_t len);

/* 安装模块 a7c_mod_hooks 整表（全成或全回滚）。owner 为模块描述符指针，
 * base/span 为模块镜像范围（用于校验 handler 落在模块可执行镜像内）。
 * 约束：REPLACE/WORD_PATCH 写入 Thumb 跳转或 32 位字，目标须为 Thumb 代码/
 * 对齐数据；不自动识别 ARM 状态指令。 */
int32_t a7c_native_hooks_install(const A7cUiModule *owner,
                                 const A7cNativeHookDef *def,
                                 uint32_t base, uint32_t span);
/* 卸载指定模块的全部钩子（幂等）：仅当目标仍等于本模块写入的补丁字节时还原；
 * 目标被外部改写时拒绝覆盖并计入 uninstall_skipped。 */
void a7c_native_hooks_uninstall(const A7cUiModule *owner);

const A7cNativeHookDiag *a7c_native_hooks_diag(void);

/* A7C_UI_SVC_HOOK v1（host_svc/a7c_ui_svc.c 挂载）。 */
uint32_t a7c_ui_hook_svc_replay(uint32_t index);
int32_t a7c_ui_hook_svc_enable(uint32_t index, uint32_t on);
int32_t a7c_ui_hook_svc_state(uint32_t index);
