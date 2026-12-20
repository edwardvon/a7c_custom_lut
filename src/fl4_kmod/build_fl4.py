"""Build and statically verify the A7C zvc_fl4.ko (M5.4: site patch sequence).

Site VAs, patch lengths and factory bytes are never hand-copied: they come from
src/sites/av-cam-sites.tsv (M1.7 evidence) and are re-checked byte-for-byte against the
shipped av-cam.bin.

The gamma hook is installed on the callee entry 0x63c43778 rather than on the
4-byte b.w site + trampoline cave: the old "cave" 0x63e3d488 turned out to be
reachable code, and patching it crashed im.elf on the first live-view entry.
The 14-byte stock prologue at 0x63c43778 ends exactly on its first bl.

Toolchain: the workspace zig (ZVC_ZIG, PATH, or a7c_wifi_agent/toolchain).
"""
import csv
import hashlib
import json
import os
import shutil
import struct
import subprocess
from pathlib import Path

from elftools.elf.elffile import ELFFile
from elftools.elf.sections import SymbolTableSection

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
WORKSPACE = HERE.parents[2]
OUT = HERE / "build"
SITES = ROOT / "src" / "sites" / "av-cam-sites.tsv"
IMAGE = ROOT / "source" / "av-cam.bin"
KO = OUT / "zvc_fl4.ko"
TOOL = OUT / "fl4_ctl.elf"
LOADER = OUT / "load_looks.elf"
HEADER = OUT / "fl4_sites.h"
GRID_PERM_HEADER = OUT / "grid_perm.h"
GRID_PERM_OFFSET = 0x927012
GRID_PERM_COUNT = 405
GRID_PERM_MD5 = "4e704a05a07e1e3d8458a2a8741991e1"
IMG_VA_BASE = 0x635C6000
VERMAGIC = "vermagic=3.0.27_nl-rt106+ SMP preempt mod_unload ARMv7 "
ALLOWED_RELOCS = {2: "R_ARM_ABS32", 28: "R_ARM_CALL", 29: "R_ARM_JUMP24"}
ALLOWED_UNDEF = {"printk", "stop_machine", "on_each_cpu", "kallsyms_lookup_name"}
SOURCES = ["module_fl4.c", "stub_fl4.c"]
ASM_SOURCES = ["meta_fl4.S"]


def zig_path():
    env = os.environ.get("ZVC_ZIG")
    if env:
        return Path(env)
    found = shutil.which("zig")
    if found:
        return Path(found)
    candidate = WORKSPACE / "a7c_wifi_agent" / "toolchain" / "zig" / "ziglang" / (
        "zig.exe" if os.name == "nt" else "zig")
    return candidate if candidate.exists() else None


def read_sites(image: bytes):
    rows = {}
    with SITES.open(newline="", encoding="utf-8") as fh:
        for row in csv.DictReader(fh, delimiter="\t"):
            if not row.get("id"):
                continue
            va = int(row["va"], 16)
            plen = int(row["patch_len"])
            orig = bytes.fromhex(row["orig_hex"])
            assert len(orig) == plen, f"{row['name']}: patch hex length mismatch"
            off = va - IMG_VA_BASE
            assert image[off:off + plen] == orig, f"{row['name']}: patch bytes differ"

            gva = int(row["gate_va"], 16)
            glen = int(row["gate_len"])
            gate = bytes.fromhex(row["gate_hex"])
            assert image[gva - IMG_VA_BASE:gva - IMG_VA_BASE + glen] == gate, \
                f"{row['name']}: gate bytes differ"
            assert image.count(gate) == 1, f"{row['name']}: gate window not unique"

            rows[row["name"]] = {
                "name": row["name"], "va": va, "len": plen, "orig": orig,
                "branch_target": row["branch_target"],
            }
    assert len(rows) == 7, f"expected 7 patch sites, got {len(rows)}"
    return rows


def c_array(name: str, data: bytes) -> str:
    body = ", ".join(f"0x{b:02x}" for b in data)
    return f"static const uint8_t {name}[{len(data)}] = {{ {body} }};\n"


def read_grid_perm(image: bytes):
    """Read the 405x u16 logical->physical table at av-cam 0x927012.

    The host packer stores logical node i at physical word perm[i]; the module
    and firmware then read those words in physical order. Assert the window is
    the verified A7C table and a true bijection before emitting it.
    """
    raw = image[GRID_PERM_OFFSET:GRID_PERM_OFFSET + GRID_PERM_COUNT * 2]
    assert len(raw) == GRID_PERM_COUNT * 2, "grid permutation window truncated"
    perm = list(struct.unpack(f"<{GRID_PERM_COUNT}H", raw))
    assert max(perm) < GRID_PERM_COUNT, f"grid perm out of range: {max(perm)}"
    assert sorted(perm) == list(range(GRID_PERM_COUNT)), "grid perm is not a bijection"
    digest = hashlib.md5(raw).hexdigest()
    assert digest == GRID_PERM_MD5, f"grid perm md5 {digest} != {GRID_PERM_MD5}"
    return perm, digest


def generate_grid_perm_header(perm):
    body = ", ".join(str(v) for v in perm)
    return ("#pragma once\n#include <stdint.h>\n\n"
            "/* Generated from av-cam 0x927012 (405x u16 logical->physical); do not edit. */\n"
            f"#define ZVC_GRID_PERM_COUNT {len(perm)}u\n"
            f"static const uint16_t zvc_grid_perm[{len(perm)}] = {{ {body} }};\n")


def generate_header(sites):
    order = [("COORD", "coord"), ("COORD_ENTRY", "coord_entry"), ("GRID", "grid"),
             ("PGAMMA", "pgamma"), ("PHOTO_GAMMA", "photo_gamma"),
             ("EC_GAMMA", "ec_gamma"), ("EC_RETURN", "ec_return")]
    out = ["#pragma once\n", "#include <stdint.h>\n\n",
           "/* Generated from src/sites/av-cam-sites.tsv + av-cam.bin; do not edit. */\n"]
    for name, macro in order:
        s = sites[name]
        out.append(f"#define ZVC_{macro.upper()}_VA 0x{s['va']:08x}u\n")
        out.append(f"#define ZVC_{macro.upper()}_LEN {s['len']}u\n")
        out.append(c_array(f"zvc_{macro}_orig", s["orig"]))
    return "".join(out)


def compile_commands(zig: Path):
    common = [str(zig), "cc", "-target", "arm-linux-gnueabi", "-mcpu=arm926ej_s", "-marm",
              "-Os", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
              "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fno-pic",
              "-nostdlib", "-c"]
    objs = []
    cmds = []
    for src in SOURCES + ASM_SOURCES:
        obj = OUT / (Path(src).stem + ".o")
        cmds.append(common + [str(HERE / src), "-o", str(obj)])
        objs.append(obj)
    link = [str(zig), "ld.lld", "-m", "armelf_linux_eabi", "-r",
            "-T", str(HERE / "zvc_kmod.ld"), "-o", str(KO)]
    link += [str(o) for o in objs]
    cmds.append(link)
    return cmds


def build_static_userland(zig: Path, src: str, out: Path):
    cmd = [str(zig), "cc", "-target", "arm-linux-gnueabi", "-mcpu=arm926ej_s",
           "-marm", "-Os", "-ffreestanding", "-fno-builtin",
           "-fno-stack-protector", "-fno-unwind-tables",
           "-fno-asynchronous-unwind-tables", "-fno-pic", "-nostdlib", "-static",
           "-Wl,--build-id=none", "-Wl,-e,_start",
           str(HERE / src), "-o", str(out)]
    print("+", " ".join(cmd))
    subprocess.run(cmd, check=True)


def verify_tool(path: Path):
    with path.open("rb") as fh:
        elf = ELFFile(fh)
        assert elf["e_machine"] == "EM_ARM", elf["e_machine"]
        assert elf["e_type"] == "ET_EXEC", elf["e_type"]
        assert elf["e_flags"] & 0xFF000000 == 0x05000000, hex(elf["e_flags"])
        assert elf["e_entry"] != 0, "entry"
        assert not any(seg["p_type"] == "PT_INTERP" for seg in elf.iter_segments()), \
            "tool must be static"
        return {"bytes": path.stat().st_size, "entry": hex(elf["e_entry"])}


def verify(path: Path):
    with path.open("rb") as fh:
        elf = ELFFile(fh)
        assert elf["e_machine"] == "EM_ARM", elf["e_machine"]
        assert elf["e_type"] == "ET_REL", elf["e_type"]
        assert elf["e_flags"] & 0xFF000000 == 0x05000000, hex(elf["e_flags"])

        modinfo = elf.get_section_by_name(".modinfo")
        assert modinfo is not None, "no .modinfo"
        strings = [x.decode("latin1") for x in modinfo.data().split(b"\0") if x]
        assert VERMAGIC in strings, strings

        tm = elf.get_section_by_name(".gnu.linkonce.this_module")
        assert tm is not None and tm["sh_size"] == 0x13C, "this_module size"
        tmdata = tm.data()
        assert tmdata[0x0C:0x14] == b"zvc_fl4\0", tmdata[0x0C:0x14]

        symtab = next(s for s in elf.iter_sections()
                      if isinstance(s, SymbolTableSection) and s.name == ".symtab")
        symbols = {s.name: s for s in symtab.iter_symbols() if s.name}
        assert "init_module" in symbols, "init_module missing"
        assert "cleanup_module" not in symbols, "must stay resident (no cleanup_module)"
        assert "__this_module" in symbols, "__this_module missing"

        undefined = sorted(n for n, s in symbols.items()
                           if s["st_shndx"] in (0, "SHN_UNDEF"))
        extra = [n for n in undefined if n not in ALLOWED_UNDEF]
        assert not extra, f"unexpected undefined symbols: {extra}"

        reloc_types = {}
        init_relocs = []
        for sec in elf.iter_sections():
            if sec["sh_type"] not in ("SHT_REL", "SHT_RELA"):
                continue
            for rel in sec.iter_relocations():
                t = rel["r_info_type"]
                reloc_types[t] = reloc_types.get(t, 0) + 1
                assert t in ALLOWED_RELOCS, f"reloc type {t} in {sec.name}"
                if sec.name == ".rel.gnu.linkonce.this_module":
                    init_relocs.append((rel["r_offset"],
                                        symbols[symtab.get_symbol(rel["r_info_sym"]).name].name))
        assert init_relocs == [(0xBC, "init_module")], init_relocs
        assert int.from_bytes(tmdata[0x134:0x138], "little") == 0, "exit must be 0"

        return {
            "bytes": path.stat().st_size,
            "modinfo": strings,
            "undefined": undefined,
            "relocs": {ALLOWED_RELOCS[k]: v for k, v in sorted(reloc_types.items())},
        }


def main():
    OUT.mkdir(exist_ok=True)
    zig = zig_path()
    if zig is None:
        raise SystemExit("No zig found: set ZVC_ZIG")

    image = IMAGE.read_bytes()
    sites = read_sites(image)
    header = generate_header(sites)
    HEADER.write_text(header, encoding="utf-8")
    perm, perm_md5 = read_grid_perm(image)
    GRID_PERM_HEADER.write_text(generate_grid_perm_header(perm), encoding="utf-8")

    for cmd in compile_commands(zig):
        print("+", " ".join(cmd))
        subprocess.run(cmd, check=True)

    info = verify(KO)
    build_static_userland(zig, "fl4_ctl.c", TOOL)
    tool_info = verify_tool(TOOL)
    build_static_userland(zig, "load_looks.c", LOADER)
    loader_info = verify_tool(LOADER)
    data = KO.read_bytes()
    tool_data = TOOL.read_bytes()
    loader_data = LOADER.read_bytes()
    manifest = {
        "file": KO.name,
        "bytes": len(data),
        "md5": hashlib.md5(data).hexdigest(),
        "sha256": hashlib.sha256(data).hexdigest(),
        "tool": {
            "file": TOOL.name,
            "bytes": len(tool_data),
            "md5": hashlib.md5(tool_data).hexdigest(),
            "sha256": hashlib.sha256(tool_data).hexdigest(),
            "elf": tool_info,
        },
        "loader": {
            "file": LOADER.name,
            "bytes": len(loader_data),
            "md5": hashlib.md5(loader_data).hexdigest(),
            "sha256": hashlib.sha256(loader_data).hexdigest(),
            "elf": loader_info,
            "bundle": "/tmp/jiritsu/a7c_looks.bin (default, argv[1] overrides)",
        },
        "sites": [{"name": s["name"], "va": hex(s["va"]), "len": s["len"]}
                  for s in sites.values()],
        "grid_permutation": {"offset": hex(GRID_PERM_OFFSET),
                             "count": len(perm), "md5": perm_md5,
                             "bijection": True},
        "assertions": ["ET_REL/EM_ARM/EABI5", "vermagic byte-identical to stock",
                       "grid perm 0x927012: 405-entry bijection (module self-check)",
                       "this_module 0x13c, name@0x0c, init@0xbc, exit=0",
                       "relocs subset {ABS32,CALL,JUMP24}",
                       "undefined subset {printk,stop_machine,on_each_cpu,"
                       "kallsyms_lookup_name}",
                       "no trampoline cave: gamma hook on callee entry 0x63c43778",
                       "M5.5 double-buffer + seqlock; M5.6 fd 0x7e57-0x7e5e",
                       "M6 catalog: 18 x 2048B slot packets, CRC32 digest commit",
                       "A7C active patches: 5 sites (COORD/GRID/PHOTO_GAMMA/PGAMMA/"
                       "COORD_ENTRY style immunity); EC_GAMMA/EC_RETURN gated but not "
                       "installed (ZV-E10-only path; A7C uses preview/photo gamma hooks)"],
        "elf": info,
    }
    (OUT / "fl4_manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
