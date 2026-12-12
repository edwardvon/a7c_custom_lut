"""Build and statically verify the A7C custom-color-menu blob (M7.4).

Blob contract (same as the blueprint's style_menu.bin):
  * linked at virtual address 0, no file header;
  * length and CRC32 are recorded outside the blob (zvc_boot check_image);
  * every self-reference is listed in menu_relocations[] as a uint16 offset and
    fixed up at install time with put32(image + site, get32(image + site) + load).

The hook site is never hand-copied: the gate bytes, the 16-byte replay window
and the trampoline immediates are read from the shipped viewUnified2.so.
"""
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import zlib
from pathlib import Path

import keystone as ks
from capstone import CS_ARCH_ARM, CS_MODE_THUMB, Cs
from elftools.elf.elffile import ELFFile
from elftools.elf.sections import SymbolTableSection

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
WORKSPACE = HERE.parents[2]
OUT = HERE / "build"
ELF = OUT / "style_menu.elf"
BLOB = OUT / "style_menu.bin"
HEADER = OUT / "menu_blob.h"
VIEW = ROOT / "source" / "viewUnified2.so"
UXC = ROOT / "source" / "string_simplifiedchinese.uxc"

# Every text id the payload references, with the exact string the shipped
# table must hold.  A wrong slot silently renders another menu's label, so the
# build refuses to emit a blob unless each id resolves to this text.
RES_TEXT = {
    0x0204E0DE: "自定义",    # tab heading (page resid 0)
    0x0204E003: "",          # blank default
    0x0204E0C1: "关",        # row 1 option 1
    0x0204E4BB: "开",        # row 1 option 2
    0x0204E082: "调整",      # row 2 fallback option 1
    0x0204E0AA: "取消",      # row 2 fallback option 2 / row 3 option 2
}
# 两行标题使用私有 resid：表内必须不存在，由运行期 setText 桩提供文本，
# 这样原厂共享同名词条的菜单行不受影响。
# 0x0204FFF1..FFFA：LUT包 / LUT选择 / LUT刷新 / 各刷新结果 / 关闭
PRIV_RESIDS = tuple(0x0204FFF1 + i for i in range(10))
# 结果文案（index 3..8：刷新成功/已是最新/未找到LUT包/包错误/模块拒绝/读包失败）。
# 弹层标题用这些 resid 显示时，桩顺带把第三行标题 resid 复位为「LUT刷新」，
# 否则关闭弹层后页面重建会一直显示最后一次刷新结果。
RESULT_IDX = tuple(range(3, 9))
# row3_items[0] 是 {id, flags, value} 三元组：0x264 是数组起点，value 在 +8。
ROW3_ITEMS_OFF = 0x264
ROW3_VALUE_OFF = ROW3_ITEMS_OFF + 8     # 0x26C（payload.c 对数组起点有断言）
RES_ICONS = (0x020CC109, 0x020CC115, 0x020CC12B)  # native tab icon triple

# 私有标题的文本由 GEN_Label::setText 入口桩提供（L3 内存补丁，重启复原）。
# libObj 固定映射 0x063DA000、viewUnified2 固定 0x16529000，桩里的绝对地址
# 因此可静态定死；桩与入口跳板随冷启动注入一起安装。
LIBOBJ_BASE = 0x063DA000
VU2_BASE = 0x16529000
SETTEXT_ENTRY_OFF = 0x1163A4        # GEN_Label::setText(u32)，运行期 0x064F03A4
SETTEXT_DIRECT_OFF = 0x11556E       # GEN_Label::setTextDirect(char const*)
SETTEXT_ORIG8 = bytes.fromhex("d0f8dc322de9f041")  # ldr.w r3,[r0,#0x2dc]; push.w {r4-r8,lr}
SETTEXT_TEXTS = ("LUT包", "LUT选择", "LUT刷新", "刷新成功", "已是最新",
                 "未找到LUT包", "包错误", "模块拒绝", "读包失败", "关闭")

GATE_VA = 0x800BBE
GATE = bytes.fromhex("98b5044600af51b100f5c233")
HOOK_VA = GATE_VA + 2          # stock push runs natively
HOOK_LEN = 16
RESUME1 = HOOK_VA + HOOK_LEN   # first non-replayed instruction
RESUME2_OFF = 0x1C             # cbz target, relative to HOOK_VA
RESUME2_HEAD = bytes.fromhex("084698bd")  # mov r0,r1; pop {r3,r4,r7,pc}

# M8.4「进入/确认」站点：行确认回调（vtable 槽 0x12DA8）的 8 字节序言。
# 与蓝本 PAS_MenuListTab::openLevel2Popup 的 8 B 钩子同构。
ENTER_VA = 0x8015BC
ENTER_LEN = 8
ENTER_BYTES = bytes.fromhex("00f5c23303f52c73")
ENTER_RESUME = ENTER_VA + ENTER_LEN   # push.w {r4-r8,sb,lr}
ENTER_RESUME_HEAD = bytes.fromhex("2de9f043")
# 0x12DA0 起的 16 B 方法描述记录 {0x000a0012, 名称偏移, Thumb 入口, 栈帧}；
# 名称偏移相对 .dynstr，指向 _ZN15PAS_MenuListTab15openLevel2PopupEP18CmnViewSettingNode
# ⇒ 与蓝本 lv_view 钩的 PAS_MenuListTab::openLevel2Popup(CmnViewSettingNode*) 同签名。
ENTER_RECORD = 0x12DA0
ENTER_NAME_ID = 0xCBFF
ENTER_NAME = b"_ZN15PAS_MenuListTab15openLevel2PopupEP18CmnViewSettingNode"

# M7.1b measured zero-fill caves inside viewUnified2.so's r-xp segment.
# 菜单 payload 超出原 cave A（1328 B 可用）后，改放在面板 cave 的尾部：
# 面板 cave 是库内唯一的 12000 B 连续零区（0x9E40A8..0x9E6F98），面板 blob
# 构建上限 9000 B，因此菜单起点取 +0x2400（9216），尾部仍有 2784 B。
PANEL_CAVE_OFF = 0x9E40A8
PANEL_CAVE_SIZE = 12000
PANEL_BLOB_MAX = 9000
MENU_CAVE_OFF = PANEL_CAVE_OFF + 0x2400
assert MENU_CAVE_OFF >= PANEL_CAVE_OFF + PANEL_BLOB_MAX, "menu cave overlaps panel blob budget"
assert MENU_CAVE_OFF + 2048 <= PANEL_CAVE_OFF + PANEL_CAVE_SIZE, "menu cave outside zero region"
CAVE_A = {"off": MENU_CAVE_OFF, "size": PANEL_CAVE_SIZE - 0x2400}
CAVE_B = {"off": 0x9AEDAE, "size": 1322}

REQUIRED_SYMS = {
    "hook_set_root", "hook_fn_set_root", "hook_set_root_resume1",
    "hook_set_root_resume2", "payload_ctx", "menu_before_set_root",
    "menu_before_enter", "hook_enter", "hook_fn_enter", "hook_enter_resume",
}
ALLOWED_RELOCS = {2: "R_ARM_ABS32", 54: "R_ARM_THM_PC12"}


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


def cave_layout(cave):
    base = (cave["off"] + 3) & ~3
    return {"off": cave["off"], "size": cave["size"], "base": base,
            "usable": cave["size"] - (base - cave["off"])}


def build_settext_stub(image: bytes, ctx_va: int):
    """装配「私有 resid -> 自定义文本」的 setText 入口桩（并入冷启动注入）。

    只钩 GEN_Label::setText 入口：命中私有 id 时把 r1 换成桩内文本指针并
    tail-call setTextDirect；其余 resid 重放入口原 8 字节后跳回 ENTRY+8。
    桩与文本落在 cave B 的 4 对齐 base，构建时复核该区在出厂库中全零。

    命中「结果文案」时，桩在跳转前把 ctx->row3_items[0].value 复位为
    「LUT刷新」：弹层标题是结果文案的唯一显示点，复位后关闭弹层重建页面
    时第三行标题即恢复原状（ctx 是菜单 blob 的固定 VA 数据）。
    """
    cave = cave_layout(CAVE_B)
    base = cave["base"]
    cave_va = VU2_BASE + base
    entry_va = LIBOBJ_BASE + SETTEXT_ENTRY_OFF
    resume = (entry_va + 8) | 1
    direct = (LIBOBJ_BASE + SETTEXT_DIRECT_OFF) | 1
    texts = [t.encode("utf-8") + b"\x00" for t in SETTEXT_TEXTS]
    assert len(texts) == len(PRIV_RESIDS)

    def body(text_vas):
        lines = [".syntax unified", ".thumb", "entry:"]
        for i, rid in enumerate(PRIV_RESIDS):
            lines += [f"movw r2, #{rid & 0xFFFF:#06x}",
                      f"movt r2, #{rid >> 16:#06x}",
                      "cmp r1, r2",
                      f"beq hit{i}"]
        lines += [
            "ldr.w r3, [r0, #0x2dc]",
            "push {r4, r5, r6, r7, r8, lr}",
            f"movw r12, #{resume & 0xFFFF:#06x}",
            f"movt r12, #{resume >> 16:#06x}",
            "bx r12",
        ]
        for i, va in enumerate(text_vas):
            lines += [f"hit{i}:",
                      f"movw r1, #{va & 0xFFFF:#06x}",
                      f"movt r1, #{va >> 16:#06x}"]
            if i in RESULT_IDX:
                reload_rid = PRIV_RESIDS[2]
                lines += [f"movw r2, #{ctx_va & 0xFFFF:#06x}",
                          f"movt r2, #{ctx_va >> 16:#06x}",
                          f"movw r3, #{reload_rid & 0xFFFF:#06x}",
                          f"movt r3, #{reload_rid >> 16:#06x}",
                          f"str.w r3, [r2, #{ROW3_VALUE_OFF:#x}]"]
            lines += ["b do_direct"]
        lines += [
            "do_direct:",
            f"movw r3, #{direct & 0xFFFF:#06x}",
            f"movt r3, #{direct >> 16:#06x}",
            "bx r3",
        ]
        return "\n".join(lines) + "\n"

    def assemble(text_vas):
        enc, _count = ks.Ks(ks.KS_ARCH_ARM, ks.KS_MODE_THUMB).asm(body(text_vas), cave_va)
        assert enc is not None, "keystone failed to assemble setText stub"
        return bytes(enc)

    # 两遍布局：文本地址依赖代码长度，定长指令保证两遍结果一致。
    code = assemble([0] * len(texts))
    code_len = (len(code) + 3) & ~3
    text_vas = []
    pos = cave_va + code_len
    for t in texts:
        text_vas.append(pos)
        pos += (len(t) + 3) & ~3
    code = assemble(text_vas)
    assert len(code) <= code_len, "setText stub layout overflow"
    stub = code + b"\x00" * (code_len - len(code))
    for t in texts:
        stub += t
        stub += b"\x00" * ((-len(stub)) & 3)

    assert len(stub) <= cave["usable"], (
        f"setText stub {len(stub)} B exceeds cave B usable {cave['usable']} B")
    assert set(image[base:base + len(stub)]) == {0}, \
        "cave B is not zero-filled in viewUnified2.so"
    assert SETTEXT_ORIG8 in stub, "replay bytes missing from setText stub"
    assert all(cave_va + code_len <= va < cave_va + cave["usable"]
               for va in text_vas), [hex(v) for v in text_vas]
    assert all(sum("\u4e00" <= ch <= "\u9fff" for ch in t) <= 6 for t in SETTEXT_TEXTS), \
        "菜单文案超过 6 个汉字"
    patch = struct.pack("<II", 0xF000F8DF, cave_va | 1)
    return {
        "entry_off": hex(SETTEXT_ENTRY_OFF),
        "entry_va": hex(entry_va),
        "resume_va": hex(resume),
        "direct_off": hex(SETTEXT_DIRECT_OFF),
        "direct_va": hex(direct),
        "orig8": SETTEXT_ORIG8.hex(),
        "cave_off": hex(base),
        "cave_va": hex(cave_va),
        "stub_len": len(stub),
        "stub_md5": hashlib.md5(stub).hexdigest(),
        "stub_hex": stub.hex(),
        "patch_hex": patch.hex(),
        "texts": list(SETTEXT_TEXTS),
        "text_vas": [hex(v) for v in text_vas],
        "rids": [hex(r) for r in PRIV_RESIDS],
        "code_len": code_len,
    }


def decode_site(image: bytes):
    assert image.count(GATE) == 1, "gate signature is not unique in viewUnified2.so"
    assert image[GATE_VA:GATE_VA + len(GATE)] == GATE, "gate bytes differ"
    window = image[HOOK_VA:HOOK_VA + HOOK_LEN]
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    ins = list(md.disasm(window, HOOK_VA))
    assert len(ins) == 6, [f"{i.mnemonic} {i.op_str}" for i in ins]
    assert sum(i.size for i in ins) == HOOK_LEN, [i.size for i in ins]

    def imm(text):
        found = re.findall(r"#(-?0x[0-9a-f]+|-?\d+)", text)
        assert found, text
        return int(found[-1], 0)

    expect = ["mov", "add", "cbz", "add.w", "add.w", "str"]
    assert [i.mnemonic for i in ins] == expect, [(i.mnemonic, i.op_str) for i in ins]
    assert ins[0].op_str == "r4, r0", ins[0].op_str
    assert ins[1].op_str == "r7, sp, #0", ins[1].op_str
    assert ins[2].op_str.startswith("r1, #"), ins[2].op_str
    add1 = imm(ins[3].op_str)
    add2 = imm(ins[4].op_str)
    resume2 = imm(ins[2].op_str)
    assert ins[5].op_str == "r1, [r3]", ins[5].op_str
    assert resume2 == HOOK_VA + RESUME2_OFF, hex(resume2)
    assert image[resume2:resume2 + 4] == RESUME2_HEAD, image[resume2:resume2 + 4].hex()
    return {"gate_va": GATE_VA, "gate_hex": GATE.hex(), "hook_va": HOOK_VA,
            "hook_len": HOOK_LEN, "window_hex": window.hex(),
            "resume1_va": RESUME1, "resume2_va": resume2,
            "add1": add1, "add2": add2}


def decode_enter_site(image: bytes, dynstr_off: int):
    """校验 M8.4 进入钩点的 8 字节签名，并解出重放用的两个立即数。

    这 8 字节不是全局唯一：0x7FF65A 处有另一函数内联的同款「取 0x18400+0x2b0
    再写字段」语句。因此改用定点校验：ENTRY 处字节相同、解码为 add.w/add.w、
    紧随其后是 push.w {r4-r8,sb,lr}（真正的函数序言）。此外用 .dynstr 里的方法名
    确认它就是 PAS_MenuListTab::openLevel2Popup(CmnViewSettingNode*)。
    """
    assert image[ENTER_VA:ENTER_VA + ENTER_LEN] == ENTER_BYTES, "enter bytes differ"
    assert image[ENTER_RESUME:ENTER_RESUME + 4] == ENTER_RESUME_HEAD, \
        image[ENTER_RESUME:ENTER_RESUME + 4].hex()
    kind, name_id, fn_ptr, frame = struct.unpack_from("<IIII", image, ENTER_RECORD)
    assert kind == 0x000A0012, hex(kind)
    assert name_id == ENTER_NAME_ID, hex(name_id)
    assert fn_ptr == ENTER_VA | 1, hex(fn_ptr)
    assert image[dynstr_off + name_id:dynstr_off + name_id + len(ENTER_NAME)] == ENTER_NAME, \
        "method name mismatch at .dynstr+0xcbff"
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    ins = list(md.disasm(ENTER_BYTES, ENTER_VA))
    assert [i.mnemonic for i in ins] == ["add.w", "add.w"], \
        [(i.mnemonic, i.op_str) for i in ins]
    assert ins[0].op_str.startswith("r3, r0, #"), ins[0].op_str
    assert ins[1].op_str.startswith("r3, r3, #"), ins[1].op_str
    twins = [i for i in range(len(image))
             if i != ENTER_VA and image.startswith(ENTER_BYTES, i)]
    return {"enter_va": ENTER_VA, "enter_hex": ENTER_BYTES.hex(),
            "enter_len": ENTER_LEN, "enter_resume_va": ENTER_RESUME,
            "add3": int(ins[0].op_str.split("#")[1], 0),
            "add4": int(ins[1].op_str.split("#")[1], 0),
            "method": ENTER_NAME.decode(), "frame": hex(frame),
            "twin_sites": [hex(x) for x in twins]}


def parse_uxc(path: Path):
    """Map full resource id -> (slot, text) for a Sony .uxc string table.

    Header (16 B): u16 kind, u16 group, u32 {count:13,...}; then count u16
    slots (0xFFFF = empty); strings start at (16 + count*2 + 3) & ~3 and each
    is preceded by its 4-byte tag (0x1E000000 | rid & 0x03FFFFFF).
    """
    raw = path.read_bytes()
    _kind, _group, desc = struct.unpack_from("<HHI", raw, 8)
    count = desc & 0x1FFF
    base = (16 + count * 2 + 3) & ~3
    table = {}
    for slot in range(count):
        off = struct.unpack_from("<H", raw, 16 + 2 * slot)[0]
        if off == 0xFFFF:
            continue
        pos = base + off * 4
        tag = struct.unpack_from("<I", raw, pos)[0]
        end = raw.find(b"\0", pos + 4)
        table[0x02000000 | (tag & 0x03FFFFFF)] = (
            slot, raw[pos + 4:end].decode("utf-8", errors="replace"))
    return table, raw


def verify_resources(payload_src: str, image: bytes):
    src = payload_src.lower()
    for rid in list(RES_TEXT) + list(RES_ICONS):
        assert f"0x{rid:08x}" in src, f"payload.c no longer references {rid:#010x}"
    # No stray text id: every 0x0204Exxxx/0x0204Fxxx literal must be either a
    # table-backed id or one of the private titles handled by the setText stub.
    stray = {int(m, 16) for m in re.findall(r"0x(0204[ef][0-9a-f]{3})", src)}
    assert stray <= set(RES_TEXT) | set(PRIV_RESIDS), \
        f"unverified resid(s): {sorted(hex(x) for x in stray - set(RES_TEXT) - set(PRIV_RESIDS))}"
    assert 0 not in RES_TEXT, "a resid of 0 renders as nothing"
    for rid in RES_ICONS:
        assert image.count(rid.to_bytes(4, "little")) >= 1, \
            f"icon {rid:#010x} absent from viewUnified2.so"

    table, _raw = parse_uxc(UXC)
    found = {}
    for rid, want in RES_TEXT.items():
        assert rid in table, f"{rid:#010x} missing from {UXC.name}"
        slot, got = table[rid]
        assert got == want, f"{rid:#010x} slot {slot}: {got!r} != {want!r}"
        found[rid] = {"slot": slot, "text": got}
    for rid in PRIV_RESIDS:
        assert f"0x{rid:08x}" in src, f"payload.c no longer references {rid:#010x}"
        assert rid not in table, \
            f"private resid {rid:#010x} exists in {UXC.name}; pick an unused id"
    return found


def build_commands(zig: Path, site, enter):
    # zig cc silently drops -mthumb for arm-linux-gnueabi (the driver still
    # emits ARM code); force the target feature so payload C is real Thumb-2.
    common = [str(zig), "cc", "-target", "arm-linux-gnueabi", "-mcpu=cortex_a9",
              "-Xclang", "-target-feature", "-Xclang", "+thumb-mode",
              "-Os", "-ffreestanding", "-fno-builtin", "-fno-pic",
              "-fno-stack-protector", "-fno-unwind-tables",
              "-fno-asynchronous-unwind-tables", "-nostdlib", "-c"]
    payload = OUT / "payload.o"
    hooks = OUT / "hooks.o"
    return [
        common + [str(HERE / "payload.c"), "-o", str(payload)],
        common + [f"-DMENU_ADD1={site['add1']:#x}", f"-DMENU_ADD2={site['add2']:#x}",
                  f"-DMENU_ADD3={enter['add3']:#x}", f"-DMENU_ADD4={enter['add4']:#x}",
                  str(HERE / "hooks.S"), "-o", str(hooks)],
        [str(zig), "ld.lld", "-m", "armelf_linux_eabi", "-static", "--emit-relocs",
         "-T", str(HERE / "link.ld"), "-e", "hook_set_root",
         "-o", str(ELF), str(payload), str(hooks)],
        [str(zig), "objcopy", "-O", "binary", str(ELF), str(BLOB)],
    ]


def load_elf(path: Path):
    fh = path.open("rb")
    elf = ELFFile(fh)
    return fh, elf


def symbols_of(elf):
    symtab = next((s for s in elf.iter_sections()
                   if isinstance(s, SymbolTableSection) and s.name == ".symtab"), None)
    assert symtab is not None, "no .symtab"
    return {s.name: s["st_value"] for s in symtab.iter_symbols() if s.name}


def verify_elf(elf, entry):
    assert elf["e_type"] == "ET_EXEC"
    assert elf["e_machine"] == "EM_ARM"
    assert elf["e_flags"] & 0xFF000000 == 0x05000000, hex(elf["e_flags"])
    assert elf["e_entry"] == entry, (hex(elf["e_entry"]), hex(entry))
    assert not any(seg["p_type"] == "PT_INTERP" for seg in elf.iter_segments())
    assert not [s.name for s in elf.iter_sections() if s.name.startswith(".dynamic")]
    undefined = sorted(s.name for s in next(
        s for s in elf.iter_sections()
        if isinstance(s, SymbolTableSection) and s.name == ".symtab").iter_symbols()
        if s.name and s["st_shndx"] in (0, "SHN_UNDEF"))
    assert not undefined, undefined
    return [s.name for s in elf.iter_sections() if s["sh_flags"] & 0x2]


def relocations_of(elf, blob):
    sites = []
    types = {}
    for sec in elf.iter_sections():
        if sec["sh_type"] not in ("SHT_REL", "SHT_RELA"):
            continue
        for rel in sec.iter_relocations():
            t = rel["r_info_type"]
            types[t] = types.get(t, 0) + 1
            assert t in ALLOWED_RELOCS, f"unexpected reloc type {t} in {sec.name}"
            if t != 2:
                # PC-relative literal-load fixups are applied by the linker and
                # must not be replayed at install time.
                continue
            off = rel["r_offset"]
            assert 0 <= off <= len(blob) - 4, f"{sec.name}: offset {off:#x} outside blob"
            assert off % 4 == 0, f"{sec.name}: unaligned ABS32 site {off:#x}"
            target = int.from_bytes(blob[off:off + 4], "little")
            assert 0 <= target < len(blob), \
                f"{sec.name}: target {target:#x} outside blob at {off:#x}"
            sites.append(off)
    assert sites, "no ABS32 self-reference in blob"
    assert len(sites) == len(set(sites)), "duplicate relocation sites"
    assert len(blob) < 0x10000, "blob must stay below 64 KiB for uint16_t offsets"
    return sorted(sites), types


def replay_check(blob, sites, displacement=0x1000):
    image = bytearray(blob)
    for off in sites:
        word = int.from_bytes(image[off:off + 4], "little")
        image[off:off + 4] = (word + displacement).to_bytes(4, "little")
    site_set = set(sites)
    for off in sites:
        want = int.from_bytes(blob[off:off + 4], "little") + displacement
        got = int.from_bytes(image[off:off + 4], "little")
        assert got == want, f"{off:#x}: {got:#x} != {want:#x}"
        assert displacement <= got < displacement + len(blob), \
            f"{off:#x}: relocated target {got:#x} outside image"
    for off in range(0, len(blob) - 3, 4):
        if off not in site_set:
            assert image[off:off + 4] == blob[off:off + 4], \
                f"unlisted word changed at {off:#x}"
    return {"displacement": hex(displacement), "sites": len(sites), "pass": True}


def c_array(name, values):
    body = ", ".join(f"0x{v:x}" for v in values)
    return f"static const uint16_t {name}[] = {{ {body} }};\n"


def write_header(site, enter, syms, blob, sites):
    out = ["#pragma once\n", "#include <stdint.h>\n\n",
           "/* Generated by src/style_menu/build.py; do not edit. */\n",
           f"#define ZVC_MENU_LINK 0u\n",
           f"#define ZVC_MENU_SIZE {len(blob)}u\n",
           f"#define ZVC_MENU_CRC 0x{zlib.crc32(blob):08x}u\n",
           f"#define ZVC_MENU_GATE_VA 0x{site['gate_va']:08x}u\n",
           f"#define ZVC_MENU_GATE_LEN {len(GATE)}u\n",
           f"#define ZVC_MENU_HOOK_VA 0x{site['hook_va']:08x}u\n",
           f"#define ZVC_MENU_HOOK_LEN {HOOK_LEN}u\n",
           f"#define ZVC_MENU_RESUME1_VA 0x{site['resume1_va']:08x}u\n",
           f"#define ZVC_MENU_RESUME2_VA 0x{site['resume2_va']:08x}u\n",
           f"#define ZVC_MENU_ADD1 0x{site['add1']:x}u\n",
           f"#define ZVC_MENU_ADD2 0x{site['add2']:x}u\n",
           f"#define ZVC_MENU_ENTER_VA 0x{enter['enter_va']:08x}u\n",
           f"#define ZVC_MENU_ENTER_LEN {enter['enter_len']}u\n",
           f"#define ZVC_MENU_ENTER_RESUME_VA 0x{enter['enter_resume_va']:08x}u\n",
           f"#define ZVC_MENU_ADD3 0x{enter['add3']:x}u\n",
           f"#define ZVC_MENU_ADD4 0x{enter['add4']:x}u\n"]
    for macro, name in (("HOOK", "hook_set_root"), ("FN", "hook_fn_set_root"),
                        ("RES1", "hook_set_root_resume1"),
                        ("RES2", "hook_set_root_resume2"),
                        ("ENTER", "hook_enter"),
                        ("FN_ENTER", "hook_fn_enter"),
                        ("ENTER_RES", "hook_enter_resume"),
                        ("CTX", "payload_ctx"),
                        ("PAY_SET", "menu_before_set_root"),
                        ("PAY_ENT", "menu_before_enter")):
        out.append(f"#define ZVC_MENU_OFF_{macro} 0x{syms[name]:x}u\n")
    out.append(c_array("zvc_menu_relocations", sites))
    out.append(f"#define ZVC_MENU_RELOC_COUNT {len(sites)}u\n")
    return "".join(out)


def main():
    OUT.mkdir(exist_ok=True)
    zig = zig_path()
    if zig is None:
        raise SystemExit("No zig found: set ZVC_ZIG")

    image = VIEW.read_bytes()
    with VIEW.open("rb") as fh:
        dynstr_off = ELFFile(fh).get_section_by_name(".dynstr")["sh_offset"]
    site = decode_site(image)
    print(f"site gate {site['gate_va']:#x}, hook {site['hook_va']:#x} "
          f"({site['hook_len']} B), add1={site['add1']:#x} add2={site['add2']:#x}, "
          f"resume1={site['resume1_va']:#x} resume2={site['resume2_va']:#x}")

    enter = decode_enter_site(image, dynstr_off)
    print(f"enter site {enter['enter_va']:#x} ({enter['enter_len']} B), "
          f"add3={enter['add3']:#x} add4={enter['add4']:#x}, "
          f"resume={enter['enter_resume_va']:#x}")

    resources = verify_resources((HERE / "payload.c").read_text(encoding="utf-8"), image)
    print("resources: " + ", ".join(f"{rid:#010x}={v['text']!r}"
                                    for rid, v in resources.items()))

    for cmd in build_commands(zig, site, enter):
        print("+", " ".join(cmd))
        subprocess.run(cmd, check=True)

    fh, elf = load_elf(ELF)
    with fh:
        syms = symbols_of(elf)
        missing = REQUIRED_SYMS - set(syms)
        assert not missing, f"missing symbols: {sorted(missing)}"
        sections = verify_elf(elf, syms["hook_set_root"])
        blob = BLOB.read_bytes()
        sites, types = relocations_of(elf, blob)
        # objcopy output must cover every allocated byte and no more than the
        # 4-byte section alignment padding.
        end = max(s["sh_addr"] + s["sh_size"] for s in elf.iter_sections()
                  if s["sh_flags"] & 0x2 and s["sh_type"] != "SHT_NOBITS")
    assert end <= len(blob) < end + 4, (hex(end), len(blob))

    replay = replay_check(blob, sites)

    # The assembled replay immediates must be byte-identical to the stock
    # window, otherwise the trampoline changes menu semantics.
    replay_bytes = bytes.fromhex(site["window_hex"])[6:16]
    assert blob.count(replay_bytes) == 1, "replay instructions differ from stock window"
    # 同理：enter 桩重放的 8 字节必须与出厂序言逐字节相同。
    assert blob.count(ENTER_BYTES) == 1, "enter replay differs from stock 8 B"

    # Rebuild link+objcopy only, then require byte-identical output.
    check_elf = OUT / "style_menu.check.elf"
    check_bin = OUT / "style_menu.check.bin"
    subprocess.run([str(zig), "ld.lld", "-m", "armelf_linux_eabi", "-static",
                    "--emit-relocs", "-T", str(HERE / "link.ld"),
                    "-e", "hook_set_root", "-o", str(check_elf),
                    str(OUT / "payload.o"), str(OUT / "hooks.o")], check=True)
    subprocess.run([str(zig), "objcopy", "-O", "binary", str(check_elf),
                    str(check_bin)], check=True)
    assert check_bin.read_bytes() == blob, "build is not deterministic"
    check_elf.unlink()
    check_bin.unlink()

    cave_a = cave_layout(CAVE_A)
    cave_b = cave_layout(CAVE_B)
    assert len(blob) <= cave_a["usable"], (
        f"blob {len(blob)} B exceeds cave A usable {cave_a['usable']} B")
    assert set(image[cave_a["base"]:cave_a["base"] + len(blob)]) == {0}, \
        "menu cave is not zero-filled in viewUnified2.so"

    assert f"__builtin_offsetof(ZvcMenuCtx, row3_items) == {ROW3_ITEMS_OFF:#x}" in \
        (HERE / "payload.c").read_text(encoding="utf-8"), \
        "payload.c row3_items offset changed; update ROW3_ITEMS_OFF"

    settext = build_settext_stub(image, VU2_BASE + cave_a["base"] + syms["payload_ctx"])
    print(f"setText stub {settext['stub_len']} B at cave B {settext['cave_va']}, "
          f"entry {settext['entry_va']}, {len(settext['texts'])} texts "
          f"@ {settext['text_vas'][0]}..{settext['text_vas'][-1]}")

    HEADER.write_text(write_header(site, enter, syms, blob, sites), encoding="utf-8")
    manifest = {
        "file": BLOB.name,
        "bytes": len(blob),
        "md5": hashlib.md5(blob).hexdigest(),
        "sha256": hashlib.sha256(blob).hexdigest(),
        "crc32": f"{zlib.crc32(blob):08x}",
        "link": "0x0",
        "site": {k: (hex(v) if isinstance(v, int) else v) for k, v in site.items()},
        "enter_site": {k: (hex(v) if isinstance(v, int) else v)
                       for k, v in enter.items()},
        "symbols": {k: hex(syms[k]) for k in sorted(REQUIRED_SYMS)},
        "relocations": [hex(x) for x in sites],
        "reloc_types": {ALLOWED_RELOCS[k]: v for k, v in sorted(types.items())},
        "caves": {"a": {k: hex(v) if isinstance(v, int) else v for k, v in cave_a.items()},
                  "b": {k: hex(v) if isinstance(v, int) else v for k, v in cave_b.items()},
                  "blob_fits_a": True},
        "settext": settext,
        "replay": replay,
        "sections": sections,
        "resources": {f"0x{rid:08x}": v for rid, v in resources.items()},
        "assertions": [
            "ET_EXEC/EM_ARM/EABI5, entry=hook_set_root, no PT_INTERP/dynamic/undef",
            "gate 12B present and globally unique in viewUnified2.so",
            "replay window decoded: mov/add/cbz/add.w/add.w/str, 16 B",
            "resume2 == cbz target, resume2 head == mov r0,r1; pop",
            "enter 8B at 0x8015bc decodes add.w/add.w and is followed by push.w {r4-r8,sb,lr}",
            "enter record 0x12da0 -> .dynstr+0xcbff == PAS_MenuListTab::openLevel2Popup(CmnViewSettingNode*)",
            "relocs all R_ARM_ABS32, 4-aligned, unique, targets inside blob",
            "replay +0x1000: only listed words change, targets stay inside image",
            "rebuild link+objcopy is byte-identical",
            "blob fits cave A (4-aligned base)",
            "every table-backed payload text id resolves in string_simplifiedchinese.uxc to the expected string",
            "both private row-title resids are referenced and absent from the shipped string table",
            "no unverified 0x0204Exxxx/0x0204Fxxx resid and no resid 0 in payload.c",
            "tab icon ids present in viewUnified2.so",
            "setText entry stub assembled deterministically; cave B zero-filled in "
            "viewUnified2.so and large enough for stub + texts",
            "entry jump patch targets cave B, replay bytes match the stock prologue",
        ],
    }
    (OUT / "menu_manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
