#!/usr/bin/env python3
"""离线校验自绘模块的注册、预算与依赖隔离（docs/40-UI与菜单/42 §3.1 / §3.3 / §8.7）。

检查项：
  1. 每个 const A7cUiModule zvc_mod_<id> 恰有一处 A7C_UI_MODULE_REGISTER(<sym>)
  2. id/非 0 route 唯一、id 命名与长度、struct_size=44、kind/enter/预算/order 合法
  3. 模块预算合计不超过 ZVC_UI_MAX_PANELS / ZVC_UI_MAX_LABELS，模块数 <= 16
  4. src/mods/*/ 只允许 include 本模块目录、核心公共头（zvc_ui.h /
     zvc_ui_widget.h / a7c_ui_mod.h 及显式共享头），禁止跨模块与核心内部头
  5. 模块源码禁止红线符号（g_lv/g_ui/zvc_ui_binding/__aeabi_/malloc/mmap/dlopen）
  6. zvc_ui.h 不得回写模块专属宏；核心文件不得出现具体模块符号（hub/adapter 除外）
  7. v7 Phase 4：服务依赖声明 A7C_UI_MOD_SERVICES 与源码使用一致；使用 v7 服务
     须声明视图 ABI >= 7；a7c_ui_service_get 结果必须赋值并在解引用前判 NULL，
     访问 ->vt 前判 version/size；禁止绕过通用服务直接做文件/网络/裸 syscall

用法：python tools/check_ui_modules.py
"""
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent

UI_CORE = "src/ui_core"
UI_MODULES = "src/mods"
# C-2 后核心不再有模块过渡适配壳；保留空集合以便后续需要时显式登记。
CORE_ADAPTERS = set()
CORE_PUBLIC_HEADERS = {"zvc_ui.h", "zvc_ui_widget.h", "zvc_ui_theme.h", "a7c_ui_mod.h"}
# 模块当前依赖的共享头（阶段 C 打包进模块目录后应移出白名单）。
SHARED_MODULE_HEADERS = {
    "src/zvc_lang.h",
    # 遗留 6 B ZvcLookAdjust 中性 ABI 头（a7c_ui_mod.h 旧 v2-v4 A7cLutSlot 布局用）
    "src/zvc_look_adjust.h",
    # LUT 持久化 ABI 头（LUTSEL 读写 a7c.cfg）
    "src/zvc_cfg.h",
    # LUT 模块使用的 FL4 控制 ABI 头（dyn_look.h；不再由 a7c_ui_mod.h 引入）
    "src/fl4_kmod/dyn_look.h",
}
ALLOWED_ANGLE_HEADERS = {"stdint.h", "stddef.h", "stdbool.h", "stdarg.h", "limits.h"}

MAX_MODULES = 16
MAX_PANELS = 48
MAX_LABELS = 96
STRUCT_SIZE = 44
ID_RE = re.compile(r"^[a-z][a-z0-9_]*$")
FORBIDDEN_MODULE_TOKENS = (
    "__aeabi_", "malloc", "free", "mmap", "munmap", "dlopen",
    "g_lv", "g_ui", "zvc_ui_binding",
    # v7 红线：不得绕过通用服务做线程/睡眠/网络直连（lcd_cal 既有硬件直连不在此列）
    "sleep", "usleep", "nanosleep", "pthread_create", "socket", "connect",
    "syscall",
    # 已废弃的业务服务组 v2（v7 宿主字段为 NULL；新模块禁止引用）
    "a7c_ui_lv_", "a7c_ui_pack_",
)


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def strip_strings(text: str) -> str:
    return re.sub(r'"(?:\\.|[^"\\])*"', '""', text)


# v7 Phase 4：服务依赖声明、缺服务未判 NULL 静态检查、绕过服务直接 I/O。
SVC_DEP_MACRO = "A7C_UI_MOD_SERVICES"
SVC_ID_PREFIX = "A7C_UI_SVC_"
SVC_ID_EXCLUDE = {"A7C_UI_SVC_SIZE"}
SVC_DEP_ENTRY_RE = re.compile(r"\{\s*([^{},]+?)\s*,\s*([^{},]+?)\s*\}")
SVC_GET_RE = re.compile(r"\ba7c_ui_service_get\s*\(")
SVC_ASM_RE = re.compile(r"\bsvc\s+0\b")
# 既有模块（v7 之前批准）的硬件/原生视图直连例外；新模块不得新增。
RAW_SVC_ALLOWED = {
    "src/mods/lcd_cal/lcd_hud.c",
}
NR_SYS_RE = re.compile(r"\b__NR_[A-Z0-9_]+\b")
# 排除 `fs->read(` / `p.read(` 这类合法服务函数成员调用。
DIRECT_IO_RE = re.compile(
    r"(?<![A-Za-z0-9_.>])\b(open|openat|creat|read|write|close|ioctl|lseek|"
    r"getdents|getdents64|fork|vfork|execve|execvp|popen|fopen|fread|fwrite|"
    r"fclose|unlink|rename|mkdir|rmdir|stat|lstat|fstat)\s*\("
)


def _strip_service_dep_defs(code: str) -> str:
    return re.sub(
        r"^\s*#\s*define\s+" + SVC_DEP_MACRO + r"\s+.*$", "", code, flags=re.M)


def _brace_spans(code: str):
    spans = []
    stack = []
    for i, ch in enumerate(code):
        if ch == "{":
            stack.append(i)
        elif ch == "}" and stack:
            spans.append((stack.pop(), i))
    return spans


def _enclosing_span(spans, pos):
    best = None
    for o, c in spans:
        if o < pos < c and (best is None or o > best[0]):
            best = (o, c)
    return best


def _parse_service_deps(rel, text, env, errors):
    clean = strip_comments(text)
    found = None
    pat = re.compile(
        r"^\s*#\s*define\s+" + SVC_DEP_MACRO + r"\s+(.+)$", flags=re.M)
    for m in pat.finditer(clean):
        raw = m.group(1).strip()
        if raw.endswith("\\"):
            errors.append(f"{rel}: {SVC_DEP_MACRO} must be single-line")
            continue
        deps = {}
        for em in SVC_DEP_ENTRY_RE.finditer(raw):
            id_expr, ver_expr = em.group(1).strip(), em.group(2).strip()
            try:
                sid = env.eval(id_expr)
                ver = env.eval(ver_expr)
            except (ValueError, SyntaxError) as exc:
                errors.append(
                    f"{rel}: bad {SVC_DEP_MACRO} entry "
                    f"'{{{id_expr}, {ver_expr}}}': {exc}")
                continue
            if ver < 1:
                errors.append(
                    f"{rel}: {SVC_DEP_MACRO} service {id_expr} "
                    f"version {ver} invalid")
                continue
            if sid in deps and deps[sid] != ver:
                errors.append(
                    f"{rel}: conflicting versions for service id {sid:#06x}")
                continue
            deps[sid] = ver
        leftover = SVC_DEP_ENTRY_RE.sub("", raw)
        leftover = re.sub(r"[\s{},]", "", leftover)
        if leftover:
            errors.append(f"{rel}: malformed {SVC_DEP_MACRO} initializer")
            continue
        if found is not None and found != deps:
            errors.append(f"{rel}: conflicting {SVC_DEP_MACRO} declarations")
            continue
        found = deps
    return found


def _check_service_get_calls(rel, code, env):
    """检查 a7c_ui_service_get：赋值保存、判 NULL、访问 ->vt 前判 version/size。"""
    errs = []
    spans = _brace_spans(code)
    for m in SVC_GET_RE.finditer(code):
        call_start = m.start()
        open_paren = code.find("(", call_start)
        depth = 0
        close_paren = -1
        j = open_paren
        while j < len(code):
            if code[j] == "(":
                depth += 1
            elif code[j] == ")":
                depth -= 1
                if depth == 0:
                    close_paren = j
                    break
            j += 1
        if close_paren < 0:
            errs.append(f"{rel}: unterminated a7c_ui_service_get call")
            continue
        arg_text = code[open_paren + 1:close_paren]
        args = []
        d = 0
        cur = 0
        for k, ch in enumerate(arg_text):
            if ch in "([{":
                d += 1
            elif ch in ")]}":
                d -= 1
            elif ch == "," and d == 0:
                args.append(arg_text[cur:k].strip())
                cur = k + 1
        args.append(arg_text[cur:].strip())
        if len(args) != 2:
            errs.append(
                f"{rel}: a7c_ui_service_get expects (id, min_version)")
        else:
            try:
                ver = env.eval(args[1])
                if ver < 1:
                    raise ValueError("version < 1")
            except (ValueError, SyntaxError) as exc:
                errs.append(
                    f"{rel}: a7c_ui_service_get min_version must be a "
                    f"constant >= 1: {exc}")
        stmt_start = max(
            code.rfind(";", 0, call_start),
            code.rfind("{", 0, call_start),
            code.rfind("}", 0, call_start),
        ) + 1
        prefix = code[stmt_start:call_start]
        am = re.search(r"([A-Za-z_]\w*)\s*=\s*\(?\s*$", prefix)
        if not am:
            errs.append(
                f"{rel}: a7c_ui_service_get result must be assigned to a "
                "variable and NULL-checked before use")
            continue
        var = am.group(1)
        inline_guard = bool(re.search(
            r"if\s*\(\s*!\s*\(?\s*" + re.escape(var) + r"\s*=\s*$", prefix))
        span = _enclosing_span(spans, call_start)
        f_start, f_end = span if span else (0, len(code))
        body = code[f_start:f_end + 1]
        rel_call = call_start - f_start
        tail = body[rel_call:]
        guard_pats = [
            r"!\s*" + re.escape(var) + r"\b",
            r"\b" + re.escape(var) + r"\s*==\s*(?:0|NULL)\b",
            r"\b" + re.escape(var) + r"\s*!=\s*(?:0|NULL)\b",
            r"\b" + re.escape(var) + r"\s*\?",
            r"if\s*\(\s*" + re.escape(var) + r"\s*\)",
        ]
        guard_pos = 0 if inline_guard else None
        for gp in guard_pats:
            gm = re.search(gp, tail)
            if gm and (guard_pos is None or gm.start() < guard_pos):
                guard_pos = gm.start()
        deref = re.search(r"\b" + re.escape(var) + r"\s*(?:->|\.)", tail)
        if deref:
            deref_pos = deref.start()
            if guard_pos is None or guard_pos > deref_pos:
                errs.append(
                    f"{rel}: a7c_ui_service_get result '{var}' dereferenced "
                    "without NULL check")
            vt = re.search(
                r"\b" + re.escape(var) + r"\s*->\s*vt\b", tail)
            if vt:
                head = tail[:vt.start()]
                if not re.search(
                        r"\b" + re.escape(var) + r"\s*->\s*version\b", head):
                    errs.append(
                        f"{rel}: service '{var}' ->vt accessed without "
                        "version check")
                if not re.search(
                        r"\b" + re.escape(var) + r"\s*->\s*size\b", head):
                    errs.append(
                        f"{rel}: service '{var}' ->vt accessed without "
                        "size check")
    return errs


class ConstEnv:
    def __init__(self):
        self.macros = {
            "ZVC_UI_KIND_PAGE": "1",
            "ZVC_UI_KIND_HUD": "2",
            "ZVC_UI_KIND_CMD": "3",
            "ZVC_TXT_COUNT": "65",
        }

    def add_defines(self, text: str):
        for m in re.finditer(
                r"^\s*#define\s+([A-Za-z_]\w*)\s+(.+)$", text, flags=re.M):
            self.macros[m.group(1)] = m.group(2).strip()

    def add_enums(self, text: str):
        for m in re.finditer(r"enum\s*\{(.*?)\}", text, flags=re.S):
            cur = 0
            for item in strip_comments(m.group(1)).split(","):
                item = item.strip()
                if not item:
                    continue
                if "=" in item:
                    name, expr = item.split("=", 1)
                    name = name.strip()
                    try:
                        cur = self.eval(expr)
                    except (ValueError, SyntaxError):
                        continue
                else:
                    name = item.split()[0]
                if re.match(r"^[A-Za-z_]\w*$", name):
                    self.macros[name] = str(cur)
                    cur += 1

    def eval(self, expr: str, depth: int = 0) -> int:
        if depth > 24:
            raise ValueError(f"macro recursion too deep: {expr}")
        s = expr.strip()
        s = re.sub(r"sizeof\s*\(\s*A7cUiModule\s*\)", str(STRUCT_SIZE), s)
        s = re.sub(
            r"\(\s*(?:u?int(?:8|16|32|64)_t|int|unsigned|s?32|u?32|s?16|u?16)\s*\)",
            "", s)
        suffix_re = re.compile(r"\b(0[xX][0-9a-fA-F]+|\d+)[uUlL]+\b")
        s = suffix_re.sub(r"\1", s)

        def subst(m):
            name = m.group(0)
            if name not in self.macros:
                raise ValueError(f"unresolved identifier: {name}")
            return f"({self.eval(self.macros[name], depth + 1)})"

        s = re.sub(r"\b[A-Za-z_]\w*\b", subst, s)
        if not re.match(r"^[0-9a-fA-FxX+\-*/%()<>|&~^ \t]+$", s):
            raise ValueError(f"unsupported expression: {expr}")
        val = eval(s, {"__builtins__": {}}, {})
        if not isinstance(val, int):
            raise ValueError(f"non-integer expression: {expr}")
        return val


def _parse_descriptor_fields(body: str):
    fields = {}
    for m in re.finditer(r"\.([A-Za-z_]\w*)\s*=\s*([^,\n]+?)\s*(?:,|$|\})",
                         body, flags=re.M):
        fields[m.group(1)] = m.group(2).strip()
    return fields


def _iter_sources(sources: dict):
    """按稳定顺序遍历源码 dict（relpath -> text）。"""
    for rel in sorted(sources):
        yield rel, sources[rel]


def analyze(sources: dict):
    """纯函数分析：sources 为 {相对路径: 源码文本}，返回错误列表。"""
    errors = []
    env = ConstEnv()
    for rel, text in _iter_sources(sources):
        env.add_defines(strip_comments(text))
        if rel.endswith("zvc_lang.h"):
            env.add_enums(strip_comments(text))

    # 通用服务 ID 表（a7c_ui_mod.h 的 A7C_UI_SVC_* 宏）。
    svc_ids = {}
    for name in sorted(env.macros):
        if not name.startswith(SVC_ID_PREFIX) or name in SVC_ID_EXCLUDE:
            continue
        try:
            svc_ids[name] = env.eval(name)
        except (ValueError, SyntaxError):
            continue

    descriptors = []
    registrations = []
    for rel, text in _iter_sources(sources):
        clean = strip_comments(text)
        for m in re.finditer(
                r"\bconst\s+A7cUiModule\s+([A-Za-z_]\w*)\s*=\s*\{(.*?)\};",
                clean, flags=re.S):
            descriptors.append((rel, m.group(1), _parse_descriptor_fields(m.group(2))))
        for m in re.finditer(
                r"\bA7C_UI_MODULE_REGISTER\s*\(\s*([A-Za-z_]\w*)\s*\)\s*;", clean):
            registrations.append((rel, m.group(1)))
        # 段声明存在性：可注册宏必须带 used + section("a7c_ui_modules")。
        if rel == "src/ui_core/zvc_ui.h":
            if 'section("a7c_ui_modules")' not in clean:
                errors.append("zvc_ui.h: A7C_UI_MODULE_REGISTER missing a7c_ui_modules section")
            if "__start_a7c_ui_modules" not in clean or "__stop_a7c_ui_modules" not in clean:
                errors.append("zvc_ui.h: missing __start/__stop_a7c_ui_modules declarations")

    # 描述符与注册宏一一对应。
    desc_by_sym = {}
    for rel, sym, fields in descriptors:
        if sym in desc_by_sym:
            errors.append(f"{rel}: duplicate descriptor definition {sym}")
        desc_by_sym[sym] = (rel, fields)
    reg_count = {}
    for rel, sym in registrations:
        reg_count[sym] = reg_count.get(sym, 0) + 1
        if sym not in desc_by_sym:
            errors.append(f"{rel}: A7C_UI_MODULE_REGISTER({sym}) has no descriptor")
    for sym in desc_by_sym:
        n = reg_count.get(sym, 0)
        if n == 0:
            errors.append(f"{desc_by_sym[sym][0]}: descriptor {sym} not registered")
        elif n > 1:
            errors.append(f"descriptor {sym} registered {n} times")

    # 仅开发工具、不随发布 SD 部署的模块（W1：wifi_shell）：仍做单模块校验，
    # 但不计入发布态的全局 Panel/Label 预算合计。
    dev_only_mods = set()
    for rel, text in _iter_sources(sources):
        if not rel.startswith(UI_MODULES + "/"):
            continue
        parts_p = rel.split("/")
        if len(parts_p) >= 4 and re.search(
                r"^\s*#\s*define\s+A7C_UI_MOD_DEV_ONLY\s+\(?\s*1[uUlL]*\s*\)?",
                strip_comments(text), flags=re.M):
            dev_only_mods.add(parts_p[2])

    # 描述符字段与全局约束。
    modules = []
    seen_ids = {}
    seen_routes = {}
    total_panels = 0
    total_labels = 0
    for sym in sorted(desc_by_sym):
        rel, fields = desc_by_sym[sym]
        if not sym.startswith("zvc_mod_"):
            errors.append(f"{rel}: descriptor symbol {sym} must be zvc_mod_<id>")
            continue
        kind_early = None
        if "kind" in fields:
            try:
                kind_early = env.eval(fields["kind"])
            except (ValueError, SyntaxError):
                kind_early = None
        base_req = ("struct_size", "id", "title", "route", "kind", "order")
        if kind_early != 3:
            base_req = base_req + ("panel_budget", "label_budget", "enter")
        missing = [f for f in base_req if f not in fields]
        if missing:
            errors.append(f"{rel}: {sym} missing fields: {', '.join(missing)}")
            continue
        id_m = re.fullmatch(r'"([^"]*)"', fields["id"])
        if not id_m:
            errors.append(f"{rel}: {sym} .id must be a string literal")
            continue
        mod_id = id_m.group(1)
        if not ID_RE.match(mod_id) or len(mod_id) > 15:
            errors.append(f"{rel}: {sym} invalid id '{mod_id}' (<=15, [a-z][a-z0-9_]*)")
        if sym != "zvc_mod_" + mod_id:
            errors.append(f"{rel}: {sym} does not match id '{mod_id}'")
        if mod_id in seen_ids:
            errors.append(f"{rel}: duplicate module id '{mod_id}' (also {seen_ids[mod_id]})")
        seen_ids[mod_id] = rel

        try:
            struct_size = env.eval(fields["struct_size"])
            title = env.eval(fields["title"])
            route = env.eval(fields["route"])
            kind = env.eval(fields["kind"])
            panels = env.eval(fields.get("panel_budget", "0"))
            labels = env.eval(fields.get("label_budget", "0"))
            order = env.eval(fields["order"])
        except (ValueError, SyntaxError) as exc:
            errors.append(f"{rel}: {sym} bad field expression: {exc}")
            continue

        if struct_size != STRUCT_SIZE:
            errors.append(f"{rel}: {sym} struct_size {struct_size} != {STRUCT_SIZE}")
        txt_count = env.eval("ZVC_TXT_COUNT") if "ZVC_TXT_COUNT" in env.macros else 64
        if not (0 <= title < txt_count):
            errors.append(f"{rel}: {sym} title {title} out of range [0,{txt_count})")
        if route < 0 or route > 0xFFFFFFFF:
            errors.append(f"{rel}: {sym} route {route} out of range")
        elif route != 0:
            if route in seen_routes:
                errors.append(
                    f"{rel}: {sym} duplicate non-zero route {route} "
                    f"(also {seen_routes[route]})")
            seen_routes[route] = sym
        if kind not in (1, 2, 3):
            errors.append(
                f"{rel}: {sym} kind {kind} must be PAGE(1), HUD(2) or CMD(3)")
        if kind == 3:
            # 命令型模块由核心命令页渲染，预算可为 0。
            if panels < 0 or panels > MAX_PANELS:
                errors.append(f"{rel}: {sym} panel_budget {panels} invalid")
            if labels < 0 or labels > MAX_LABELS:
                errors.append(f"{rel}: {sym} label_budget {labels} invalid")
        else:
            if panels <= 0 or panels > MAX_PANELS:
                errors.append(f"{rel}: {sym} panel_budget {panels} invalid")
            if labels <= 0 or labels > MAX_LABELS:
                errors.append(f"{rel}: {sym} label_budget {labels} invalid")
        if not (-32768 <= order <= 32767):
            errors.append(f"{rel}: {sym} order {order} out of int16 range")
        if "enter" in fields:
            enter = fields["enter"].strip()
            if not re.match(r"^[A-Za-z_]\w*$", enter):
                errors.append(f"{rel}: {sym} .enter must be a function")
        for cb in ("action", "draw", "leave"):
            if cb in fields and not re.match(r"^[A-Za-z_]\w*$", fields[cb].strip()):
                errors.append(f"{rel}: {sym} .{cb} must be a function")
        rel_parts = rel.split("/")
        is_dev_only = rel.startswith(UI_MODULES + "/") and len(rel_parts) >= 4 and rel_parts[2] in dev_only_mods
        if not is_dev_only:
            total_panels += max(panels, 0)
            total_labels += max(labels, 0)
        modules.append((sym, mod_id, route, kind, panels, labels, order))

    if not modules:
        errors.append("no ui modules found")
    if len(modules) > MAX_MODULES:
        errors.append(f"ui module count {len(modules)} > {MAX_MODULES}")
    if total_panels > MAX_PANELS:
        errors.append(f"total panel budget {total_panels} > {MAX_PANELS}")
    if total_labels > MAX_LABELS:
        errors.append(f"total label budget {total_labels} > {MAX_LABELS}")

    # v7 Phase 4：按模块解析服务依赖声明与视图 ABI 声明。
    mod_files = {}
    for rel, text in _iter_sources(sources):
        if rel.startswith(UI_MODULES + "/"):
            parts = rel.split("/")
            if len(parts) >= 4:
                mod_files.setdefault(parts[2], []).append((rel, text))
    mod_deps = {}
    mod_abi = {}
    for mod in sorted(mod_files):
        found = None
        abi_val = None
        for rel, text in mod_files[mod]:
            deps = _parse_service_deps(rel, text, env, errors)
            if deps is not None:
                if found is not None and found != deps:
                    errors.append(
                        f"{rel}: conflicting {SVC_DEP_MACRO} declarations")
                else:
                    found = deps
            clean = strip_comments(text)
            for m in re.finditer(
                    r"^\s*#\s*define\s+A7C_UI_MOD_REQUIRED_ABI\s+"
                    r"\(?\s*(\d+)[uUlL]*\s*\)?", clean, flags=re.M):
                v = int(m.group(1))
                if abi_val is not None and abi_val != v:
                    errors.append(f"{rel}: conflicting A7C_UI_MOD_REQUIRED_ABI")
                abi_val = v
        if found is not None:
            for sid in sorted(found):
                if sid not in svc_ids.values():
                    errors.append(
                        f"module {mod}: unknown service id {sid:#06x} "
                        f"in {SVC_DEP_MACRO}")
            mod_deps[mod] = found
        if abi_val is not None:
            mod_abi[mod] = abi_val

    # 模块目录 include 隔离与红线检查。
    for rel, text in _iter_sources(sources):
        if not rel.startswith(UI_MODULES + "/"):
            continue
        parts = rel.split("/")
        mod_name = parts[2] if len(parts) > 3 else None
        if not mod_name:
            errors.append(f"{rel}: module file must live in {UI_MODULES}/<id>/")
            continue
        clean = strip_comments(text)
        for m in re.finditer(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', clean, flags=re.M):
            angle, inc = m.group(1), m.group(2).strip()
            if angle == "<":
                if inc not in ALLOWED_ANGLE_HEADERS:
                    errors.append(f"{rel}: forbidden system include <{inc}>")
                continue
            target = (Path(rel).parent / inc).as_posix()
            try:
                resolved = Path(_normpath(target)).as_posix()
            except Exception:
                errors.append(f"{rel}: bad include path {inc}")
                continue
            if not resolved.startswith("src/"):
                errors.append(f"{rel}: include escapes src/: {inc}")
                continue
            mods_prefix = UI_MODULES + "/"
            if resolved.startswith(mods_prefix):
                owner = resolved[len(mods_prefix):].split("/", 1)[0]
                if owner != mod_name:
                    errors.append(f"{rel}: cross-module include {inc}")
                continue
            if resolved == f"{UI_CORE}/ui_internal.h" or resolved.endswith(".c"):
                errors.append(f"{rel}: forbidden core internal include {inc}")
                continue
            if resolved.startswith(UI_CORE + "/"):
                if Path(resolved).name not in CORE_PUBLIC_HEADERS:
                    errors.append(f"{rel}: include non-public core header {inc}")
                continue
            if resolved not in SHARED_MODULE_HEADERS:
                errors.append(f"{rel}: include not in shared allowlist: {inc}")
        code = strip_strings(clean)
        for tok in FORBIDDEN_MODULE_TOKENS:
            tail = "" if tok.endswith("_") else r"(?![A-Za-z0-9_])"
            pat = r"(?<![A-Za-z0-9_])" + re.escape(tok) + tail
            if re.search(pat, code):
                errors.append(f"{rel}: forbidden symbol '{tok}' in module source")

        # v7 Phase 4：绕过通用服务直接 I/O / 裸 syscall。
        code_nodep = _strip_service_dep_defs(code)
        dio = DIRECT_IO_RE.search(code_nodep)
        if dio:
            errors.append(
                f"{rel}: direct I/O/syscall '{dio.group(1)}(' not allowed "
                "(use FS/IPC services)")
        if NR_SYS_RE.search(code_nodep):
            errors.append(
                f"{rel}: raw syscall number (__NR_*) not allowed in module source")
        if SVC_ASM_RE.search(clean) and rel not in RAW_SVC_ALLOWED:
            errors.append(
                f"{rel}: inline svc syscall not allowed in module source")
        # v7 Phase 4：服务依赖声明与缺服务未判 NULL 静态检查。
        deps = mod_deps.get(mod_name, {})
        if SVC_GET_RE.search(code_nodep):
            if not deps:
                errors.append(
                    f"{rel}: uses a7c_ui_service_get without "
                    f"{SVC_DEP_MACRO} declaration")
            abi = mod_abi.get(mod_name, 7)
            if abi < 7:
                errors.append(
                    f"{rel}: a7c_ui_service_get requires "
                    f"A7C_UI_MOD_REQUIRED_ABI >= 7 (got {abi})")
            errors.extend(_check_service_get_calls(rel, code_nodep, env))
        for sm in re.finditer(r"\b(A7C_UI_SVC_[A-Z0-9_]+)\b", code_nodep):
            sname = sm.group(1)
            if sname in svc_ids and svc_ids[sname] not in deps:
                errors.append(
                    f"{rel}: service {sname} used but not declared in "
                    f"{SVC_DEP_MACRO}")

    # 核心隔离：zvc_ui.h 不出现模块专属宏/符号；核心不出现具体模块描述符。
    for rel, text in _iter_sources(sources):
        if not rel.startswith(UI_CORE + "/"):
            continue
        clean = strip_comments(text)
        if re.search(r"#\s*include\s*[\"<][^>\"]*mods/", clean):
            errors.append(f"{rel}: core must not include module sources")
        if re.search(r"\bZVC_MOD_(?!HUB)[A-Z0-9_]+", clean):
            errors.append(f"{rel}: module-specific ZVC_MOD_* macro in core")
        if rel == "src/ui_core/zvc_ui.h":
            if re.search(r"\bg_zvc_modules\b|\bg_zvc_module_count\b", clean):
                errors.append(f"{rel}: handwritten module table symbol in zvc_ui.h")
            if re.search(r"\bzvc_mod_(?!hub\b)[A-Za-z0-9_]+", clean):
                errors.append(f"{rel}: module-specific descriptor declaration in zvc_ui.h")
        elif rel not in CORE_ADAPTERS:
            if re.search(r"\bzvc_mod_(?!hub\b)[A-Za-z0-9_]+", clean):
                errors.append(f"{rel}: core references specific module descriptor")
    return errors


def _normpath(p: str) -> str:
    """解析 .. / . 片段，不访问文件系统。"""
    out = []
    for part in p.replace("\\", "/").split("/"):
        if part in ("", "."):
            continue
        if part == "..":
            if out:
                out.pop()
            else:
                out.append("..")
        else:
            out.append(part)
    return "/".join(out)


def collect_sources(root: Path):
    sources = {}
    files = []
    lang = root / "src" / "zvc_lang.h"
    if lang.exists():
        files.append(lang)
    for sub in (UI_CORE, UI_MODULES):
        base = root / sub
        if not base.exists():
            continue
        for p in sorted(base.rglob("*")):
            rel = p.relative_to(root).as_posix()
            # 模块自带的独立后端源码（如 wifi_shell/backend/）不编入 .7CM，
            # 由 embed.py 单独构建压缩，不适用模块侧静态检查。
            if "/backend/" in rel:
                continue
            if p.suffix in (".c", ".h") and p.is_file():
                files.append(p)
    for p in files:
        rel = p.relative_to(root).as_posix()
        sources[rel] = p.read_text(encoding="utf-8", errors="replace")
    return sources


# 常驻基座预算门禁（prebuilt/libzvc_preload.so，LD_PRELOAD 进 im.elf 等进程）。
# 2026-12-20 优化后实测：file ≈77 KB、text ≈42 KB、bss ≈28 KB；留少量余量。
PRELOAD_FILE_LIMIT = 80 * 1024
PRELOAD_TEXT_LIMIT = 46 * 1024
PRELOAD_BSS_LIMIT = 32 * 1024


def _elf_alloc_stats(path: Path):
    """极简 ELF 节表解析，汇总可分配段大小（text/bss/alloc）。"""
    import struct
    data = path.read_bytes()
    if len(data) < 52 or data[:4] != b"\x7fELF":
        return None
    is64 = data[4] == 2
    if is64:
        shoff = struct.unpack_from("<Q", data, 0x28)[0]
        shentsize, shnum, _shstrndx = struct.unpack_from("<HHH", data, 0x3A)
        if shnum == 0:
            return None
        fmt = "<IIQQQQIIQQ"
    else:
        shoff = struct.unpack_from("<I", data, 0x20)[0]
        shentsize, shnum, _shstrndx = struct.unpack_from("<HHH", data, 0x2E)
        if shnum == 0:
            return None
        fmt = "<IIIIIIIIII"
    if shoff + shentsize * shnum > len(data):
        return None
    stats = {"file": len(data), "text": 0, "bss": 0, "alloc": 0}
    for i in range(shnum):
        off = shoff + i * shentsize
        (_name, typ, flags, _addr, _offset, size,
         _link, _info, _align, _entsize) = struct.unpack_from(fmt, data, off)
        if not (flags & 0x2):  # SHF_ALLOC
            continue
        stats["alloc"] += size
        if typ == 8:  # SHT_NOBITS
            stats["bss"] += size
        elif flags & 0x4:  # SHF_EXECINSTR
            stats["text"] += size
    return stats


def check_preload_budget(root: Path):
    so = Path(root) / "prebuilt" / "libzvc_preload.so"
    if not so.exists():
        return [], None
    stats = _elf_alloc_stats(so)
    if not stats:
        return ["prebuilt/libzvc_preload.so: unreadable ELF"], None
    errors = []
    if stats["file"] > PRELOAD_FILE_LIMIT:
        errors.append(
            f"prebuilt/libzvc_preload.so: file {stats['file']} B > "
            f"budget {PRELOAD_FILE_LIMIT} B")
    if stats["text"] > PRELOAD_TEXT_LIMIT:
        errors.append(
            f"prebuilt/libzvc_preload.so: .text {stats['text']} B > "
            f"budget {PRELOAD_TEXT_LIMIT} B")
    if stats["bss"] > PRELOAD_BSS_LIMIT:
        errors.append(
            f"prebuilt/libzvc_preload.so: .bss {stats['bss']} B > "
            f"budget {PRELOAD_BSS_LIMIT} B")
    return errors, stats


def check(root: Path):
    errors = analyze(collect_sources(Path(root)))
    budget_errors, _stats = check_preload_budget(Path(root))
    errors.extend(budget_errors)
    return errors


def main():
    errors = check(ROOT)
    if errors:
        print(f"check_ui_modules: {len(errors)} error(s)")
        for e in errors:
            print("  -", e)
        return 1
    sources = collect_sources(ROOT)
    mods = [m.group(1) for rel, text in sorted(sources.items())
            for m in re.finditer(r"\bA7C_UI_MODULE_REGISTER\s*\(\s*(zvc_mod_\w+)\s*\)",
                                 strip_comments(text))]
    _be, stats = check_preload_budget(ROOT)
    if stats:
        print(f"check_ui_modules: preload file={stats['file']} B "
              f"text={stats['text']} B bss={stats['bss']} B "
              f"(budget {PRELOAD_FILE_LIMIT}/{PRELOAD_TEXT_LIMIT}/"
              f"{PRELOAD_BSS_LIMIT} B)")
    print(f"check_ui_modules: OK ({len(mods)} modules: {', '.join(mods)})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
