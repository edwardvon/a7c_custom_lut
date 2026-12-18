/* 模块配额内存作用域（docs/40-UI与菜单/42 §4.3）：平台无关，映射/释放通过注入 ops。
 *
 * 每个已注册模块保留一份配额（来自 .7CM 头 ram_budget，0=禁止分配）；
 * 首次 mem_alloc 才映射对齐 4KB 的匿名页，作用域仅限 enter 调用期，
 * leave 水位归零但映射保留至卸载；未注册/非 enter 期/越界/非法对齐
 * 一律返回 NULL 并计违规。
 */
#pragma once

#include <stdint.h>
#include "a7c_ui_mod.h"
#include "a7c_mod_parse.h"

#define A7C_ARENA_MAX_MODS 16u
#define A7C_ARENA_MAX_ALIGN 256u

typedef struct A7cArenaOps {
    void *ctx;
    uint32_t (*map)(void *ctx, uint32_t size); /* 匿名 RW 映射，返回基址，0=失败 */
    void (*unmap)(void *ctx, uint32_t base, uint32_t size);
} A7cArenaOps;

void a7c_arena_set_ops(const A7cArenaOps *ops);
void a7c_arena_reset(void);

/* 装载成功时登记模块配额（不映射）。0=成功，-1=表满/重复/超上限。 */
int32_t a7c_arena_register(const A7cUiModule *m, uint32_t ram_budget);
/* 卸载：解除映射并移除登记。 */
void a7c_arena_unregister(const A7cUiModule *m);

/* enter 调用作用域：begin 允许分配，end 关闭分配但保留已分配区，leave 水位归零。 */
void a7c_arena_enter_begin(const A7cUiModule *m);
void a7c_arena_enter_end(const A7cUiModule *m);
void a7c_arena_leave(const A7cUiModule *m);

void *a7c_arena_alloc_current(uint32_t bytes, uint32_t align);
uint32_t a7c_arena_used_current(void);
uint32_t a7c_arena_violations(void);

uint32_t a7c_arena_resident_total(void);
uint32_t a7c_arena_used_peak_total(void);
uint32_t a7c_arena_quota_total(void);
