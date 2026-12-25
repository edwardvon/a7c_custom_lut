/* 自绘模块动态装载器（docs/40-UI与菜单/42 §6）：平台无关的状态机 + 可注入平台操作。
 *
 * 平台无关部分（扫描顺序/配额/解析/重定位/入口/运行时表/跳过集/诊断）全部
 * 在本文件实现；设备侧的真实 SD 枚举、mmap2、cacheflush、入口调用、
 * 注册表/资源钩子由 a7c_ui_services.c 注入 A7cModOps；主机单测注入 fake
 * ops 与记录器，同一份装载逻辑直接驱动。
 */
#pragma once

#include "a7c_mod_parse.h"
#include "a7c_ui_mod.h"

#define A7C_MOD_ID_MAX 16u

typedef struct A7cModFileEnt {
    char id[A7C_MOD_ID_MAX]; /* 去后缀文件名，NUL 结尾 */
    uint32_t size;           /* 目录项声明的文件大小 */
} A7cModFileEnt;

typedef struct A7cModOps {
    void *ctx;
    /* 枚举 A7C_MOD_DIR 下 .7CM 模块（已过滤目录/后缀并按 name 升序）。
     * 返回条数(>=0)、-1=SD 未挂载、-2=枚举失败。out 容量 max。 */
    int32_t (*list_mods)(void *ctx, A7cModFileEnt *out, uint32_t max);
    /* 读取整个模块文件；返回字节数，失败 -1。 */
    int32_t (*read_mod)(void *ctx, const char *id, uint8_t *buf, uint32_t cap);
    /* 单次扫描复用的匿名 RW 暂存缓冲（页对齐 size）。 */
    uint8_t *(*map_tmp)(void *ctx, uint32_t size);
    void (*unmap_tmp)(void *ctx, uint8_t *p, uint32_t size);
    /* 模块镜像 RWX 映射/释放/取基址/刷指令缓存。 */
    uint8_t *(*map_image)(void *ctx, uint32_t span);
    void (*unmap_image)(void *ctx, uint8_t *img, uint32_t span);
    uint32_t (*image_base)(void *ctx, uint8_t *img);
    void (*flush_image)(void *ctx, uint8_t *img, uint32_t span);
    /* 可选：按页应用最终权限（page_prot 长度 page_count，值 1=R 2=W 4=X）。
     * 装载器在重定位完成后调用，使代码页 R-X、数据页 RW，避免全局 RWX；
     * 返回 0 成功，负值装载器弃载该模块。 */
    int32_t (*protect_image)(void *ctx, uint8_t *img, uint32_t span,
                             const uint8_t *page_prot, uint32_t page_count);
    /* 调用入口并返回描述符（NULL=入口拒绝/返回空）；abi 为容器声明的
     * Host 视图 ABI，实现需取对应只读兼容视图传给入口。 */
    const A7cUiModule *(*call_entry)(void *ctx, uint8_t *img, uint32_t base,
                                     uint32_t entry_vaddr, uint32_t abi);
    /* 可选：模块导出 a7c_mod_init 时在注册后调用（boot 模块初始化入口）。 */
    int32_t (*call_init)(void *ctx, uint8_t *img, uint32_t base,
                         uint32_t init_vaddr, uint32_t abi);
    /* 装载归属上下文：入口期内 title/hook 记到 token。 */
    void (*owner_begin)(void *ctx, const void *token, uint32_t ram_budget);
    void (*owner_end)(void *ctx);
    void (*owner_rollback)(void *ctx, const void *token);
    /* 校验描述符并加入注册表（含重复 id/route、预算、title 合法性、
     * owner token→m 的 title/hook 归属转移、arena 配额登记）；
     * file_id 为目录项 id（8.3 大写名情形可大写），实现按描述符 id 校验、不强制两者一致。
     * 成功返回 0；失败返回 A7C_MOD_FAIL_DESC/DUP/NOMEM。 */
    int32_t (*mod_add)(void *ctx, const void *token, const A7cUiModule *m,
                       uint32_t ram_budget, const char *file_id);
    /* v4 可选：模块镜像内声明了 a7c_mod_page7（plan.page7_vaddr != 0）时调用；
     * 实现校验并复制定义到核心 page7 入口表。 */
    void (*mod_page7)(void *ctx, const A7cUiModule *m, const A7cPage7Def *def);
    /* 可选 v1：安装模块导出 a7c_mod_hooks（plan.hooks_vaddr != 0）；在 mod_add
     * 之后、call_init 之前调用。0=成功；非 0 → 装载器回滚弃载并计 A7C_MOD_FAIL_HOOK。 */
    int32_t (*mod_hooks)(void *ctx, const void *token, const A7cUiModule *m,
                         const A7cNativeHookDef *def, uint32_t base,
                         uint32_t span);
    /* 可选 v1：撤销模块原生钩子（卸载/回滚前调用，幂等）。 */
    void (*mod_hooks_remove)(void *ctx, const A7cUiModule *m);
    /* 可选 v1：注册模块导出 a7c_mod_cmds（plan.cmds_vaddr != 0）；在 mod_add
     * 之后、call_init 之后调用（允许 init 注册动态文案）。0=成功；非 0 计
     * A7C_MOD_FAIL_CMD 并回滚弃载。 */
    int32_t (*mod_cmds)(void *ctx, const A7cUiModule *m, const A7cCmdDef *def,
                        uint32_t base, uint32_t span);
    /* 可选 v1：移除模块命令定义（卸载/回滚前调用，幂等）。 */
    void (*mod_cmds_remove)(void *ctx, const A7cUiModule *m);
    /* 卸载：注册表移除 + title/hook/pool/arena 回收 + 镜像由装载器释放。 */
    void (*mod_remove)(void *ctx, const A7cUiModule *m);
    /* 当前活动模块/回调中/生命周期切换中返回非 0（禁止卸载）。 */
    int32_t (*mod_busy)(void *ctx, const A7cUiModule *m);
} A7cModOps;

typedef struct A7cModDiag {
    uint32_t loaded;
    uint32_t image_span_total;
    uint32_t arena_quota_total;
    uint32_t rejects[A7C_MOD_FAIL_COUNT];
    uint32_t last_fail_reason;
    char last_fail_name[A7C_MOD_ID_MAX];
} A7cModDiag;

void a7c_mod_loader_set_ops(const A7cModOps *ops);
void a7c_mod_loader_reset(void);

/* page7 入口查询/hub 等需要模块列表时调用：0=成功（含列表未变化跳过）；
 * 非 0=本次未挂载/枚举失败（下次重试）。列表指纹变化（SD 热插拔/文件增删）
 * 时重新扫描并装载新增模块；已加载模块保留到重启，不重复装载。重入安全。
 * ensure_boot 仅加载容器声明 BOOT 策略的模块（开机路径）；
 * ensure_loaded 加载全部（boot + on_demand，菜单/hub 路径）。 */
uint32_t a7c_ui_modules_ensure_boot(void);
uint32_t a7c_ui_modules_ensure_loaded(void);

/* 卸载已加载的动态模块：0=成功或本就不存在（幂等）；1=被拒（忙/重入）。 */
uint32_t a7c_mod_unload(const char *id);

const A7cModDiag *a7c_mod_diag(void);
uint32_t a7c_mod_loaded_count(void);
const A7cUiModule *a7c_mod_loaded_at(uint32_t i);
