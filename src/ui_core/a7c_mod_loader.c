/* 自绘模块动态装载器实现（平台无关部分，docs/40-UI与菜单/42 §6）。 */
#include "a7c_mod_loader.h"

#define A7C_MOD_MAX_SKIP 16u

typedef struct A7cModRt {
    const A7cUiModule *mod;
    uint8_t *img;
    uint32_t span;
    uint32_t quota;
    char id[A7C_MOD_ID_MAX];
} A7cModRt;

static struct {
    const A7cModOps *ops;
    uint32_t scan_state; /* 0 idle / 1 scanning / 2 done */
    uint32_t unload_busy;
    uint32_t loaded;
    uint32_t span_total;
    uint32_t arena_total;
    uint32_t list_sig[2];
    uint32_t list_ready[2];
    A7cModRt rt[A7C_MOD_MAX_LOADED];
    char skip[A7C_MOD_MAX_SKIP][A7C_MOD_ID_MAX];
    uint32_t skip_n;
    A7cModDiag diag;
} g_ml;

static int ml_streq(const char *a, const char *b)
{
    if (!a || !b)
        return 0;
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static void ml_strcpy(char *dst, const char *src, uint32_t cap)
{
    uint32_t i = 0;
    if (!dst || !cap)
        return;
    if (src) {
        while (i + 1u < cap && src[i]) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = 0;
}

static void ml_zero(void *p, uint32_t n)
{
    uint8_t *b = (uint8_t *)p;
    for (uint32_t i = 0; i < n; i++)
        b[i] = 0;
}

static void fail_record(uint32_t reason, const char *id)
{
    if (reason < A7C_MOD_FAIL_COUNT)
        g_ml.diag.rejects[reason]++;
    g_ml.diag.last_fail_reason = reason;
    ml_strcpy(g_ml.diag.last_fail_name, id ? id : "", A7C_MOD_ID_MAX);
}

static int loaded_has(const char *id)
{
    for (uint32_t i = 0; i < g_ml.loaded; i++)
        if (ml_streq(g_ml.rt[i].id, id))
            return 1;
    return 0;
}

#define ML_PF_X 1u
#define ML_PF_W 2u

/* 按 PT_LOAD 段权限生成逐页权限表并交给平台 op；未覆盖的填充页只读。
 * 无 protect_image op（主机假 ops）时跳过。返回 1=成功/可继续，0=失败。 */
static int image_apply_protect(const A7cModPlan *plan, uint8_t *img)
{
    const A7cModOps *ops = g_ml.ops;
    if (!ops || !ops->protect_image)
        return 1;
    uint32_t pages = plan->span >> 12;
    if (pages == 0u || pages > (A7C_MOD_MAX_SPAN >> 12))
        return 0;
    uint8_t prots[A7C_MOD_MAX_SPAN >> 12];
    for (uint32_t i = 0; i < pages; i++)
        prots[i] = 1u;
    for (uint32_t i = 0; i < plan->seg_count; i++) {
        const A7cModSeg *s = &plan->segs[i];
        uint8_t sp = 1u;
        if (s->flags & ML_PF_X)
            sp |= 4u;
        if (s->flags & ML_PF_W)
            sp |= 2u;
        uint32_t p0 = s->vaddr >> 12;
        uint32_t p1 = (s->vaddr + s->memsz + 0xfffu) >> 12;
        if (p1 > pages)
            p1 = pages;
        for (uint32_t p = p0; p < p1; p++)
            prots[p] |= sp;
    }
    return ops->protect_image(ops->ctx, img, plan->span, prots, pages) == 0
               ? 1 : 0;
}

/* 目录列表指纹（id+size）：用于检测 SD 卡热插拔/文件变更，避免重复读取。 */
static uint32_t list_sig_of(const A7cModFileEnt *ents, int32_t n)
{
    uint32_t h = 2166136261u;
    h = (h ^ (uint32_t)n) * 16777619u;
    for (int32_t i = 0; i < n; i++) {
        const unsigned char *p = (const unsigned char *)ents[i].id;
        while (*p) {
            h = (h ^ (uint32_t)*p++) * 16777619u;
        }
        h = (h ^ ents[i].size) * 16777619u;
        h = (h ^ 0xFFu) * 16777619u;
    }
    return h;
}

static int skip_has(const char *id)
{
    for (uint32_t i = 0; i < g_ml.skip_n; i++)
        if (ml_streq(g_ml.skip[i], id))
            return 1;
    return 0;
}

static void skip_add(const char *id)
{
    if (skip_has(id))
        return;
    if (g_ml.skip_n >= A7C_MOD_MAX_SKIP) {
        /* 满：丢弃最旧一条，保证最近卸载的仍会被跳过 */
        for (uint32_t i = 1; i < g_ml.skip_n; i++)
            ml_strcpy(g_ml.skip[i - 1u], g_ml.skip[i], A7C_MOD_ID_MAX);
        g_ml.skip_n--;
    }
    ml_strcpy(g_ml.skip[g_ml.skip_n++], id, A7C_MOD_ID_MAX);
}

static void sync_diag(void)
{
    g_ml.diag.loaded = g_ml.loaded;
    g_ml.diag.image_span_total = g_ml.span_total;
    g_ml.diag.arena_quota_total = g_ml.arena_total;
}

void a7c_mod_loader_set_ops(const A7cModOps *ops)
{
    g_ml.ops = ops;
}

void a7c_mod_loader_reset(void)
{
    g_ml.scan_state = 0;
    g_ml.unload_busy = 0;
    g_ml.loaded = 0;
    g_ml.span_total = 0;
    g_ml.arena_total = 0;
    g_ml.list_sig[0] = 0;
    g_ml.list_sig[1] = 0;
    g_ml.list_ready[0] = 0;
    g_ml.list_ready[1] = 0;
    g_ml.skip_n = 0;
    ml_zero(g_ml.rt, (uint32_t)sizeof(g_ml.rt));
    ml_zero(g_ml.skip, (uint32_t)sizeof(g_ml.skip));
    ml_zero(&g_ml.diag, (uint32_t)sizeof(g_ml.diag));
}

static uint32_t ensure_scan(uint32_t boot_only)
{
    uint32_t slot = boot_only ? 1u : 0u;
    if (g_ml.scan_state == 1u)
        return 0; /* 重入保护 */
    const A7cModOps *ops = g_ml.ops;
    if (!ops || !ops->list_mods || !ops->read_mod || !ops->map_tmp) {
        fail_record(A7C_MOD_FAIL_NOTMOUNT, "");
        return A7C_MOD_FAIL_NOTMOUNT;
    }
    g_ml.scan_state = 1u;
    uint32_t scan_rc = 0u;

    A7cModFileEnt ents[A7C_MOD_SCAN_LIMIT];
    int32_t n = ops->list_mods(ops->ctx, ents, A7C_MOD_SCAN_LIMIT);
    if (n < 0) {
        g_ml.scan_state = 0u;
        uint32_t r = (n == -2) ? A7C_MOD_FAIL_LIST : A7C_MOD_FAIL_NOTMOUNT;
        fail_record(r, "");
        return r;
    }
    if (n > (int32_t)A7C_MOD_SCAN_LIMIT)
        n = (int32_t)A7C_MOD_SCAN_LIMIT;
    uint32_t sig = list_sig_of(ents, n) ^ (boot_only ? 0x9E3779B9u : 0u);
    if (g_ml.list_ready[slot] && sig == g_ml.list_sig[slot]) {
        g_ml.scan_state = 2u;
        return 0;
    }

    uint32_t tmp_size = (A7C_MOD_MAX_FILE + 0xfffu) & ~0xfffu;
    uint8_t *tmp = 0;
    for (int32_t i = 0; i < n; i++) {
        const char *id = ents[i].id;
        if (!id[0] || skip_has(id) || loaded_has(id))
            continue;
        if (ents[i].size <= A7C_MOD_HDR_SIZE || ents[i].size > A7C_MOD_MAX_FILE) {
            fail_record(A7C_MOD_FAIL_TOOBIG, id);
            continue;
        }
        if (!tmp) {
            tmp = ops->map_tmp(ops->ctx, tmp_size);
            if (!tmp) {
                fail_record(A7C_MOD_FAIL_NOMEM, id);
                scan_rc = A7C_MOD_FAIL_NOMEM;
                break;
            }
        }
        int32_t len = ops->read_mod(ops->ctx, id, tmp, A7C_MOD_MAX_FILE);
        if (len < 0 || (uint32_t)len > A7C_MOD_MAX_FILE) {
            fail_record(A7C_MOD_FAIL_READ, id);
            continue;
        }
        A7cModPlan plan;
        ml_zero(&plan, (uint32_t)sizeof(plan));
        uint32_t prc = a7c_mod_parse_file(tmp, (uint32_t)len, &plan);
        if (prc != A7C_MOD_OK) {
            fail_record(prc, id);
            continue;
        }
        if (boot_only && !(plan.flags & A7C_MOD_FLAG_BOOT))
            continue; /* 有条件 B：开机只装载声明 boot 的模块 */
        uint32_t quota = (plan.ram_budget + 0xfffu) & ~0xfffu;
        if (g_ml.loaded >= A7C_MOD_MAX_LOADED ||
            g_ml.span_total + plan.span > A7C_MOD_TOTAL_SPAN ||
            g_ml.arena_total + quota > A7C_MOD_TOTAL_ARENA) {
            fail_record(A7C_MOD_FAIL_NOMEM, id);
            continue;
        }
        if (!ops->map_image || !ops->call_entry) {
            fail_record(A7C_MOD_FAIL_NOMEM, id);
            continue;
        }
        uint8_t *img = ops->map_image(ops->ctx, plan.span);
        if (!img) {
            fail_record(A7C_MOD_FAIL_NOMEM, id);
            continue;
        }
        uint32_t base = ops->image_base ? ops->image_base(ops->ctx, img)
                                        : (uint32_t)(uintptr_t)img;
        a7c_mod_build_image(tmp, &plan, img, base);
        if (ops->flush_image)
            ops->flush_image(ops->ctx, img, plan.span);
        if (!image_apply_protect(&plan, img)) {
            fail_record(A7C_MOD_FAIL_NOMEM, id);
            if (ops->unmap_image)
                ops->unmap_image(ops->ctx, img, plan.span);
            continue;
        }

        const void *token = (const void *)img;
        if (ops->owner_begin)
            ops->owner_begin(ops->ctx, token, plan.ram_budget);
        const A7cUiModule *m =
            ops->call_entry(ops->ctx, img, base, plan.entry_vaddr, plan.host_abi);
        int32_t add_rc;
        int added = 0;     /* 后续步骤仍可继续 */
        int was_added = 0; /* mod_add 已成功（失败时需移除注册） */
        if (!m) {
            add_rc = A7C_MOD_FAIL_REJECTED;
            if (ops->owner_rollback)
                ops->owner_rollback(ops->ctx, token);
        } else {
            add_rc = ops->mod_add
                         ? ops->mod_add(ops->ctx, token, m, plan.ram_budget, id)
                         : A7C_MOD_FAIL_DESC;
            if (add_rc != 0) {
                if (ops->owner_rollback)
                    ops->owner_rollback(ops->ctx, token);
            } else {
                added = 1;
                was_added = 1;
            }
        }
        /* 声明式原生钩子：mod_add 之后、call_init 之前整表安装。 */
        if (added && plan.hooks_vaddr && plan.hooks_count) {
            if (!ops->mod_hooks) {
                add_rc = A7C_MOD_FAIL_HOOK;
                added = 0;
            } else {
                const A7cNativeHookDef *hdef =
                    (const A7cNativeHookDef *)(img + plan.hooks_vaddr);
                if (ops->mod_hooks(ops->ctx, token, m, hdef, base,
                                   plan.span) != 0) {
                    add_rc = A7C_MOD_FAIL_HOOK;
                    added = 0;
                }
            }
        }
        if (added && plan.init_vaddr && ops->call_init) {
            /* init 返回负值视为模块初始化失败：按装载失败整体回滚（不让半初始化
             * 模块驻留注册表/钩子表）。 */
            int32_t irc = ops->call_init(ops->ctx, img, base, plan.init_vaddr,
                                         plan.host_abi);
            if (irc < 0) {
                add_rc = A7C_MOD_FAIL_REJECTED;
                added = 0;
            }
        }
        /* 声明式命令模块：call_init 之后注册（动态文案已可用）。 */
        if (added && plan.cmds_vaddr && plan.cmds_count) {
            if (!ops->mod_cmds) {
                add_rc = A7C_MOD_FAIL_CMD;
                added = 0;
            } else {
                const A7cCmdDef *cdef =
                    (const A7cCmdDef *)(img + plan.cmds_vaddr);
                if (ops->mod_cmds(ops->ctx, m, cdef, base, plan.span) != 0) {
                    add_rc = A7C_MOD_FAIL_CMD;
                    added = 0;
                }
            }
        }
        if (was_added && !added) {
            /* 已加入注册表但后续步骤失败：撤销钩子/命令定义并移除注册。 */
            if (ops->mod_hooks_remove)
                ops->mod_hooks_remove(ops->ctx, m);
            if (ops->mod_cmds_remove)
                ops->mod_cmds_remove(ops->ctx, m);
            if (ops->mod_remove)
                ops->mod_remove(ops->ctx, m);
        }
        if (ops->owner_end)
            ops->owner_end(ops->ctx);
        if (!added) {
            if (ops->unmap_image)
                ops->unmap_image(ops->ctx, img, plan.span);
            fail_record((uint32_t)add_rc, id);
            continue;
        }
        if (plan.page7_vaddr && ops->mod_page7) {
            const A7cPage7Def *def =
                (const A7cPage7Def *)(uintptr_t)(base + plan.page7_vaddr);
            ops->mod_page7(ops->ctx, m, def);
        }
        A7cModRt *e = &g_ml.rt[g_ml.loaded++];
        e->mod = m;
        e->img = img;
        e->span = plan.span;
        e->quota = quota;
        ml_strcpy(e->id, id, A7C_MOD_ID_MAX);
        g_ml.span_total += plan.span;
        g_ml.arena_total += quota;
        sync_diag();
    }
    if (tmp && ops->unmap_tmp)
        ops->unmap_tmp(ops->ctx, tmp, tmp_size);
    if (scan_rc == 0u) {
        g_ml.list_sig[slot] = sig;
        g_ml.list_ready[slot] = 1u;
        g_ml.scan_state = 2u;
    } else {
        /* 暂存映射失败属本次扫描中止：不缓存指纹，下次查询重试。 */
        g_ml.scan_state = 0u;
    }
    sync_diag();
    return scan_rc;
}

uint32_t a7c_ui_modules_ensure_boot(void)
{
    return ensure_scan(1u);
}

uint32_t a7c_ui_modules_ensure_loaded(void)
{
    return ensure_scan(0u);
}

uint32_t a7c_mod_unload(const char *id)
{
    if (!id || !id[0])
        return 1;
    if (g_ml.scan_state == 1u || g_ml.unload_busy)
        return 1;
    uint32_t idx = A7C_MOD_MAX_LOADED;
    for (uint32_t i = 0; i < g_ml.loaded; i++) {
        if (ml_streq(g_ml.rt[i].id, id)) {
            idx = i;
            break;
        }
    }
    if (idx == A7C_MOD_MAX_LOADED)
        return 0; /* 幂等：不存在即成功 */
    const A7cModOps *ops = g_ml.ops;
    if (ops && ops->mod_busy && ops->mod_busy(ops->ctx, g_ml.rt[idx].mod))
        return 1;
    g_ml.unload_busy = 1u;
    if (ops && ops->mod_hooks_remove)
        ops->mod_hooks_remove(ops->ctx, g_ml.rt[idx].mod);
    if (ops && ops->mod_cmds_remove)
        ops->mod_cmds_remove(ops->ctx, g_ml.rt[idx].mod);
    if (ops && ops->mod_remove)
        ops->mod_remove(ops->ctx, g_ml.rt[idx].mod);
    if (ops && ops->unmap_image && g_ml.rt[idx].img)
        ops->unmap_image(ops->ctx, g_ml.rt[idx].img, g_ml.rt[idx].span);
    g_ml.span_total -= g_ml.rt[idx].span;
    g_ml.arena_total -= g_ml.rt[idx].quota;
    for (uint32_t i = idx; i + 1u < g_ml.loaded; i++)
        g_ml.rt[i] = g_ml.rt[i + 1u];
    g_ml.loaded--;
    ml_zero(&g_ml.rt[g_ml.loaded], (uint32_t)sizeof(g_ml.rt[0]));
    skip_add(id);
    sync_diag();
    g_ml.unload_busy = 0u;
    return 0;
}

const A7cModDiag *a7c_mod_diag(void)
{
    return &g_ml.diag;
}

uint32_t a7c_mod_loaded_count(void)
{
    return g_ml.loaded;
}

const A7cUiModule *a7c_mod_loaded_at(uint32_t i)
{
    return i < g_ml.loaded ? g_ml.rt[i].mod : 0;
}
