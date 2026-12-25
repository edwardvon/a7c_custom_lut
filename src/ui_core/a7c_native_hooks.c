/* 声明式原生代码钩子管理器实现（平台无关，2026-12-18）。
 * 语义与约束见 a7c_native_hooks.h 与 a7c_ui_mod.h 中 a7c_mod_hooks 说明。 */
#include "a7c_native_hooks.h"

#define NH_SLOTS        64u /* 8 模块 × 8 钩子 */
#define NH_RESERVED_MAX 8u
#define NH_STUB_PAGE    4096u
#define NH_STUB_SLOT    32u
#define NH_STUB_MAX     (NH_STUB_PAGE / NH_STUB_SLOT)

typedef struct {
    uint8_t used;
    uint8_t enabled;
    uint8_t has_stub;
    uint8_t reserved0;
    uint32_t base_kind;
    uint32_t offset;
    uint32_t target;
    uint32_t orig_len;
    uint32_t patched_len;
    uint32_t handler;
    uint32_t arg;
    uint32_t mode;
    uint32_t index;
    uint8_t orig[16];
    uint8_t patched[16];
    uint32_t stub;
    const A7cUiModule *owner;
} NhEntry;

typedef struct {
    uint32_t base_kind;
    uint32_t offset;
    uint32_t len;
} NhRange;

static struct {
    const A7cNativeHookOps *ops;
    NhEntry ent[NH_SLOTS];
    NhRange rsv[NH_RESERVED_MAX];
    uint32_t rsv_n;
    uint8_t *stub_page;
    uint32_t stub_page_bytes;
    uint32_t stub_bitmap[NH_STUB_MAX / 32u];
    A7cNativeHookDiag diag;
} g_nh;

static void nh_zero(void *p, uint32_t n)
{
    uint8_t *d = (uint8_t *)p;
    for (uint32_t i = 0; i < n; i++)
        d[i] = 0;
}

static int nh_bytes_eq(const uint8_t *a, const uint8_t *b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

static uint16_t nh_rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t nh_rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void nh_wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void nh_wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void nh_copy_entry(NhEntry *d, const NhEntry *s)
{
    d->used = s->used;
    d->enabled = s->enabled;
    d->has_stub = s->has_stub;
    d->reserved0 = s->reserved0;
    d->base_kind = s->base_kind;
    d->offset = s->offset;
    d->target = s->target;
    d->orig_len = s->orig_len;
    d->patched_len = s->patched_len;
    d->handler = s->handler;
    d->arg = s->arg;
    d->mode = s->mode;
    d->index = s->index;
    for (uint32_t i = 0; i < 16u; i++) {
        d->orig[i] = s->orig[i];
        d->patched[i] = s->patched[i];
    }
    d->stub = s->stub;
    d->owner = s->owner;
}

static int nh_overlap(uint32_t a, uint32_t alen, uint32_t b, uint32_t blen)
{
    if (!alen || !blen)
        return 0;
    if (a > 0xFFFFFFFFu - alen || b > 0xFFFFFFFFu - blen)
        return 1;
    return a < b + blen && b < a + alen;
}

static int32_t nh_resolve_base(uint32_t base_kind, uint32_t *out)
{
    if (!g_nh.ops || !g_nh.ops->base_addr)
        return A7C_NHOOK_ERR_ARG;
    if (base_kind > A7C_NHOOK_BASE_AVCAM)
        return A7C_NHOOK_ERR_DEF;
    if (base_kind == A7C_NHOOK_BASE_ABS) {
        *out = 0u;
        return A7C_NHOOK_OK;
    }
    if (base_kind == A7C_NHOOK_BASE_AVCAM)
        return A7C_NHOOK_ERR_RANGE; /* av-cam 不在本进程地址空间 */
    uint32_t b = 0u;
    if (g_nh.ops->base_addr(g_nh.ops->ctx, base_kind, &b) != 0 || !b)
        return A7C_NHOOK_ERR_RANGE;
    *out = b;
    return A7C_NHOOK_OK;
}

/* 查询不可用时的目标页恢复权限回退：REPLACE 为代码页 R-X，WORD_PATCH 为数据页 RW。 */
static uint32_t nh_fallback_prot(uint32_t mode)
{
    return mode == A7C_NHOOK_MODE_WORD_PATCH ? 3u : 5u;
}

/* 逆序 16 位写 + 刷缓存 + 读回复核；失败不回滚，由上层统一处理。
 * 写前查询目标页原保护位，写后按原权限恢复（查询不可用时按 fallback_prot：
 * REPLACE=代码 R-X(5)、WORD_PATCH=数据 RW(3)），避免把可写数据页误改为只读。 */
static int32_t nh_write_bytes(uint32_t va, const uint8_t *buf, uint32_t len,
                              uint32_t fallback_prot)
{
    if (!g_nh.ops || !g_nh.ops->mem_write16 || !g_nh.ops->mem_read ||
        !g_nh.ops->mem_protect)
        return A7C_NHOOK_ERR_ARG;
    if (!len || (len & 1u) || len > 16u)
        return A7C_NHOOK_ERR_ARG;
    uint32_t page = va & ~0xFFFu;
    uint32_t end = (va + len + 0xFFFu) & ~0xFFFu;
    if (end <= page || end - page > 0x2000u)
        return A7C_NHOOK_ERR_RANGE;
    uint32_t prot[2] = { fallback_prot, fallback_prot };
    uint32_t pages = (end - page) >> 12;
    for (uint32_t i = 0; i < pages && i < 2u; i++) {
        uint32_t p = 0u;
        if (g_nh.ops->mem_prot_query &&
            g_nh.ops->mem_prot_query(g_nh.ops->ctx, page + i * 0x1000u, &p) == 0 &&
            p != 0u)
            prot[i] = p;
    }
    if (g_nh.ops->mem_protect(g_nh.ops->ctx, page, end - page, 7u) != 0)
        return A7C_NHOOK_ERR_PROTECT;
    uint32_t off = len;
    int32_t rc = A7C_NHOOK_OK;
    while (off > 0u) {
        off -= 2u;
        uint16_t h = nh_rd16(buf + off);
        if (g_nh.ops->mem_write16(g_nh.ops->ctx, va + off, h) != 0) {
            rc = A7C_NHOOK_ERR_WRITE;
            break;
        }
    }
    if (rc == A7C_NHOOK_OK) {
        __sync_synchronize();
        if (g_nh.ops->cacheflush)
            g_nh.ops->cacheflush(g_nh.ops->ctx, va, va + len);
    }
    for (uint32_t i = 0; i < pages && i < 2u; i++) {
        if (g_nh.ops->mem_protect(g_nh.ops->ctx, page + i * 0x1000u, 0x1000u,
                                  prot[i]) != 0 && rc == A7C_NHOOK_OK)
            rc = A7C_NHOOK_ERR_PROTECT;
    }
    if (rc != A7C_NHOOK_OK)
        return rc;
    uint8_t chk[16];
    if (g_nh.ops->mem_read(g_nh.ops->ctx, va, chk, len) != 0 ||
        !nh_bytes_eq(chk, buf, len))
        return A7C_NHOOK_ERR_WRITE;
    return A7C_NHOOK_OK;
}

static int32_t nh_read_bytes(uint32_t va, uint8_t *buf, uint32_t len)
{
    if (!g_nh.ops || !g_nh.ops->mem_read)
        return A7C_NHOOK_ERR_ARG;
    if (g_nh.ops->mem_read(g_nh.ops->ctx, va, buf, len) != 0)
        return A7C_NHOOK_ERR_RANGE;
    return A7C_NHOOK_OK;
}

/* 生成补丁字节：REPLACE 为 Thumb ldr.w pc 跳转，WORD_PATCH 改首 32 位字。 */
static int32_t nh_build_patch(const A7cNativeHook *h, uint32_t va,
                              uint8_t *patched, uint32_t *plen)
{
    for (uint32_t i = 0; i < h->orig_len; i++)
        patched[i] = h->orig[i];
    if (h->mode == A7C_NHOOK_MODE_WORD_PATCH) {
        if (va & 3u)
            return A7C_NHOOK_ERR_RANGE;
        nh_wr32(patched, h->handler);
        *plen = h->orig_len;
        return A7C_NHOOK_OK;
    }
    if ((va & 3u) == 0u) {
        if (h->orig_len < 8u)
            return A7C_NHOOK_ERR_MODE;
        /* ldr.w pc,[pc,#0] ; .word handler */
        nh_wr16(patched + 0u, 0xF8DFu);
        nh_wr16(patched + 2u, 0xF000u);
        nh_wr32(patched + 4u, h->handler);
        *plen = 8u;
        return A7C_NHOOK_OK;
    }
    if ((va & 3u) == 2u) {
        if (h->orig_len < 12u)
            return A7C_NHOOK_ERR_MODE;
        /* nop ; ldr.w pc,[pc,#0] ; .word handler */
        nh_wr16(patched + 0u, 0xBF00u);
        nh_wr16(patched + 2u, 0xF8DFu);
        nh_wr16(patched + 4u, 0xF000u);
        nh_wr32(patched + 6u, h->handler);
        *plen = 10u;
        return A7C_NHOOK_OK;
    }
    return A7C_NHOOK_ERR_RANGE;
}

static int nh_stub_alloc(uint32_t *out_addr)
{
    if (!g_nh.stub_page) {
        if (!g_nh.ops || !g_nh.ops->alloc_stub)
            return A7C_NHOOK_ERR_NOMEM;
        void *p = g_nh.ops->alloc_stub(g_nh.ops->ctx, NH_STUB_PAGE);
        if (!p)
            return A7C_NHOOK_ERR_NOMEM;
        g_nh.stub_page = (uint8_t *)p;
        g_nh.stub_page_bytes = NH_STUB_PAGE;
    }
    for (uint32_t i = 0; i < NH_STUB_MAX; i++) {
        uint32_t bit = 1u << (i & 31u);
        if (!(g_nh.stub_bitmap[i >> 5] & bit)) {
            g_nh.stub_bitmap[i >> 5] |= bit;
            *out_addr = (uint32_t)(uintptr_t)g_nh.stub_page + i * NH_STUB_SLOT;
            return A7C_NHOOK_OK;
        }
    }
    return A7C_NHOOK_ERR_NOMEM;
}

static void nh_stub_free(uint32_t addr)
{
    if (!g_nh.stub_page || !addr)
        return;
    uint32_t base = (uint32_t)(uintptr_t)g_nh.stub_page;
    if (addr < base)
        return;
    uint32_t off = addr - base;
    if (off >= g_nh.stub_page_bytes || (off & (NH_STUB_SLOT - 1u)) != 0u)
        return;
    uint32_t i = off / NH_STUB_SLOT;
    if (i < NH_STUB_MAX)
        g_nh.stub_bitmap[i >> 5] &= ~(1u << (i & 31u));
}

/* 回放桩：原字节（orig_len）+ ldr.w pc,[pc,#0] + (target+orig_len)|1。 */
static int32_t nh_stub_write(const A7cNativeHook *h, uint32_t target,
                             uint32_t stub)
{
    if (!g_nh.ops || !g_nh.ops->mem_write16 || !g_nh.ops->mem_read)
        return A7C_NHOOK_ERR_ARG;
    uint8_t buf[NH_STUB_SLOT];
    uint32_t n = h->orig_len;
    for (uint32_t i = 0; i < n; i++)
        buf[i] = h->orig[i];
    nh_wr16(buf + n, 0xF8DFu);
    nh_wr16(buf + n + 2u, 0xF000u);
    nh_wr32(buf + n + 4u, (target + n) | 1u);
    uint32_t total = n + 8u;
    for (uint32_t off = total; off > 0u;) {
        off -= 2u;
        if (g_nh.ops->mem_write16(g_nh.ops->ctx, stub + off,
                                  nh_rd16(buf + off)) != 0)
            return A7C_NHOOK_ERR_WRITE;
    }
    __sync_synchronize();
    if (g_nh.ops->cacheflush)
        g_nh.ops->cacheflush(g_nh.ops->ctx, stub, stub + NH_STUB_SLOT);
    uint8_t chk[NH_STUB_SLOT];
    if (g_nh.ops->mem_read(g_nh.ops->ctx, stub, chk, total) != 0 ||
        !nh_bytes_eq(chk, buf, total))
        return A7C_NHOOK_ERR_WRITE;
    return A7C_NHOOK_OK;
}

static int nh_conflict(uint32_t va, uint32_t len, const A7cUiModule *owner,
                       const NhEntry *tmp, uint32_t tmp_n)
{
    (void)owner;
    for (uint32_t i = 0; i < NH_SLOTS; i++) {
        const NhEntry *e = &g_nh.ent[i];
        if (e->used && nh_overlap(va, len, e->target, e->orig_len))
            return 1;
    }
    for (uint32_t i = 0; i < tmp_n; i++) {
        if (tmp[i].used && nh_overlap(va, len, tmp[i].target, tmp[i].orig_len))
            return 1;
    }
    for (uint32_t i = 0; i < g_nh.rsv_n; i++) {
        uint32_t b = 0u;
        if (nh_resolve_base(g_nh.rsv[i].base_kind, &b) != A7C_NHOOK_OK)
            continue;
        if (g_nh.rsv[i].offset > 0xFFFFFFFFu - b)
            continue;
        uint32_t rva = b + g_nh.rsv[i].offset;
        if (nh_overlap(va, len, rva, g_nh.rsv[i].len))
            return 1;
    }
    return 0;
}

static int32_t nh_reject(int32_t rc)
{
    g_nh.diag.rejects++;
    g_nh.diag.last_error = rc;
    return rc;
}

void a7c_native_hooks_set_ops(const A7cNativeHookOps *ops)
{
    g_nh.ops = ops;
}

void a7c_native_hooks_reset(void)
{
    nh_zero(&g_nh, (uint32_t)sizeof(g_nh));
}

int32_t a7c_native_hooks_reserve(uint32_t base_kind, uint32_t offset,
                                 uint32_t len)
{
    if (base_kind > A7C_NHOOK_BASE_AVCAM || offset == 0u || len == 0u)
        return A7C_NHOOK_ERR_ARG;
    for (uint32_t i = 0; i < g_nh.rsv_n; i++) {
        if (g_nh.rsv[i].base_kind == base_kind &&
            g_nh.rsv[i].offset == offset && g_nh.rsv[i].len == len)
            return A7C_NHOOK_OK;
    }
    uint32_t b = 0u;
    int resolvable = 0;
    uint32_t va = 0u;
    if (base_kind == A7C_NHOOK_BASE_ABS) {
        va = offset;
        resolvable = 1;
    } else if (base_kind != A7C_NHOOK_BASE_AVCAM &&
               nh_resolve_base(base_kind, &b) == A7C_NHOOK_OK &&
               offset <= 0xFFFFFFFFu - b) {
        va = b + offset;
        resolvable = 1;
    }
    if (resolvable) {
        for (uint32_t i = 0; i < NH_SLOTS; i++) {
            const NhEntry *e = &g_nh.ent[i];
            if (e->used && nh_overlap(va, len, e->target, e->orig_len))
                return nh_reject(A7C_NHOOK_ERR_CONFLICT);
        }
    }
    if (g_nh.rsv_n >= NH_RESERVED_MAX)
        return nh_reject(A7C_NHOOK_ERR_NOMEM);
    g_nh.rsv[g_nh.rsv_n].base_kind = base_kind;
    g_nh.rsv[g_nh.rsv_n].offset = offset;
    g_nh.rsv[g_nh.rsv_n].len = len;
    g_nh.rsv_n++;
    return A7C_NHOOK_OK;
}

int32_t a7c_native_hooks_install(const A7cUiModule *owner,
                                 const A7cNativeHookDef *def,
                                 uint32_t base, uint32_t span)
{
    if (!owner || !def || !base || !span || !g_nh.ops)
        return nh_reject(A7C_NHOOK_ERR_ARG);
    if (def->magic != A7C_NHOOK_MAGIC || def->version != A7C_NHOOK_VERSION ||
        def->count == 0u || def->count > A7C_NHOOK_MAX)
        return nh_reject(A7C_NHOOK_ERR_DEF);
    uint32_t free_slots = 0u;
    for (uint32_t i = 0; i < NH_SLOTS; i++)
        if (!g_nh.ent[i].used)
            free_slots++;
    if (free_slots < def->count)
        return nh_reject(A7C_NHOOK_ERR_NOMEM);

    NhEntry tmp[A7C_NHOOK_MAX];
    nh_zero(tmp, (uint32_t)sizeof(tmp));
    uint32_t tmp_n = 0u;
    for (uint32_t i = 0; i < def->count; i++) {
        const A7cNativeHook *h = &def->hooks[i];
        if (h->base_kind > A7C_NHOOK_BASE_AVCAM ||
            h->mode > A7C_NHOOK_MODE_WORD_PATCH)
            return nh_reject(A7C_NHOOK_ERR_DEF);
        if (h->offset == 0u || (h->offset & 1u) != 0u ||
            h->offset >= 0x80000000u)
            return nh_reject(A7C_NHOOK_ERR_DEF);
        if (h->orig_len != 8u && h->orig_len != 12u && h->orig_len != 16u)
            return nh_reject(A7C_NHOOK_ERR_DEF);
        uint32_t b = 0u;
        int32_t brc = nh_resolve_base(h->base_kind, &b);
        if (brc != A7C_NHOOK_OK)
            return nh_reject(brc);
        if (h->offset > 0xFFFFFFFFu - b)
            return nh_reject(A7C_NHOOK_ERR_RANGE);
        uint32_t va = b + h->offset;
        if (!va || (va & 1u) != 0u)
            return nh_reject(A7C_NHOOK_ERR_RANGE);
        if (h->mode == A7C_NHOOK_MODE_REPLACE) {
            uint32_t ha = h->handler & ~1u;
            if (!h->handler || ha < base || ha - base >= span)
                return nh_reject(A7C_NHOOK_ERR_RANGE);
        } else if (va & 3u) {
            return nh_reject(A7C_NHOOK_ERR_RANGE);
        }
        if (nh_conflict(va, h->orig_len, owner, tmp, tmp_n))
            return nh_reject(A7C_NHOOK_ERR_CONFLICT);
        uint8_t cur[16];
        if (nh_read_bytes(va, cur, h->orig_len) != A7C_NHOOK_OK)
            return nh_reject(A7C_NHOOK_ERR_RANGE);
        if (!nh_bytes_eq(cur, h->orig, h->orig_len))
            return nh_reject(A7C_NHOOK_ERR_ORIG);
        NhEntry *e = &tmp[tmp_n];
        e->used = 1u;
        e->enabled = 1u;
        e->base_kind = h->base_kind;
        e->offset = h->offset;
        e->target = va;
        e->orig_len = h->orig_len;
        e->handler = h->handler;
        e->arg = h->arg;
        e->mode = h->mode;
        e->index = i;
        for (uint32_t k = 0; k < 16u; k++)
            e->orig[k] = h->orig[k];
        int32_t prc = nh_build_patch(h, va, e->patched, &e->patched_len);
        if (prc != A7C_NHOOK_OK)
            return nh_reject(prc);
        tmp_n++;
    }

    /* 先分配并写好回放桩（代码尚未写入，失败可直接放弃）。 */
    for (uint32_t i = 0; i < tmp_n; i++) {
        if (tmp[i].mode != A7C_NHOOK_MODE_REPLACE)
            continue;
        uint32_t stub = 0u;
        int32_t rc = nh_stub_alloc(&stub);
        if (rc == A7C_NHOOK_OK)
            rc = nh_stub_write(&def->hooks[i], tmp[i].target, stub);
        if (rc != A7C_NHOOK_OK) {
            if (stub)
                nh_stub_free(stub);
            for (uint32_t j = 0; j < i; j++)
                if (tmp[j].has_stub)
                    nh_stub_free(tmp[j].stub);
            return nh_reject(rc);
        }
        tmp[i].stub = stub;
        tmp[i].has_stub = 1u;
    }

    /* 顺序写入补丁；任一条失败则逆序还原已写入的条目。 */
    for (uint32_t i = 0; i < tmp_n; i++) {
        int32_t rc = nh_write_bytes(tmp[i].target, tmp[i].patched,
                                    tmp[i].patched_len,
                                    nh_fallback_prot(tmp[i].mode));
        if (rc != A7C_NHOOK_OK) {
            /* 回滚已写入条目及当前可能已部分写入的条目（逆序还原）。 */
            for (uint32_t j = i + 1u; j > 0u; j--) {
                NhEntry *p = &tmp[j - 1u];
                (void)nh_write_bytes(p->target, p->orig, p->patched_len,
                                     nh_fallback_prot(p->mode));
            }
            for (uint32_t j = 0; j < tmp_n; j++)
                if (tmp[j].has_stub)
                    nh_stub_free(tmp[j].stub);
            return nh_reject(rc);
        }
    }

    /* 提交到全局槽位。 */
    uint32_t slot = 0u;
    for (uint32_t i = 0; i < tmp_n; i++) {
        while (slot < NH_SLOTS && g_nh.ent[slot].used)
            slot++;
        NhEntry *d = &g_nh.ent[slot++];
        nh_copy_entry(d, &tmp[i]);
        d->owner = owner;
    }
    g_nh.diag.installed += tmp_n;
    g_nh.diag.modules++;
    return A7C_NHOOK_OK;
}

void a7c_native_hooks_uninstall(const A7cUiModule *owner)
{
    if (!owner)
        return;
    int had = 0;
    for (int32_t i = (int32_t)NH_SLOTS - 1; i >= 0; i--) {
        NhEntry *e = &g_nh.ent[i];
        if (!e->used || e->owner != owner)
            continue;
        had = 1;
        if (e->enabled) {
            uint8_t cur[16];
            int same = 0;
            if (nh_read_bytes(e->target, cur, e->patched_len) == A7C_NHOOK_OK &&
                nh_bytes_eq(cur, e->patched, e->patched_len))
                same = 1;
            if (same) {
                int32_t rc = nh_write_bytes(e->target, e->orig,
                                            e->patched_len,
                                            nh_fallback_prot(e->mode));
                if (rc != A7C_NHOOK_OK) {
                    g_nh.diag.rejects++;
                    g_nh.diag.last_error = rc;
                }
            } else {
                /* 目标已被外部改写：绝不覆盖，仅记录并丢弃本槽。 */
                g_nh.diag.uninstall_skipped++;
                g_nh.diag.last_error = A7C_NHOOK_ERR_STATE;
            }
        }
        if (e->has_stub)
            nh_stub_free(e->stub);
        if (g_nh.diag.installed)
            g_nh.diag.installed--;
        nh_zero(e, (uint32_t)sizeof(*e));
    }
    if (had && g_nh.diag.modules)
        g_nh.diag.modules--;
}

const A7cNativeHookDiag *a7c_native_hooks_diag(void)
{
    return &g_nh.diag;
}

/* ---------------- A7C_UI_SVC_HOOK v1 ---------------- */
static NhEntry *nh_lookup_svc(uint32_t index)
{
    if (!g_nh.ops || !g_nh.ops->current_owner)
        return 0;
    const void *owner = g_nh.ops->current_owner(g_nh.ops->ctx);
    if (!owner)
        return 0;
    for (uint32_t i = 0; i < NH_SLOTS; i++) {
        NhEntry *e = &g_nh.ent[i];
        if (e->used && e->owner == (const A7cUiModule *)owner &&
            e->index == index)
            return e;
    }
    return 0;
}

uint32_t a7c_ui_hook_svc_replay(uint32_t index)
{
    NhEntry *e = nh_lookup_svc(index);
    if (!e || !e->enabled || e->mode != A7C_NHOOK_MODE_REPLACE || !e->has_stub)
        return 0u;
    /* 回放桩是 Thumb 代码：函数指针低位置 1。 */
    return e->stub | 1u;
}

int32_t a7c_ui_hook_svc_enable(uint32_t index, uint32_t on)
{
    NhEntry *e = nh_lookup_svc(index);
    if (!e)
        return A7C_NHOOK_ERR_ARG;
    if (on) {
        if (e->enabled)
            return A7C_NHOOK_OK;
        uint8_t cur[16];
        if (nh_read_bytes(e->target, cur, e->orig_len) != A7C_NHOOK_OK ||
            !nh_bytes_eq(cur, e->orig, e->orig_len))
            return A7C_NHOOK_ERR_ORIG;
        int32_t rc = nh_write_bytes(e->target, e->patched, e->patched_len,
                                    nh_fallback_prot(e->mode));
        if (rc != A7C_NHOOK_OK)
            return rc;
        e->enabled = 1u;
        g_nh.diag.enable_ops++;
        return A7C_NHOOK_OK;
    }
    if (!e->enabled)
        return A7C_NHOOK_OK;
    uint8_t cur[16];
    if (nh_read_bytes(e->target, cur, e->patched_len) != A7C_NHOOK_OK ||
        !nh_bytes_eq(cur, e->patched, e->patched_len))
        return A7C_NHOOK_ERR_STATE;
    int32_t rc = nh_write_bytes(e->target, e->orig, e->patched_len,
                                nh_fallback_prot(e->mode));
    if (rc != A7C_NHOOK_OK)
        return rc;
    e->enabled = 0u;
    g_nh.diag.enable_ops++;
    return A7C_NHOOK_OK;
}

int32_t a7c_ui_hook_svc_state(uint32_t index)
{
    NhEntry *e = nh_lookup_svc(index);
    if (!e)
        return A7C_NHOOK_ERR_ARG;
    return e->enabled ? 1 : 0;
}
