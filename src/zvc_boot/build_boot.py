"""Build and statically verify the A7C zvc_boot.elf skeleton (M4).

Gate bytes are not hand-copied: kernel windows come from src/sites/av-cam-sites.tsv
(M1.7 evidence), UI windows from the M7/M8 manifests. Every window is
re-checked byte-for-byte against the shipped av-cam.bin / viewUnified2.so
before boot_cfg.h is generated.

Toolchain resolution: ZVC_ARM_TOOLCHAIN (arm-none-eabi-*) if set, otherwise zig
cc (ZVC_ZIG, PATH, or the workspace copy under a7c_wifi_agent/toolchain).
"""
import csv
import hashlib
import json
import os
import shutil
import struct
import subprocess
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
WORKSPACE = HERE.parents[2]
OUT = HERE / "build"
SRC = HERE / "zvc_boot.c"
ELF = OUT / "zvc_boot.elf"
SITES = ROOT / "src" / "sites" / "av-cam-sites.tsv"
IMAGE = ROOT / "source" / "av-cam.bin"
MENU_MANIFEST = ROOT / "src" / "style_menu" / "build" / "menu_manifest.json"
VIEW_MANIFEST = ROOT / "src" / "lut_view_v2" / "build" / "lut_view_v2_manifest.json"
VIEW_LIB = ROOT / "source" / "viewUnified2.so"

IMG_VA_BASE = 0x635C6000
IMG_PHYS_DELTA = 0x60000000

PAYLOADS = {
    "KO": ROOT / "src" / "fl4_kmod" / "build" / "zvc_fl4.ko",
    "MENU": ROOT / "src" / "style_menu" / "build" / "style_menu.bin",
    "VIEW": ROOT / "src" / "lut_view_v2" / "build" / "lut_view_v2.bin",
}


def zig_path():
    env = os.environ.get("ZVC_ZIG")
    if env:
        return Path(env)
    found = shutil.which("zig")
    if found:
        return Path(found)
    workspace = WORKSPACE / "a7c_wifi_agent" / "toolchain" / "zig" / "ziglang"
    candidate = workspace / ("zig.exe" if os.name == "nt" else "zig")
    return candidate if candidate.exists() else None


def build_command():
    toolchain = os.environ.get("ZVC_ARM_TOOLCHAIN")
    if toolchain:
        gcc = Path(toolchain) / ("arm-none-eabi-gcc.exe" if os.name == "nt" else "arm-none-eabi-gcc")
        if gcc.exists():
            return [[
                str(gcc), "-march=armv7-a", "-marm", "-Os", "-ffreestanding",
                "-fno-builtin", "-fno-stack-protector", "-fno-unwind-tables",
                "-fno-asynchronous-unwind-tables", "-nostdlib", "-static",
                "-Wl,-e,_start", "-Wl,--build-id=none", str(SRC), "-o", str(ELF),
            ]]
    zig = zig_path()
    if zig is None:
        raise SystemExit("No ARM toolchain: set ZVC_ARM_TOOLCHAIN or ZVC_ZIG")
    obj = OUT / "zvc_boot.o"
    # Two steps so lld keeps .symtab (zig cc's driver strips it).
    return [
        [
            str(zig), "cc", "-target", "arm-linux-gnueabi", "-mcpu=cortex_a9", "-marm",
            "-Os", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
            "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-nostdlib",
            "-fno-pie", "-c", str(SRC), "-o", str(obj),
        ],
        [
            str(zig), "ld.lld", "-m", "armelf_linux_eabi", "-static", "-e", "_start",
            "--build-id=none", "-o", str(ELF), str(obj),
        ],
    ]


def read_gates(image: bytes):
    rows = []
    with SITES.open(newline="", encoding="utf-8") as fh:
        for row in csv.DictReader(fh, delimiter="\t"):
            if not row.get("id"):
                continue
            va = int(row["gate_va"], 16)
            n = int(row["gate_len"])
            gate = bytes.fromhex(row["gate_hex"])
            assert len(gate) == n, f"{row['name']}: gate hex length mismatch"
            off = va - IMG_VA_BASE
            assert 0 <= off <= len(image) - n, f"{row['name']}: gate outside image"
            assert image[off:off + n] == gate, f"{row['name']}: gate bytes differ from av-cam.bin"
            assert image.count(gate) == 1, f"{row['name']}: gate window is not globally unique"

            pva = int(row["va"], 16)
            plen = int(row["patch_len"])
            orig = bytes.fromhex(row["orig_hex"])
            assert len(orig) == plen, f"{row['name']}: patch hex length mismatch"
            poff = pva - IMG_VA_BASE
            assert image[poff:poff + plen] == orig, f"{row['name']}: patch site differs"
            rows.append({"name": row["name"], "va": va, "n": n, "bytes": gate,
                         "patch_va": pva, "patch_len": plen})
    assert len(rows) == 4, f"expected the 4 M1.7 sites, got {len(rows)}"
    return rows


def read_ui_gates():
    """UI hook windows live in viewUnified2.so, so boot verifies them through
    /proc/<pid>/mem at the runtime view base instead of /dev/mem. Bytes come
    from the M7/M8 manifests, not hand-copied, and are re-checked against the
    shipped library here."""
    lib = VIEW_LIB.read_bytes()
    menu = json.loads(MENU_MANIFEST.read_text(encoding="utf-8"))
    view = json.loads(VIEW_MANIFEST.read_text(encoding="utf-8"))

    rows = [
        ("menu", int(menu["site"]["gate_va"], 16), menu["site"]["gate_hex"]),
        ("menu_enter", int(menu["enter_site"]["enter_va"], 16),
         menu["enter_site"]["enter_hex"]),
    ]
    for site in view["sites"]:
        rows.append((site["name"], int(site["va"], 16), site["original"]))

    gates = []
    for name, off, gate_hex in rows:
        data = bytes.fromhex(gate_hex)
        assert 0 <= off <= len(lib) - len(data), f"{name}: gate outside viewUnified2.so"
        assert lib[off:off + len(data)] == data, \
            f"{name}: gate bytes differ from viewUnified2.so"
        gates.append({"name": name, "off": off, "n": len(data), "bytes": data,
                      "occurrences": lib.count(data)})
    assert len(gates) == 7, f"expected 7 UI hook windows, got {len(gates)}"
    return gates


def c_array(name, data: bytes):
    body = ", ".join(f"0x{b:02x}" for b in data)
    return f"static const uint8_t {name}[] = {{ {body} }};\n"


def u16_array(name, values):
    body = ", ".join(f"0x{v:04x}" for v in values)
    return f"static const uint16_t {name}[] = {{ {body} }};\n"


def payload_state():
    present = {k: p for k, p in PAYLOADS.items() if p.exists()}
    if len(present) != len(PAYLOADS):
        missing = [k for k in PAYLOADS if k not in present]
        print(f"warning: payload set incomplete (missing {missing}); "
              "building with ZVC_PAYLOAD_READY=0")
        return {k: None for k in PAYLOADS}
    return {k: p.read_bytes() for k, p in present.items()}


def generate_ui_plan():
    """Emit build/ui_plan.h: the A09 menu/panel injection plan for the frozen
    viewUnified2.so image (runtime base 0x16529000, no ASLR).

    The blobs are not embedded here; boot loads them from /setting/zvc/ at run
    time and only needs the cave offsets, site patches, menu relocation table and
    payload_ctx / LvState constants. Everything is re-derived from the manifests
    and re-checked against the shipped library, so a wrong cave placement, a
    stale patch or a non-zero cave aborts the build.
    """
    lib = VIEW_LIB.read_bytes()
    menu_man = json.loads(MENU_MANIFEST.read_text(encoding="utf-8"))
    view_man = json.loads(VIEW_MANIFEST.read_text(encoding="utf-8"))
    menu_blob = PAYLOADS["MENU"].read_bytes()
    view_blob = PAYLOADS["VIEW"].read_bytes()

    vu2 = int(view_man["vu2_base"], 16)
    assert vu2 == 0x16529000, f"viewUnified2 base {vu2:#x}"
    cave_menu = int(menu_man["caves"]["a"]["base"], 16)
    cave_view = int(view_man["cave_off"], 16)
    assert cave_menu % 4 == 0 and cave_view % 4 == 0, "cave base not 4-aligned"

    assert len(menu_blob) == menu_man["bytes"], "menu blob size != manifest"
    assert hashlib.md5(menu_blob).hexdigest() == menu_man["md5"], "menu blob md5"
    assert int(menu_man["caves"]["a"]["usable"], 16) >= len(menu_blob), "menu cave too small"
    # 菜单 blob 位于面板 12000 B 零区的尾部（见 style_menu/build.py CAVE_A），
    # 两者同区不同段：面板增长后绝不能压到菜单起点。
    assert cave_menu >= cave_view + len(view_blob), "menu cave overlaps panel blob"
    assert len(view_blob) == view_man["blob_len"], "view blob size != manifest"
    assert hashlib.md5(view_blob).hexdigest() == view_man["blob_md5"], "view blob md5"

    # Both caves are zero-filled dead space in the shipped library, so the
    # pre-image a rollback restores (and inject_ui's runtime zero check) is zero.
    assert set(lib[cave_menu:cave_menu + len(menu_blob)]) == {0}, "menu cave not zero in lib"
    assert set(lib[cave_view:cave_view + len(view_blob)]) == {0}, "view cave not zero in lib"

    # setText 入口桩随菜单注入一起安装：桩/文本在 cave B，入口 8 B 跳板在
    # libObj（无 ASLR）。桩字节由 style_menu/build.py 装配并校验，这里只
    # 复核尺寸、地址与 cave B 零值，防止 manifest 与发布库脱节。
    st = menu_man["settext"]
    st_off = int(st["cave_off"], 16)
    st_usable = int(menu_man["caves"]["b"]["usable"], 16)
    stub_bytes = bytes.fromhex(st["stub_hex"])
    entry_patch = bytes.fromhex(st["patch_hex"])
    orig8 = bytes.fromhex(st["orig8"])
    assert st_off == int(menu_man["caves"]["b"]["base"], 16), "setText cave base"
    assert st_off % 4 == 0, "setText cave base not 4-aligned"
    assert int(st["cave_va"], 16) == vu2 + st_off, "setText cave VA"
    assert len(stub_bytes) == st["stub_len"] <= st_usable, "setText stub size"
    assert hashlib.md5(stub_bytes).hexdigest() == st["stub_md5"], "setText stub md5"
    assert set(lib[st_off:st_off + len(stub_bytes)]) == {0}, "setText cave not zero in lib"
    assert len(entry_patch) == 8 and entry_patch[:4] == b"\xdf\xf8\x00\xf0", \
        "setText entry jump shape"
    assert struct.unpack_from("<I", entry_patch, 4)[0] == (vu2 + st_off) | 1, \
        "setText entry jump target"
    assert len(orig8) == 8, "setText replay bytes"
    assert int(st["entry_off"], 16) % 2 == 0, "setText entry offset alignment"

    syms = {k: int(v, 16) for k, v in menu_man["symbols"].items()}
    relocs = [int(r, 16) for r in menu_man["relocations"]]
    assert len(relocs) == menu_man["reloc_types"]["R_ARM_ABS32"] == 29, "menu reloc count"
    for off in relocs:
        assert 0 <= off <= len(menu_blob) - 4, f"menu reloc {off:#x} outside blob"
        assert struct.unpack_from("<I", menu_blob, off)[0] < len(menu_blob), \
            f"menu reloc {off:#x} target outside blob"

    # Menu site patches: 8-byte absolute Thumb jump stub (ldr.w pc, [pc, #0] +
    # literal), padded with nop. The blob's hook trampolines replay the stock
    # window themselves, so the padding after the stub is never executed.
    def stub(target):
        return b"\xdf\xf8\x00\xf0" + struct.pack("<I", target)

    s1_off = int(menu_man["site"]["hook_va"], 16)
    s2_off = int(menu_man["enter_site"]["enter_va"], 16)
    s1_stock = bytes.fromhex(menu_man["site"]["window_hex"])
    s2_stock = bytes.fromhex(menu_man["enter_site"]["enter_hex"])
    assert lib[s1_off:s1_off + len(s1_stock)] == s1_stock, "menu hook stock bytes"
    assert lib[s2_off:s2_off + len(s2_stock)] == s2_stock, "menu enter stock bytes"
    assert len(s1_stock) == 16 and len(s2_stock) == 8, "menu window sizes"
    t1 = (vu2 + cave_menu + (syms["hook_set_root"] & ~1)) | 1
    t2 = (vu2 + cave_menu + (syms["hook_enter"] & ~1)) | 1
    menu_hook = stub(t1) + b"\xbf\x00" * 4
    menu_enter = stub(t2)
    assert menu_hook != s1_stock and menu_enter != s2_stock, "menu patch == stock"
    for t in (t1, t2):
        assert vu2 + cave_menu <= (t & ~1) < vu2 + cave_menu + len(menu_blob), \
            "menu patch target outside cave"

    sites = []
    for site in view_man["sites"]:
        off = int(site["va"], 16)
        n = int(site["orig_len"])
        stock = bytes.fromhex(site["original"])
        patch = bytes.fromhex(site["patch"])
        assert n % 2 == 0 and len(patch) == site["patch_len"] == 8, f"{site['name']}: patch size"
        assert lib[off:off + n] == stock, f"{site['name']}: stock bytes differ from lib"
        assert patch[:4] == b"\xdf\xf8\x00\xf0", f"{site['name']}: stub encoding changed"
        # 只写 8 B 桩，绝不用 NOP 补到 orig_len：trampoline 回跳点
        # （resume_off）往往紧跟在桩后，补 NOP 会把回跳处要执行的原厂
        # 指令（如 exit 的 0x2146、render 的 0x8b46）覆盖成 0xbf00，
        # 进创意风格视图即死机（2026-12-01 实测）。
        resume_off = int(site["resume_off"], 16)
        assert resume_off - off >= len(patch), \
            f"{site['name']}: patch overlaps resume target"
        body = patch
        assert body != stock, f"{site['name']}: patch == stock"
        tgt = struct.unpack_from("<I", patch, 4)[0]
        assert vu2 + cave_view <= (tgt & ~1) < vu2 + cave_view + len(view_blob), \
            f"{site['name']}: trampoline outside panel cave"
        sites.append((site["name"], off, body))
    assert len(sites) == 5, f"expected 5 panel sites, got {len(sites)}"

    ctx = syms["payload_ctx"]
    patch_rows = int(view_man["symbols"]["lv_patch_rows"], 16)
    active_off = int(view_man["active_word_va"], 16) - (vu2 + cave_view)
    # 菜单第三行调用的面板热加载入口：符号带 Thumb 位（bit0=1），boot 原样写入
    # payload_ctx.fn_reload；菜单侧 ((int(*)(void))fn)() 因此进入 Thumb 代码。
    reload_off = int(view_man["symbols"]["lv_reload_bundle"], 16) - (vu2 + cave_view)
    assert 0 <= reload_off < len(view_blob), f"reload symbol offset {reload_off:#x}"

    out = [
        "/* Generated by src/zvc_boot/build_boot.py; do not edit.\n",
        " *\n",
        " * A09 UI injection plan for viewUnified2.so (runtime base 0x16529000, no\n",
        " * ASLR). Cave offsets are relative to that base, so the absolute targets\n",
        " * baked into the patch words only hold while inject_ui's runtime base\n",
        " * check matches ZVC_UI_VIEW_BASE_EXPECT. Blob bytes stay out of here: boot\n",
        " * loads them from /setting/zvc/ and passes the length+CRC check first. */\n",
        "#pragma once\n",
        "#include <stdint.h>\n\n",
        f"#define ZVC_UI_VIEW_BASE_EXPECT 0x{vu2:08x}u\n\n",
        f"#define ZVC_UI_CAVE_MENU 0x{cave_menu:08x}u\n",
        f"#define ZVC_UI_CAVE_VIEW 0x{cave_view:08x}u\n",
        f"#define ZVC_UI_SETTEXT_CAVE_OFF 0x{st_off:08x}u\n",
        f"#define ZVC_UI_SETTEXT_LEN {len(stub_bytes)}u\n",
        f"#define ZVC_UI_SETTEXT_ENTRY_OFF 0x{int(st['entry_off'], 16):08x}u\n",
        f"#define ZVC_UI_MENU_LEN {len(menu_blob)}u\n",
        f"#define ZVC_UI_VIEW_LEN {len(view_blob)}u\n\n",
        f"#define ZVC_UI_MENU_HOOK_OFF 0x{s1_off:08x}u\n",
        f"#define ZVC_UI_MENU_ENTER_OFF 0x{s2_off:08x}u\n\n",
        "/* menu blob symbol offsets (menu_blob.h / menu_manifest.json) */\n",
        f"#define ZVC_UI_MENU_OFF_FN 0x{syms['hook_fn_set_root']:x}u\n",
        f"#define ZVC_UI_MENU_OFF_RES1 0x{syms['hook_set_root_resume1']:x}u\n",
        f"#define ZVC_UI_MENU_OFF_RES2 0x{syms['hook_set_root_resume2']:x}u\n",
        f"#define ZVC_UI_MENU_OFF_FN_ENTER 0x{syms['hook_fn_enter']:x}u\n",
        f"#define ZVC_UI_MENU_OFF_ENTER_RES 0x{syms['hook_enter_resume']:x}u\n",
        f"#define ZVC_UI_MENU_OFF_CTX 0x{ctx:x}u\n",
        f"#define ZVC_UI_MENU_OFF_PAY_SET 0x{syms['menu_before_set_root']:x}u\n",
        f"#define ZVC_UI_MENU_OFF_PAY_ENT 0x{syms['menu_before_enter']:x}u\n",
        f"#define ZVC_UI_MENU_RESUME1_VA 0x{int(menu_man['site']['resume1_va'], 16):08x}u\n",
        f"#define ZVC_UI_MENU_RESUME2_VA 0x{int(menu_man['site']['resume2_va'], 16):08x}u\n",
        f"#define ZVC_UI_MENU_ENTER_RESUME_VA "
        f"0x{int(menu_man['enter_site']['enter_resume_va'], 16):08x}u\n\n",
        "/* payload_ctx fields (payload.c layout) + panel linkage constants */\n",
        "#define ZVC_UI_MENU_CTX_OPEN_VIEW 0x28u\n",
        "#define ZVC_UI_MENU_CTX_PANEL_DELTA 0x38u\n",
        "#define ZVC_UI_MENU_CTX_PATCH_ROWS 0x3cu\n",
        "#define ZVC_UI_MENU_CTX_ARMED_OFF 0x40u\n",
        "/* LUT 热加载：菜单第三行确认时调用面板 lv_reload_bundle（追加区）。 */\n",
        "#define ZVC_UI_MENU_CTX_RELOAD 0x260u\n",
        f"#define ZVC_UI_PANEL_RELOAD_OFF 0x{reload_off:x}u\n",
        "/* One-step menu -> panel jump, same binding as tmp/menu_install.py:\n",
        " * fn_open_view = libObj + 0x140DDC | 1 (A7C 7216 fixed mapping). */\n",
        "#define ZVC_UI_LIB_OBJ_BASE_EXPECT 0x063da000u\n",
        "#define ZVC_UI_LIB_OBJ_OPEN_VIEW 0x140ddcu\n",
        f"#define ZVC_UI_PANEL_ARMED_OFF {view_man['armed_off']}u\n",
        f"#define ZVC_UI_PANEL_PATCH_ROWS_OFF 0x{patch_rows - (vu2 + cave_view):x}u\n\n",
        "/* LvState seeding (blob-relative offsets) */\n",
        f"#define ZVC_UI_LV_ACTIVE_OFF {active_off}u\n",
        f"#define ZVC_UI_LV_NUM_SLOTS_OFF {view_man['num_slots_off']}u\n",
        f"#define ZVC_UI_LV_NUM_SLOTS {view_man['num_slots_default']}u\n",
        f"#define ZVC_UI_LV_NAMES_OFF {view_man['names_off']}u\n",
        f"#define ZVC_UI_LV_NAMES_STRIDE {view_man['names_stride']}u\n",
        f"#define ZVC_UI_LV_NAMES_COUNT {view_man['names_count']}u\n\n",
        u16_array("zvc_ui_menu_relocs", relocs),
        f"#define ZVC_UI_MENU_RELOC_COUNT {len(relocs)}u\n\n",
        c_array("zvc_ui_menu_hook", menu_hook),
        c_array("zvc_ui_menu_enter", menu_enter),
        c_array("zvc_ui_settext_orig", orig8),
        c_array("zvc_ui_settext_stub", stub_bytes),
        c_array("zvc_ui_settext_patch", entry_patch),
        "\ntypedef struct { uint32_t off; uint32_t n; const uint8_t *bytes; } "
        "ZvcUiViewPatch;\n\n",
    ]
    entries = []
    for name, off, body in sites:
        array = f"zvc_ui_view_patch_{name}"
        out.append(c_array(array, body))
        entries.append(f'    {{ 0x{off:08x}u, {len(body)}u, {array} }}')
    out.append("\nstatic const ZvcUiViewPatch zvc_ui_view_patches[] = {\n")
    out.append(",\n".join(entries) + "\n};\n")
    out.append(f"#define ZVC_UI_VIEW_PATCH_COUNT {len(sites)}u\n")

    info = {
        "cave_menu_va": hex(vu2 + cave_menu),
        "cave_view_va": hex(vu2 + cave_view),
        "menu_hook": menu_hook.hex(),
        "menu_enter": menu_enter.hex(),
        "menu_relocs": len(relocs),
        "panel_sites": [s[0] for s in sites],
        "settext_cave_va": hex(vu2 + st_off),
        "settext_len": len(stub_bytes),
        "settext_md5": st["stub_md5"],
        "settext_entry_va": hex(int(menu_man["settext"]["entry_off"], 16) + 0x063da000),
        "panel_reload_va": hex(vu2 + cave_view + reload_off),
    }
    return "".join(out), info


def generate_cfg(gates, ui_gates, payloads):
    cfg = ["#pragma once\n", "#include <stdint.h>\n\n"]
    cfg.append(f"#define ZVC_IMG_VA_BASE   0x{IMG_VA_BASE:08x}u\n")
    cfg.append(f"#define ZVC_IMG_PHYS_DELTA 0x{IMG_PHYS_DELTA:08x}u\n")
    cfg.append('#define ZVC_TARGET_PROC "im.elf"\n')
    cfg.append('#define ZVC_LIB_VIEW    "viewUnified2.so"\n')
    cfg.append('#define ZVC_LIB_OBJ     "libObj.so"\n')
    cfg.append('#define ZVC_PERSIST_DIR "/setting/zvc/"\n')
    cfg.append('#define ZVC_GUARD_PATH  "/setting/zvc/a7c_boot.guard"\n')
    cfg.append('#define ZVC_GUARD_TMP   "/setting/zvc/a7c_boot.guard.new"\n')
    cfg.append('#define ZVC_DISABLE_PATH "/setting/zvc/a7c.disable"\n')
    cfg.append('#define ZVC_PRELOAD_PATH "/setting/zvc/libzvc_preload.so"\n')
    cfg.append('#define ZVC_LOG_PATH    "/tmp/zvc_boot.log"\n')

    ready = all(payloads[k] is not None for k in PAYLOADS)
    cfg.append(f"#define ZVC_PAYLOAD_READY {1 if ready else 0}\n")
    cfg.append("#define ZVC_HAVE_INJECT   1 /* L4 end-to-end: boot injects menu + LUT view */\n")
    for key in PAYLOADS:
        data = payloads[key]
        size = len(data) if data else 0
        crc = zlib.crc32(data) if data else 0
        cfg.append(f"#define ZVC_{key}_SIZE {size}u\n")
        cfg.append(f"#define ZVC_{key}_CRC  0x{crc:08x}u\n")

    cfg.append("\ntypedef struct { const char *name; uint32_t va; uint32_t n; "
               "const uint8_t *bytes; } ZvcGateSite;\n\n")
    entries = []
    for i, gate in enumerate(gates):
        array = f"zvc_gate_{i}"
        cfg.append(c_array(array, gate["bytes"]))
        entries.append(f'    {{ "{gate["name"]}", 0x{gate["va"]:08x}u, {gate["n"]}u, {array} }}')
    cfg.append("\nstatic const ZvcGateSite zvc_gates[] = {\n")
    cfg.append(",\n".join(entries) + "\n};\n")
    cfg.append(f"#define ZVC_GATE_COUNT {len(gates)}u\n")

    cfg.append("\ntypedef struct { const char *name; uint32_t off; uint32_t n; "
               "const uint8_t *bytes; } ZvcUiGateSite;\n\n")
    entries = []
    for i, gate in enumerate(ui_gates):
        array = f"zvc_ui_gate_{i}"
        cfg.append(c_array(array, gate["bytes"]))
        entries.append(f'    {{ "{gate["name"]}", 0x{gate["off"]:08x}u, '
                       f'{gate["n"]}u, {array} }}')
    cfg.append("\nstatic const ZvcUiGateSite zvc_ui_gates[] = {\n")
    cfg.append(",\n".join(entries) + "\n};\n")
    cfg.append(f"#define ZVC_UI_GATE_COUNT {len(ui_gates)}u\n")
    return "".join(cfg), ready


def verify(path: Path):
    from elftools.elf.elffile import ELFFile
    from elftools.elf.sections import SymbolTableSection

    with path.open("rb") as fh:
        elf = ELFFile(fh)
        assert elf["e_machine"] == "EM_ARM", f"not an ARM ELF: {elf['e_machine']}"
        assert elf["e_type"] == "ET_EXEC", f"not ET_EXEC: {elf['e_type']}"
        assert elf["e_flags"] & 0xFF000000 == 0x05000000, "not EABI version 5"

        segments = list(elf.iter_segments())
        assert not any(ph["p_type"] == "PT_INTERP" for ph in segments), "unexpected PT_INTERP"
        loads = [ph for ph in segments if ph["p_type"] == "PT_LOAD"]
        assert loads, "no PT_LOAD segments"
        assert any(ph["p_flags"] & 1 for ph in loads), "no executable PT_LOAD segment"

        symtab = next((s for s in elf.iter_sections()
                       if isinstance(s, SymbolTableSection) and s.name == ".symtab"), None)
        assert symtab is not None, "no .symtab"
        start = None
        undefined = []
        for sym in symtab.iter_symbols():
            if sym.name == "_start":
                start = sym["st_value"]
            if sym["st_shndx"] in (0, "SHN_UNDEF") and sym.name:
                undefined.append(sym.name)
        assert start is not None, "_start not found"
        assert elf["e_entry"] == start, f"entry {elf['e_entry']:#x} != _start {start:#x}"
        assert not undefined, f"undefined symbols: {undefined}"

        dyn = [s.name for s in elf.iter_sections() if s.name.startswith(".dynamic")]
        assert not dyn, f"unexpected dynamic sections: {dyn}"
        return {
            "entry": hex(start),
            "e_flags": hex(elf["e_flags"]),
            "segments": len(loads),
            "bytes": path.stat().st_size,
        }


def main():
    OUT.mkdir(exist_ok=True)
    image = IMAGE.read_bytes()
    gates = read_gates(image)
    ui_gates = read_ui_gates()
    payloads = payload_state()
    cfg, ready = generate_cfg(gates, ui_gates, payloads)
    (OUT / "boot_cfg.h").write_text(cfg, encoding="utf-8")

    if ready:
        plan, plan_info = generate_ui_plan()
        (OUT / "ui_plan.h").write_text(plan, encoding="utf-8")
        print("ui_plan.h:", json.dumps(plan_info))

    for cmd in build_command():
        print("+", " ".join(cmd))
        subprocess.run(cmd, check=True)

    info = verify(ELF)
    data = ELF.read_bytes()
    manifest = {
        "file": ELF.name,
        "bytes": len(data),
        "md5": hashlib.md5(data).hexdigest(),
        "sha256": hashlib.sha256(data).hexdigest(),
        "image": {"va_base": hex(IMG_VA_BASE), "phys_delta": hex(IMG_PHYS_DELTA),
                  "phys": [hex(IMG_VA_BASE - IMG_PHYS_DELTA),
                           hex(IMG_VA_BASE - IMG_PHYS_DELTA + len(image))]},
        "gates": [{"name": g["name"], "va": hex(g["va"]), "n": g["n"],
                   "patch_va": hex(g["patch_va"]), "patch_len": g["patch_len"]} for g in gates],
        "ui_gates": [{"name": g["name"], "off": hex(g["off"]), "n": g["n"],
                      "occurrences": g["occurrences"]} for g in ui_gates],
        "payload_ready": ready,
        "payloads": {key: {"bytes": len(data) if data else 0,
                           "crc32": f"{zlib.crc32(data) & 0xFFFFFFFF:08x}" if data else None}
                     for key, data in payloads.items()},
        "ui_plan": plan_info if ready else None,
        "elf": info,
        "assertions": ["ET_EXEC/EM_ARM/EABI5", "no PT_INTERP", "no dynamic section",
                       "no undefined symbols", "entry=_start",
                       "gate bytes match av-cam.bin", "gate windows globally unique",
                       "UI gate bytes match viewUnified2.so", "7 UI hook windows",
                       "ui_plan: patches != stock", "ui_plan: targets inside caves",
                       "ui_plan: caves zero in lib", "ui_plan: menu relocs inside blob"],
    }
    (OUT / "boot_manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
