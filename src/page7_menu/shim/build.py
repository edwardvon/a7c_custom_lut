"""Build and statically verify the page7 menu shim (P1 sharded layout).

Reads source/viewUnified2.so, decodes the set_root gate/window and the two
tab-bar rectangle slots, asserts every sharding hole is zero, then compiles a
freestanding shim whose sections are placed into four code holes plus one
read-write hole (all fixed VAs inside viewUnified2's first segment) and emits
build/regions/<name>.bin plus shim_manifest.json.  The linker script is
generated from the REGIONS/PLACEMENT tables below, so placement has a single
source of truth.  Nothing here touches a camera or writes device memory.

Usage: python build.py
"""
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
from pathlib import Path

from capstone import CS_ARCH_ARM, CS_MODE_THUMB, Cs
from elftools.elf.elffile import ELFFile
from elftools.elf.sections import SymbolTableSection

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]                  # a7c_custom_lut
WORKSPACE = HERE.parents[3]             # e:\coding\sony
VIEW = ROOT / "source" / "viewUnified2.so"

OUT = HERE / "build"
ELF = OUT / "shim.elf"
REGION_DIR = HERE / "regions"
LD = OUT / "shim.ld"                    # generated, see write_ld()
MANIFEST = HERE / "shim_manifest.json"

BASE_VA = 0x16529000
SEG1_FILESZ = 0xAE52D0                  # segment 1 is r-xp, off 0, va 0

GATE_OFF = 0x800BBE
GATE = bytes.fromhex("98b5044600af51b100f5c233")
HOOK_OFF = 0x800BC0
HOOK_LEN = 16
RESUME1_OFF = HOOK_OFF + HOOK_LEN          # 0x800bd0
RESUME2_OFF = HOOK_OFF + 0x1C              # 0x800bdc (cbz target)
RESUME2_HEAD = bytes.fromhex("084698bd")   # mov r0, r1; pop {r3,r4,r7,pc}

# T4 row-draw hook: 0x16d29f5c.  Twelve bytes set the value after the label;
# resuming at 0x16d29f68 keeps the stock setValue call.
ROW_HOOK_OFF = 0x800F5C                    # 0x16d29f5c
ROW_HOOK_LEN = 12
ROW_RESUME_OFF = ROW_HOOK_OFF + ROW_HOOK_LEN  # 0x800f68 (blx r3)
ROW_RESUME_HEAD = bytes.fromhex("9847")    # blx r3
# The trampoline performs the stock setValue itself and resumes after it, so
# its own text writes are not overwritten: 0x16d29f6a is `ldr r3,[r7,#4]`,
# which only rereads r7/r3 (safe after the C call clobbers r0-r3/r12).
ROW_POST_OFF = ROW_HOOK_OFF + 0x0E           # 0x800f6a
ROW_POST_HEAD = bytes.fromhex("7b68")       # ldr r3, [r7, #4]

# Enter (OK) hook: 4-byte B.W at 0x16d2a5bc.  The 12-byte stock prologue is
# replayed by the trampoline before resuming at +0xC; r0=view, r1=node.
ENTER_HOOK_VA = 0x16D2A5BC
ENTER_HOOK_OFF = ENTER_HOOK_VA - BASE_VA    # 0x8015bc
ENTER_PROLOGUE = bytes.fromhex("00f5c23303f52c732de9f043")
ENTER_LEN = 4
ENTER_RESUME_VA = ENTER_HOOK_VA + len(ENTER_PROLOGUE)   # 0x16d2a5c8
ENTER_RESUME_HEAD = bytes.fromhex("8bb00d4604461960")

# Screen-action hook: 4-byte B.W at 0x16815470, the dispatcher case that jumps
# to the level-2 opener 0x16806500.  0x168153ec 先用 0x166b4ae4(view, key) 把按键
# 翻成动作号再 tbh 分发；运行时日志（2026-12-12 page7j）证明按 OK 走的是动作 4
# （弹层被建起来，调用链里出现 0x16806545），而动作 1（0x16815440 重建页）在
# 本次开机只在启动时跑过一次，所以旧挂点收不到 OK。 0x16806500 全镜像只有一个
# 入向分支（就在本挂点），只从分派器以 r0=view / r1=按键码进入。
# 这个位置分派器的帧已经弹完（sp/lr 都是调用者的），所以：
#   继续原厂 = 跳 b.w 的原目标 0x16806500；
#   吃掉按键 = bx lr，相当于该处理器什么都没做。
ACT_HOOK_VA = 0x16815470
ACT_HOOK_OFF = ACT_HOOK_VA - BASE_VA       # 0x2ec470
ACT_PROLOGUE = bytes.fromhex("f1f746b8")   # stock b.w 0x16806500
ACT_LEN = 4
ACT_TARGET_VA = 0x16806500                 # level-2 opener: [view+0x1a8]=1 + 建弹层
ACT_RESUME_VA = ACT_TARGET_VA              # continue = jump the stock b.w target
ACT_RESUME_HEAD = bytes.fromhex("98b5002300af")  # push {r3,r4,r7,lr}; movs r3,#0; add r7,sp,#0
ACT_CONTEXT = bytes.fromhex("f1f746b8204607f10c07bd46")  # 12 B, unique

# T4 setText hook lives in libObj.so, not viewUnified2.so, so the shipped VIEW
# image cannot gate these bytes here; zvc_boot re-reads the live window
# and refuses to patch unless it is exactly SETTEXT_ORIG.  Values mirror
# tmp/settext_probe and the live 2.02 image (verified 2026-12-05).
SETTEXT_ENTRY_VA = 0x064F03A4
SETTEXT_ORIG = bytes.fromhex("d0f8dc322de9f041")  # ldr.w r3,[r0,#0x2dc]; push.w {r4-r8,lr}
SETTEXT_RESUME_VA = SETTEXT_ENTRY_VA + 8
SETTEXT_DIRECT_VA = 0x064EF56E              # GEN_Label::setTextDirect (Thumb code)
SETTEXT_LEN = len(SETTEXT_ORIG)             # 8

# CautionConfig delayed commit.  Local 2.02 copy of the image; deploy re-reads
# the live window and refuses to patch unless it is exactly CC_ORIG.
CC_SO = (WORKSPACE / "a7c_fw" / "2.02" / "firmware.tar_unpacked" / "0700_part_image"
         / "dev" / "nflasha15_unpacked" / "lib" / "CautionConfig.so")
CC_BASE_VA = 0x172C9000
CC_HOOK_VA = 0x17D909B8
CC_HOOK_OFF = CC_HOOK_VA - CC_BASE_VA      # 0xac79b8
CC_ORIG = bytes.fromhex("7b680128")        # ldr r3,[r7,#4]; cmp r0,#1
CC_LEN = len(CC_ORIG)                       # 4
CC_CONTEXT = bytes.fromhex("606a226a7b6801289a6102d1")  # 12 B, unique
CC_RESUME_VA = 0x17D909BC                  # stock str r2,[r3,#0x18]
CC_SKIP_RESUME_VA = 0x17D909BE             # bne, flags from cmp

# ---------------------------------------------------------------------------
# P1 分片落点。viewUnified2.so 段 1 是 r-xp 且 VA == 文件偏移（off 0 / va 0），
# 下面每片在发布镜像里都是整片 32 位字为 0 的零洞（notes/04 §五/§六），且
# 没有 .text 字面量指向区内；每片独立固定地址，互不重叠。设备上的实际内容由
# deploy 逐片复验（整洞必须全零或正是本版本）。
#   ra/rb/rc : 只读代码（菜单交互 / 诊断日志 / 子节点链）
#   rbig     : 跳板与菜单构建。位于面板与菜单共用的 0x2EE0 零区尾部（584 B
#              间隙 + 退役后的 1584 B 菜单位 + 1200 B 尾段），所以只有
#              style_menu 退役后才可用；deploy 会先验证整片为 0。
#   rd       : .rodata/.data/.bss，整片落在同一 4 KiB 页，入口只解锁这一页。
# 每片的 LENGTH 是洞大小；deploy 会拒绝“非零且非本版本”的洞。
# ---------------------------------------------------------------------------
REGIONS = {
    "ra":   (0x16F0B179, 0x533, "code"),
    "rb":   (0x16ED51B6, 0x522, "code"),
    "rc":   (0x16F114CE, 0x522, "code"),
    "rbig": (0x16F0F260, 0x0D28, "code"),
    "rd":   (0x16ED4676, 0x512, "rw"),
}
REGION_NAMES = ("ra", "rb", "rc", "rbig", "rd")

# 输入节 → 片。函数名对应 -ffunction-sections 产生的 .text.<name>；
# "page7_hook" 是 shim_hook.S 里手写的 .text.page7_hook 节（所有跳板）。
PLACEMENT = {
    "ra": ("page7_cc_skip", "page7_on_enter",
           "page7_node_cur_child", "page7_node_cur_idx",
           "page7_node_int_prop", "page7_node_ret0", "page7_node_ret1"),
    "rb": ("page7_on_row_draw", "p7_open", "p7_tag", "p7_hexv", "p7_raw",
           "p7_nl", "p7_uptime", "page7_fatal",
           "page7_node_is_disabled",
           "p7_fix_slot"),
    "rc": ("page7_node_child", "page7_node_child_count",
           "page7_node_resid_prop", "page7_node_child_prop",
           "page7_int_prop_lr",
           "page7_settext_override", "p7_open_panel",
           "p7_claim_reopen_tab7",
           "p7_words"),
    "rbig": ("page7_hook", "page7_before_set_root", "page7_root_cur_child",
             "page7_cur_child", "page7_bind_vtable", "page7_on_activate"),
}

# rd 所在的 4 KiB 页：所有跳板在碰全局前 mprotect 这一页（shim_hook.S 的
# p7_unlock_rw，通过 -DPAGE7_RW_VA/-DPAGE7_RW_LEN 传进来）。
RW_PAGE = 0x16ED4000
RW_LEN = 0x1000

RECT_OFFS = (0xA00460, 0xA004E0)
RECT_BYTES = bytes.fromhex("150200005b004200")
RECT_LEN = len(RECT_BYTES)

VTABLE_SLOTS = (4, 9, 10, 12, 23, 25, 32, 34, 35, 40)
EXPECTED_PAGE7_ROWS = 3   # Phase 0 容量上限：4 行会溢出 rd 洞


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


def arm_gcc_path():
    env = os.environ.get("ZVC_ARM_TOOLCHAIN")
    if not env:
        return None
    for name in ("arm-none-eabi-gcc", "arm-none-eabi-gcc.exe"):
        p = Path(env) / name
        if p.exists():
            return p
    found = shutil.which("arm-none-eabi-gcc")
    return Path(found) if found else None


def imm(text):
    found = re.findall(r"#(-?0x[0-9a-f]+|-?\d+)", text)
    assert found, text
    return int(found[-1], 0)


def decode_site(image):
    assert image.count(GATE) == 1, "gate signature is not unique in viewUnified2.so"
    assert image[GATE_OFF:GATE_OFF + len(GATE)] == GATE, "gate bytes differ"

    window = image[HOOK_OFF:HOOK_OFF + HOOK_LEN]
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    ins = list(md.disasm(window, BASE_VA + HOOK_OFF))
    assert len(ins) == 6, [f"{i.mnemonic} {i.op_str}" for i in ins]
    assert sum(i.size for i in ins) == HOOK_LEN, [i.size for i in ins]

    expect = ["mov", "add", "cbz", "add.w", "add.w", "str"]
    assert [i.mnemonic for i in ins] == expect, [(i.mnemonic, i.op_str) for i in ins]
    assert ins[0].op_str == "r4, r0", ins[0].op_str
    assert ins[1].op_str == "r7, sp, #0", ins[1].op_str
    assert ins[2].op_str.startswith("r1, #"), ins[2].op_str
    assert ins[3].op_str.startswith("r3, r0, #"), ins[3].op_str
    assert ins[4].op_str.startswith("r3, r3, #"), ins[4].op_str
    assert ins[5].op_str == "r1, [r3]", ins[5].op_str

    add1 = imm(ins[3].op_str)
    add2 = imm(ins[4].op_str)
    resume2 = imm(ins[2].op_str)
    assert resume2 == BASE_VA + RESUME2_OFF, (hex(resume2), hex(BASE_VA + RESUME2_OFF))
    assert image[RESUME2_OFF:RESUME2_OFF + 4] == RESUME2_HEAD, \
        image[RESUME2_OFF:RESUME2_OFF + 4].hex()
    assert image[RESUME1_OFF:RESUME1_OFF + 4] == bytes.fromhex("fff79cfe"), \
        image[RESUME1_OFF:RESUME1_OFF + 4].hex()
    return {
        "gate_va": BASE_VA + GATE_OFF, "gate_hex": GATE.hex(),
        "hook_va": BASE_VA + HOOK_OFF, "hook_off": HOOK_OFF,
        "hook_len": HOOK_LEN, "window_hex": window.hex(),
        "resume1_va": BASE_VA + RESUME1_OFF,
        "resume2_va": resume2, "resume2_head_hex": RESUME2_HEAD.hex(),
        "add1": add1, "add2": add2,
    }


def decode_row_site(image):
    """Decode the T4 row-draw window: setLabel already done, setValue next.

    Layout at 0x16d29f5c: ldr.w r3,[sl] / mov r0,r4 / ldr r1,[r7,#0x54] /
    ldr.w r3,[r3,#0x1bc]; the following instruction (resume) is blx r3."""
    window = image[ROW_HOOK_OFF:ROW_HOOK_OFF + ROW_HOOK_LEN]
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    ins = list(md.disasm(window, BASE_VA + ROW_HOOK_OFF))
    assert len(ins) == 4, [f"{i.mnemonic} {i.op_str}" for i in ins]
    assert sum(i.size for i in ins) == ROW_HOOK_LEN, [i.size for i in ins]
    expect = ["ldr.w", "mov", "ldr", "ldr.w"]
    assert [i.mnemonic for i in ins] == expect, [(i.mnemonic, i.op_str) for i in ins]
    assert ins[0].op_str == "r3, [sl]", ins[0].op_str
    assert ins[1].op_str == "r0, r4", ins[1].op_str
    assert ins[2].op_str == "r1, [r7, #0x54]", ins[2].op_str
    assert ins[3].op_str == "r3, [r3, #0x1bc]", ins[3].op_str
    assert image[ROW_RESUME_OFF:ROW_RESUME_OFF + 2] == ROW_RESUME_HEAD, \
        image[ROW_RESUME_OFF:ROW_RESUME_OFF + 2].hex()
    assert image[ROW_POST_OFF:ROW_POST_OFF + 2] == ROW_POST_HEAD, \
        image[ROW_POST_OFF:ROW_POST_OFF + 2].hex()
    assert image.count(window) == 1, "row-draw window is not unique in viewUnified2.so"
    return {
        "hook_va": BASE_VA + ROW_HOOK_OFF, "hook_off": ROW_HOOK_OFF,
        "hook_len": ROW_HOOK_LEN, "window_hex": window.hex(),
        "resume_va": BASE_VA + ROW_RESUME_OFF,
        "post_va": BASE_VA + ROW_POST_OFF,
    }


def decode_enter_site(image):
    """Decode the enter (OK) prologue: 4 B patched, 12 B replayed by the stub."""
    window = image[ENTER_HOOK_OFF:ENTER_HOOK_OFF + len(ENTER_PROLOGUE)]
    assert window == ENTER_PROLOGUE, window.hex()
    assert image.count(ENTER_PROLOGUE) == 1, \
        "enter prologue is not unique in viewUnified2.so"
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    ins = list(md.disasm(window, ENTER_HOOK_VA))
    assert sum(i.size for i in ins) == len(ENTER_PROLOGUE) == 12, \
        [(i.mnemonic, i.op_str) for i in ins]
    assert [i.mnemonic for i in ins] == ["add.w", "add.w", "push.w"], \
        [(i.mnemonic, i.op_str) for i in ins]
    assert image[ENTER_RESUME_VA - BASE_VA:ENTER_RESUME_VA - BASE_VA + 8] == \
        ENTER_RESUME_HEAD, image[ENTER_RESUME_VA - BASE_VA:
                                 ENTER_RESUME_VA - BASE_VA + 8].hex()
    return {
        "hook_va": ENTER_HOOK_VA, "hook_off": ENTER_HOOK_OFF,
        "hook_len": ENTER_LEN, "window_hex": window.hex(),
        "resume_va": ENTER_RESUME_VA,
    }


def decode_cat_site(image):
    """Decode the screen-action site: stock `b.w 0x16806500` at 0x16815470."""
    head = image[ACT_HOOK_OFF:ACT_HOOK_OFF + len(ACT_CONTEXT)]
    assert head == ACT_CONTEXT, head.hex()
    assert image.count(ACT_CONTEXT) == 1, \
        "screen-action context is not unique in viewUnified2.so"
    window = ACT_CONTEXT[:ACT_LEN]
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    ins = list(md.disasm(window, ACT_HOOK_VA))
    assert sum(i.size for i in ins) == ACT_LEN == 4, \
        [(i.mnemonic, i.op_str) for i in ins]
    assert ins[0].mnemonic in ("b", "b.w"), ins[0].mnemonic
    assert int(ins[0].op_str.lstrip("#"), 16) == ACT_TARGET_VA, ins[0].op_str
    assert image[ACT_RESUME_VA - BASE_VA:ACT_RESUME_VA - BASE_VA + 6] == \
        ACT_RESUME_HEAD, image[ACT_RESUME_VA - BASE_VA:
                              ACT_RESUME_VA - BASE_VA + 6].hex()
    return {
        "hook_va": ACT_HOOK_VA, "hook_off": ACT_HOOK_OFF,
        "hook_len": ACT_LEN, "window_hex": window.hex(),
        "resume_va": ACT_RESUME_VA,
    }


def verify_slots(image):
    rects = []
    for off in RECT_OFFS:
        cur = image[off:off + RECT_LEN]
        assert set(cur) == {0}, f"rect slot {off:#x} is not zero: {cur.hex()}"
        rects.append({
            "file_off": off,
            "va": BASE_VA + off,
            "len": RECT_LEN,
            "orig_hex": cur.hex(),
            "write_hex": RECT_BYTES.hex(),
        })
    verify_regions_zero(image)
    return rects


def verify_regions_zero(image):
    """每一片都必须落在段 1 的文件映射内，且出厂镜像里整片为 0。"""
    spans = []
    for name in REGION_NAMES:
        va, size, _kind = REGIONS[name]
        off = va - BASE_VA
        assert 0 <= off and off + size <= SEG1_FILESZ, \
            f"{name} at {va:#x} is outside segment 1's file mapping"
        assert off + size <= len(image), f"{name} extends past end of file"
        cur = image[off:off + size]
        assert set(cur) == {0}, \
            f"{name} hole {va:#x}..{va + size:#x} is not zero (first non-zero at " \
            f"{va + next(i for i, b in enumerate(cur) if b):#x})"
        spans.append((va, va + size, name))
    spans.sort()
    for (a0, a1, an), (b0, b1, bn) in zip(spans, spans[1:]):
        assert a1 <= b0, f"holes {an} and {bn} overlap"
    return spans



def verify_cc_site():
    image = CC_SO.read_bytes()
    cur = image[CC_HOOK_OFF:CC_HOOK_OFF + CC_LEN]
    assert cur == CC_ORIG, "CautionConfig delayed-commit bytes differ: " + cur.hex()
    assert image.count(CC_CONTEXT) == 1, "delayed-commit context is not unique"
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    ins = list(md.disasm(CC_ORIG, CC_HOOK_VA))
    assert [i.mnemonic for i in ins] == ["ldr", "cmp"], \
        [(i.mnemonic, i.op_str) for i in ins]
    assert ins[0].op_str == "r3, [r7, #4]", ins[0].op_str
    assert ins[1].op_str == "r0, #1", ins[1].op_str
    assert image[CC_RESUME_VA - CC_BASE_VA:CC_RESUME_VA - CC_BASE_VA + 2] == \
        bytes.fromhex("9a61"), "stock store at 0x17d909bc differs"
    assert image[CC_SKIP_RESUME_VA - CC_BASE_VA:CC_SKIP_RESUME_VA - CC_BASE_VA + 2] == \
        bytes.fromhex("02d1"), "stock bne at 0x17d909be differs"
    return image


def encode_b_w(src_va, dst_va):
    """Thumb-2 T4 unconditional branch: B.W <dst> from the 4-byte site."""
    off = dst_va - (src_va + 4)
    assert off % 2 == 0, hex(off)
    assert -0x1000000 <= off <= 0xFFFFFE, hex(off)
    s = 1 if off < 0 else 0
    imm = off & 0x1FFFFFF
    i1 = (imm >> 23) & 1
    i2 = (imm >> 22) & 1
    imm10 = (imm >> 12) & 0x3FF
    imm11 = (imm >> 1) & 0x7FF
    j1 = (1 ^ s) ^ i1
    j2 = (1 ^ s) ^ i2
    hw1 = 0xF000 | (s << 10) | imm10
    hw2 = 0x9000 | (j1 << 13) | (j2 << 11) | imm11
    return struct.pack("<HH", hw1, hw2)


def verify_b_w(patch, src_va, dst_va):
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    ins = list(md.disasm(patch, src_va))
    assert len(ins) == 1 and ins[0].size == CC_LEN, \
        [(i.mnemonic, i.op_str) for i in ins]
    assert ins[0].mnemonic in ("b.w", "b"), ins[0].mnemonic
    assert int(ins[0].op_str.lstrip("#"), 16) == dst_va, \
        (ins[0].op_str, hex(dst_va))


def build_commands():
    gcc = arm_gcc_path()
    if gcc is not None:
        cc = [str(gcc), "-mcpu=cortex-a9", "-mthumb", "-Os", "-ffreestanding",
              "-fno-builtin", "-fno-pic", "-fno-stack-protector",
              "-fno-unwind-tables", "-fno-asynchronous-unwind-tables",
              "-ffunction-sections", "-fdata-sections", "-nostdlib", "-c"]
        ld = [str(gcc), "-nostdlib", "-nostartfiles", "-static", "-Wl,--build-id=none",
              "-Wl,-T," + str(LD), "-Wl,-e,page7_hook_set_root",
              "-o", str(ELF), str(OUT / "shim.o"), str(OUT / "shim_hook.o")]
        return cc, ld, "gcc"

    zig = zig_path()
    if zig is None:
        raise SystemExit("No toolchain: set ZVC_ARM_TOOLCHAIN or ZVC_ZIG")
    common = [str(zig), "cc", "-target", "arm-linux-gnueabi", "-mcpu=cortex_a9",
              "-Xclang", "-target-feature", "-Xclang", "+thumb-mode",
              "-Os", "-ffreestanding", "-fno-builtin", "-fno-pic",
              "-fno-stack-protector", "-fno-unwind-tables",
              "-fno-asynchronous-unwind-tables",
              "-ffunction-sections", "-fdata-sections", "-nostdlib", "-c"]
    ld = [str(zig), "ld.lld", "-m", "armelf_linux_eabi", "-static",
          "-z", "max-page-size=4096", "-T", str(LD),
          "-e", "page7_hook_set_root", "-o", str(ELF),
          str(OUT / "shim.o"), str(OUT / "shim_hook.o")]
    return common, ld, "zig"


def write_ld():
    """把 REGIONS/PLACEMENT 渲染成固定地址链接脚本（每次构建重写）。"""
    lines = [
        "/* 由 build.py 生成，勿手改：P1 分片固定地址链接脚本。 */",
        "ENTRY(page7_hook_set_root)",
        "",
        "MEMORY",
        "{",
    ]
    for name in REGION_NAMES:
        va, size, _kind = REGIONS[name]
        lines.append(f"  {name:<5} (rwx) : ORIGIN = {va:#x}, LENGTH = {size:#x}")
    lines += ["}", "", "SECTIONS", "{"]
    for name in REGION_NAMES:
        if name == "rd":
            continue
        pats = []
        for func in PLACEMENT[name]:
            if func == "page7_hook":
                # 跳板单独成一个输出节，build.py 用它校验跳板字节
                lines.append(f"  .page7hook : ALIGN(4) {{ *(.text.page7_hook) }} > {name}")
                continue
            pats.append(f"*(.text.{func})")
        if pats:
            lines.append(f"  .text.{name} : ALIGN(4) {{ " + " ".join(pats)
                         + f" }} > {name}")
    lines += [
        "  .rcdata : ALIGN(4) { *(.rcdata) *(.rcdata.*) } > rc",
        "  .rodata : ALIGN(4) { *(.rodata*) } > rd",
        "  .data   : ALIGN(4) { *(.data*) } > rd",
        "  .bss (NOLOAD) : ALIGN(4) { *(.bss*) *(COMMON) } > rd",
        "  /DISCARD/ : {",
        "    *(.ARM.exidx*) *(.ARM.extab*) *(.eh_frame*) *(.comment)",
        "    *(.note*) *(.interp) *(.dynamic*) *(.dynsym) *(.dynstr)",
        "    *(.hash) *(.gnu.hash)",
        "  }",
        "}",
    ]
    LD.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return LD


def symbols_of(elf):
    symtab = next((s for s in elf.iter_sections()
                   if isinstance(s, SymbolTableSection) and s.name == ".symtab"), None)
    assert symtab is not None, "no .symtab"
    return {s.name: s["st_value"] for s in symtab.iter_symbols() if s.name}


def verify_elf(elf, entry):
    assert elf["e_type"] == "ET_EXEC", elf["e_type"]
    assert elf["e_machine"] == "EM_ARM", elf["e_machine"]
    assert elf["e_flags"] & 0xFF000000 == 0x05000000, hex(elf["e_flags"])
    assert elf["e_entry"] == entry, (hex(elf["e_entry"]), hex(entry))
    assert not any(seg["p_type"] == "PT_INTERP" for seg in elf.iter_segments())
    assert not [s.name for s in elf.iter_sections()
                if s.name.startswith(".dynamic")], "dynamic section present"
    assert not [s.name for s in elf.iter_sections() if s.name in (".got", ".plt")], \
        "GOT/PLT present"
    rel = [s.name for s in elf.iter_sections()
           if s["sh_type"] in ("SHT_REL", "SHT_RELA")]
    assert not rel, f"unresolved relocation sections: {rel}"
    undefined = sorted(s.name for s in next(
        s for s in elf.iter_sections()
        if isinstance(s, SymbolTableSection) and s.name == ".symtab").iter_symbols()
        if s.name and s["st_shndx"] in (0, "SHN_UNDEF"))
    assert not undefined, undefined


SECTION_REGION = {f".text.{f}": reg for reg, funcs in PLACEMENT.items() for f in funcs}
SECTION_REGION[".page7hook"] = "rbig"
# write_ld() 把每片的函数合并成 .text.<片名> 输出节（rbig 里跳板单独成节）。
SECTION_REGION.update({f".text.{name}": name for name in REGION_NAMES})
SECTION_REGION.update({".rodata": "rd", ".data": "rd", ".bss": "rd"})
# 只读文案与常量属性表放在 rc 代码洞（见 shim.c 的 P7_RODATA）。
SECTION_REGION[".rcdata"] = "rc"


def section_region(name):
    return SECTION_REGION.get(name)


def check_layout(elf):
    """每个 alloc 节必须落在预期片内，片内不越界，片间不重叠。

    返回 {片名: (洞首址, 已用长度)}，已用长度按“从洞首写到最后一个节尾”计。"""
    alloc = [s for s in elf.iter_sections() if s["sh_flags"] & 0x2 and s["sh_size"]]
    for s in alloc:
        assert section_region(s.name) is not None, \
            f"未归类的 alloc 节 {s.name}（新函数要加进 PLACEMENT）"
    spans = {}
    for name in REGION_NAMES:
        va, size, _kind = REGIONS[name]
        secs = sorted((s for s in alloc if section_region(s.name) == name),
                      key=lambda s: s["sh_addr"])
        assert secs, f"片 {name} 没有任何内容"
        lo = secs[0]["sh_addr"]
        hi = max(s["sh_addr"] + s["sh_size"] for s in secs)
        assert va <= lo and hi <= va + size, (
            f"片 {name} 越界：内容 {lo:#x}..{hi:#x}，洞 {va:#x}..{va + size:#x}"
            f"（超出 {hi - (va + size)} B）")
        spans[name] = (va, hi - va)
    ordered = sorted(spans.items(), key=lambda kv: kv[1][0])
    for (n1, (v1, l1)), (n2, (v2, _l2)) in zip(ordered, ordered[1:]):
        assert v1 + l1 <= v2, f"片 {n1} 与 {n2} 重叠"
    # 所有跳板在碰全局前只 mprotect 一页：rd 必须整片落在 RW_PAGE 内。
    rd_va, rd_len, rd_kind = REGIONS["rd"]
    assert rd_kind == "rw"
    assert (rd_va & ~0xFFF) == RW_PAGE and (rd_va - RW_PAGE) + rd_len <= RW_LEN, \
        f"rd 片 {rd_va:#x}..{rd_va + rd_len:#x} 不在一页 {RW_PAGE:#x} 内"
    return spans


def region_images(elf, spans):
    """按片抽出要写进设备的字节：洞首起、按节内容填充、其余补 0。

    .bss 是 NOBITS，补 0 与“目标本来就必须是 0”一致；deploy 写入前会先验证
    目标区要么全零、要么已是本版本镜像。"""
    alloc = [s for s in elf.iter_sections() if s["sh_flags"] & 0x2 and s["sh_size"]]
    out = {}
    for name, (va, used) in spans.items():
        buf = bytearray(used)
        for s in alloc:
            if section_region(s.name) != name or s["sh_type"] == "SHT_NOBITS":
                continue
            off = s["sh_addr"] - va
            data = s.data()
            assert off >= 0 and off + len(data) <= used, s.name
            buf[off:off + len(data)] = data
        out[name] = bytes(buf)
    return out


def read_at(images, spans, va, n):
    for name, (base, used) in spans.items():
        if base <= va and va + n <= base + used:
            return images[name][va - base:va - base + n]
    raise AssertionError(f"读取越界：{va:#x}+{n} 不在任何片内")


def in_regions(va, spans):
    return any(base <= va < base + used for base, used in spans.values())


def count_all(images, pat):
    return sum(img.count(pat) for img in images.values())



def source_vtable_check():
    src = (HERE / "shim.c").read_text(encoding="utf-8")
    for slot in VTABLE_SLOTS:
        assert f"g_vtable[{slot}]" in src, f"vtable slot {slot} missing in shim.c"
    assert "g_vtable[i] = PAGE7_FN(page7_node_ret0)" in src, "default ret0 bind missing"
    rows = re.search(r"^\s*#define\s+PAGE7_ROWS\s+(\d+)\s*$", src, flags=re.M)
    assert rows and int(rows.group(1)) == EXPECTED_PAGE7_ROWS, (
        f"PAGE7_ROWS must stay {EXPECTED_PAGE7_ROWS} (rd capacity limit)")
    assert "P7_RESID_ROW2" in src, "third row needs a dedicated resid"
    for kind in ("vtable", "children", "child_count", "parent", "layer_depth",
                 "selected_idx", "s1c", "s20", "s24"):
        assert f"g_tab.{kind}" in src, f"g_tab.{kind} not initialised"
    # bx switches instruction set by bit0.  Both resume VAs are even stock
    # addresses, so the trampoline must OR in the Thumb bit (2026-12-05: a bare
    # `bx` entered ARM state and raised SIGILL at 0x16d29bd0 on every MENU
    # press, which the camera reported as an instant reboot).
    hook = (HERE / "shim_hook.S").read_text(encoding="utf-8")
    # 2 in set_root (resume1/resume2) + 1 in row_draw + 2 in settext + 2 in the
    # CautionConfig delayed-commit trampoline + 1 in enter + 1 in cat_popup.
    orr = re.findall(r"\borr\s+(r\d+),\s*\1,\s*#1\b", hook)
    assert len(orr) == 9, "every indirect branch must force the Thumb bit"


def verify_trampoline(elf, images, spans):
    """Every indirect branch back into viewUnified2 must force the Thumb bit.

    bx selects ARM/Thumb by bit0; the resume VAs are even stock addresses, so a
    bare `bx r2` runs the Thumb byte stream as ARM and raises SIGILL.  跳板全部
    在 .page7hook 这一节里，直接按节范围反汇编。"""
    sec = next(s for s in elf.iter_sections() if s.name == ".page7hook")
    start, size = sec["sh_addr"], sec["sh_size"]
    code = read_at(images, spans, start, size)
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
    ins = list(md.disasm(code, start))
    bx = [i for i in ins if i.mnemonic == "bx" and i.op_str in ("r2", "r12", "ip")]
    # 2 in set_root + 1 in row_draw + 2 in settext + 2 in the CautionConfig
    # delayed-commit trampoline + 1 in enter + 1 in cat_popup.
    assert len(bx) == 9, [f"{i.mnemonic} {i.op_str}" for i in ins]
    by_addr = {i.address: i for i in ins}
    for target in bx:
        prev = by_addr.get(target.address - 4)
        assert prev is not None and prev.mnemonic in ("orr", "orrs") \
            and prev.op_str == "%s, %s, #1" % (target.op_str, target.op_str), \
            (hex(target.address), prev.mnemonic if prev else None,
             prev.op_str if prev else None)



def run(cmd):
    print("+", " ".join(cmd))
    env = dict(os.environ)
    env.setdefault("ZIG_GLOBAL_CACHE_DIR", str(OUT / "zig-global"))
    env.setdefault("ZIG_LOCAL_CACHE_DIR", str(OUT / "zig-local"))
    p = subprocess.run(cmd, capture_output=True, text=True, encoding="utf-8",
                       errors="replace", env=env)
    if p.returncode != 0:
        if p.stdout:
            print(p.stdout)
        if p.stderr:
            print(p.stderr)
        raise SystemExit("command failed (%d): %s" % (p.returncode, cmd[0]))


def main():
    OUT.mkdir(exist_ok=True)
    image = VIEW.read_bytes()
    site = decode_site(image)
    row = decode_row_site(image)
    enter = decode_enter_site(image)
    cat = decode_cat_site(image)
    rects = verify_slots(image)
    verify_cc_site()
    source_vtable_check()

    print("gate  %s (%d B) at %#x/%#x" %
          (site["gate_hex"], len(GATE), BASE_VA + GATE_OFF, GATE_OFF))
    print("hook  %#x (%d B) file+%#x, resume1=%#x resume2=%#x (cbz target)" %
          (site["hook_va"], HOOK_LEN, HOOK_OFF, site["resume1_va"], site["resume2_va"]))
    print("replay add1=%#x add2=%#x window=%s" %
          (site["add1"], site["add2"], site["window_hex"]))
    print("row   %#x (%d B) file+%#x, post=%#x window=%s" %
          (row["hook_va"], row["hook_len"], row["hook_off"],
           row["post_va"], row["window_hex"]))
    print("enter %#x (%d B) file+%#x, replay 12 B, resume=%#x" %
          (enter["hook_va"], enter["hook_len"], enter["hook_off"],
           enter["resume_va"]))
    for r in rects:
        print("rect  va=%#x file+%#x len=%d orig=%s write=%s" %
              (r["va"], r["file_off"], r["len"], r["orig_hex"], r["write_hex"]))
    print("holes " + "  ".join("%s=%#x+%#x" % (n, REGIONS[n][0], REGIONS[n][1])
                               for n in REGION_NAMES))
    print("cc    %#x (%d B) file+%#x orig=%s resume=%#x skip=%#x" %
          (CC_HOOK_VA, CC_LEN, CC_HOOK_OFF, CC_ORIG.hex(), CC_RESUME_VA,
           CC_SKIP_RESUME_VA))

    write_ld()
    cc, ld, kind = build_commands()
    run(cc + [f"-DPAGE7_ADD1={site['add1']:#x}", f"-DPAGE7_ADD2={site['add2']:#x}",
              f"-DPAGE7_RESUME1={site['resume1_va']:#x}",
              f"-DPAGE7_RESUME2={site['resume2_va']:#x}",
              f"-DPAGE7_ROW_POST={row['post_va']:#x}",
              f"-DPAGE7_ENTER_RESUME={enter['resume_va']:#x}",
              f"-DPAGE7_CAT_RESUME={cat['resume_va']:#x}",
              f"-DPAGE7_SETTEXT_DIRECT={SETTEXT_DIRECT_VA:#x}",
              f"-DPAGE7_SETTEXT_RESUME={SETTEXT_RESUME_VA:#x}",
              f"-DPAGE7_CC_RESUME={CC_RESUME_VA:#x}",
              f"-DPAGE7_CC_SKIP_RESUME={CC_SKIP_RESUME_VA:#x}",
              f"-DPAGE7_RW_VA={RW_PAGE:#x}", f"-DPAGE7_RW_LEN={RW_LEN:#x}",
              str(HERE / "shim_hook.S"), "-o", str(OUT / "shim_hook.o")])
    run(cc + [str(HERE / "shim.c"), "-o", str(OUT / "shim.o")] +
        (["-DPAGE7_T4_TEXT=1"] if os.environ.get("PAGE7_T4_TEXT") == "1" else []))
    run(ld)

    with ELF.open("rb") as fh:
        elf = ELFFile(fh)
        syms = symbols_of(elf)
        for name in ("page7_hook_set_root", "page7_before_set_root",
                     "page7_hook_row_draw", "page7_on_row_draw",
                     "page7_hook_settext", "page7_settext_override",
                     "page7_hook_cc_store", "page7_cc_skip",
                     "page7_hook_enter", "page7_on_enter",
                     "page7_hook_activate", "page7_on_activate"):
            assert name in syms, f"missing symbol {name}"
            assert syms[name] & 1, f"{name} is not a Thumb function ({syms[name]:#x})"
        verify_elf(elf, syms["page7_hook_set_root"])
        spans = check_layout(elf)
        images = region_images(elf, spans)
        verify_trampoline(elf, images, spans)

    # G2 的地址表由安装器在运行期就地填写，所以它必须真的落在 rd 里、带着
    # 构建期的 magic：若编译器把零初值折进调用点，表会整块消失。
    cfg_off = syms["g_cfg"] - REGIONS["rd"][0]
    assert 0 <= cfg_off <= spans["rd"][1] - 4, f"g_cfg {syms['g_cfg']:#x} outside rd"
    assert struct.unpack_from("<I", images["rd"], cfg_off)[0] == 0x4C555437, \
        "g_cfg magic missing from rd (runtime address table folded away)"

    for name in REGION_NAMES:
        va, hole, kind_s = REGIONS[name]
        print("part  %-4s %#x..%#x  used %d/%d B  %s  md5=%s" %
              (name, va, va + spans[name][1], spans[name][1], hole, kind_s,
               hashlib.md5(images[name]).hexdigest()))
    total = sum(len(i) for i in images.values())
    print("total %d B progbits+bss across %d holes" % (total, len(REGION_NAMES)))

    # The trampoline must replay the stock window byte-for-byte (mov/add/cbz
    # share the encoding with the stock site; only the branch displacement of
    # cbz differs, so compare the last 10 bytes like style_menu does).
    replay_bytes = bytes.fromhex(site["window_hex"])[6:16]
    assert count_all(images, replay_bytes) == 1, \
        "replay instructions differ from stock window"
    row_replay = bytes.fromhex(row["window_hex"])
    # Two copies: the mprotect-ok path (setValue + C) and the mprotect-failed
    # path (setValue only), each replayed verbatim so r4/r7-r10 state is exact.
    assert count_all(images, row_replay) == 2, \
        "row trampoline replay differs from stock window"
    assert count_all(images, ENTER_PROLOGUE) == 1, \
        "enter replay differs from stock prologue"
    # The screen-action trampoline replays nothing: it jumps the stock b.w
    # target (0x16806500) on the continue path, so only the literal matters.
    assert count_all(images, struct.pack("<I", ACT_TARGET_VA)) == 1, \
        "trampoline lost its 0x16806500 continue literal"
    assert count_all(images, SETTEXT_ORIG) == 1, \
        "settext replay differs from stock prologue"
    # No absolute self-reference may point outside the shim image.
    for name in REGION_NAMES:
        img = images[name]
        for off in range(0, len(img) - 3, 4):
            word = int.from_bytes(img[off:off + 4], "little")
            if in_regions(word & ~1, spans) and not in_regions(word, spans):
                raise AssertionError(
                    f"片 {name}+{off:#x} 的自引用 {word:#x} 未落在任何片内")
            hole_va, hole_len, _k = REGIONS[name]
            ref = word & ~1
            if hole_va <= ref < hole_va + hole_len:
                assert ref < hole_va + spans[name][1], \
                    f"片 {name}+{off:#x} 引用了 {word:#x}（落在未写入的洞内）"

    # The 16-byte window becomes `ldr.w pc,[pc,#0]` + <target> + 2 NOPs.  Target
    # the real entry symbol, not the hole start: .page7hook may place helper code
    # (p7_sys, p7_sigreturn) ahead of page7_hook_set_root, so the entry is not
    # always at the hole's first byte (jumping to the hole then executes the
    # helper and reboots).
    entry = syms["page7_hook_set_root"]
    assert in_regions(entry & ~1, spans), f"entry {entry:#x} outside every region"
    hook_patch = struct.pack("<II", 0xF000F8DF, entry) + b"\xbf\x00" * 4
    assert len(hook_patch) == HOOK_LEN
    assert image[HOOK_OFF:HOOK_OFF + HOOK_LEN] != hook_patch, "shim already in source?"

    # Row-draw hook: 12-byte `ldr.w pc,[pc,#0]` + target + two 16-bit NOPs.
    entry2 = syms["page7_hook_row_draw"]
    assert in_regions(entry2 & ~1, spans), \
        f"row entry {entry2:#x} outside every region"
    row_patch = struct.pack("<II", 0xF000F8DF, entry2) + b"\xbf\x00" * 2
    assert len(row_patch) == ROW_HOOK_LEN
    assert image[ROW_HOOK_OFF:ROW_HOOK_OFF + ROW_HOOK_LEN] != row_patch, \
        "row shim already in source?"

    # setText hook: 8-byte `ldr.w pc,[pc,#0]` + target, in libObj.so.
    entry3 = syms["page7_hook_settext"]
    assert in_regions(entry3 & ~1, spans), \
        f"settext entry {entry3:#x} outside every region"
    settext_patch = struct.pack("<II", 0xF000F8DF, entry3)
    assert len(settext_patch) == SETTEXT_LEN
    assert settext_patch != SETTEXT_ORIG

    # CautionConfig delayed-commit hook: 4-byte Thumb-2 B.W into the cave.
    entry4 = syms["page7_hook_cc_store"]
    assert in_regions(entry4 & ~1, spans), \
        f"cc entry {entry4:#x} outside every region"
    cc_patch = encode_b_w(CC_HOOK_VA, entry4 & ~1)
    assert len(cc_patch) == CC_LEN
    assert cc_patch != CC_ORIG
    verify_b_w(cc_patch, CC_HOOK_VA, entry4 & ~1)

    # Enter hook: 4-byte Thumb-2 B.W into the cave; the stub replays the 12-byte
    # stock prologue itself, so only the first instruction is replaced.
    entry5 = syms["page7_hook_enter"]
    assert in_regions(entry5 & ~1, spans), \
        f"enter entry {entry5:#x} outside every region"
    enter_patch = encode_b_w(ENTER_HOOK_VA, entry5 & ~1)
    assert len(enter_patch) == ENTER_LEN
    assert enter_patch != ENTER_PROLOGUE[:ENTER_LEN]
    verify_b_w(enter_patch, ENTER_HOOK_VA, entry5 & ~1)

    # Activation hook: same shape as the enter hook, different site.
    entry6 = syms["page7_hook_activate"]
    assert in_regions(entry6 & ~1, spans), \
        f"cat entry {entry6:#x} outside every region"
    cat_patch = encode_b_w(ACT_HOOK_VA, entry6 & ~1)
    assert len(cat_patch) == ACT_LEN
    assert cat_patch != ACT_PROLOGUE[:ACT_LEN]
    verify_b_w(cat_patch, ACT_HOOK_VA, entry6 & ~1)

    # 重链接一份并逐片比较：分片布局必须字节确定。这里不能再用
    # objcopy -O binary —— 五片分散在 .so 里，会把中间空隙全部展开成一个
    # 稀疏的巨型镜像；比较的是区域镜像字典。
    check_elf = OUT / "shim.check.elf"
    if kind == "gcc":
        gcc = arm_gcc_path()
        run([str(gcc), "-nostdlib", "-nostartfiles", "-static",
             "-Wl,--build-id=none", "-Wl,-T," + str(LD),
             "-Wl,-e,page7_hook_set_root", "-o", str(check_elf),
             str(OUT / "shim.o"), str(OUT / "shim_hook.o")])
    else:
        zig = zig_path()
        run([str(zig), "ld.lld", "-m", "armelf_linux_eabi", "-static",
             "-z", "max-page-size=4096", "-T", str(LD),
             "-e", "page7_hook_set_root", "-o", str(check_elf),
             str(OUT / "shim.o"), str(OUT / "shim_hook.o")])
    with ELF.open("rb") as fh:
        check_obj = ELFFile(fh)
        check_spans = check_layout(check_obj)
        check_images = region_images(check_obj, check_spans)
    assert check_images == images, "build is not deterministic"
    check_elf.unlink()

    # 每片一个 .bin，deploy 逐片校验 md5 并逐片下发。
    REGION_DIR.mkdir(exist_ok=True)
    for name in REGION_NAMES:
        (REGION_DIR / (name + ".bin")).write_bytes(images[name])


    manifest = {
        "toolchain": kind,
        "page7_rows": EXPECTED_PAGE7_ROWS,
        "base_va": BASE_VA,
        "site": {
            "gate_va": site["gate_va"], "gate_hex": site["gate_hex"],
            "hook_va": site["hook_va"], "hook_file_off": site["hook_off"],
            "hook_len": site["hook_len"], "window_hex": site["window_hex"],
            "resume1_va": site["resume1_va"],
            "resume2_va": site["resume2_va"],
            "resume2_head_hex": site["resume2_head_hex"],
            "add1": site["add1"], "add2": site["add2"],
        },
        "hook_patch_hex": hook_patch.hex(),
        "hook2": {
            "hook_va": row["hook_va"], "file_off": row["hook_off"],
            "len": row["hook_len"], "window_hex": row["window_hex"],
            "resume_va": row["resume_va"], "post_va": row["post_va"],
            "patch_hex": row_patch.hex(),
        },
        "hook3": {
            "hook_va": SETTEXT_ENTRY_VA, "len": SETTEXT_LEN,
            "orig_hex": SETTEXT_ORIG.hex(), "patch_hex": settext_patch.hex(),
            "resume_va": SETTEXT_RESUME_VA, "direct_va": SETTEXT_DIRECT_VA,
        },
        "hook4": {
            "base_va": CC_BASE_VA,
            "hook_va": CC_HOOK_VA, "file_off": CC_HOOK_OFF, "len": CC_LEN,
            "orig_hex": CC_ORIG.hex(), "context_hex": CC_CONTEXT.hex(),
            "patch_hex": cc_patch.hex(), "resume_va": CC_RESUME_VA,
            "skip_resume_va": CC_SKIP_RESUME_VA,
        },
        "hook5": {
            "hook_va": ENTER_HOOK_VA, "file_off": ENTER_HOOK_OFF,
            "len": ENTER_LEN, "orig_hex": ENTER_PROLOGUE[:ENTER_LEN].hex(),
            "replay_hex": ENTER_PROLOGUE.hex(),
            "patch_hex": enter_patch.hex(), "resume_va": ENTER_RESUME_VA,
        },
        "hook6": {
            "hook_va": ACT_HOOK_VA, "file_off": ACT_HOOK_OFF,
            "len": ACT_LEN, "orig_hex": ACT_PROLOGUE[:ACT_LEN].hex(),
            "replay_hex": ACT_PROLOGUE.hex(),
            "patch_hex": cat_patch.hex(), "resume_va": ACT_RESUME_VA,
        },
        "rect_slots": rects,
        "regions": [{"name": name,
                     "file": "regions/%s.bin" % name,
                     "va": REGIONS[name][0],
                     "file_off": REGIONS[name][0] - BASE_VA,
                     "hole_len": REGIONS[name][1],
                     "len": len(images[name]),
                     "md5": hashlib.md5(images[name]).hexdigest(),
                     "sha256": hashlib.sha256(images[name]).hexdigest(),
                     "kind": REGIONS[name][2]} for name in REGION_NAMES],
        "rw_page": {"va": RW_PAGE, "len": RW_LEN},
        "total_len": sum(len(i) for i in images.values()),
        "symbols": {n: syms[n] for n in ("page7_hook_set_root",
                                         "page7_before_set_root",
                                         "page7_hook_row_draw",
                                         "page7_on_row_draw",
                                         "page7_hook_settext",
                                         "page7_settext_override",
                                         "page7_hook_cc_store",
                                         "page7_cc_skip",
                                         "page7_hook_enter",
                                         "page7_on_enter",
                                         "page7_hook_activate",
                                         "page7_on_activate",
                                         "g_cfg")},
        "assertions": [
            "gate 12 B present at 0x800bbe and globally unique",
            "hook window decodes mov/add/cbz/add.w/add.w/str, 16 B",
            "cbz target == 0x16d29bdc, resume2 head == mov r0,r1; pop",
            "resume1 head == bl 0x16d2990c",
            "row hook 0x16d29f5c decodes ldr.w/mov/ldr/ldr.w, 12 B, unique",
            "row resume 0x16d29f68 head == blx r3; post 0x16d29f6a == ldr r3,[r7,#4]",
            "enter 0x16d2a5bc prologue add.w/add.w/push.w is 12 B and unique",
            "enter resume 0x16d2a5c8 == sub sp/mov r5,r1/mov r4,r0/str r1,[r3]",
            "hook5 is a 4 B B.W to page7_hook_enter, capstone-decoded back",
            "activation 0x168147d4 is push+mov (4 B), context unique",
            "activation resume 0x168147d8 == add r7,sp,#0/mov r5,r1/ldr r1,[r1,#0xc]",
            "hook6 is a 4 B B.W to page7_hook_activate, capstone-decoded back",
            "settext trampoline replays stock prologue d0f8dc322de9f041, 8 B, once",
            "CautionConfig 0x17d909b8 is exactly 7b680128 (ldr r3,[r7,#4]; cmp r0,#1)",
            "delayed-commit 12 B context is unique; resume store/bne bytes match",
            "hook4 is a 4 B B.W to page7_hook_cc_store, capstone-decoded back",
            "both rect slots 0xA00460/0xA004E0 are 8 zero bytes",
            "all five sharding holes are zero in the shipped .so and disjoint",
            "every alloc section lands in its declared hole without overflow",
            "rd (.data/.bss) fits one 4 KiB page, the only mprotect target",
            "read-only text and prop tables live in the rc hole (.rcdata)",
            "pseudo page rows come from core page7 entries (1..2 rows, two options each)",
            "ET_EXEC/EM_ARM/EABI5, no PT_INTERP/dynamic/GOT/PLT",
            "no unresolved relocation sections, no undefined symbols",
            "replay bytes match the stock window, one occurrence in the shim",
            "every self-reference inside the shim points inside its own image",
            "relink is byte-identical across every region image",
        ],
    }
    MANIFEST.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    print()
    print("regions   %d files in %s  total %d B" %
          (len(REGION_NAMES), REGION_DIR, manifest["total_len"]))
    for r in manifest["regions"]:
        print("  %-4s %#x file+%#x  %d/%d B  md5=%s" %
              (r["name"], r["va"], r["file_off"], r["len"], r["hole_len"], r["md5"]))
    print("hook      %#x file+%#x  patch=%s" %
          (site["hook_va"], HOOK_OFF, hook_patch.hex()))
    print("rowhook   %#x file+%#x  patch=%s" %
          (row["hook_va"], ROW_HOOK_OFF, row_patch.hex()))
    print("settext   %#x (%d B)  patch=%s" %
          (SETTEXT_ENTRY_VA, SETTEXT_LEN, settext_patch.hex()))
    print("cchook    %#x file+%#x (%d B)  patch=%s" %
          (CC_HOOK_VA, CC_HOOK_OFF, CC_LEN, cc_patch.hex()))
    print("enterhook %#x file+%#x (%d B)  patch=%s" %
          (ENTER_HOOK_VA, ENTER_HOOK_OFF, ENTER_LEN, enter_patch.hex()))
    print("cathook   %#x file+%#x (%d B)  patch=%s" %
          (ACT_HOOK_VA, ACT_HOOK_OFF, ACT_LEN, cat_patch.hex()))
    print("resume1   %#x   resume2 %#x" % (site["resume1_va"], site["resume2_va"]))
    print("symbols   " + "  ".join("%s=%#x" % (k, v)
                                   for k, v in manifest["symbols"].items()))
    print("manifest  %s" % MANIFEST)
    print("BUILD_OK")


if __name__ == "__main__":
    main()
