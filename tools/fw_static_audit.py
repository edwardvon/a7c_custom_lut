"""Static (read-only) audit of the A7C 2.02 firmware libraries.

Verifies the reference-library (R2 mlv2) hook table and answers the questions in
docs/30-色彩与训练/14 (S1-S5).  Nothing here touches a camera or writes device memory.

Usage:
  python fw_static_audit.py elf     # ELF layout + symbol inventory
  python fw_static_audit.py syms    # search interesting symbols
  python fw_static_audit.py hooks   # verify the three view hooks at +0x68E0
  python fw_static_audit.py xref    # find callers / data refs of openLevel2Popup
  python fw_static_audit.py tabbar  # tab-bar slot constants (B1 re-verify)
  python fw_static_audit.py strings # ModsTabLook / alcor strings (B2/F3 re-verify)
"""
import os
import sys
from pathlib import Path
from elftools.elf.elffile import ELFFile
from elftools.elf.sections import SymbolTableSection
from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WORKSPACE = ROOT.parent
LIB = (WORKSPACE / "a7c_fw" / "2.02" / "firmware.tar_unpacked" / "0700_part_image"
       / "dev" / "nflasha15_unpacked" / "lib")
VIEW = LIB / "viewUnified2.so"
if os.environ.get("AUDIT_SO"):
    VIEW = Path(os.environ["AUDIT_SO"])
LIBOBJ = LIB / "libObj.so"
CAUTION = LIB / "CautionConfig.so"

BASE_VA = 0x16529000

HOOKS = {
    "set_root": 0x800BC0,
    "refresh": 0x800FF8,
    "open_item": 0x8015BC,
}


def load(path):
    with open(path, "rb") as f:
        data = f.read()
    elf = ELFFile(open(path, "rb"))
    return data, elf


def elf_layout():
    data, elf = load(VIEW)
    print(f"file={VIEW}  size={len(data):#x}")
    print(f"arch={elf.get_machine_arch()}  entry={elf.header['e_entry']:#x}")
    print("-- program headers --")
    for s in elf.iter_segments():
        if s["p_type"] == "PT_LOAD":
            print(f"  LOAD off={s['p_offset']:#x} va={s['p_vaddr']:#x} "
                  f"filesz={s['p_filesz']:#x} memsz={s['p_memsz']:#x} flags={s['p_flags']}")
    print("-- section headers --")
    for sec in elf.iter_sections():
        if sec["sh_flags"] & 0x2 or sec.name in (".text", ".rodata", ".data"):
            print(f"  {sec.name:24s} addr={sec['sh_addr']:#x} off={sec['sh_offset']:#x} "
                  f"size={sec['sh_size']:#x} flags={sec['sh_flags']:#x}")
    # symbol tables
    for sec in elf.iter_sections():
        if isinstance(sec, SymbolTableSection):
            n = sec.num_symbols()
            print(f"-- symtab {sec.name}: {n} symbols")


def interesting(name):
    keys = ("openLevel", "Level2", "Popup", "setText", "SetText", "setMode",
            "SetMode", "MenuListTab", "MenuTab", "select", "Select", "hook",
            "genLabel", "GEN_Label", "Label", "TabBar", "tab")
    return any(k in name for k in keys)


def search_syms():
    _, elf = load(VIEW)
    hits = []
    for sec in elf.iter_sections():
        if isinstance(sec, SymbolTableSection):
            for sym in sec.iter_symbols():
                nm = sym.name
                if nm and interesting(nm):
                    hits.append((sym["st_value"], sym["st_size"], nm))
    hits.sort()
    print(f"interesting symbols in viewUnified2.so: {len(hits)}")
    for v, sz, nm in hits[:400]:
        print(f"  {v:#010x} {sz:#8x} {nm}")


def verify_hooks():
    data, _ = load(VIEW)
    for name, off in HOOKS.items():
        win = data[off:off + 16]
        md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
        ins = [f"{i.mnemonic} {i.op_str}" for i in md.disasm(win, BASE_VA + off)]
        print(f"{name:10s} off={off:#x} va={BASE_VA + off:#x} uniq={data.count(win)}")
        for s in ins:
            print(f"     {s}")


def iter_bl():
    """Linear-sweep the .text of viewUnified2.so and yield BL/BLX target VAs."""
    data, elf = load(VIEW)
    text = None
    for sec in elf.iter_sections():
        if sec.name == ".text":
            text = sec
            break
    if text is None:
        print("no .text")
        return
    body = text.data()
    base = text["sh_addr"]
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    md.skipdata = True
    for ins in md.disasm(body, base):
        if ins.mnemonic in ("bl", "blx") and "#" in ins.op_str:
            try:
                tgt = int(ins.op_str.split("#")[-1], 0)
            except ValueError:
                continue
            yield ins.address, tgt, f"{ins.mnemonic} {ins.op_str}"


def xref(target_off):
    data, _ = load(VIEW)
    tgt = BASE_VA + target_off
    thumb = tgt | 1
    print(f"target openLevel2Popup va={tgt:#x} thumb={thumb:#x}")
    # 1) BL / BLX direct
    print("-- direct BL/BLX --")
    cnt = 0
    for addr, t, text in iter_bl():
        if t in (tgt, thumb):
            print(f"  {addr:#x}: {text}")
            cnt += 1
    print(f"  total={cnt}")
    # 2) literal words anywhere in file
    print("-- literal words equal to target (data refs / vtables) --")
    import struct
    needles = {struct.pack("<I", tgt): "va", struct.pack("<I", thumb): "thumb"}
    for needle, tag in needles.items():
        start = 0
        hits = []
        while True:
            i = data.find(needle, start)
            if i < 0:
                break
            hits.append(i)
            start = i + 1
        print(f"  {tag}: {len(hits)} hit(s): {[hex(h) for h in hits[:40]]}")

    # 3) for each literal site, find PC-relative ldr that points at it
    print("-- code that PC-relative-loads a literal site --")
    lit_offs = []
    for needle in needles:
        start = 0
        while True:
            i = data.find(needle, start)
            if i < 0:
                break
            lit_offs.append(i)
            start = i + 1
    for lo in lit_offs:
        lit_va = BASE_VA + lo
        found = False
        # thumb ldr pc-relative literal: search a window of 0x400 bytes before
        md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
        win_start = max(0, lo - 0x400)
        for ins in md.disasm(data[win_start:lo + 4], BASE_VA + win_start):
            if ins.mnemonic in ("ldr", "ldr.w") and "pc" in ins.op_str:
                print(f"  lit@{lit_va:#x} <- {ins.address:#x}: {ins.mnemonic} {ins.op_str}")
                found = True
        if not found:
            print(f"  lit@{lit_va:#x} (no ldr found nearby)")


def tabbar():
    data, _ = load(VIEW)
    import struct
    print("-- tab-bar constants re-verify (B1) --")
    for val, label in [(0xB9C, "0xb9c"), (0x1A7C, "0x1a7c"), (0x220, "stride 0x220"),
                       (6, "cap 6 (too common)")]:
        if label.startswith("cap"):
            print(f"  {label}: skipped (too common)")
            continue
        for width, fmt in ((2, "<H"), (4, "<I")):
            needle = struct.pack(fmt, val)
            hits = []
            start = 0
            while True:
                i = data.find(needle, start)
                if i < 0:
                    break
                hits.append(i)
                start = i + 1
            print(f"  {label} as u{width*8}: {len(hits)} hit(s) first={[hex(h) for h in hits[:10]]}")
    # look for add.w rX,rY,#0xb9c style immediates is hard; instead disassemble
    # around the set_root hook which reads the tab table.
    print("-- tab table access near set_root hook --")
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    win = data[0x800BC0:0x800BC0 + 0x120]
    for ins in md.disasm(win, BASE_VA + 0x800BC0):
        print(f"  {ins.address:#x}: {ins.mnemonic} {ins.op_str}")


def vamap():
    """Return (data, elf, list of (va_start, va_end, off_start))."""
    data, elf = load(VIEW)
    segs = []
    for s in elf.iter_segments():
        if s["p_type"] == "PT_LOAD":
            segs.append((s["p_vaddr"], s["p_vaddr"] + s["p_filesz"], s["p_offset"]))
    return data, elf, segs


def va_to_off(segs, va):
    for vs, ve, off in segs:
        if vs <= va < ve:
            return off + (va - vs)
    return None


def read_u32(data, off):
    import struct
    return struct.unpack_from("<I", data, off)[0]


def sym_table():
    _, elf = load(VIEW)
    out = []
    for sec in elf.iter_sections():
        if isinstance(sec, SymbolTableSection):
            for sym in sec.iter_symbols():
                out.append((sym.name, sym["st_value"], sym["st_size"],
                            sym["st_info"]["type"], sym["st_shndx"]))
    return out


def symgrep(substr):
    rows = [r for r in sym_table() if substr in r[0]]
    rows.sort(key=lambda r: r[1])
    print(f"symbols containing '{substr}': {len(rows)}")
    for name, val, size, typ, shndx in rows:
        tag = "DEF" if shndx not in ("SHN_UNDEF", 0) else "UND"
        print(f"  {tag} {val:#010x} {size:#8x} {name}")


def reloc_to(target_off, include_thumb=True):
    """Find R_ARM_RELATIVE slots whose in-place addend == target (2.02 vaddr)."""
    import struct
    data, elf, segs = vamap()
    want = {target_off}
    if include_thumb:
        want.add(target_off | 1)
    print(f"-- relocations pointing to {[hex(w) for w in want]} --")
    hits = []
    for sec in elf.iter_sections():
        if sec.name not in (".rel.dyn",):
            continue
        for rel in sec.iter_relocations():
            roff = rel["r_offset"]
            fo = va_to_off(segs, roff)
            if fo is None:
                continue
            val = read_u32(data, fo)
            if val in want:
                hits.append((roff, val, rel["r_info_type"]))
    for roff, val, typ in hits:
        print(f"  slot_va={roff:#010x} addend={val:#010x} type={typ}")
        # dump neighbours 3 words each side to identify the vtable
        for d in range(-3, 4):
            va = roff + d * 4
            fo = va_to_off(segs, va)
            if fo is None:
                continue
            wv = read_u32(data, fo)
            mark = "<<" if d == 0 else "  "
            print(f"      {mark} {va:#010x} = {wv:#010x}  {annotate_target(wv)}")
    print(f"  total={len(hits)}")
    return hits


def vtable(cls):
    """Locate _ZTV<class> and print its pointer slots (via reloc addends)."""
    import struct
    data, elf, segs = vamap()
    rows = [r for r in sym_table() if r[0] == f"_ZTV{cls}"]
    if not rows:
        print(f"no _ZTV{cls}")
        return
    vstart = rows[0][1]
    # find next _ZTV symbol to bound the table
    all_z = sorted([r[1] for r in sym_table() if r[0].startswith("_ZTV")])
    vend = next((v for v in all_z if v > vstart), vstart + 0x400)
    print(f"_ZTV{cls} va={vstart:#x} .. {vend:#x} ({(vend-vstart)//4} slots)")
    # relocation addends in this range
    addends = {}
    for sec in elf.iter_sections():
        if sec.name != ".rel.dyn":
            continue
        for rel in sec.iter_relocations():
            roff = rel["r_offset"]
            if vstart <= roff < vend:
                fo = va_to_off(segs, roff)
                addends[roff] = read_u32(data, fo)
    for va in range(vstart, vend, 4):
        val = addends.get(va)
        if val is None:
            fo = va_to_off(segs, va)
            val = read_u32(data, fo) if fo is not None else 0
        name = ""
        if val:
            for nm, sv, sz, typ, shndx in sym_table():
                if sv == (val & ~1) and sv:
                    name = nm
                    break
        print(f"  +{(va-vstart)//4:02d} {va:#010x} = {val:#010x}  {name}")


def sym_by_name(name):
    best = None
    for nm, val, sz, typ, shndx in sym_table():
        if nm == name and val:
            return (nm, val, sz)
        if name in nm and val and best is None:
            best = (nm, val, sz)
    return best


def annotate_target(va):
    for nm, val, sz, typ, shndx in sym_table():
        if val and (val & ~1) == (va & ~1):
            return nm
    return ""


def disasm_symbol(name):
    data, elf, segs = vamap()
    hit = sym_by_name(name)
    if not hit:
        print(f"symbol not found: {name}")
        return
    nm, val, sz = hit
    start = val & ~1
    print(f"== {nm} va={val:#x} size={sz:#x} ==")
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    md.detail = True
    code = data[va_to_off(segs, start):va_to_off(segs, start) + sz + 8]
    for ins in md.disasm(code, start):
        if ins.address >= start + sz:
            break
        note = ""
        if ins.mnemonic in ("bl", "blx") and "#" in ins.op_str:
            try:
                t = int(ins.op_str.split("#")[-1], 0)
                note = "-> " + annotate_target(t)
            except ValueError:
                pass
        if ins.mnemonic in ("ldr", "ldr.w") and "pc" in ins.op_str:
            # resolve literal
            try:
                t = int(ins.op_str.split("#")[-1].rstrip("]"), 0)
                lit_addr = (ins.address + 4) & ~3
                lit_addr += t if abs(t) < 0x1000 and t >= 0 else 0
                fo = va_to_off(segs, lit_addr)
                if fo is not None:
                    wv = read_u32(data, fo)
                    note = f"; lit[{lit_addr:#x}]={wv:#x} {annotate_target(wv)}"
            except Exception:
                pass
        if ins.mnemonic == "ldr" and "[" in ins.op_str and "#" in ins.op_str:
            note = note or ""
        print(f"  {ins.address:#010x}: {ins.bytes.hex():<10s} {ins.mnemonic} {ins.op_str}  {note}")


def xrefreloc(symname):
    data, elf, segs = vamap()
    # locate dynsym
    dyn = None
    for sec in elf.iter_sections():
        if isinstance(sec, SymbolTableSection):
            dyn = sec
            break
    if dyn is None:
        print("no dynsym")
        return
    idxs = {}
    for i, sym in enumerate(dyn.iter_symbols()):
        if sym.name == symname:
            idxs[i] = (sym["st_value"], sym["st_size"])
    print(f"target symbol {symname}: {[(i, hex(v[0]), v[1]) for i, v in idxs.items()]}")
    tvals = {(v[0] & ~1) for v in idxs.values()}
    n_rel = 0
    by_type = {}
    for sec in elf.iter_sections():
        if sec.name != ".rel.dyn":
            continue
        for rel in sec.iter_relocations():
            n_rel += 1
            t = rel["r_info_type"]
            by_type[t] = by_type.get(t, 0) + 1
            roff = rel["r_offset"]
            fo = va_to_off(segs, roff)
            inplace = read_u32(data, fo) if fo is not None else 0
            si = rel["r_info_sym"]
            name = dyn.get_symbol(si).name if si < dyn.num_symbols() else ""
            if si in idxs or (t == 23 and (inplace & ~1) in tvals):
                print(f"  slot={roff:#010x} type={t} symidx={si} {name} inplace={inplace:#010x}")
    print(f"total .rel.dyn entries={n_rel} types={by_type}")


def symat(addr):
    for name, val, size, typ, shndx in sym_table():
        if val and (val & ~1) <= addr < (val & ~1) + max(size, 1):
            print(f"  {addr:#010x} in {name} (start={val:#x} size={size:#x})")
            return
    print(f"  {addr:#010x} no containing symbol")


def strings():
    data, _ = load(VIEW)
    for needle in (b"ModsTabLook", b"alcor", b"tab_look", b"Mods"):
        i = data.find(needle)
        print(f"viewUnified2.so '{needle.decode()}': {'found @ %#x' % i if i >= 0 else 'NOT FOUND'}")
    for path, label in ((LIBOBJ, "libObj.so"), (CAUTION, "CautionConfig.so")):
        d = path.read_bytes()
        for needle in (b"ModsTabLook", b"alcor"):
            i = d.find(needle)
            print(f"{label} '{needle.decode()}': {'found @ %#x' % i if i >= 0 else 'NOT FOUND'}")


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else "elf"
    if cmd == "elf":
        elf_layout()
    elif cmd == "syms":
        search_syms()
    elif cmd == "hooks":
        verify_hooks()
    elif cmd == "xref":
        xref(HOOKS["open_item"])
    elif cmd == "tabbar":
        tabbar()
    elif cmd == "strings":
        strings()
    elif cmd == "symgrep":
        symgrep(sys.argv[2])
    elif cmd == "reloc":
        reloc_to(int(sys.argv[2], 0))
    elif cmd == "vtable":
        vtable(sys.argv[2])
    elif cmd == "dis":
        disasm_symbol(sys.argv[2])
    elif cmd == "xrefreloc":
        xrefreloc(sys.argv[2])
    elif cmd == "symat":
        symat(int(sys.argv[2], 0))
    else:
        print(__doc__)
