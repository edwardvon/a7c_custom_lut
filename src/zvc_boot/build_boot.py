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
PAGE7_MANIFEST = ROOT / "src" / "page7_menu" / "shim" / "shim_manifest.json"
VIEW_MANIFEST = ROOT / "src" / "lut_view_v2" / "build" / "lut_view_v2_manifest.json"
VIEW_LIB = ROOT / "source" / "viewUnified2.so"
PRELOAD_MANIFEST = OUT / "preload_manifest.json"
PRELOAD_SO = OUT / "libzvc_preload.so"

IMG_VA_BASE = 0x635C6000
IMG_PHYS_DELTA = 0x60000000

# The page7 shim is injected as one bundle: the five region images concatenated
# in shim_manifest order. boot writes each slice into its own hole at run time.
P7_BUNDLE = OUT / "page7.bin"

PAYLOADS = {
    "P7": P7_BUNDLE,
    "VIEW": ROOT / "src" / "lut_view_v2" / "build" / "lut_view_v2.bin",
}

LIB_OBJ_BASE = 0x063DA000
LIB_OBJ_OPEN_VIEW = 0x140DDC
DEFERRED_BASE = 0x30000000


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
    assert len(rows) == 7, \
        f"expected the 7 sites (4 core + EC gamma pair + coord entry), got {len(rows)}"
    return rows


def read_ui_gates():
    """Page7 hook windows live in viewUnified2.so, so boot verifies them through
    /proc/<pid>/mem at the runtime view base instead of /dev/mem. Bytes come
    from the page7 manifest, not hand-copied, and are re-checked against the
    shipped library here.  viewUnified2 面板五站点由 LUTSEL.7CM 自行门禁/注入，
    boot 不再把面板站点纳入门禁或注入清单（docs/40-UI与菜单/46 §7.5）。"""
    lib = VIEW_LIB.read_bytes()
    p7 = json.loads(PAGE7_MANIFEST.read_text(encoding="utf-8"))
    base = p7["base_va"]

    # page7 view-side hook windows (set_root / row_draw / enter).  The setText
    # stub lives in libObj.so and the CautionConfig hook in another library, so
    # both are verified from absolute VAs inside inject_ui instead.
    rows = [
        ("p7_set_root", p7["site"]["hook_va"] - base, p7["site"]["window_hex"]),
        ("p7_row_draw", p7["hook2"]["hook_va"] - base, p7["hook2"]["window_hex"]),
        ("p7_enter", p7["hook5"]["hook_va"] - base, p7["hook5"]["orig_hex"]),
    ]

    gates = []
    for name, off, gate_hex in rows:
        data = bytes.fromhex(gate_hex)
        assert 0 <= off <= len(lib) - len(data), f"{name}: gate outside viewUnified2.so"
        assert lib[off:off + len(data)] == data, \
            f"{name}: gate bytes differ from viewUnified2.so"
        gates.append({"name": name, "off": off, "n": len(data), "bytes": data,
                      "occurrences": lib.count(data)})
    assert len(gates) == 3, f"expected 3 page7 UI hook windows, got {len(gates)}"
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


def page7_bundle():
    """Concatenate the five shim region images in shim_manifest order."""
    man = json.loads(PAGE7_MANIFEST.read_text(encoding="utf-8"))
    blobs = []
    for r in man["regions"]:
        data = (PAGE7_MANIFEST.parent / r["file"]).read_bytes()
        assert len(data) == r["len"], f"{r['name']}: region size != manifest"
        assert hashlib.md5(data).hexdigest() == r["md5"], f"{r['name']}: region md5"
        blobs.append(data)
    bundle = b"".join(blobs)
    assert len(bundle) == man["total_len"], "page7 bundle size != manifest"
    return bundle, man


def generate_ui_plan():
    """Emit build/ui_plan.h: the page7 menu + LUT panel injection plan for the
    frozen viewUnified2.so image (runtime base 0x16529000, no ASLR).

    Blob bytes stay out of the header: boot loads /setting/zvc/page7.bin and
    /setting/zvc/lut_view.bin, checks length+CRC, then writes each page7 slice
    into its own hole. Everything is re-derived from the shim/panel manifests
    and re-checked against the shipped library, so a stale region image, a moved
    hook window or a non-zero hole aborts the build.
    """
    lib = VIEW_LIB.read_bytes()
    p7 = json.loads(PAGE7_MANIFEST.read_text(encoding="utf-8"))
    view_man = json.loads(VIEW_MANIFEST.read_text(encoding="utf-8"))
    assert PRELOAD_MANIFEST.exists(), \
        "missing build/preload_manifest.json: run src/zvc_boot/build_preload.py first"
    pre_man = json.loads(PRELOAD_MANIFEST.read_text(encoding="utf-8"))
    pre_so = PRELOAD_SO.read_bytes()
    assert len(pre_so) == pre_man["bytes"], "preload size != preload manifest"
    assert hashlib.sha256(pre_so).hexdigest() == pre_man["sha256"], "preload sha256"
    pre_syms = {k: int(v, 16) for k, v in pre_man["symbols"].items()}
    for need in ("zvc_ui_route_state", "zvc_ui_binding",
                 "lv_on_action", "lv_on_exit", "lv_on_cursor", "lv_on_setvis",
                 "lv_on_render", "zvc_ui_page7_entries"):
        assert need in pre_syms, f"preload manifest missing symbol {need}"
    for need in ("lv_on_action", "lv_on_exit", "lv_on_cursor", "lv_on_setvis",
                 "lv_on_render", "zvc_ui_page7_entries"):
        assert pre_syms[need] & 1, f"{need} lost Thumb bit in preload manifest"
    bundle = PAYLOADS["P7"].read_bytes()
    view_blob = PAYLOADS["VIEW"].read_bytes()

    vu2 = int(view_man["vu2_base"], 16)
    assert vu2 == 0x16529000, f"viewUnified2 base {vu2:#x}"
    assert p7["base_va"] == vu2, "page7 shim base != viewUnified2 base"
    cave_view = int(view_man["cave_off"], 16)
    assert cave_view % 4 == 0, "panel cave base not 4-aligned"

    assert len(view_blob) == view_man["blob_len"], "view blob size != manifest"
    assert hashlib.md5(view_blob).hexdigest() == view_man["blob_md5"], "view blob md5"
    assert set(lib[cave_view:cave_view + len(view_blob)]) == {0}, "view cave not zero in lib"

    # --- page7 sharded holes ------------------------------------------------
    assert len(bundle) == p7["total_len"], "bundle size != manifest"
    regions = []
    spans = []
    img_off = 0
    for r in p7["regions"]:
        data = (PAGE7_MANIFEST.parent / r["file"]).read_bytes()
        off, n, hole = r["va"] - vu2, r["len"], r["hole_len"]
        assert len(data) == n and hashlib.md5(data).hexdigest() == r["md5"], \
            f"{r['name']}: region image != manifest"
        assert bundle[img_off:img_off + n] == data, f"{r['name']}: bundle mismatch"
        assert 0 <= off and off + hole <= len(lib), f"{r['name']}: hole outside lib"
        assert n <= hole, f"{r['name']}: image larger than hole"
        assert set(lib[off:off + hole]) == {0}, f"{r['name']}: hole not zero in lib"
        assert r["kind"] in ("code", "rw"), f"{r['name']}: bad kind"
        spans.append((off, off + hole, r["name"]))
        regions.append({"name": r["name"], "off": off, "img_off": img_off,
                        "n": n, "hole": hole, "kind": r["kind"]})
        img_off += n
    assert len(regions) == 5, f"expected 5 shard regions, got {len(regions)}"
    assert img_off == len(bundle), "region table does not cover the bundle"
    spans.sort()
    for i in range(1, len(spans)):
        assert spans[i - 1][1] <= spans[i][0], \
            f"{spans[i - 1][2]} overlaps {spans[i][2]}"
    # Holes and the panel blob share the first segment and must not overlap.
    for off, end, name in spans:
        assert end <= cave_view or cave_view + len(view_blob) <= off, \
            f"{name} overlaps the panel blob"

    # rd (.data/.bss) is the only writable region and must sit inside the one
    # page the shim unlocks (rw_page) before touching its globals.
    rw = [r for r in regions if r["kind"] == "rw"]
    assert len(rw) == 1, "expected exactly one rw region"
    rd = rw[0]
    rw_va, rw_len = p7["rw_page"]["va"], p7["rw_page"]["len"]
    assert rw_va <= vu2 + rd["off"] and vu2 + rd["off"] + rd["n"] <= rw_va + rw_len, \
        "rd outside the unlocked rw page"

    cfg_off = p7["symbols"]["g_cfg"] - vu2
    assert rd["off"] <= cfg_off and cfg_off + 20 <= rd["off"] + rd["n"], \
        "g_cfg outside rd"
    cfg_img = rd["img_off"] + cfg_off - rd["off"]
    assert struct.unpack_from("<I", bundle, cfg_img)[0] == 0x4C555437, "g_cfg magic"
    assert set(bundle[cfg_img + 4:cfg_img + 20]) == {0}, "g_cfg fields not zero"

    # --- page7 hook windows -------------------------------------------------
    def target_inside_regions(tgt):
        return any(vu2 + r["off"] <= (tgt & ~1) < vu2 + r["off"] + r["n"]
                   for r in regions)

    # set_root comes last: raising the tab count is the step that makes the row
    # refresher walk the new widgets, so it must be the final write.
    hook_defs = [
        ("p7_row_draw", p7["hook2"]["hook_va"], p7["hook2"]["window_hex"],
         p7["hook2"]["patch_hex"]),
        ("p7_enter", p7["hook5"]["hook_va"], p7["hook5"]["orig_hex"],
         p7["hook5"]["patch_hex"]),
        ("p7_set_root", p7["site"]["hook_va"], p7["site"]["window_hex"],
         p7["hook_patch_hex"]),
    ]
    hooks = []
    for name, va, stock_hex, patch_hex in hook_defs:
        off = va - vu2
        stock, patch = bytes.fromhex(stock_hex), bytes.fromhex(patch_hex)
        assert len(stock) == len(patch) and len(patch) in (4, 12, 16), f"{name}: size"
        assert lib[off:off + len(stock)] == stock, f"{name}: stock window != lib"
        assert patch != stock, f"{name}: patch == stock"
        if patch[:4] == b"\xdf\xf8\x00\xf0":
            assert target_inside_regions(struct.unpack_from("<I", patch, 4)[0]), \
                f"{name}: target outside the shard regions"
        hooks.append((name, off, stock, patch))

    # setText entry lives in libObj.so; shipping image not in source/, so only
    # the offset/shape are gated here and inject_ui re-reads the live window.
    st = p7["hook3"]
    st_off = st["hook_va"] - LIB_OBJ_BASE
    assert st_off == 0x1163A4, "setText entry offset"
    st_stock, st_patch = bytes.fromhex(st["orig_hex"]), bytes.fromhex(st["patch_hex"])
    assert len(st_stock) == len(st_patch) == st["len"] == 8, "setText window size"
    assert st_patch != st_stock, "setText patch == stock"
    assert target_inside_regions(struct.unpack_from("<I", st_patch, 4)[0]), \
        "setText target outside the shard regions"

    # CautionConfig delayed commit: another library, fixed absolute VA.
    cc = p7["hook4"]
    assert cc["hook_va"] - cc["base_va"] == cc["file_off"], "cc hook offset"
    cc_stock, cc_patch = bytes.fromhex(cc["orig_hex"]), bytes.fromhex(cc["patch_hex"])
    assert len(cc_stock) == len(cc_patch) == cc["len"] == 4, "cc window size"
    assert cc_patch != cc_stock, "cc patch == stock"

    rects = []
    for i, r in enumerate(p7["rect_slots"]):
        off = r["va"] - vu2
        stock, body = bytes.fromhex(r["orig_hex"]), bytes.fromhex(r["write_hex"])
        assert len(stock) == len(body) == r["len"] == 8, f"rect{i}: size"
        assert r["file_off"] == off, f"rect{i}: file_off != va-base"
        assert set(lib[off:off + len(stock)]) == {0}, f"rect{i}: slot not zero in lib"
        rects.append((off, body))
    assert len(rects) == 2, f"expected 2 rect slots, got {len(rects)}"

    # --- panel shell sites (shell-v2: thin shell + deferred preload cells) --
    assert view_man.get("layout") == "shell-v2", "view manifest is not shell-v2"
    lv_va = vu2 + cave_view
    armed_off = view_man["armed_off"]
    assert armed_off == 0, "route state armed offset must be 0"
    shell_len = len(view_blob)
    cell_vas = {k: int(v, 16) for k, v in view_man["cell_vas"].items()}
    cell_syms = ("lv_fn_on_action", "lv_fn_on_exit", "lv_fn_on_cursor",
                 "lv_fn_on_setvis", "lv_fn_on_render")
    assert set(cell_vas) == set(cell_syms), f"unexpected shell cells: {sorted(cell_vas)}"
    for name in cell_syms:
        va = cell_vas[name]
        assert lv_va <= va < lv_va + shell_len, f"{name} outside shell cave: {va:#x}"
        assert va % 4 == 0, f"{name} cell not word aligned"
        off = va - lv_va
        assert view_blob[off:off + 4] == b"\x00\x00\x00\x00", f"{name} cell not zero at build"
    open_view = (LIB_OBJ_BASE + LIB_OBJ_OPEN_VIEW) | 1

    # shell-v2 deferred loader: preload is never mapped into im.elf on A7C
    # (im.elf starts ~1 s before /etc is mounted), so the shell loader maps
    # libzvc_preload.so itself at a fixed free base on the first hook call.
    stage_bind_va = int(view_man["stage_bind_va"], 16)
    stage_bind_off = int(view_man["stage_bind_off"], 16)
    stage_state_va = int(view_man["stage_state_va"], 16)
    stage_state_off = int(view_man["stage_state_off"], 16)
    binding_size = int(view_man["stage_bind_size"])
    state_size = int(view_man["stage_state_size"])
    assert binding_size == 32 and state_size == 36, "stage sizes"
    assert view_man["state_size"] == state_size, "manifest route state size"
    assert stage_bind_va == lv_va + stage_bind_off, "stage bind va/off mismatch"
    assert stage_state_va == lv_va + stage_state_off, "stage state va/off mismatch"
    assert lv_va <= stage_bind_va and stage_bind_off + binding_size <= shell_len, \
        "stage bind outside shell"
    assert lv_va <= stage_state_va and stage_state_off + state_size <= shell_len, \
        "stage state outside shell"
    assert set(view_blob[stage_bind_off:stage_bind_off + binding_size]) == {0}, \
        "stage bind not zero at build"
    assert set(view_blob[stage_state_off:stage_state_off + state_size]) == {0}, \
        "stage state not zero at build"

    wrapper_vas = {k: int(v, 16) for k, v in view_man["wrapper_vas"].items()}
    wrap_names = ("lv_wrap_on_action", "lv_wrap_on_exit", "lv_wrap_on_cursor",
                  "lv_wrap_on_setvis", "lv_wrap_on_render",
                  "lv_wrap_page7_entries")
    assert set(wrapper_vas) == set(wrap_names), f"unexpected wrappers: {sorted(wrapper_vas)}"
    loader_va = int(view_man["loader_va"], 16)
    loader_len = int(view_man["loader_len"])
    assert lv_va <= loader_va < lv_va + shell_len and loader_len > 0, "loader range"
    for name in wrap_names:
        va = wrapper_vas[name]
        assert va & 1, f"{name} lost Thumb bit"
        assert loader_va <= (va & ~1) < min(loader_va + loader_len, lv_va + shell_len), \
            f"{name} outside loader: {va:#x}"
    wrap_page7_entries = wrapper_vas["lv_wrap_page7_entries"]

    # loader config must match the current preload manifest / shipped .so
    loader_cfg = view_man["loader"]
    pre_node = view_man["preload"]
    def_base = int(loader_cfg["base"], 16)
    def_span = int(loader_cfg["span"], 16)
    assert def_base == DEFERRED_BASE, f"deferred base {def_base:#x} != {DEFERRED_BASE:#x}"
    assert def_span % 0x1000 == 0 and 0 < def_span <= 0x100000, "deferred span"
    assert pre_node["bytes"] == pre_man["bytes"], "view manifest preload bytes != manifest"
    assert pre_node["md5"] == pre_man["md5"], "view manifest preload md5 != manifest"
    assert pre_node["sha256"] == pre_man["sha256"], "view manifest preload sha256 != manifest"
    assert pre_node["symbols"] == pre_man["symbols"], "view manifest preload symbols != manifest"
    assert pre_node["state_size"] == state_size and pre_node["binding_size"] == binding_size
    assert pre_node["span"] == pre_man["elf"]["span"] == loader_cfg["span"], "preload span"
    assert pre_node["segments"] == pre_man["elf"]["segments"], "preload segments != manifest"
    assert pre_node["reloc_offsets"] == pre_man["elf"]["reloc_offsets"], \
        "preload reloc offsets != manifest"
    assert len(pre_node["segments"]) == loader_cfg["segment_count"], "segment count"
    assert len(pre_node["reloc_offsets"]) == loader_cfg["reloc_count"], "reloc count"
    assert pre_man.get("state_size") == state_size, "preload manifest route state size"
    assert pre_man.get("binding_size") == binding_size, "preload manifest binding size"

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
        # 指令覆盖掉，进创意风格视图即死机（2026-12-01 实测）。
        assert int(site["resume_off"], 16) - off >= len(patch), \
            f"{site['name']}: patch overlaps resume target"
        assert patch != stock, f"{site['name']}: patch == stock"
        assert lv_va <= (struct.unpack_from("<I", patch, 4)[0] & ~1) < lv_va + shell_len, \
            f"{site['name']}: trampoline outside shell cave"
        sites.append((site["name"], off, patch))
    assert len(sites) == 5, f"expected 5 panel sites, got {len(sites)}"

    out = [
        "/* Generated by src/zvc_boot/build_boot.py; do not edit.\n",
        " *\n",
        " * page7 menu (five sharded holes) + generic VIEW shell injection plan\n",
        " * for viewUnified2.so at its fixed runtime base 0x16529000 (no ASLR). The\n",
        " * absolute targets baked into the patches only hold while inject_ui's\n",
        " * runtime base checks match. Blob bytes stay out of here: boot loads\n",
        " * them from /setting/zvc/ and checks length+CRC first. */\n",
        "#pragma once\n",
        "#include <stdint.h>\n\n",
        f"#define ZVC_UI_VIEW_BASE_EXPECT 0x{vu2:08x}u\n",
        f"#define ZVC_UI_LIB_OBJ_BASE_EXPECT 0x{LIB_OBJ_BASE:08x}u\n",
        f"#define ZVC_UI_CAVE_VIEW 0x{cave_view:08x}u\n",
        f"#define ZVC_UI_VIEW_LEN {len(view_blob)}u\n\n",
        "/* page7 shim bundle: five independent holes in the first segment. */\n",
        f"#define ZVC_UI_P7_BUNDLE_LEN {len(bundle)}u\n",
        f"#define ZVC_UI_P7_REGION_COUNT {len(regions)}u\n\n",
        "typedef struct { const char *name; uint32_t off; uint32_t img_off; "
        "uint32_t n; uint32_t hole; } ZvcP7Region;\n\n",
        "static const ZvcP7Region zvc_p7_regions[] = {\n",
    ]
    out.append(",\n".join(
        f'    {{ "{r["name"]}", 0x{r["off"]:08x}u, {r["img_off"]}u, '
        f'{r["n"]}u, {r["hole"]}u }}' for r in regions) + "\n};\n\n")

    out.append("/* view-relative hook windows; the table order is the install "
               "order and\n * set_root is deliberately last. */\n")
    out.append("typedef struct { const char *name; uint32_t off; uint32_t n; "
               "const uint8_t *stock; const uint8_t *patch; } ZvcP7Hook;\n\n")
    hook_entries = []
    for name, off, stock, patch in hooks:
        a_stock, a_patch = f"zvc_p7_{name}_stock", f"zvc_p7_{name}_patch"
        out.append(c_array(a_stock, stock))
        out.append(c_array(a_patch, patch))
        hook_entries.append(f'    {{ "{name}", 0x{off:08x}u, {len(stock)}u, '
                            f'{a_stock}, {a_patch} }}')
    out.append("\nstatic const ZvcP7Hook zvc_p7_hooks[] = {\n")
    out.append(",\n".join(hook_entries) + "\n};\n")
    out.append(f"#define ZVC_UI_P7_HOOK_COUNT {len(hooks)}u\n\n")

    out.append("/* setText entry stub in libObj.so (8 B jump into the rc region). */\n")
    out.append(f"#define ZVC_UI_SETTEXT_ENTRY_OFF 0x{st_off:08x}u\n")
    out.append(f"#define ZVC_UI_SETTEXT_LEN {len(st_stock)}u\n")
    out.append(c_array("zvc_ui_settext_orig", st_stock))
    out.append(c_array("zvc_ui_settext_patch", st_patch))
    out.append("\n")

    out.append("/* CautionConfig delayed commit (fixed absolute VA). */\n")
    out.append(f"#define ZVC_UI_P7_CC_VA 0x{cc['hook_va']:08x}u\n")
    out.append(f"#define ZVC_UI_P7_CC_LEN {len(cc_stock)}u\n")
    out.append(c_array("zvc_p7_cc_stock", cc_stock))
    out.append(c_array("zvc_p7_cc_patch", cc_patch))
    out.append("\n")

    out.append("/* rect slots: tab-row layout entries the stock build never fills. */\n")
    out.append("typedef struct { uint32_t off; uint32_t n; const uint8_t *bytes; } "
               "ZvcP7Rect;\n\n")
    rect_entries = []
    for i, (off, body) in enumerate(rects):
        array = f"zvc_p7_rect_{i}"
        out.append(c_array(array, body))
        rect_entries.append(f'    {{ 0x{off:08x}u, {len(body)}u, {array} }}')
    out.append("\nstatic const ZvcP7Rect zvc_p7_rects[] = {\n")
    out.append(",\n".join(rect_entries) + "\n};\n")
    out.append(f"#define ZVC_UI_P7_RECT_COUNT {len(rects)}u\n\n")

    out.append("/* P7Cfg (rd + 0x22): magic is compiled in, boot fills 16 B at +4.\n"
               " * route_va / page7_entries are computed at runtime from the\n"
               " * live preload base, so they are NOT baked here. */\n")
    out.append(f"#define ZVC_UI_P7_CFG_OFF 0x{cfg_off:08x}u\n")
    out.append("#define ZVC_UI_P7_CFG_LEN 16u\n")
    out.append(f"#define ZVC_UI_P7_CFG_OPEN_VIEW 0x{open_view:08x}u\n")
    out.append(f"#define ZVC_UI_P7_CFG_ARMED_OFF {armed_off}u\n\n")

    out.append("/* preload symbol offsets (boot adds the live preload load base;\n"
               " * Thumb function offsets keep bit0 for blx). */\n")
    out.append(f"#define ZVC_UI_PRELOAD_ROUTE_OFF 0x{pre_syms['zvc_ui_route_state']:x}u\n")
    out.append(f"#define ZVC_UI_PRELOAD_BINDING_OFF 0x{pre_syms['zvc_ui_binding']:x}u\n")
    out.append(f"#define ZVC_UI_PRELOAD_PAGE7_ENTRIES_OFF 0x{pre_syms['zvc_ui_page7_entries']:x}u\n")
    pre_fn_macros = {
        "lv_on_action": "ZVC_UI_PRELOAD_ON_ACTION_OFF",
        "lv_on_exit": "ZVC_UI_PRELOAD_ON_EXIT_OFF",
        "lv_on_cursor": "ZVC_UI_PRELOAD_ON_CURSOR_OFF",
        "lv_on_setvis": "ZVC_UI_PRELOAD_ON_SETVIS_OFF",
        "lv_on_render": "ZVC_UI_PRELOAD_ON_RENDER_OFF",
    }
    for sym, macro in pre_fn_macros.items():
        out.append(f"#define {macro} 0x{pre_syms[sym]:x}u\n")
    out.append("\n")

    out.append("/* deferred preload loader (shell-v2): the thin shell maps\n"
               " * libzvc_preload.so itself at a fixed free base; boot seeds the\n"
               " * staged binding/route state in the cave and writes wrapper VAs\n"
               " * into the five cells. */\n")
    out.append("#define ZVC_UI_SHELL_DEFERRED 1\n")
    out.append(f"#define ZVC_UI_DEFERRED_BASE 0x{def_base:08x}u\n")
    out.append(f"#define ZVC_UI_DEFERRED_SPAN 0x{def_span:x}u\n")
    out.append(f"#define ZVC_UI_STAGE_BIND_OFF 0x{stage_bind_off:x}u\n")
    out.append(f"#define ZVC_UI_STAGE_BIND_VA 0x{stage_bind_va:08x}u\n")
    out.append(f"#define ZVC_UI_STAGE_BIND_SIZE {binding_size}u\n")
    out.append(f"#define ZVC_UI_STAGE_STATE_OFF 0x{stage_state_off:x}u\n")
    out.append(f"#define ZVC_UI_STAGE_STATE_VA 0x{stage_state_va:08x}u\n")
    out.append(f"#define ZVC_UI_STAGE_STATE_SIZE {state_size}u\n")
    out.append(f"#define ZVC_UI_WRAP_PAGE7_ENTRIES_VA 0x{wrap_page7_entries:08x}u\n\n")

    out.append("/* thin shell cells (fixed cave VAs; boot writes wrapper or preload\n"
               " * fn addresses depending on whether preload is mapped). */\n")
    cell_macro = {
        "lv_fn_on_action": "ZVC_UI_CELL_ON_ACTION_VA",
        "lv_fn_on_exit": "ZVC_UI_CELL_ON_EXIT_VA",
        "lv_fn_on_cursor": "ZVC_UI_CELL_ON_CURSOR_VA",
        "lv_fn_on_setvis": "ZVC_UI_CELL_ON_SETVIS_VA",
        "lv_fn_on_render": "ZVC_UI_CELL_ON_RENDER_VA",
    }
    for sym, macro in cell_macro.items():
        out.append(f"#define {macro} 0x{cell_vas[sym]:08x}u\n")
    out.append("typedef struct { uint32_t cell_va; uint32_t fn_off; uint32_t fn_va; } ZvcUiCellBind;\n")
    out.append("static const ZvcUiCellBind zvc_ui_cell_binds[] = {\n")
    binds = []
    for sym in cell_syms:
        pre_sym = sym.replace("lv_fn_", "lv_")
        wrap_sym = "lv_wrap_" + pre_sym[3:]
        binds.append(f"    {{ 0x{cell_vas[sym]:08x}u, 0x{pre_syms[pre_sym]:x}u, "
                     f"0x{wrapper_vas[wrap_sym]:08x}u }}")
    out.append(",\n".join(binds) + "\n};\n")
    out.append(f"#define ZVC_UI_CELL_BIND_COUNT {len(cell_syms)}u\n\n")

    out.append("typedef struct { uint32_t off; uint32_t n; const uint8_t *bytes; } "
               "ZvcUiViewPatch;\n\n")
    entries = []
    for name, off, body in sites:
        array = f"zvc_ui_view_patch_{name}"
        out.append(c_array(array, body))
        entries.append(f'    {{ 0x{off:08x}u, {len(body)}u, {array} }}')
    # 面板五站点由 LUTSEL.7CM 注入：boot 注入清单不再包含它们（保留构建期校验）。
    out.append("\n/* panel sites moved to LUTSEL.7CM (docs/46 §7.5); table stays empty. */\n")
    out.append("static const ZvcUiViewPatch zvc_ui_view_patches[] = {\n")
    out.append("    { 0u, 0u, 0 }\n};\n")
    out.append("#define ZVC_UI_VIEW_PATCH_COUNT 0u\n")

    info = {
        "cave_view_va": hex(lv_va),
        "shell_len": shell_len,
        "p7_regions": [r["name"] for r in regions],
        "p7_bundle_len": len(bundle),
        "p7_cfg_va": hex(vu2 + cfg_off),
        "panel_sites": [s[0] for s in sites],
        "settext_entry_va": hex(LIB_OBJ_BASE + st_off),
        "preload_route_off": hex(pre_syms["zvc_ui_route_state"]),
        "preload_binding_off": hex(pre_syms["zvc_ui_binding"]),
        "cell_vas": {k: hex(v) for k, v in sorted(cell_vas.items())},
        "shell_deferred": True,
        "deferred_base": hex(def_base),
        "deferred_span": hex(def_span),
        "stage_bind_va": hex(stage_bind_va),
        "stage_bind_off": hex(stage_bind_off),
        "stage_state_va": hex(stage_state_va),
        "stage_state_off": hex(stage_state_off),
        "wrap_page7_entries_va": hex(wrap_page7_entries),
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

    pre_data = PRELOAD_SO.read_bytes() if PRELOAD_SO.exists() else None
    ready = all(payloads[k] is not None for k in PAYLOADS) and pre_data is not None
    cfg.append(f"#define ZVC_PAYLOAD_READY {1 if ready else 0}\n")
    cfg.append("#define ZVC_HAVE_INJECT   1 /* L4 end-to-end: boot injects page7 + generic VIEW shell */\n")
    for key in PAYLOADS:
        data = payloads[key]
        size = len(data) if data else 0
        crc = zlib.crc32(data) if data else 0
        cfg.append(f"#define ZVC_{key}_SIZE {size}u\n")
        cfg.append(f"#define ZVC_{key}_CRC  0x{crc:08x}u\n")
    pre_size = len(pre_data) if pre_data else 0
    pre_crc = zlib.crc32(pre_data) if pre_data else 0
    cfg.append(f"#define ZVC_PRELOAD_SIZE {pre_size}u\n")
    cfg.append(f"#define ZVC_PRELOAD_CRC  0x{pre_crc:08x}u\n")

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
    bundle, _p7 = page7_bundle()
    P7_BUNDLE.write_bytes(bundle)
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
    payload_gates = {
        key: {"bytes": len(d) if d else 0,
              "crc32": f"{zlib.crc32(d) & 0xFFFFFFFF:08x}" if d else None}
        for key, d in payloads.items()
    }
    pre_data = PRELOAD_SO.read_bytes() if PRELOAD_SO.exists() else None
    if pre_data is not None:
        payload_gates["PRELOAD"] = {
            "bytes": len(pre_data),
            "crc32": f"{zlib.crc32(pre_data) & 0xFFFFFFFF:08x}",
        }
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
        "payloads": payload_gates,
        "ui_plan": plan_info if ready else None,
        "elf": info,
        "assertions": ["ET_EXEC/EM_ARM/EABI5", "no PT_INTERP", "no dynamic section",
                       "no undefined symbols", "entry=_start",
                       "gate bytes match av-cam.bin", "gate windows globally unique",
                       "UI gate bytes match viewUnified2.so", "3 page7 UI hook windows",
                       "ui_plan: patches != stock", "ui_plan: targets inside shards",
                       "ui_plan: holes/caves zero in lib", "ui_plan: regions disjoint",
                       "ui_plan: g_cfg magic + zero fields inside rd",
                       "ui_plan: rd inside the unlocked rw page"],
    }
    (OUT / "boot_manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
