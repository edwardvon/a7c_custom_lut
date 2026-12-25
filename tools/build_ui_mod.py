"""构建单个自绘动态模块（.7CM），docs/40-UI与菜单/42 §5、§8、§10 阶段 B2。

用法：
    python tools/build_ui_mod.py src/mods/<id>
    python tools/build_ui_mod.py <mod_dir> --out-dir <dir>

产物（本脚本只输出本地构建中间物；发布/部署用 tools/make_prebuilt.py 统一打包到
prebuilt/sd/7CM/MODS/<8.3 大写名>.7CM，build_all.py --prebuilt 会自动完成）：
    build/ui_mods/<id>.7CM   48 B 容器头 + 校验后的 ELF32 ARM PIC
    build/ui_mods/<id>.json  容器/ELF 元数据（大小、span、重定位数、栈用量等）

工具链复用 build_preload.py 的解析（ZVC_ARM_TOOLCHAIN 的 arm-none-eabi-gcc
或 zig cc）。模块以 `-DA7C_UI_DYNAMIC -DA7C_UI_MOD_SYMBOL=zvc_mod_<id>` 编译，
并与 SDK shim（src/ui_core/a7c_ui_mod_shim.c）链接；只导出 `a7c_mod_entry`。
不自动拼 SD 镜像；prebuilt/sd/7CM/MODS/ 的 8.3 大写文件名由 make_prebuilt.py 统一映射打包。
"""
import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SHIM = ROOT / "src" / "ui_core" / "a7c_ui_mod_shim.c"
DEFAULT_OUT = ROOT / "build" / "ui_mods"

# 与 src/ui_core/a7c_mod_parse.h 保持一致。
HDR_SIZE = 48
MAGIC = b"7CMOD001"
HOST_ABI = 7
MIN_ABI = 5
FLAG_BOOT = 1
MAX_FILE = 96 * 1024
MAX_SPAN = 128 * 1024
MAX_SEGS = 4
MAX_RELOCS = 4096
MAX_ARENA_MOD = 24 * 1024
STACK_LIMIT = 2048
# 与 src/ui_core/a7c_ui_mod.h 声明式原生钩子 / 命令模块 ABI 一致。
NHOOK_MAGIC = 0x4B483741
NHOOK_VERSION = 1
NHOOK_MAX = 8
NHOOK_SIZE = 40
NHOOK_DEF_SIZE = 12 + NHOOK_MAX * NHOOK_SIZE
CMD_MAX_ITEMS = 8
CMD_MAX_OPTIONS = 16
CMD_ITEM_SIZE = 32
CMD_DEF_SIZE = 4 + CMD_MAX_ITEMS * CMD_ITEM_SIZE

ID_RE = re.compile(r"^[a-z][a-z0-9_]{0,14}$")
BUDGET_RE = re.compile(
    r"^\s*#\s*define\s+A7C_UI_MOD_RAM_BUDGET\s+\(?\s*(\d+)[uUlL]*\s*\)?",
    re.MULTILINE,
)
ABI_RE = re.compile(
    r"^\s*#\s*define\s+A7C_UI_MOD_REQUIRED_ABI\s+\(?\s*(\d+)[uUlL]*\s*\)?",
    re.MULTILINE,
)
SERVICES_RE = re.compile(
    r"^\s*#\s*define\s+A7C_UI_MOD_SERVICES\s+(.+)$",
    re.MULTILINE,
)
SERVICE_ID_DEF_RE = re.compile(
    r"^\s*#\s*define\s+(A7C_UI_SVC_[A-Z0-9_]+)\s+(0x[0-9a-fA-F]+|\d+)[uUlL]*\b",
    re.MULTILINE,
)
SERVICE_ID_EXCLUDE = {"A7C_UI_SVC_SIZE"}
SERVICE_ENTRY_RE = re.compile(r"\{\s*([^{},]+?)\s*,\s*([^{},]+?)\s*\}")
POLICY_RE = re.compile(
    r"^\s*#\s*define\s+A7C_UI_MOD_POLICY\s+\(?\s*(\d+)[uUlL]*\s*\)?",
    re.MULTILINE,
)


class BuildError(RuntimeError):
    pass


def _zig_path():
    sys.path.insert(0, str(ROOT / "src" / "zvc_boot"))
    try:
        import build_preload
    finally:
        sys.path.pop(0)
    return build_preload.zig_path()


def read_ram_budget(mod_dir: Path) -> int:
    """从模块源码/头文件的 A7C_UI_MOD_RAM_BUDGET 宏读取配额（缺省 0）。"""
    budget = 0
    found = False
    for p in sorted(list(mod_dir.glob("*.h")) + list(mod_dir.glob("*.c"))):
        m = BUDGET_RE.search(p.read_text(encoding="utf-8", errors="replace"))
        if not m:
            continue
        v = int(m.group(1))
        if found and v != budget:
            raise BuildError(f"conflicting A7C_UI_MOD_RAM_BUDGET in {p.name}")
        budget = v
        found = True
    if budget > MAX_ARENA_MOD:
        raise BuildError(
            f"A7C_UI_MOD_RAM_BUDGET {budget} exceeds {MAX_ARENA_MOD}"
        )
    return budget


def read_required_abi(mod_dir: Path) -> int:
    """读取模块声明的 A7C_UI_MOD_REQUIRED_ABI（缺省当前宿主 ABI）。"""
    abi = None
    for p in sorted(list(mod_dir.glob("*.h")) + list(mod_dir.glob("*.c"))):
        m = ABI_RE.search(p.read_text(encoding="utf-8", errors="replace"))
        if not m:
            continue
        v = int(m.group(1))
        if abi is not None and v != abi:
            raise BuildError(f"conflicting A7C_UI_MOD_REQUIRED_ABI in {p.name}")
        abi = v
    if abi is None:
        return HOST_ABI
    if abi < MIN_ABI or abi > HOST_ABI:
        raise BuildError(
            f"A7C_UI_MOD_REQUIRED_ABI {abi} out of range [{MIN_ABI},{HOST_ABI}]"
        )
    return abi


def read_policy(mod_dir: Path) -> int:
    """读取模块声明的 A7C_UI_MOD_POLICY（缺省 0 = on_demand，1 = boot）。"""
    policy = 0
    found = False
    for p in sorted(list(mod_dir.glob("*.h")) + list(mod_dir.glob("*.c"))):
        m = POLICY_RE.search(p.read_text(encoding="utf-8", errors="replace"))
        if not m:
            continue
        v = int(m.group(1))
        if v not in (0, 1):
            raise BuildError(f"invalid A7C_UI_MOD_POLICY {v} in {p.name}")
        if found and v != policy:
            raise BuildError(f"conflicting A7C_UI_MOD_POLICY in {p.name}")
        policy = v
        found = True
    return policy


def read_service_deps(mod_dir: Path):
    """读取模块声明的 A7C_UI_MOD_SERVICES（{服务 ID 宏, 最低版本} 列表）。"""
    hdr = ROOT / "src" / "ui_core" / "a7c_ui_mod.h"
    ids = {}
    for m in SERVICE_ID_DEF_RE.finditer(
            hdr.read_text(encoding="utf-8", errors="replace")):
        if m.group(1) in SERVICE_ID_EXCLUDE:
            continue
        ids[m.group(1)] = int(m.group(2), 0)
    deps = None
    for p in sorted(list(mod_dir.glob("*.h")) + list(mod_dir.glob("*.c"))):
        text = p.read_text(encoding="utf-8", errors="replace")
        for m in SERVICES_RE.finditer(text):
            raw = m.group(1).strip()
            if raw.endswith("\\"):
                raise BuildError(
                    f"{p.name}: A7C_UI_MOD_SERVICES must be single-line")
            merged = {}
            for em in SERVICE_ENTRY_RE.finditer(raw):
                id_name = em.group(1).strip()
                ver_s = em.group(2).strip()
                if id_name not in ids:
                    raise BuildError(
                        f"{p.name}: unknown service '{id_name}' "
                        "in A7C_UI_MOD_SERVICES")
                vm = re.fullmatch(r"(\d+)[uUlL]*", ver_s)
                if not vm or int(vm.group(1)) < 1:
                    raise BuildError(
                        f"{p.name}: bad service version '{ver_s}'")
                ver = int(vm.group(1))
                sid = ids[id_name]
                if sid in merged and merged[sid] != ver:
                    raise BuildError(
                        f"{p.name}: conflicting versions for service {id_name}")
                merged[sid] = max(merged.get(sid, 0), ver)
            leftover = SERVICE_ENTRY_RE.sub("", raw)
            leftover = re.sub(r"[\s{},]", "", leftover)
            if leftover:
                raise BuildError(
                    f"{p.name}: malformed A7C_UI_MOD_SERVICES initializer")
            cur = [{"id": k, "version": v} for k, v in sorted(merged.items())]
            if deps is not None and deps != cur:
                raise BuildError(
                    f"{p.name}: conflicting A7C_UI_MOD_SERVICES declarations")
            deps = cur
    return deps or []


def zvc_crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def pack_7cm(payload: bytes, ram_budget: int, host_abi: int = HOST_ABI,
             flags: int = 0) -> bytes:
    if ram_budget > MAX_ARENA_MOD:
        raise BuildError(f"ram_budget {ram_budget} exceeds {MAX_ARENA_MOD}")
    if host_abi < MIN_ABI or host_abi > HOST_ABI:
        raise BuildError(f"host_abi {host_abi} out of range [{MIN_ABI},{HOST_ABI}]")
    if flags & ~1:
        raise BuildError(f"unsupported module flags {flags:#x}")
    if len(payload) > MAX_FILE - HDR_SIZE:
        raise BuildError(f"payload {len(payload)} bytes exceeds container limit")
    header = struct.pack(
        "<8s6I4I",
        MAGIC,
        HDR_SIZE,
        host_abi,
        len(payload),
        zvc_crc32(payload),
        flags,
        ram_budget,
        0,
        0,
        0,
        0,
    )
    assert len(header) == HDR_SIZE
    return header + payload


def _parse_stack_usage(su_paths):
    """解析 -fstack-usage 产出的 .su 文件；返回 (条目列表, 最大栈字节)。"""
    entries = []
    max_bytes = 0
    for su in su_paths:
        text = su.read_text(encoding="utf-8", errors="replace")
        for line in text.splitlines():
            line = line.strip()
            if not line:
                continue
            parts = line.split("\t")
            if len(parts) < 3:
                raise BuildError(f"malformed stack usage line: {line}")
            loc, size_s, qual = parts[0], parts[1], parts[2]
            try:
                size = int(size_s)
            except ValueError:
                raise BuildError(f"malformed stack usage size: {line}")
            if "dynamic" in qual:
                raise BuildError(
                    f"dynamic stack frame (VLA/alloca) not allowed: {loc}"
                )
            if size > STACK_LIMIT:
                raise BuildError(
                    f"stack frame {size} B > {STACK_LIMIT} B: {loc}"
                )
            entries.append({"loc": loc, "bytes": size, "qual": qual})
            if size > max_bytes:
                max_bytes = size
    return entries, max_bytes


def _parse_zig_stack(out, src_name):
    """zig cc 不含 -fstack-usage；用 -Wframe-larger-than=1 警告回收栈帧大小。"""
    entries = []
    max_bytes = 0
    rx = re.compile(
        r"stack frame size \((\d+)\) exceeds limit \(\d+\) in '([^']*)'"
    )
    for m in rx.finditer(out):
        size = int(m.group(1))
        fn = m.group(2)
        if size > STACK_LIMIT:
            raise BuildError(
                f"stack frame {size} B > {STACK_LIMIT} B: {src_name}:{fn}"
            )
        entries.append({"loc": f"{src_name}:{fn}", "bytes": size, "qual": ""})
        if size > max_bytes:
            max_bytes = size
    return entries, max_bytes


def verify_payload(payload: bytes) -> dict:
    """按运行时解析器的同一套约束校验 ELF 载荷（docs/40-UI与菜单/42 §5）。"""
    from elftools.elf.elffile import ELFFile
    from elftools.elf.dynamic import DynamicSection
    from elftools.elf.sections import SymbolTableSection
    from io import BytesIO

    if len(payload) < 52:
        raise BuildError("payload too small for ELF header")
    try:
        elf = ELFFile(BytesIO(payload))
    except Exception as exc:
        raise BuildError(f"not an ELF32 ARM object: {exc}")

    if elf.elfclass != 32 or not elf.little_endian:
        raise BuildError("module must be ELF32 little-endian")
    if elf["e_type"] != "ET_DYN":
        raise BuildError(f"module must be ET_DYN, got {elf['e_type']}")
    if elf["e_machine"] != "EM_ARM":
        raise BuildError(f"module must be EM_ARM, got {elf['e_machine']}")
    if elf["e_flags"] & 0xFF000000 != 0x05000000:
        raise BuildError("module is not EABI5")
    if elf["e_ehsize"] != 52:
        raise BuildError(f"unexpected e_ehsize {elf['e_ehsize']}")

    segs = []
    dyn_seg = None
    max_end = 0
    for ph in elf.iter_segments():
        ptype = ph["p_type"]
        if ptype == "PT_INTERP":
            raise BuildError("PT_INTERP is not allowed")
        if ptype == "PT_DYNAMIC":
            if dyn_seg is not None:
                raise BuildError("multiple PT_DYNAMIC segments")
            dyn_seg = ph
            if ph["p_filesz"] & 7:
                raise BuildError("unaligned PT_DYNAMIC")
            continue
        if ptype != "PT_LOAD":
            continue
        if len(segs) >= MAX_SEGS:
            raise BuildError("too many PT_LOAD segments")
        off, vaddr = ph["p_offset"], ph["p_vaddr"]
        filesz, memsz = ph["p_filesz"], ph["p_memsz"]
        if filesz > memsz:
            raise BuildError("PT_LOAD filesz > memsz")
        if (off & 0xFFF) != (vaddr & 0xFFF):
            raise BuildError("PT_LOAD offset/vaddr not page-congruent")
        if off + filesz > len(payload):
            raise BuildError("PT_LOAD out of file bounds")
        if vaddr + memsz > 0xFFFFFFFF:
            raise BuildError("PT_LOAD address overflow")
        segs.append(
            {
                "vaddr": vaddr,
                "offset": off,
                "filesz": filesz,
                "memsz": memsz,
                "flags": int(ph["p_flags"]),
            }
        )
        max_end = max(max_end, vaddr + memsz)
    if not segs or max_end == 0:
        raise BuildError("no PT_LOAD segments")
    for i in range(len(segs)):
        a0 = segs[i]["vaddr"]
        a1 = a0 + segs[i]["memsz"]
        for j in range(i + 1, len(segs)):
            b0 = segs[j]["vaddr"]
            b1 = b0 + segs[j]["memsz"]
            if a0 < b1 and b0 < a1:
                raise BuildError("PT_LOAD segments overlap")
    span = (max_end + 0xFFF) & ~0xFFF
    if span > MAX_SPAN:
        raise BuildError(f"image span {span} exceeds {MAX_SPAN}")

    def vaddr_to_off(vaddr, size):
        for s in segs:
            if vaddr >= s["vaddr"] and vaddr - s["vaddr"] <= s["filesz"]:
                d = vaddr - s["vaddr"]
                if size <= s["filesz"] - d:
                    off = s["offset"] + d
                    if off + size <= len(payload):
                        return off
        raise BuildError("address not mapped to file")

    # 动态段：只接受 DT_REL / R_ARM_RELATIVE。
    tags = {}
    dyn = next(
        (s for s in elf.iter_sections() if isinstance(s, DynamicSection)), None
    )
    if dyn is not None:
        for t in dyn.iter_tags():
            tag = t.entry.d_tag
            val = t.entry.d_val if hasattr(t.entry, "d_val") else 0
            tags.setdefault(tag, []).append(val)
    forbidden = (
        "DT_NEEDED",
        "DT_RELA",
        "DT_RELASZ",
        "DT_RELAENT",
        "DT_TEXTREL",
        "DT_RELR",
        "DT_RELRSZ",
        "DT_RELRENT",
        "DT_JMPREL",
    )
    for tag in forbidden:
        if tag in tags:
            raise BuildError(f"{tag} is not allowed in module")
    if tags.get("DT_PLTRELSZ", [0])[0] != 0:
        raise BuildError("DT_PLTRELSZ must be 0")
    if ("DT_REL" in tags) != ("DT_RELSZ" in tags):
        raise BuildError("DT_REL/DT_RELSZ must appear together")
    reloc_count = 0
    if "DT_REL" in tags and tags["DT_RELSZ"][0]:
        relsz = tags["DT_RELSZ"][0]
        if relsz & 7:
            raise BuildError("DT_RELSZ not a multiple of 8")
        reloc_count = relsz // 8
        if reloc_count > MAX_RELOCS:
            raise BuildError(f"too many relocations ({reloc_count})")
        rel_off = vaddr_to_off(tags["DT_REL"][0], relsz)
        for i in range(reloc_count):
            r_offset, r_info = struct.unpack_from(
                "<II", payload, rel_off + i * 8
            )
            if (r_info & 0xFF) != 23 or (r_info >> 8) != 0:
                raise BuildError("only R_ARM_RELATIVE relocations are allowed")
            if r_offset & 3:
                raise BuildError("relocation target not 4-byte aligned")
            ok = False
            for s in segs:
                if not (s["flags"] & 2):
                    continue
                if (
                    r_offset >= s["vaddr"]
                    and r_offset - s["vaddr"] <= s["memsz"]
                    and s["memsz"] - (r_offset - s["vaddr"]) >= 4
                ):
                    ok = True
                    break
            if not ok:
                raise BuildError("relocation target outside writable PT_LOAD")

    def exec_vaddr_ok(v):
        ev = v & ~1
        return any(
            (s["flags"] & 1) and ev >= s["vaddr"]
            and ev - s["vaddr"] < s["filesz"]
            for s in segs
        )

    def thumb_func_ok(v):
        # ARM(偶) 或 Thumb(奇) 函数地址均可，只需落在模块可执行 PT_LOAD。
        return v != 0 and exec_vaddr_ok(v)

    def mem_range_ok(v, size):
        if not v:
            return False
        return any(
            v >= s["vaddr"] and v - s["vaddr"] <= s["memsz"]
            and size <= s["memsz"] - (v - s["vaddr"])
            for s in segs
        )

    # 符号表：无未解析符号，恰一个公开 a7c_mod_entry。
    dynsym = None
    for sec in elf.iter_sections():
        if isinstance(sec, SymbolTableSection) and sec["sh_type"] == "SHT_DYNSYM":
            if dynsym is not None:
                raise BuildError("multiple SHT_DYNSYM sections")
            dynsym = sec
    if dynsym is None:
        raise BuildError("missing SHT_DYNSYM section")
    entry_val = 0
    entry_count = 0
    p7_val = 0
    p7_count = 0
    init_val = 0
    init_count = 0
    hooks_val = 0
    hooks_count = 0
    cmds_val = 0
    cmds_count = 0
    for idx, sym in enumerate(dynsym.iter_symbols()):
        if idx == 0:
            continue
        if sym["st_shndx"] == "SHN_UNDEF":
            raise BuildError(f"unresolved symbol: {sym.name}")
        if sym.name.startswith("__aeabi_"):
            raise BuildError(f"__aeabi_ symbol not allowed: {sym.name}")
        if sym.name == "a7c_mod_entry":
            entry_count += 1
            if sym["st_info"]["bind"] != "STB_GLOBAL":
                raise BuildError("a7c_mod_entry must be GLOBAL")
            if sym["st_info"]["type"] != "STT_FUNC":
                raise BuildError("a7c_mod_entry must be FUNC")
            if sym["st_other"]["visibility"] != "STV_DEFAULT":
                raise BuildError("a7c_mod_entry must have default visibility")
            entry_val = sym["st_value"]
        elif sym.name == "a7c_mod_page7":
            p7_count += 1
            if sym["st_info"]["bind"] != "STB_GLOBAL":
                raise BuildError("a7c_mod_page7 must be GLOBAL")
            if sym["st_info"]["type"] != "STT_OBJECT":
                raise BuildError("a7c_mod_page7 must be OBJECT")
            if sym["st_other"]["visibility"] != "STV_DEFAULT":
                raise BuildError("a7c_mod_page7 must have default visibility")
            p7_val = sym["st_value"]
        elif sym.name == "a7c_mod_init":
            init_count += 1
            if sym["st_info"]["bind"] != "STB_GLOBAL":
                raise BuildError("a7c_mod_init must be GLOBAL")
            if sym["st_info"]["type"] != "STT_FUNC":
                raise BuildError("a7c_mod_init must be FUNC")
            if sym["st_other"]["visibility"] != "STV_DEFAULT":
                raise BuildError("a7c_mod_init must have default visibility")
            init_val = sym["st_value"]
        elif sym.name == "a7c_mod_hooks":
            hooks_count += 1
            if sym["st_info"]["bind"] != "STB_GLOBAL":
                raise BuildError("a7c_mod_hooks must be GLOBAL")
            if sym["st_info"]["type"] != "STT_OBJECT":
                raise BuildError("a7c_mod_hooks must be OBJECT")
            if sym["st_other"]["visibility"] != "STV_DEFAULT":
                raise BuildError("a7c_mod_hooks must have default visibility")
            hooks_val = sym["st_value"]
        elif sym.name == "a7c_mod_cmds":
            cmds_count += 1
            if sym["st_info"]["bind"] != "STB_GLOBAL":
                raise BuildError("a7c_mod_cmds must be GLOBAL")
            if sym["st_info"]["type"] != "STT_OBJECT":
                raise BuildError("a7c_mod_cmds must be OBJECT")
            if sym["st_other"]["visibility"] != "STV_DEFAULT":
                raise BuildError("a7c_mod_cmds must have default visibility")
            cmds_val = sym["st_value"]
    if entry_count != 1 or entry_val == 0:
        raise BuildError("module must export exactly one a7c_mod_entry")
    ev = entry_val & ~1
    if not any(
        (s["flags"] & 1) and ev >= s["vaddr"] and ev - s["vaddr"] < s["filesz"]
        for s in segs
    ):
        raise BuildError("a7c_mod_entry not inside executable PT_LOAD")
    if p7_count > 1:
        raise BuildError("module may export at most one a7c_mod_page7")
    if p7_count == 1:
        ok = False
        for s in segs:
            if p7_val >= s["vaddr"] and s["memsz"] - (p7_val - s["vaddr"]) >= 68:
                ok = True
                break
        if not ok:
            raise BuildError("a7c_mod_page7 not inside a PT_LOAD segment")
    if init_count > 1:
        raise BuildError("module may export at most one a7c_mod_init")
    if init_count == 1:
        iv = init_val & ~1
        if not any(
            (s["flags"] & 1) and iv >= s["vaddr"] and iv - s["vaddr"] < s["filesz"]
            for s in segs
        ):
            raise BuildError("a7c_mod_init not inside executable PT_LOAD")
    # a7c_mod_hooks（可选声明式原生钩子表）校验。
    if hooks_count > 1:
        raise BuildError("module may export at most one a7c_mod_hooks")
    n_hooks = 0
    if hooks_count == 1:
        if hooks_val & 3:
            raise BuildError("a7c_mod_hooks not 4-byte aligned")
        if not mem_range_ok(hooks_val, NHOOK_DEF_SIZE):
            raise BuildError("a7c_mod_hooks not inside a PT_LOAD segment")
        off = vaddr_to_off(hooks_val, NHOOK_DEF_SIZE)
        magic, ver, cnt = struct.unpack_from("<III", payload, off)
        if magic != NHOOK_MAGIC:
            raise BuildError(f"a7c_mod_hooks bad magic {magic:#x}")
        if ver != NHOOK_VERSION:
            raise BuildError(f"a7c_mod_hooks unsupported version {ver}")
        if not (1 <= cnt <= NHOOK_MAX):
            raise BuildError(f"a7c_mod_hooks count {cnt} out of range")
        for i in range(cnt):
            eo = off + 12 + i * NHOOK_SIZE
            (base_kind, offset, orig_len, handler, _arg, mode) = (
                struct.unpack_from("<6I", payload, eo)
            )
            if base_kind > 3:
                raise BuildError(f"a7c_mod_hooks[{i}] bad base_kind {base_kind}")
            if mode > 1:
                raise BuildError(f"a7c_mod_hooks[{i}] bad mode {mode}")
            if offset == 0 or (offset & 1) or offset >= 0x80000000:
                raise BuildError(f"a7c_mod_hooks[{i}] bad offset {offset:#x}")
            if orig_len not in (8, 12, 16):
                raise BuildError(f"a7c_mod_hooks[{i}] bad orig_len {orig_len}")
            if mode == 1 and (offset & 3):
                raise BuildError(
                    f"a7c_mod_hooks[{i}] word patch offset not 4-byte aligned")
            if mode == 0 and not thumb_func_ok(handler):
                raise BuildError(
                    f"a7c_mod_hooks[{i}] handler {handler:#x} not in module code")
        n_hooks = cnt
    # a7c_mod_cmds（可选声明式命令模块表）校验。
    if cmds_count > 1:
        raise BuildError("module may export at most one a7c_mod_cmds")
    n_cmds = 0
    if cmds_count == 1:
        if cmds_val & 3:
            raise BuildError("a7c_mod_cmds not 4-byte aligned")
        if not mem_range_ok(cmds_val, CMD_DEF_SIZE):
            raise BuildError("a7c_mod_cmds not inside a PT_LOAD segment")
        off = vaddr_to_off(cmds_val, CMD_DEF_SIZE)
        (cnt,) = struct.unpack_from("<I", payload, off)
        if not (1 <= cnt <= CMD_MAX_ITEMS):
            raise BuildError(f"a7c_mod_cmds count {cnt} out of range")
        for i in range(cnt):
            eo = off + 4 + i * CMD_ITEM_SIZE
            (_title, _id, typ, _order, get_fn, set_fn, opts, optn) = (
                struct.unpack_from("<8I", payload, eo)
            )
            if typ > 2:
                raise BuildError(f"a7c_mod_cmds[{i}] bad type {typ}")
            if get_fn and not thumb_func_ok(get_fn):
                raise BuildError(
                    f"a7c_mod_cmds[{i}] get {get_fn:#x} not in module code")
            if set_fn and not thumb_func_ok(set_fn):
                raise BuildError(
                    f"a7c_mod_cmds[{i}] set {set_fn:#x} not in module code")
            if typ == 0 and (not get_fn or not set_fn):
                raise BuildError(f"a7c_mod_cmds[{i}] toggle needs get/set")
            if typ == 1 and not set_fn:
                raise BuildError(f"a7c_mod_cmds[{i}] action needs set")
            if typ == 2:
                if not get_fn or not set_fn:
                    raise BuildError(f"a7c_mod_cmds[{i}] cycle needs get/set")
                if (optn == 0 or optn > CMD_MAX_OPTIONS or opts == 0
                        or (opts & 3) or not mem_range_ok(opts, optn * 4)):
                    raise BuildError(
                        f"a7c_mod_cmds[{i}] bad option_titles/option_count")
        n_cmds = cnt

    return {
        "span": span,
        "segments": len(segs),
        "reloc_count": reloc_count,
        "entry_vaddr": entry_val,
        "page7_vaddr": p7_val if p7_count == 1 else None,
        "init_vaddr": init_val if init_count == 1 else None,
        "hooks_vaddr": hooks_val if hooks_count == 1 else None,
        "hooks_count": n_hooks if hooks_count == 1 else 0,
        "cmds_vaddr": cmds_val if cmds_count == 1 else None,
        "cmds_count": n_cmds if cmds_count == 1 else 0,
    }


def _run(cmd, cwd):
    proc = subprocess.run(
        [str(c) for c in cmd],
        cwd=str(cwd),
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    if proc.returncode != 0:
        out = proc.stdout.decode("utf-8", errors="replace")
        raise BuildError(
            f"command failed ({proc.returncode}): {' '.join(str(c) for c in cmd)}\n{out[-4000:]}"
        )
    return proc.stdout.decode("utf-8", errors="replace")


def _toolchain():
    gcc_env = os.environ.get("ZVC_ARM_TOOLCHAIN")
    if gcc_env:
        gcc = Path(gcc_env) / (
            "arm-none-eabi-gcc.exe" if os.name == "nt" else "arm-none-eabi-gcc"
        )
        if gcc.exists():
            ld = Path(gcc_env) / (
                "arm-none-eabi-ld.exe" if os.name == "nt" else "arm-none-eabi-ld"
            )
            return ("gcc", gcc, ld)
    zig = _zig_path()
    if zig is None:
        raise BuildError(
            "No ARM toolchain: set ZVC_ARM_TOOLCHAIN or ZVC_ZIG"
        )
    return ("zig", Path(zig), None)


def build_module(mod_dir, out_dir=None, keep_work=False) -> dict:
    mod_dir = Path(mod_dir).resolve()
    if not mod_dir.is_dir():
        raise BuildError(f"module directory not found: {mod_dir}")
    mod_id = mod_dir.name
    if not ID_RE.match(mod_id):
        raise BuildError(f"invalid module id '{mod_id}'")
    if mod_id == "hub":
        raise BuildError("id 'hub' is reserved for the permanent hub")
    srcs = sorted(mod_dir.glob("*.c"))
    embed_script = mod_dir / "embed.py"
    if not srcs and not embed_script.exists():
        raise BuildError(f"no .c sources in {mod_dir}")
    ram_budget = read_ram_budget(mod_dir)
    required_abi = read_required_abi(mod_dir)
    service_deps = read_service_deps(mod_dir)
    policy = read_policy(mod_dir)
    if service_deps and required_abi < 7:
        raise BuildError(
            "A7C_UI_MOD_SERVICES requires A7C_UI_MOD_REQUIRED_ABI >= 7")
    out_dir = Path(out_dir).resolve() if out_dir else DEFAULT_OUT
    out_dir.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix=f".tmp_{mod_id}_", dir=str(out_dir)))
    try:
        kind, compiler, ld = _toolchain()
        embed_srcs = []
        embed_dir = work / "embed"
        if embed_script.exists():
            embed_dir.mkdir(parents=True, exist_ok=True)
            _run([sys.executable, str(embed_script),
                  "--out-dir", str(embed_dir)], mod_dir)
            embed_srcs = sorted(embed_dir.glob("*.c"))
            if not embed_srcs:
                raise BuildError(f"{embed_script.name} generated no .c sources")
        inc = [
            f"-I{mod_dir}",
            f"-I{ROOT / 'src' / 'ui_core'}",
            f"-I{ROOT / 'src'}",
            f"-I{embed_dir}",
        ]
        defines = [
            "-DA7C_UI_DYNAMIC",
            f"-DA7C_UI_MOD_SYMBOL=zvc_mod_{mod_id}",
        ]
        common = [
            "-fPIC",
            "-fvisibility=hidden",
            "-Os",
            "-ffreestanding",
            "-fno-builtin",
            "-fno-stack-protector",
            "-fno-unwind-tables",
            "-fno-asynchronous-unwind-tables",
        ]
        if kind == "gcc":
            arch = ["-march=armv7-a"]
            stack_flags = ["-fstack-usage"]
        else:
            # zig cc 以 -mcpu 表达 ARMv7-A；-march=armv7-a 会被误当 CPU 名。
            arch = ["-mcpu=cortex_a9"]
            stack_flags = [
                "-fno-builtin-alloca",
                "-Werror=vla",
                "-Wframe-larger-than=1",
            ]
        base = arch + common + stack_flags
        all_srcs = list(srcs) + embed_srcs + [SHIM]
        objs = []
        su_paths = []
        zig_entries = []
        zig_max = 0
        for i, src in enumerate(all_srcs):
            obj = work / f"obj{i}.o"
            # 容器头与全部编译单元（含 shim）统一使用同一视图 ABI。
            extra_defs = list(defines)
            extra_defs.append(f"-DA7C_UI_MOD_REQUIRED_ABI={required_abi}u")
            if kind == "gcc":
                cmd = (
                    [compiler, *base, *inc, *extra_defs, "-c", str(src), "-o", str(obj)]
                )
            else:
                cmd = [
                    compiler,
                    "cc",
                    "-target",
                    "arm-linux-gnueabi",
                    *base,
                    "-nostdlib",
                    "-c",
                    *inc,
                    *extra_defs,
                    str(src),
                    "-o",
                    str(obj),
                ]
            before = set(work.glob("*.su"))
            out = _run(cmd, work)
            after = set(work.glob("*.su"))
            su_paths.extend(sorted(after - before))
            if kind != "gcc":
                e, m = _parse_zig_stack(out, src.name)
                zig_entries.extend(e)
                if m > zig_max:
                    zig_max = m
            if not obj.exists():
                raise BuildError(f"compiler produced no object for {src.name}")
            objs.append(obj)
        if kind == "gcc":
            stack_entries, stack_max = _parse_stack_usage(su_paths)
            if not stack_entries:
                raise BuildError("stack usage report missing (-fstack-usage)")
        else:
            stack_entries, stack_max = zig_entries, zig_max

        elf_out = work / f"zvc_mod_{mod_id}.so"
        soname = f"zvc_mod_{mod_id}.so"
        if kind == "gcc":
            link = [
                compiler,
                "-march=armv7-a",
                "-nostdlib",
                "-shared",
                "-Wl,--build-id=none",
                "-Wl,--no-rosegment",
                f"-Wl,-soname,{soname}",
                *[str(o) for o in objs],
                "-o",
                str(elf_out),
            ]
        else:
            link = [
                compiler,
                "ld.lld",
                "-m",
                "armelf_linux_eabi",
                "-shared",
                "--no-rosegment",
                "-z",
                "max-page-size=4096",
                "-z",
                "noseparate-code",
                "--soname=" + soname,
                "--build-id=none",
                "-o",
                str(elf_out),
                *[str(o) for o in objs],
            ]
        _run(link, work)
        payload = elf_out.read_bytes()
        info = verify_payload(payload)
        container = pack_7cm(payload, ram_budget, required_abi,
                             FLAG_BOOT if policy == 1 else 0)
        if len(container) > MAX_FILE:
            raise BuildError(
                f"container {len(container)} bytes exceeds {MAX_FILE}"
            )
        out_path = out_dir / f"{mod_id}.7CM"
        out_path.write_bytes(container)
        meta = {
            "id": mod_id,
            "file": out_path.name,
            "container_size": len(container),
            "header_size": HDR_SIZE,
            "host_abi": required_abi,
            "required_abi": required_abi,
            "policy": "boot" if policy == 1 else "on_demand",
            "flags": 1 if policy == 1 else 0,
            "payload_size": len(payload),
            "payload_crc32": f"{zvc_crc32(payload):08x}",
            "ram_budget": ram_budget,
            "services": service_deps,
            "span": info["span"],
            "segments": info["segments"],
            "reloc_count": info["reloc_count"],
            "entry_vaddr": info["entry_vaddr"],
            "page7_vaddr": info["page7_vaddr"],
            "init_vaddr": info["init_vaddr"],
            "hooks_vaddr": info["hooks_vaddr"],
            "hooks_count": info["hooks_count"],
            "cmds_vaddr": info["cmds_vaddr"],
            "cmds_count": info["cmds_count"],
            "stack_max": stack_max,
            "stack_entries": stack_entries,
        }
        meta_path = out_dir / f"{mod_id}.json"
        meta_path.write_text(
            json.dumps(meta, indent=2, sort_keys=True) + "\n", encoding="utf-8"
        )
        meta["container"] = str(out_path)
        meta["metadata"] = str(meta_path)
        return meta
    finally:
        if keep_work:
            pass
        else:
            shutil.rmtree(work, ignore_errors=True)


def main(argv=None):
    ap = argparse.ArgumentParser(description="Build a .7CM UI module")
    ap.add_argument("mod_dir", help="module source directory (id = dir name)")
    ap.add_argument("--out-dir", default=str(DEFAULT_OUT))
    args = ap.parse_args(argv)
    try:
        meta = build_module(args.mod_dir, args.out_dir)
    except BuildError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    print(
        f"built {meta['id']}: {meta['container_size']} B "
        f"(payload {meta['payload_size']} B, span {meta['span']}, "
        f"relocs {meta['reloc_count']}, stack_max {meta['stack_max']} B, "
        f"ram_budget {meta['ram_budget']}) -> {meta['container']}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
