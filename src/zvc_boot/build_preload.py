"""Build and statically verify the A7C preload shim (M3).

Produces build/libzvc_preload.so with DT_INIT=zvc_preload_init and no external
DT_NEEDED entries, then asserts the ELF properties required by M3.2.

Toolchain resolution: ZVC_ARM_TOOLCHAIN (arm-none-eabi-*) if set, otherwise zig
cc (ZVC_ZIG, PATH, or the workspace copy under a7c_wifi_agent/toolchain).
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
OUT = HERE / "build"
SRC = HERE / "libzvc_preload.c"
SO = OUT / "libzvc_preload.so"

PF_X = 1
STB_GLOBAL, STB_WEAK = 1, 2
SHN_UNDEF = 0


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


def build_command():
    toolchain = os.environ.get("ZVC_ARM_TOOLCHAIN")
    if toolchain:
        gcc = Path(toolchain) / ("arm-none-eabi-gcc.exe" if os.name == "nt" else "arm-none-eabi-gcc")
        if gcc.exists():
            return [[
                str(gcc), "-march=armv7-a", "-marm", "-fPIC", "-Os", "-ffreestanding",
                "-fno-builtin", "-fno-stack-protector", "-fno-unwind-tables",
                "-fno-asynchronous-unwind-tables", "-nostdlib", "-shared",
                "-Wl,-init,zvc_preload_init", "-Wl,-soname,libzvc_preload.so",
                "-Wl,--build-id=none", str(SRC), "-o", str(SO),
            ]]
    zig = zig_path()
    if zig is None:
        raise SystemExit("No ARM toolchain: set ZVC_ARM_TOOLCHAIN or ZVC_ZIG")
    obj = OUT / "libzvc_preload.o"
    # zig's cc driver rejects -Wl,--init, so compile then link with lld directly.
    return [
        [
            str(zig), "cc", "-target", "arm-linux-gnueabi", "-mcpu=cortex_a9", "-marm",
            "-fPIC", "-Os", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
            "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-nostdlib",
            "-c", str(SRC), "-o", str(obj),
        ],
        [
            str(zig), "ld.lld", "-m", "armelf_linux_eabi", "-shared", "--no-rosegment",
            "--init=zvc_preload_init", "--soname=libzvc_preload.so", "--build-id=none",
            "-o", str(SO), str(obj),
        ],
    ]


def verify(path: Path):
    from elftools.elf.elffile import ELFFile
    from elftools.elf.dynamic import DynamicSection
    from elftools.elf.sections import SymbolTableSection

    with path.open("rb") as fh:
        elf = ELFFile(fh)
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
        assert 0 < text_size <= 32768, f"unexpected text size {text_size}"

        dyn = next((s for s in elf.iter_sections() if isinstance(s, DynamicSection)), None)
        assert dyn is not None, "no .dynamic section"
        tags = {tag.entry.d_tag: tag.entry.d_val for tag in dyn.iter_tags()}
        assert "DT_INIT" in tags, "missing DT_INIT"
        assert "DT_NEEDED" not in tags, "unexpected DT_NEEDED"

        symtab = next((s for s in elf.iter_sections()
                       if isinstance(s, SymbolTableSection) and s.name == ".symtab"), None)
        init_sym = None
        if symtab is not None:
            for sym in symtab.iter_symbols():
                if sym.name == "zvc_preload_init":
                    init_sym = sym["st_value"]
                    break
        assert init_sym is not None, "zvc_preload_init not in .symtab"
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
        for sec in elf.iter_sections():
            if sec["sh_type"] in ("SHT_REL", "SHT_RELA"):
                for rel in sec.iter_relocations():
                    reloc_types.add(rel["r_info_type"])
        assert reloc_types <= {23}, f"unexpected relocation types: {sorted(reloc_types)}"

        strtab = elf.get_section_by_name(".dynstr")
        soname = None
        if "DT_SONAME" in tags and strtab is not None:
            soname = strtab.data()[tags["DT_SONAME"]:].split(b"\0", 1)[0].decode()
        assert soname == "libzvc_preload.so", f"unexpected soname: {soname}"

        return {
            "e_flags": hex(elf["e_flags"]),
            "text": {"vaddr": hex(text_vaddr), "filesz": hex(text_size)},
            "dt_init": hex(tags["DT_INIT"]),
            "zvc_preload_init": hex(init_sym),
            "soname": soname,
            "relocation_types": sorted(reloc_types),
            "dynamic_tags": sorted(tags),
        }


def main():
    OUT.mkdir(exist_ok=True)
    for cmd in build_command():
        print("+", " ".join(cmd))
        subprocess.run(cmd, check=True)
    info = verify(SO)
    data = SO.read_bytes()
    manifest = {
        "file": SO.name,
        "bytes": len(data),
        "md5": hashlib.md5(data).hexdigest(),
        "sha256": hashlib.sha256(data).hexdigest(),
        "elf": info,
        "assertions": ["DT_INIT", "no DT_NEEDED", "no unresolved dynsym", "EABI5/ARMv7"],
    }
    (OUT / "preload_manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
