/* 模块配额内存作用域实现（docs/40-UI与菜单/42 §4.3）。 */
#include "a7c_ui_arena.h"

typedef struct {
    const A7cUiModule *mod;
    uint32_t base;
    uint32_t quota; /* 4KB 取整后的配额/映射大小 */
    uint32_t used;
    uint8_t mapped;
    uint8_t in_enter;
    uint8_t in_use;
} A7cArenaEnt;

static struct {
    const A7cArenaOps *ops;
    A7cArenaEnt ent[A7C_ARENA_MAX_MODS];
    const A7cUiModule *cur;
    uint32_t violations;
    uint32_t peak;
} g_ar;

static A7cArenaEnt *ar_find(const A7cUiModule *m)
{
    if (!m)
        return 0;
    for (uint32_t i = 0; i < A7C_ARENA_MAX_MODS; i++)
        if (g_ar.ent[i].in_use && g_ar.ent[i].mod == m)
            return &g_ar.ent[i];
    return 0;
}

static uint32_t ar_sum_used(void)
{
    uint32_t s = 0;
    for (uint32_t i = 0; i < A7C_ARENA_MAX_MODS; i++)
        if (g_ar.ent[i].in_use)
            s += g_ar.ent[i].used;
    return s;
}

static uint32_t ar_sum_quota(void)
{
    uint32_t s = 0;
    for (uint32_t i = 0; i < A7C_ARENA_MAX_MODS; i++)
        if (g_ar.ent[i].in_use)
            s += g_ar.ent[i].quota;
    return s;
}

void a7c_arena_set_ops(const A7cArenaOps *ops)
{
    g_ar.ops = ops;
}

void a7c_arena_reset(void)
{
    for (uint32_t i = 0; i < A7C_ARENA_MAX_MODS; i++) {
        g_ar.ent[i].mod = 0;
        g_ar.ent[i].base = 0;
        g_ar.ent[i].quota = 0;
        g_ar.ent[i].used = 0;
        g_ar.ent[i].mapped = 0;
        g_ar.ent[i].in_enter = 0;
        g_ar.ent[i].in_use = 0;
    }
    g_ar.cur = 0;
    g_ar.violations = 0;
    g_ar.peak = 0;
}

int32_t a7c_arena_register(const A7cUiModule *m, uint32_t ram_budget)
{
    if (!m || ram_budget > A7C_MOD_MAX_ARENA_MOD)
        return -1;
    if (ar_find(m))
        return -1;
    uint32_t quota = (ram_budget + 0xfffu) & ~0xfffu;
    if (quota > A7C_MOD_MAX_ARENA_MOD)
        return -1;
    if (ar_sum_quota() + quota > A7C_MOD_TOTAL_ARENA)
        return -1;
    for (uint32_t i = 0; i < A7C_ARENA_MAX_MODS; i++) {
        A7cArenaEnt *e = &g_ar.ent[i];
        if (e->in_use)
            continue;
        e->mod = m;
        e->base = 0;
        e->quota = quota;
        e->used = 0;
        e->mapped = 0;
        e->in_enter = 0;
        e->in_use = 1;
        return 0;
    }
    return -1;
}

void a7c_arena_unregister(const A7cUiModule *m)
{
    A7cArenaEnt *e = ar_find(m);
    if (!e)
        return;
    if (e->mapped && g_ar.ops && g_ar.ops->unmap && e->base)
        g_ar.ops->unmap(g_ar.ops->ctx, e->base, e->quota);
    if (g_ar.cur == m)
        g_ar.cur = 0;
    e->mod = 0;
    e->base = 0;
    e->quota = 0;
    e->used = 0;
    e->mapped = 0;
    e->in_enter = 0;
    e->in_use = 0;
}

void a7c_arena_enter_begin(const A7cUiModule *m)
{
    A7cArenaEnt *e = ar_find(m);
    g_ar.cur = m;
    if (e)
        e->in_enter = 1u;
}

void a7c_arena_enter_end(const A7cUiModule *m)
{
    A7cArenaEnt *e = ar_find(m);
    if (e)
        e->in_enter = 0u;
    if (g_ar.cur == m)
        g_ar.cur = 0;
}

void a7c_arena_leave(const A7cUiModule *m)
{
    A7cArenaEnt *e = ar_find(m);
    if (e) {
        e->used = 0;
        e->in_enter = 0;
    }
    if (g_ar.cur == m)
        g_ar.cur = 0;
}

void *a7c_arena_alloc_current(uint32_t bytes, uint32_t align)
{
    if (!bytes || align == 0u || align > A7C_ARENA_MAX_ALIGN ||
        (align & (align - 1u)) != 0u) {
        g_ar.violations++;
        return 0;
    }
    A7cArenaEnt *e = ar_find(g_ar.cur);
    if (!e || !e->in_enter) {
        g_ar.violations++;
        return 0;
    }
    uint32_t a = align < 4u ? 4u : align;
    if (bytes > e->quota) {
        g_ar.violations++;
        return 0;
    }
    uint32_t off = (e->used + a - 1u) & ~(a - 1u);
    if (off < e->used || off > e->quota || bytes > e->quota - off) {
        g_ar.violations++;
        return 0;
    }
    if (!e->mapped) {
        if (!g_ar.ops || !g_ar.ops->map) {
            g_ar.violations++;
            return 0;
        }
        uint32_t base = g_ar.ops->map(g_ar.ops->ctx, e->quota);
        if (!base) {
            g_ar.violations++;
            return 0;
        }
        e->base = base;
        e->mapped = 1u;
    }
    uint32_t p = e->base + off;
    e->used = off + bytes;
    uint32_t total = ar_sum_used();
    if (total > g_ar.peak)
        g_ar.peak = total;
    return (void *)(uintptr_t)p;
}

uint32_t a7c_arena_used_current(void)
{
    A7cArenaEnt *e = ar_find(g_ar.cur);
    return e ? e->used : 0u;
}

uint32_t a7c_arena_violations(void)
{
    return g_ar.violations;
}

uint32_t a7c_arena_resident_total(void)
{
    uint32_t s = 0;
    for (uint32_t i = 0; i < A7C_ARENA_MAX_MODS; i++)
        if (g_ar.ent[i].in_use && g_ar.ent[i].mapped)
            s += g_ar.ent[i].quota;
    return s;
}

uint32_t a7c_arena_used_peak_total(void)
{
    return g_ar.peak;
}

uint32_t a7c_arena_quota_total(void)
{
    return ar_sum_quota();
}
