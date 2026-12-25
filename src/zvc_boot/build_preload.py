"""Build and statically verify the A7C preload runtime (M0).

Sources (all linked into one hidden-visibility PIC shared object):
  - libzvc_preload.c   DT_INIT 门控/启动 zvc_boot.elf
  - zvc_runtime.c      ZvcUiBinding 绑定块 + 语言表骨架
  - ../lut_view_v2/lut_view.c  通用 VIEW 五站点薄转发壳 + 通用路由状态 ZvcUiRouteState（Thumb）
  - ../sd_import/zvc_fsys.c    Fsys（PrFILE2）文件封装（仅 zvc_fsys，不含裸 FAT32）

Produces build/libzvc_preload.so with DT_INIT=zvc_preload_init and no external
DT_NEEDED entries.  Symbol offsets (含 Thumb bit0) are written to
build/preload_manifest.json for zvc_boot => build_boot 烘焙。

Toolchain resolution: ZVC_ARM_TOOLCHAIN (arm-none-eabi-*) if set, otherwise zig
cc (ZVC_ZIG, PATH, or the workspace copy under a7c_wifi_agent/toolchain).
"""
import hashlib
import json
import os
import shutil
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
OUT = HERE / "build"
SO = OUT / "libzvc_preload.so"

SRC_PRELOAD = HERE / "libzvc_preload.c"
SRC_RUNTIME = HERE / "zvc_runtime.c"
SRC_LUT_VIEW = ROOT / "lut_view_v2" / "lut_view.c"
SRC_UI_WIDGET = ROOT / "ui_core" / "zvc_ui_widget.c"
SRC_UI_CORE = ROOT / "ui_core" / "ui_core.c"
SRC_UI_REGISTRY = ROOT / "ui_core" / "ui_registry.c"
SRC_UI_HUB = ROOT / "ui_core" / "ui_hub.c"
SRC_MOD_PARSE = ROOT / "ui_core" / "a7c_mod_parse.c"
SRC_MOD_LOADER = ROOT / "ui_core" / "a7c_mod_loader.c"
SRC_UI_ARENA = ROOT / "ui_core" / "a7c_ui_arena.c"
SRC_UI_SERVICES = ROOT / "ui_core" / "a7c_ui_services.c"
SRC_NATIVE_HOOKS = ROOT / "ui_core" / "a7c_native_hooks.c"
SRC_CMD_PAGE = ROOT / "ui_core" / "ui_cmd_page.c"
SRC_UI_WIFI = ROOT / "host_svc" / "a7c_ui_wifi.c"
SRC_UI_SVC = ROOT / "host_svc" / "a7c_ui_svc.c"
SRC_FSYS = ROOT / "sd_import" / "zvc_fsys.c"
SRC_UI_EVT_HOOK = HERE / "ui_evt_hook.S"
SRC_PM_HOOK = HERE / "wlan_pm_hook.S"

PF_X = 1
PF_W = 2
STB_GLOBAL, STB_WEAK = 1, 2
SHN_UNDEF = 0

# boot 运行期需要的符号（值为 st_value，Thumb 函数保留 bit0）。
REQUIRED_SYMS = (
    "zvc_ui_binding",
    "zvc_ui_route_state",
    "lv_on_action",
    "lv_on_exit",
    "lv_on_cursor",
    "lv_on_setvis",
    "lv_on_render",
    "zvc_ui_page7_entries",
)
THUMB_SYMS = (
    "lv_on_action",
    "lv_on_exit",
    "lv_on_cursor",
    "lv_on_setvis",
    "lv_on_render",
    "zvc_ui_page7_entries",
)
ROUTE_STATE_SIZE = 36
BINDING_SIZE = 32
# 链接段自注册门禁：核心按 [__start,__stop) 遍历，每个条目必须被延迟加载器的
# R_ARM_RELATIVE 清单覆盖（见 docs/40-UI与菜单/42 §3.2）。
UI_MODULE_SECTION = "a7c_ui_modules"
UI_MODULE_SYMS = ("zvc_mod_hub",)
UI_MODULE_COUNT = len(UI_MODULE_SYMS)

# 交付 ELF 用 --strip-all 裁掉整张 .symtab/.strtab（约 5 KB，符号均隐藏可见性，
# 不能进 .dynsym 以免引入 PLT/GLOB_DAT）；verify() 的符号取值改对照同参数链接的
# 符号版（仅 build 目录中间产物，不随 prebuilt 交付），并逐段比对已加载字节一致。
SO_SYM = OUT / "libzvc_preload.sym.so"


def zig_path():
    env = os.environ.get("ZVC_ZIG")
    if env:
        return Path(env)
    found = shutil.which("zig")
    if found:
        return Path(found)
    workspace = HERE.parents[2] / "a7c_wifi_agent" / "toolchain" / "zig" / "ziglang"
    candidate = workspace / ("zig.exe" if os.name == "nt" else "zig")
    return candidate if candidate.exists() else None


def build_commands():
    cfg_flags = []
    if os.environ.get("ZVC_CFG_IO") is not None:
        cfg_flags = [f"-DLV_CFG_IO={os.environ['ZVC_CFG_IO']}"]
    inc = [f"-I{ROOT / 'lut_view_v2'}", f"-I{ROOT}", f"-I{HERE}", f"-I{ROOT / 'src'}"]

    toolchain = os.environ.get("ZVC_ARM_TOOLCHAIN")
    if toolchain:
        gcc = Path(toolchain) / ("arm-none-eabi-gcc.exe" if os.name == "nt" else "arm-none-eabi-gcc")
        if gcc.exists():
            def arm(extra=None):
                base = [str(gcc), "-march=armv7-a", "-fPIC", "-fvisibility=hidden", "-Os",
                        "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                        "-fno-unwind-tables", "-fno-asynchronous-unwind-tables"]
                if extra:
                    base = base[:2] + extra + base[2:]
                return base
            return [[
                *arm(), *inc, *cfg_flags,
                "-nostdlib", "-shared",
                "-Wl,-init,zvc_preload_init", "-Wl,-soname,libzvc_preload.so",
                "-Wl,--build-id=none", "-Wl,--no-rosegment",
                "-Wl,--discard-all",  # GCC 分支保留符号表（体积优化仅 Zig 路径做 strip）
                str(SRC_PRELOAD), str(SRC_RUNTIME),
                str(SRC_UI_WIDGET), str(SRC_UI_CORE), str(SRC_UI_REGISTRY),
                str(SRC_UI_HUB),
                str(SRC_MOD_PARSE), str(SRC_MOD_LOADER), str(SRC_UI_ARENA),
                str(SRC_UI_SERVICES), str(SRC_NATIVE_HOOKS), str(SRC_CMD_PAGE),
                str(SRC_UI_WIFI),
                str(SRC_UI_SVC), str(SRC_LUT_VIEW),
                str(SRC_FSYS), str(SRC_UI_EVT_HOOK), str(SRC_PM_HOOK), "-o", str(SO),
            ]]

    zig = zig_path()
    if zig is None:
        raise SystemExit("No ARM toolchain: set ZVC_ARM_TOOLCHAIN or ZVC_ZIG")
    arm_obj = OUT / "libzvc_preload.o"
    rt_obj = OUT / "zvc_runtime.o"
    ui_obj = OUT / "zvc_ui_widget.o"
    core_obj = OUT / "ui_core.o"
    reg_obj = OUT / "ui_registry.o"
    hub_obj = OUT / "ui_hub.o"
    lv_obj = OUT / "lut_view.o"
    fsys_obj = OUT / "zvc_fsys.o"
    parse_obj = OUT / "a7c_mod_parse.o"
    loader_obj = OUT / "a7c_mod_loader.o"
    arena_obj = OUT / "a7c_ui_arena.o"
    svc_obj = OUT / "a7c_ui_services.o"
    nhook_obj = OUT / "a7c_native_hooks.o"
    cmd_obj = OUT / "ui_cmd_page.o"
    wifi_obj = OUT / "a7c_ui_wifi.o"
    svc_gen_obj = OUT / "a7c_ui_svc.o"
    huikh_obj = OUT / "ui_evt_hook.o"
    pmhook_obj = OUT / "wlan_pm_hook.o"
    arm_flags = [
        str(zig), "cc", "-target", "arm-linux-gnueabi", "-mcpu=cortex_a9", "-marm",
        "-fPIC", "-fvisibility=hidden", "-Os", "-ffreestanding", "-fno-builtin",
        "-fno-stack-protector", "-fno-unwind-tables",
        "-fno-asynchronous-unwind-tables", "-nostdlib", "-c",
    ]
    # zig cc 对 arm-linux-gnueabi 会静默丢掉 -mthumb，必须显式打开 thumb-mode。
    thumb_flags = [
        str(zig), "cc", "-target", "arm-linux-gnueabi", "-mcpu=cortex_a9",
        "-Xclang", "-target-feature", "-Xclang", "+thumb-mode",
        "-fPIC", "-fvisibility=hidden", "-Os", "-ffreestanding", "-fno-builtin",
        "-fno-stack-protector", "-fno-unwind-tables",
        "-fno-asynchronous-unwind-tables", "-nostdlib", "-c",
    ]
    objs = [
        str(arm_obj), str(rt_obj), str(ui_obj), str(core_obj), str(reg_obj),
        str(hub_obj), str(parse_obj), str(loader_obj), str(arena_obj),
        str(svc_obj), str(nhook_obj), str(cmd_obj), str(wifi_obj),
        str(svc_gen_obj), str(lv_obj), str(fsys_obj), str(huikh_obj),
        str(pmhook_obj),
    ]
    link = [
        str(zig), "ld.lld", "-m", "armelf_linux_eabi", "-shared", "--no-rosegment",
        "--init=zvc_preload_init", "--soname=libzvc_preload.so", "--build-id=none",
    ]
    return [
        arm_flags + [str(SRC_PRELOAD), "-o", str(arm_obj)],
        arm_flags + [str(SRC_RUNTIME), "-o", str(rt_obj)],
        thumb_flags + inc + cfg_flags + [str(SRC_UI_WIDGET), "-o", str(ui_obj)],
        thumb_flags + inc + cfg_flags + [str(SRC_UI_CORE), "-o", str(core_obj)],
        thumb_flags + inc + cfg_flags + [str(SRC_UI_REGISTRY), "-o", str(reg_obj)],
        thumb_flags + inc + cfg_flags + [str(SRC_UI_HUB), "-o", str(hub_obj)],
        thumb_flags + inc + cfg_flags + [str(SRC_MOD_PARSE), "-o", str(parse_obj)],
        thumb_flags + inc + cfg_flags + [str(SRC_MOD_LOADER), "-o", str(loader_obj)],
        thumb_flags + inc + cfg_flags + [str(SRC_UI_ARENA), "-o", str(arena_obj)],
        thumb_flags + inc + cfg_flags + [str(SRC_UI_SERVICES), "-o", str(svc_obj)],
        thumb_flags + inc + cfg_flags + [str(SRC_NATIVE_HOOKS), "-o", str(nhook_obj)],
        thumb_flags + inc + cfg_flags + [str(SRC_CMD_PAGE), "-o", str(cmd_obj)],
        thumb_flags + inc + cfg_flags + [str(SRC_UI_WIFI), "-o", str(wifi_obj)],
        thumb_flags + inc + cfg_flags + [str(SRC_UI_SVC), "-o", str(svc_gen_obj)],
        thumb_flags + inc + cfg_flags + [str(SRC_LUT_VIEW), "-o", str(lv_obj)],
        thumb_flags + inc + [str(SRC_FSYS), "-o", str(fsys_obj)],
        thumb_flags + [str(SRC_UI_EVT_HOOK), "-o", str(huikh_obj)],
        thumb_flags + [str(SRC_PM_HOOK), "-o", str(pmhook_obj)],
        link + ["--strip-all", "-o", str(SO), *objs],      # 交付件：无 .symtab/.strtab
        link + ["--discard-all", "-o", str(SO_SYM), *objs],  # verify 取证用符号版
    ]


def verify(path: Path, sym_path: Path = None):
    import io
    from elftools.elf.elffile import ELFFile
    from elftools.elf.dynamic import DynamicSection
    from elftools.elf.sections import SymbolTableSection

    raw = path.read_bytes()
    elf = ELFFile(io.BytesIO(raw))
    sym_elf = elf
    if sym_path is not None:
        raw_sym = sym_path.read_bytes()
        sym_elf = ELFFile(io.BytesIO(raw_sym))
        # strip 只应移除非加载的符号表；逐 PT_LOAD 比对布局与已加载字节，确保符号取值可套用到交付件。
        seg = lambda e: [(ph["p_type"], ph["p_offset"], ph["p_vaddr"],
                          ph["p_filesz"], ph["p_memsz"], ph["p_flags"])
                         for ph in e.iter_segments()]
        assert seg(elf) == seg(sym_elf), "stripped/symbolized preload layout differs"
        for ph in elf.iter_segments():
            if ph["p_type"] == "PT_LOAD":
                off, sz = ph["p_offset"], ph["p_filesz"]
                # 首个 PT_LOAD 覆盖 ELF 头；e_shoff/e_shnum/e_shstrndx 随符号表增减变化，
                # 运行期不读这些字段，故从 ELF 头之后（52 B）起比对。
                beg = max(off, 52)
                assert raw[beg:off + sz] == raw_sym[beg:off + sz], \
                    "loaded bytes differ between stripped and symbolized preload"
    with path.open("rb") as fh:
        assert elf["e_machine"] == "EM_ARM", f"not an ARM ELF: {elf['e_machine']}"
        assert elf["e_type"] == "ET_DYN", f"not ET_DYN: {elf['e_type']}"
        assert elf["e_flags"] & 0xFF000000 == 0x05000000, "not EABI version 5"

        loads = [ph for ph in elf.iter_segments() if ph["p_type"] == "PT_LOAD"]
        assert loads, "no PT_LOAD segments"
        exec_segs = [ph for ph in loads if ph["p_flags"] & PF_X]
        assert exec_segs, "no executable PT_LOAD segment"
        text = exec_segs[0]
        text_vaddr, text_size = text["p_vaddr"], text["p_filesz"]
        assert text["p_offset"] == 0, "first executable segment is not file-backed at offset 0"
        # 文本段不设固定 32 KB 硬上限：deferred loader 按 manifest 的 span 整段
        # mmap，boot 映射前会做 range_free；这里只约束文本段不与其它 PT_LOAD
        # 重叠，整包 span 上限由下方 0x100000 断言兜住。
        assert 0 < text_size <= 0x100000, f"unexpected text size {text_size}"
        text_end = text_vaddr + text["p_memsz"]
        for ph in loads:
            if ph is text:
                continue
            seg_end = ph["p_vaddr"] + ph["p_memsz"]
            assert text_end <= ph["p_vaddr"] or seg_end <= text_vaddr, \
                f"text [{text_vaddr:#x},{text_end:#x}) overlaps PT_LOAD " \
                f"[{ph['p_vaddr']:#x},{seg_end:#x})"
        writable = [ph for ph in loads if ph["p_flags"] & PF_W]
        assert writable, "no writable PT_LOAD segment"

        dyn = next((s for s in elf.iter_sections() if isinstance(s, DynamicSection)), None)
        assert dyn is not None, "no .dynamic section"
        tags = {tag.entry.d_tag: tag.entry.d_val for tag in dyn.iter_tags()}
        assert "DT_INIT" in tags, "missing DT_INIT"
        assert "DT_NEEDED" not in tags, "unexpected DT_NEEDED"

        symtab = next((s for s in sym_elf.iter_sections()
                       if isinstance(s, SymbolTableSection) and s.name == ".symtab"), None)
        assert symtab is not None, "no .symtab in symbolized preload"
        symsrc = symtab
        all_syms = {}
        for sym in symsrc.iter_symbols():
            if sym.name and sym["st_shndx"] not in (SHN_UNDEF, "SHN_UNDEF"):
                all_syms[sym.name] = {
                    "value": sym["st_value"],
                    "size": sym["st_size"],
                    "type": sym["st_info"]["type"],
                }
        assert "zvc_preload_init" in all_syms, "zvc_preload_init not in .symtab"
        init_sym = all_syms["zvc_preload_init"]["value"]
        assert tags["DT_INIT"] == init_sym, (
            f"DT_INIT {tags['DT_INIT']:#x} != zvc_preload_init {init_sym:#x}")
        assert text_vaddr <= init_sym < text_vaddr + text_size, "DT_INIT outside executable segment"

        for sec in elf.iter_sections():
            if not isinstance(sec, SymbolTableSection) or not sec.name.startswith(".dynsym"):
                continue
            for sym in sec.iter_symbols():
                bind = sym["st_info"]["bind"]
                if sym["st_shndx"] in (SHN_UNDEF, "SHN_UNDEF") and bind in (STB_GLOBAL, STB_WEAK):
                    raise AssertionError(f"unresolved dynamic symbol: {sym.name}")

        reloc_types = set()
        reloc_offsets = []
        for sec in elf.iter_sections():
            if sec["sh_type"] in ("SHT_REL", "SHT_RELA"):
                for rel in sec.iter_relocations():
                    reloc_types.add(rel["r_info_type"])
                    off = rel["r_offset"]
                    assert off % 4 == 0, f"unaligned relocation offset {off:#x}"
                    assert any(ph["p_vaddr"] <= off < ph["p_vaddr"] + ph["p_memsz"]
                               and (ph["p_flags"] & PF_W)
                               for ph in loads), \
                        f"relocation offset {off:#x} outside writable segment"
                    reloc_offsets.append(off)
        assert reloc_types <= {23}, f"unexpected relocation types: {sorted(reloc_types)}"
        reloc_offsets.sort()
        assert len(set(reloc_offsets)) == len(reloc_offsets), "duplicate relocation offset"

        # Loader metadata: the deferred loader in the thin shell maps a fixed
        # base, copies every PT_LOAD file image and applies R_ARM_RELATIVE by
        # adding the base.  Emit the exact table so no constant is hand-copied.
        segments = [{
            "offset": ph["p_offset"],
            "vaddr": ph["p_vaddr"],
            "filesz": ph["p_filesz"],
            "memsz": ph["p_memsz"],
            "flags": ph["p_flags"],
        } for ph in loads]
        for seg in segments:
            assert seg["filesz"] <= seg["memsz"], "segment filesz > memsz"
        span = max(seg["vaddr"] + seg["memsz"] for seg in segments)
        span = (span + 0xFFF) & ~0xFFF
        assert 0 < span <= 0x100000, f"preload span {span:#x} out of range"

        strtab = elf.get_section_by_name(".dynstr")
        soname = None
        if "DT_SONAME" in tags and strtab is not None:
            soname = strtab.data()[tags["DT_SONAME"]:].split(b"\0", 1)[0].decode()
        assert soname == "libzvc_preload.so", f"unexpected soname: {soname}"

        for name in REQUIRED_SYMS:
            assert name in all_syms, f"missing required symbol: {name}"
        for name in THUMB_SYMS:
            v = all_syms[name]["value"]
            assert v & 1, f"{name} lost Thumb bit: {v:#x}"
        assert all_syms["zvc_ui_route_state"]["size"] == ROUTE_STATE_SIZE, \
            f"ZvcUiRouteState {all_syms['zvc_ui_route_state']['size']} B != {ROUTE_STATE_SIZE}"
        assert all_syms["zvc_ui_binding"]["size"] == BINDING_SIZE, \
            f"ZvcUiBinding {all_syms['zvc_ui_binding']['size']} B != {BINDING_SIZE}"
        for name in ("zvc_ui_route_state", "zvc_ui_binding"):
            v = all_syms[name]["value"]
            assert any(ph["p_vaddr"] <= v < ph["p_vaddr"] + ph["p_memsz"]
                       for ph in writable), f"{name} not in writable PT_LOAD: {v:#x}"

        # 链接段自注册门禁（docs/40-UI与菜单/42 §3.2）：链接器必须合成 __start/__stop，
        # 条目数正确，且每个条目都在已拷贝的可写段内并被 R_ARM_RELATIVE 覆盖。
        for name in ("__start_" + UI_MODULE_SECTION, "__stop_" + UI_MODULE_SECTION):
            assert name in all_syms, f"missing linker section symbol: {name}"
        ui_start = all_syms["__start_" + UI_MODULE_SECTION]["value"]
        ui_stop = all_syms["__stop_" + UI_MODULE_SECTION]["value"]
        assert ui_stop > ui_start, \
            f"{UI_MODULE_SECTION} empty: {ui_start:#x}..{ui_stop:#x}"
        assert (ui_stop - ui_start) % 4 == 0, "ui module section not 4-byte aligned"
        ui_count = (ui_stop - ui_start) // 4
        assert ui_count == UI_MODULE_COUNT, \
            f"ui module entries {ui_count} != expected {UI_MODULE_COUNT}"
        ui_seg = [ph for ph in writable
                  if ph["p_vaddr"] <= ui_start and ui_stop <= ph["p_vaddr"] + ph["p_filesz"]]
        assert ui_seg, \
            f"{UI_MODULE_SECTION} [{ui_start:#x},{ui_stop:#x}) not in file-backed writable PT_LOAD"

        def read_u32(va):
            for ph in loads:
                if ph["p_vaddr"] <= va < ph["p_vaddr"] + ph["p_filesz"]:
                    off = ph["p_offset"] + (va - ph["p_vaddr"])
                    return int.from_bytes(raw[off:off + 4], "little")
            raise AssertionError(f"VA {va:#x} not file-backed")

        for name in UI_MODULE_SYMS:
            assert name in all_syms, f"missing ui module descriptor: {name}"
        reg_syms = sorted(n for n in all_syms if n.startswith("a7c_ui_reg_"))
        assert len(reg_syms) == UI_MODULE_COUNT, \
            f"register entries {len(reg_syms)} != expected {UI_MODULE_COUNT}"
        got_mods = []
        for i in range(ui_count):
            entry_va = ui_start + 4 * i
            assert entry_va in reloc_offsets, \
                f"ui module entry {entry_va:#x} missing R_ARM_RELATIVE"
            ptr = read_u32(entry_va)
            assert ptr % 4 == 0, f"ui module pointer {ptr:#x} unaligned"
            match = [n for n in UI_MODULE_SYMS if all_syms[n]["value"] == ptr]
            assert match, f"ui module entry {entry_va:#x} -> {ptr:#x} not a descriptor"
            got_mods.append(match[0])
        assert sorted(got_mods) == sorted(UI_MODULE_SYMS), \
            f"ui module entries {got_mods} != {sorted(UI_MODULE_SYMS)}"

        symbols = {name: hex(all_syms[name]["value"]) for name in REQUIRED_SYMS}
        return {
            "e_flags": hex(elf["e_flags"]),
            "text": {"vaddr": hex(text_vaddr), "filesz": hex(text_size)},
            "dt_init": hex(tags["DT_INIT"]),
            "zvc_preload_init": hex(init_sym),
            "soname": soname,
            "relocation_types": sorted(reloc_types),
            "reloc_offsets": [hex(o) for o in reloc_offsets],
            "segments": [{k: hex(v) for k, v in seg.items()} for seg in segments],
            "span": hex(span),
            "dynamic_tags": sorted(tags),
            "symbols": symbols,
            "ui_modules": {
                "start": hex(ui_start),
                "stop": hex(ui_stop),
                "count": ui_count,
                "modules": got_mods,
            },
        }


def main():
    OUT.mkdir(exist_ok=True)
    try:
        SO_SYM.unlink()
    except OSError:
        pass
    for cmd in build_commands():
        print("+", " ".join(cmd))
        subprocess.run(cmd, check=True)
    info = verify(SO, SO_SYM if SO_SYM.exists() else None)
    try:
        SO_SYM.unlink()
    except OSError:
        pass
    data = SO.read_bytes()
    manifest = {
        "file": SO.name,
        "bytes": len(data),
        "md5": hashlib.md5(data).hexdigest(),
        "sha256": hashlib.sha256(data).hexdigest(),
        "symbols": info["symbols"],
        "state_size": ROUTE_STATE_SIZE,
        "binding_size": BINDING_SIZE,
        "elf": info,
        "assertions": [
            "DT_INIT", "no DT_NEEDED", "no unresolved dynsym", "EABI5/ARMv7",
            "required symbols", "Thumb bit", "route state 36B", "binding 32B",
            "a7c_ui_modules __start/__stop", "ui module entries relocated",
        ],
    }
    (OUT / "preload_manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
