/* 模块注册表：遍历链接段 a7c_ui_modules（由 A7C_UI_MODULE_REGISTER 填充），
 * 首次使用时惰性做运行时校验并建立运行时表；不设中心 switch 与手写模块表。
 * 动态装载模块经 zvc_ui_registry_add/remove 与静态模块共用同一张表与预算。 */
#include "ui_internal.h"
#include "../zvc_lang.h"

typedef struct {
    const A7cUiModule *mods[A7C_UI_MAX_MODULES];
    uint32_t count;
    uint32_t skipped;
    uint32_t ready;
    uint32_t panels;
    uint32_t labels;
} A7cUiRegistry;

static A7cUiRegistry g_reg;

static uint32_t reg_strlen(const char *s, uint32_t cap)
{
    uint32_t n = 0;
    while (n < cap && s[n])
        n++;
    return n;
}

static int reg_str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static int module_valid(const A7cUiModule *m)
{
    if (!m)
        return 0;
    if (m->struct_size != (uint32_t)sizeof(A7cUiModule))
        return 0;
    if (!m->id)
        return 0;
    uint32_t len = reg_strlen(m->id, 16u);
    if (len == 0u || len > 15u)
        return 0;
    if (!a7c_ui_title_valid(m->title))
        return 0;
    if (m->kind == (uint32_t)ZVC_UI_KIND_CMD) {
        /* 命令型模块由核心命令页渲染：无 enter/预算下限要求。 */
        if (m->panel_budget > ZVC_UI_MOD_PANELS_MAX ||
            m->label_budget > ZVC_UI_MOD_LABELS_MAX)
            return 0;
        return 1;
    }
    if (m->kind != (uint32_t)ZVC_UI_KIND_PAGE &&
        m->kind != (uint32_t)ZVC_UI_KIND_HUD)
        return 0;
    if (!m->enter)
        return 0;
    if (m->panel_budget == 0u || m->label_budget == 0u)
        return 0;
    if (m->panel_budget > ZVC_UI_MOD_PANELS_MAX ||
        m->label_budget > ZVC_UI_MOD_LABELS_MAX)
        return 0;
    return 1;
}

static int reg_dup(const A7cUiModule *m)
{
    for (uint32_t i = 0; i < g_reg.count; i++) {
        const A7cUiModule *o = g_reg.mods[i];
        if (reg_str_eq(o->id, m->id) ||
            (m->route != 0u && o->route == m->route))
            return 1;
    }
    return 0;
}

void a7c_ui_registry_init(void)
{
    a7c_ui_services_init();
    if (g_reg.ready)
        return;
    g_reg.count = 0;
    g_reg.skipped = 0;
    g_reg.panels = 0;
    g_reg.labels = 0;
    const A7cUiModule *const *p = __start_a7c_ui_modules;
    const A7cUiModule *const *end = __stop_a7c_ui_modules;
    if (!p || !end || p > end) {
        g_reg.ready = 1u;
        return;
    }
    while (p < end) {
        const A7cUiModule *m = *p++;
        if (!module_valid(m)) {
            g_reg.skipped++;
            continue;
        }
        if (g_reg.count >= A7C_UI_MAX_MODULES) {
            g_reg.skipped++;
            continue;
        }
        if (reg_dup(m)) {
            g_reg.skipped++;
            continue;
        }
        if (g_reg.panels + (uint32_t)m->panel_budget > ZVC_UI_MOD_PANELS_MAX ||
            g_reg.labels + (uint32_t)m->label_budget > ZVC_UI_MOD_LABELS_MAX) {
            g_reg.skipped++;
            continue;
        }
        g_reg.panels += (uint32_t)m->panel_budget;
        g_reg.labels += (uint32_t)m->label_budget;
        g_reg.mods[g_reg.count++] = m;
    }
    g_reg.ready = 1u;
}

int32_t zvc_ui_registry_add(const A7cUiModule *m)
{
    a7c_ui_registry_init();
    if (!module_valid(m))
        return (int32_t)A7C_MOD_FAIL_DESC;
    if (g_reg.count >= A7C_UI_MAX_MODULES)
        return (int32_t)A7C_MOD_FAIL_NOMEM;
    if (reg_dup(m))
        return (int32_t)A7C_MOD_FAIL_DUP;
    if (g_reg.panels + (uint32_t)m->panel_budget > ZVC_UI_MOD_PANELS_MAX ||
        g_reg.labels + (uint32_t)m->label_budget > ZVC_UI_MOD_LABELS_MAX)
        return (int32_t)A7C_MOD_FAIL_NOMEM;
    g_reg.panels += (uint32_t)m->panel_budget;
    g_reg.labels += (uint32_t)m->label_budget;
    g_reg.mods[g_reg.count++] = m;
    return 0;
}

void zvc_ui_registry_remove(const A7cUiModule *m)
{
    if (!m)
        return;
    a7c_ui_registry_init();
    for (uint32_t i = 0; i < g_reg.count; i++) {
        if (g_reg.mods[i] != m)
            continue;
        g_reg.panels -= (uint32_t)m->panel_budget;
        g_reg.labels -= (uint32_t)m->label_budget;
        for (uint32_t j = i + 1u; j < g_reg.count; j++)
            g_reg.mods[j - 1u] = g_reg.mods[j];
        g_reg.count--;
        g_reg.mods[g_reg.count] = 0;
        return;
    }
}

uint32_t zvc_ui_module_count(void)
{
    a7c_ui_registry_init();
    return g_reg.count;
}

const A7cUiModule *zvc_ui_module_at(uint32_t i)
{
    a7c_ui_registry_init();
    return i < g_reg.count ? g_reg.mods[i] : 0;
}

const A7cUiModule *zvc_ui_find_route(uint32_t route)
{
    if (!route)
        return 0;
    a7c_ui_registry_init();
    for (uint32_t i = 0; i < g_reg.count; i++) {
        const A7cUiModule *m = g_reg.mods[i];
        if (m->route == route)
            return m;
    }
    return 0;
}

const A7cUiModule *zvc_ui_find_id(const char *id)
{
    if (!id)
        return 0;
    a7c_ui_registry_init();
    for (uint32_t i = 0; i < g_reg.count; i++) {
        const A7cUiModule *m = g_reg.mods[i];
        if (reg_str_eq(m->id, id))
            return m;
    }
    return 0;
}
