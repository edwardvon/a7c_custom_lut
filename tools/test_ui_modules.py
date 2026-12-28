#!/usr/bin/env python3
"""Unit tests for tools/check_ui_modules.py (docs/40-UI与菜单/42 §3.3 offline gate)."""
from pathlib import Path
import sys
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import check_ui_modules as cm


ZVC_UI_H = """#pragma once
#include <stdint.h>
#define ZVC_UI_MAX_PANELS 32u
#define ZVC_UI_MAX_LABELS 48u
#define A7C_UI_MAX_MODULES 16u
#define ZVC_MOD_HUB_PANELS 8u
#define ZVC_MOD_HUB_LABELS 10u
#define ZVC_MOD_HUB_ROUTE 2u
extern const A7cUiModule *const __start_a7c_ui_modules[];
extern const A7cUiModule *const __stop_a7c_ui_modules[];
#define A7C_UI_MODULE_REGISTER(sym) \\
    const A7cUiModule *const a7c_ui_reg_##sym \\
        __attribute__((used, section("a7c_ui_modules"))) = &sym;
"""

A7C_UI_MOD_H = """#pragma once
#define A7C_UI_SVC_FS 0x0001u
#define A7C_UI_SVC_TIME 0x0002u
#define A7C_UI_SVC_IPC 0x0003u
#define A7C_UI_SVC_LOG 0x0004u
#define A7C_UI_SVC_SIZE 20u
"""

ZVC_LANG_H = """#pragma once
enum {
    ZVC_TXT_TITLE = 0,
    ZVC_TXT_ALPHA,
    ZVC_TXT_COUNT
};
"""


def mod_src(name, mod_id=None, route="0u", panels="10u", labels="10u",
            order="10", kind="(uint32_t)ZVC_UI_KIND_PAGE", extra_include="",
            register=True, body=""):
    mod_id = mod_id or name
    sym = "zvc_mod_" + name
    reg = f"\nA7C_UI_MODULE_REGISTER({sym});\n" if register else "\n"
    return f"""#include "../../ui_core/zvc_ui.h"
{extra_include}
#define A7C_{name.upper()}_PANELS {panels}
#define A7C_{name.upper()}_LABELS {labels}
{body}
const A7cUiModule {sym} = {{
    .struct_size = (uint32_t)sizeof(A7cUiModule),
    .id = "{mod_id}",
    .title = 1u,
    .route = {route},
    .kind = {kind},
    .panel_budget = (uint16_t)A7C_{name.upper()}_PANELS,
    .label_budget = (uint16_t)A7C_{name.upper()}_LABELS,
    .order = {order},
    .enter = {name}_enter,
    .action = {name}_action,
    .draw = {name}_draw,
    .leave = {name}_leave,
}};
{reg}"""


def base_sources():
    return {
        "src/zvc_lang.h": ZVC_LANG_H,
        "src/ui_core/zvc_ui.h": ZVC_UI_H,
        "src/ui_core/a7c_ui_mod.h": A7C_UI_MOD_H,
        "src/mods/alpha/ui_alpha.c": mod_src("alpha"),
    }


SVC_VALID_BODY = (
    "#define A7C_UI_MOD_SERVICES {{A7C_UI_SVC_FS, 1u}}\n"
    "static int probe(void) {\n"
    "    const A7cUiService *s = a7c_ui_service_get(A7C_UI_SVC_FS, 1u);\n"
    "    if (!s || s->version < 1u || s->reserved != 0u)\n"
    "        return 0;\n"
    "    if (s->size < (uint32_t)sizeof(A7cUiService))\n"
    "        return 0;\n"
    "    if (!s->vt)\n"
    "        return 0;\n"
    "    return s->vt ? 1 : 0;\n"
    "}\n"
)


class CheckUiModulesTest(unittest.TestCase):
    def test_repo_passes(self):
        sources = cm.collect_sources(cm.ROOT)
        self.assertEqual(cm.analyze(sources), [])
        self.assertEqual(cm.check(cm.ROOT), [])
        mods = [m for rel, text in sorted(sources.items())
                for m in __import__("re").findall(
                    r"A7C_UI_MODULE_REGISTER\s*\(\s*(zvc_mod_\w+)\s*\)",
                    cm.strip_comments(text))]
        self.assertEqual(sorted(mods),
                         ["zvc_mod_hub", "zvc_mod_lcd_cal",
                          "zvc_mod_lutmgr", "zvc_mod_lutsel", "zvc_mod_phonelink",
                          "zvc_mod_wifi_shell", "zvc_mod_wifi_shell_lite"])

    def test_valid_base(self):
        self.assertEqual(cm.analyze(base_sources()), [])

    def test_duplicate_id(self):
        sources = base_sources()
        sources["src/mods/beta/ui_beta.c"] = mod_src("beta", mod_id="alpha")
        errors = cm.analyze(sources)
        self.assertTrue(any("duplicate module id" in e for e in errors), errors)
        self.assertTrue(any("does not match id" in e for e in errors), errors)

    def test_duplicate_nonzero_route(self):
        sources = base_sources()
        sources["src/mods/alpha/ui_alpha.c"] = mod_src("alpha", route="5u")
        sources["src/mods/beta/ui_beta.c"] = mod_src("beta", route="5u")
        errors = cm.analyze(sources)
        self.assertTrue(any("duplicate non-zero route" in e for e in errors), errors)

    def test_multiple_zero_routes_allowed(self):
        sources = base_sources()
        sources["src/mods/beta/ui_beta.c"] = mod_src("beta")
        self.assertEqual(cm.analyze(sources), [])

    def test_budget_sum_over_limit(self):
        sources = base_sources()
        sources["src/mods/alpha/ui_alpha.c"] = mod_src("alpha", panels="30u")
        sources["src/mods/beta/ui_beta.c"] = mod_src("beta", panels="30u")
        errors = cm.analyze(sources)
        self.assertTrue(any("total panel budget" in e for e in errors), errors)

    def test_zero_budget_rejected(self):
        sources = base_sources()
        sources["src/mods/alpha/ui_alpha.c"] = mod_src("alpha", labels="0u")
        errors = cm.analyze(sources)
        self.assertTrue(any("label_budget" in e for e in errors), errors)

    def test_cmd_kind_minimal_descriptor_accepted(self):
        sources = base_sources()
        sources["src/mods/cmdtest/ui_cmdtest.c"] = """#include "../../ui_core/zvc_ui.h"

const A7cUiModule zvc_mod_cmdtest = {
    .struct_size = sizeof(A7cUiModule),
    .id = "cmdtest",
    .title = 1u,
    .route = 0u,
    .kind = (uint32_t)ZVC_UI_KIND_CMD,
    .order = 5,
};
A7C_UI_MODULE_REGISTER(zvc_mod_cmdtest);
"""
        self.assertEqual(cm.analyze(sources), [])

    def test_cmd_kind_budgets_limited_but_zero_ok(self):
        sources = base_sources()
        sources["src/mods/cmdtest/ui_cmdtest.c"] = """#include "../../ui_core/zvc_ui.h"

const A7cUiModule zvc_mod_cmdtest = {
    .struct_size = sizeof(A7cUiModule),
    .id = "cmdtest",
    .title = 1u,
    .route = 0u,
    .kind = (uint32_t)ZVC_UI_KIND_CMD,
    .panel_budget = 0u,
    .label_budget = 0u,
    .order = 5,
};
A7C_UI_MODULE_REGISTER(zvc_mod_cmdtest);
"""
        self.assertEqual(cm.analyze(sources), [])

    def test_bad_id_and_kind(self):
        sources = base_sources()
        sources["src/mods/alpha/ui_alpha.c"] = mod_src(
            "alpha", mod_id="Alpha-Too-Long-Name-X", kind="9")
        errors = cm.analyze(sources)
        self.assertTrue(any("invalid id" in e for e in errors), errors)
        self.assertTrue(any("kind 9" in e for e in errors), errors)

    def test_missing_registration(self):
        sources = base_sources()
        sources["src/mods/alpha/ui_alpha.c"] = mod_src("alpha", register=False)
        errors = cm.analyze(sources)
        self.assertTrue(any("not registered" in e for e in errors), errors)

    def test_cross_module_include(self):
        sources = base_sources()
        sources["src/mods/alpha/alpha_priv.h"] = "#pragma once\n"
        sources["src/mods/beta/ui_beta.c"] = mod_src(
            "beta", extra_include='#include "../alpha/alpha_priv.h"')
        errors = cm.analyze(sources)
        self.assertTrue(any("cross-module include" in e for e in errors), errors)

    def test_core_internal_include(self):
        sources = base_sources()
        sources["src/mods/alpha/ui_alpha.c"] = mod_src(
            "alpha", extra_include='#include "../../ui_core/ui_internal.h"')
        errors = cm.analyze(sources)
        self.assertTrue(any("core internal include" in e for e in errors), errors)

    def test_forbidden_redline_symbol(self):
        sources = base_sources()
        sources["src/mods/alpha/ui_alpha.c"] = mod_src(
            "alpha", body="static int leak(void) { return g_lv.armed; }")
        errors = cm.analyze(sources)
        self.assertTrue(any("forbidden symbol 'g_lv'" in e for e in errors), errors)

    def test_ui_header_module_macro_rejected(self):
        sources = base_sources()
        sources["src/ui_core/zvc_ui.h"] = ZVC_UI_H + "\n#define ZVC_MOD_ALPHA_PANELS 10u\n"
        errors = cm.analyze(sources)
        self.assertTrue(any("module-specific ZVC_MOD_" in e for e in errors), errors)

    def test_core_specific_descriptor_rejected(self):
        sources = base_sources()
        sources["src/ui_core/ui_core.c"] = "extern int x;\nvoid f(void){ (void)&zvc_mod_lut_manage; }\n"
        errors = cm.analyze(sources)
        self.assertTrue(any("specific module descriptor" in e for e in errors), errors)

    def test_service_deps_valid(self):
        sources = base_sources()
        sources["src/mods/alpha/ui_alpha.c"] = mod_src(
            "alpha", body=SVC_VALID_BODY)
        self.assertEqual(cm.analyze(sources), [])

    def test_service_get_without_deps_declaration(self):
        sources = base_sources()
        body = SVC_VALID_BODY.replace(
            "#define A7C_UI_MOD_SERVICES {{A7C_UI_SVC_FS, 1u}}\n", "")
        sources["src/mods/alpha/ui_alpha.c"] = mod_src("alpha", body=body)
        errors = cm.analyze(sources)
        self.assertTrue(
            any("without A7C_UI_MOD_SERVICES" in e for e in errors), errors)

    def test_service_get_must_be_assigned(self):
        sources = base_sources()
        body = (
            "#define A7C_UI_MOD_SERVICES {{A7C_UI_SVC_FS, 1u}}\n"
            "static int probe(void) {\n"
            "    return a7c_ui_service_get(A7C_UI_SVC_FS, 1u)->vt != 0;\n"
            "}\n"
        )
        sources["src/mods/alpha/ui_alpha.c"] = mod_src("alpha", body=body)
        errors = cm.analyze(sources)
        self.assertTrue(
            any("must be assigned to a variable" in e for e in errors), errors)

    def test_service_get_missing_null_check(self):
        sources = base_sources()
        body = (
            "#define A7C_UI_MOD_SERVICES {{A7C_UI_SVC_FS, 1u}}\n"
            "static int probe(void) {\n"
            "    const A7cUiService *s = "
            "a7c_ui_service_get(A7C_UI_SVC_FS, 1u);\n"
            "    return s->vt != 0;\n"
            "}\n"
        )
        sources["src/mods/alpha/ui_alpha.c"] = mod_src("alpha", body=body)
        errors = cm.analyze(sources)
        self.assertTrue(
            any("without NULL check" in e for e in errors), errors)

    def test_service_get_missing_version_size_check(self):
        sources = base_sources()
        body = (
            "#define A7C_UI_MOD_SERVICES {{A7C_UI_SVC_FS, 1u}}\n"
            "static int probe(void) {\n"
            "    const A7cUiService *s = "
            "a7c_ui_service_get(A7C_UI_SVC_FS, 1u);\n"
            "    if (!s) return 0;\n"
            "    return s->vt != 0;\n"
            "}\n"
        )
        sources["src/mods/alpha/ui_alpha.c"] = mod_src("alpha", body=body)
        errors = cm.analyze(sources)
        self.assertTrue(
            any("without version check" in e for e in errors), errors)
        self.assertTrue(
            any("without size check" in e for e in errors), errors)

    def test_service_used_but_not_declared(self):
        sources = base_sources()
        body = SVC_VALID_BODY + "static int ipc_id(void) { return A7C_UI_SVC_IPC; }\n"
        sources["src/mods/alpha/ui_alpha.c"] = mod_src("alpha", body=body)
        errors = cm.analyze(sources)
        self.assertTrue(
            any("A7C_UI_SVC_IPC used but not declared" in e for e in errors),
            errors)

    def test_service_requires_abi_v7(self):
        sources = base_sources()
        body = (
            "#define A7C_UI_MOD_REQUIRED_ABI 6u\n" + SVC_VALID_BODY)
        sources["src/mods/alpha/ui_alpha.c"] = mod_src("alpha", body=body)
        errors = cm.analyze(sources)
        self.assertTrue(
            any("A7C_UI_MOD_REQUIRED_ABI >= 7" in e for e in errors), errors)

    def test_bad_service_dep_declaration(self):
        sources = base_sources()
        body = SVC_VALID_BODY.replace(
            "{{A7C_UI_SVC_FS, 1u}}", "{{A7C_UI_SVC_FS, 0u}}")
        sources["src/mods/alpha/ui_alpha.c"] = mod_src("alpha", body=body)
        errors = cm.analyze(sources)
        self.assertTrue(any("version 0 invalid" in e for e in errors), errors)

    def test_direct_io_rejected(self):
        sources = base_sources()
        body = "static int leakio(void) { return open(\"/tmp/x\", 0); }\n"
        sources["src/mods/alpha/ui_alpha.c"] = mod_src("alpha", body=body)
        errors = cm.analyze(sources)
        self.assertTrue(
            any("direct I/O/syscall 'open('" in e for e in errors), errors)

    def test_service_member_read_allowed(self):
        sources = base_sources()
        body = (
            "struct vt { int (*read)(const char *, void *, unsigned); };\n"
            "static int rd(struct vt *fs) { return fs->read(\"x\", 0, 0); }\n"
        )
        sources["src/mods/alpha/ui_alpha.c"] = mod_src("alpha", body=body)
        self.assertEqual(cm.analyze(sources), [])


if __name__ == "__main__":
    unittest.main()
