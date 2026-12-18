"""构建 A7C 微调面板 v2 薄壳 blob（shell-v2，延迟加载 preload）。

通用 VIEW 转发壳包含：
  - `.hooks`（blob 偏移 0）：ViewCreativeStyle 五个入口 trampoline（Thumb）；
  - `.loader`：lv_deferred.c 延迟加载器（A7C 上 im.elf 早于 /etc 挂载，
    preload 不会映射进 im.elf；首次 hook 调用时自行 mmap 固定基址并拷贝）；
  - `.lv_ctl`：加载器状态字；
  - `.lv_data`：五个函数指针 cell，初值 0，运行期由 zvc_boot 写成
    wrapper VA（deferred）或「preload 基址 + 符号偏移」（mapped，Thumb
    保留 bit0）；
  - `.stage_bind` / `.stage_state`：暂存 binding（32 B）/ 通用路由状态
    ZvcUiRouteState（36 B），zvc_boot 写入，loader 搬入固定基址映射的 live 结构。

逻辑只保留通用路由转发与 36 B 路由状态（libzvc_preload.so）；LUT 面板业务
状态归 LUTSEL.7CM。薄壳仍链接固定 VMA 0x16F0D0A8（无 ASLR），站点 patch
仍指向固定 cave。

preload 的段表/重定位/symbol 偏移来自 src/zvc_boot/build/preload_manifest.json
（build_all.py 保证 preload 先于本脚本构建），生成 build/lv_loader_cfg.h。

产物：
  build/lut_view_v2.bin
  build/lut_view_v2_manifest.json
"""
from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

from elftools.elf.elffile import ELFFile
from elftools.elf.sections import SymbolTableSection

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
WORKSPACE = HERE.parents[2]
OUT = HERE / "build"
ELF = OUT / "lut_view_v2.elf"
BLOB = OUT / "lut_view_v2.bin"
MANIFEST = OUT / "lut_view_v2_manifest.json"
LOADER_CFG = OUT / "lv_loader_cfg.h"

PRELOAD_DIR = ROOT / "src" / "zvc_boot" / "build"
PRELOAD_MANIFEST = PRELOAD_DIR / "preload_manifest.json"
PRELOAD_SO = PRELOAD_DIR / "libzvc_preload.so"
DEVICE_PRELOAD_PATH = "/setting/zvc/libzvc_preload.so"

# 现场实测（2026-11-28，本 boot）：viewUnified2 r-xp 基址 0x16529000，无 ASLR。
VU2_BASE = 0x16529000
CAVE_OFF = 0x9E40A8          # 12000 B 连续零区起点（对真实 ELF 实测全零）
CAVE_SIZE = 12000
BLOB_VA = VU2_BASE + CAVE_OFF

# 通用路由状态契约（preload zvc_ui_route_state；armed 固定在偏移 0）。
STATE_SIZE = 36
BINDING_SIZE = 32
ARMED_OFF = 0
BLOB_MAX = 8632              # 0x9E6260 - CAVE_OFF：page7 rbig hole 的起点，不可越过
BLOB_MIN = 64

# 延迟加载固定映射基址（im.elf 已实测空闲的 0x2fe00000..0x5ece7000 空洞内）。
DEFERRED_BASE = 0x30000000

# ViewCreativeStyle 入口站点（模块内偏移 / 原字节实测 / 重放后回跳偏移）。
SITES = (
    {"name": "action", "va": 0x86F2E4, "orig": "b0b5044600af1629",
     "resume_off": 0x86F2EC, "sym": "lv_tramp_action"},
    {"name": "exit", "va": 0x86DD2C, "orig": "b0b5044600afd0f854012146",
     "resume_off": 0x86DD36, "sym": "lv_tramp_exit"},
    {"name": "cursor", "va": 0x86C9E8, "orig": "98b50c4600af062a",
     "resume_off": 0x86C9F0, "sym": "lv_tramp_cursor"},
    {"name": "render", "va": 0x86CAD8, "orig": "2de9f04f85b000af8b469149",
     "resume_off": 0x86CAE0, "sym": "lv_tramp_render"},
    {"name": "setvis", "va": 0x86E0CC, "orig": "b0b582b0044600af1546d0f85801",
     "resume_off": 0x86E0D4, "sym": "lv_tramp_setvis"},
)

CELL_SYMS = (
    "lv_fn_on_action",
    "lv_fn_on_exit",
    "lv_fn_on_cursor",
    "lv_fn_on_setvis",
    "lv_fn_on_render",
)

WRAPPER_SYMS = (
    "lv_wrap_on_action",
    "lv_wrap_on_exit",
    "lv_wrap_on_cursor",
    "lv_wrap_on_setvis",
    "lv_wrap_on_render",
    "lv_wrap_page7_entries",
)

STAGE_SYMS = ("lv_ctl", "lv_stage_bind", "lv_stage_state")

REQUIRED_SYMS = {"lv_shell_start", *CELL_SYMS, *(s["sym"] for s in SITES),
                 *WRAPPER_SYMS, *STAGE_SYMS}

SECTIONS = (".hooks", ".loader", ".lv_ctl", ".lv_data",
            ".stage_bind", ".stage_state")


def resume_va(s: dict) -> int:
    """回跳地址 = 运行期 VA | 1（bx 用 bit0 选 Thumb）。"""
    return (VU2_BASE + s["resume_off"]) | 1


FW = ROOT / "source" / "viewUnified2.so"


def zig_path() -> Path:
    env = os.environ.get("ZVC_ZIG")
    if env:
        return Path(env)
    found = shutil.which("zig")
    if found:
        return Path(found)
    candidate = WORKSPACE / "a7c_wifi_agent" / "toolchain" / "zig" / "ziglang" / (
        "zig.exe" if os.name == "nt" else "zig")
    if not candidate.exists():
        raise SystemExit("No zig found: set ZVC_ZIG")
    return candidate


def build_commands(zig: Path):
    # zig cc 对 arm-linux-gnueabi 会静默丢掉 -mthumb，必须显式打开 thumb-mode。
    common = [str(zig), "cc", "-target", "arm-linux-gnueabi", "-mcpu=cortex_a9",
              "-Xclang", "-target-feature", "-Xclang", "+thumb-mode",
              "-Os", "-ffreestanding", "-fno-builtin", "-fno-pic",
              "-fno-stack-protector", "-fno-unwind-tables",
              "-fno-asynchronous-unwind-tables", "-nostdlib", "-c"]
    sobj = OUT / "lut_view_hooks.o"
    dobj = OUT / "lv_deferred.o"
    resume_flags = [f"-DLV_RESUME_{s['name'].upper()}={resume_va(s):#x}"
                    for s in SITES]
    return [
        common + resume_flags + [str(HERE / "lut_view_hooks.S"), "-o", str(sobj)],
        common + ["-I", str(OUT), str(HERE / "lv_deferred.c"), "-o", str(dobj)],
        [str(zig), "ld.lld", "-m", "armelf_linux_eabi", "-static",
         "-T", str(HERE / "link.ld"), "-e", "lv_tramp_action",
         "-o", str(ELF), str(sobj), str(dobj)],
        [str(zig), "objcopy", "-O", "binary", str(ELF), str(BLOB)],
    ]


def verify_site(image: bytes):
    for s in SITES:
        orig = bytes.fromhex(s["orig"])
        assert image[s["va"]:s["va"] + len(orig)] == orig, \
            f"{s['name']} site bytes differ from measured ELF"
        assert image.count(orig) == 1, \
            f"{s['name']} site signature is not unique"
    assert image[CAVE_OFF:CAVE_OFF + CAVE_SIZE] == bytes(CAVE_SIZE), \
        "cave is not all-zero in the shipped image"


def symbols_of(elf) -> dict[str, dict]:
    symtab = next(s for s in elf.iter_sections()
                  if isinstance(s, SymbolTableSection) and s.name == ".symtab")
    return {s.name: {"value": s["st_value"], "size": s["st_size"]}
            for s in symtab.iter_symbols() if s.name}


def verify_elf(path: Path):
    with path.open("rb") as fh:
        elf = ELFFile(fh)
        assert elf["e_type"] == "ET_EXEC"
        assert elf["e_machine"] == "EM_ARM"
        assert elf["e_flags"] & 0xFF000000 == 0x05000000, hex(elf["e_flags"])
        assert not any(seg["p_type"] == "PT_INTERP" for seg in elf.iter_segments())
        rel = [s.name for s in elf.iter_sections()
               if s["sh_type"] in ("SHT_REL", "SHT_RELA")]
        assert not rel, f"unexpected relocation sections: {rel}"
        syms = symbols_of(elf)
        alloc = [s for s in elf.iter_sections()
                 if (s["sh_flags"] & 0x2) and s["sh_size"] > 0]
        assert {s.name for s in alloc} == set(SECTIONS), \
            f"unexpected allocated sections: {sorted(s.name for s in alloc)}"
        sec = {s.name: s for s in alloc}
        hooks = sec[".hooks"]
        loader = sec[".loader"]
        ctl = sec[".lv_ctl"]
        cells = sec[".lv_data"]
        stage_bind = sec[".stage_bind"]
        stage_state = sec[".stage_state"]

        # 布局必须紧密连续（仅允许 4 字节对齐间隙）。
        ordered = [hooks, loader, ctl, cells, stage_bind, stage_state]
        assert hooks["sh_addr"] == BLOB_VA, ".hooks must start at blob offset 0"
        for prev, nxt in zip(ordered, ordered[1:]):
            want = (prev["sh_addr"] + prev["sh_size"] + 3) & ~3
            assert nxt["sh_addr"] == want, \
                f"gap before {nxt.name}: {nxt['sh_addr']:#x} != {want:#x}"
        end = (stage_state["sh_addr"] + stage_state["sh_size"] + 3) & ~3
        assert end <= BLOB_VA + BLOB_MAX, "shell exceeds cave rbig limit"
        assert loader["sh_size"] > 0, "empty .loader section"
        assert ctl["sh_size"] == 4, f".lv_ctl size {ctl['sh_size']} != 4"
        assert stage_bind["sh_size"] == BINDING_SIZE, \
            f".stage_bind size {stage_bind['sh_size']} != {BINDING_SIZE}"
        assert stage_state["sh_size"] == STATE_SIZE, \
            f".stage_state size {stage_state['sh_size']} != {STATE_SIZE}"

        for name in REQUIRED_SYMS:
            assert name in syms, f"missing symbol {name}"
        assert syms["lv_shell_start"]["value"] == BLOB_VA, "shell start not at offset 0"
        assert syms["lv_ctl"]["value"] == ctl["sh_addr"], "lv_ctl outside .lv_ctl"
        assert syms["lv_stage_bind"]["value"] == stage_bind["sh_addr"], \
            "lv_stage_bind outside .stage_bind"
        assert syms["lv_stage_state"]["value"] == stage_state["sh_addr"], \
            "lv_stage_state outside .stage_state"

        cell_va = {}
        for name in CELL_SYMS:
            v = syms[name]["value"]
            assert cells["sh_addr"] <= v < cells["sh_addr"] + cells["sh_size"], \
                f"{name} cell outside .lv_data: {v:#x}"
            assert v % 4 == 0, f"{name} cell not word aligned: {v:#x}"
            assert syms[name]["size"] in (0, 4), f"{name} cell has code/data size"
            cell_va[name] = v
        assert len(set(cell_va.values())) == len(CELL_SYMS), "duplicate cell addresses"

        for s in SITES:
            v = syms[s["sym"]]["value"]
            assert hooks["sh_addr"] <= (v & ~1) < hooks["sh_addr"] + hooks["sh_size"], \
                f"{s['sym']} outside .hooks: {v:#x}"
        wrap_va = {}
        for name in WRAPPER_SYMS:
            v = syms[name]["value"]
            assert v & 1, f"{name} lost Thumb bit"
            assert loader["sh_addr"] <= (v & ~1) < loader["sh_addr"] + loader["sh_size"], \
                f"{name} outside .loader: {v:#x}"
            wrap_va[name] = v

        code_len = cells["sh_addr"] - BLOB_VA
        stage = {
            "ctl_va": ctl["sh_addr"],
            "bind_va": stage_bind["sh_addr"],
            "bind_off": stage_bind["sh_addr"] - BLOB_VA,
            "state_va": stage_state["sh_addr"],
            "state_off": stage_state["sh_addr"] - BLOB_VA,
            "loader_va": loader["sh_addr"],
            "loader_len": loader["sh_size"],
        }
    blob = BLOB.read_bytes()
    return syms, blob, code_len, cell_va, wrap_va, stage


def load_preload():
    """读取并校验 preload manifest，生成 lv_loader_cfg.h。"""
    assert PRELOAD_MANIFEST.exists(), \
        "missing build/preload_manifest.json: run src/zvc_boot/build_preload.py first"
    man = json.loads(PRELOAD_MANIFEST.read_text(encoding="utf-8"))
    so = PRELOAD_SO.read_bytes()
    assert len(so) == man["bytes"], "preload size != manifest"
    assert hashlib.sha256(so).hexdigest() == man["sha256"], "preload sha256"
    assert hashlib.md5(so).hexdigest() == man["md5"], "preload md5"
    assert man["state_size"] == STATE_SIZE, "preload route state size != shell contract"
    assert man["binding_size"] == BINDING_SIZE, "preload binding size != shell contract"

    elf = man["elf"]
    span = int(elf["span"], 16)
    assert span % 0x1000 == 0 and 0 < span <= 0x100000, f"preload span {span:#x}"
    segs = [{
        "foff": int(s["offset"], 16),
        "vaddr": int(s["vaddr"], 16),
        "filesz": int(s["filesz"], 16),
    } for s in elf["segments"]]
    assert 1 <= len(segs) <= 8, f"unexpected preload segment count {len(segs)}"
    for s in segs:
        assert s["filesz"] > 0, "empty PT_LOAD file image"
        assert s["vaddr"] % 4 == 0, "PT_LOAD vaddr not word aligned"
        assert s["vaddr"] + s["filesz"] <= span, "PT_LOAD outside deferred span"
    relocs = [int(x, 16) for x in elf["reloc_offsets"]]
    assert 1 <= len(relocs) <= 256, f"unexpected reloc count {len(relocs)}"
    for off in relocs:
        assert off % 4 == 0 and off + 4 <= span, f"bad reloc offset {off:#x}"
    assert set(elf["relocation_types"]) <= {23}, "non-RELATIVE preload relocation"

    fn_syms = ("lv_on_action", "lv_on_exit", "lv_on_cursor", "lv_on_setvis",
               "lv_on_render", "zvc_ui_page7_entries")
    need = ("zvc_ui_route_state", "zvc_ui_binding", *fn_syms)
    syms = {k: int(v, 16) for k, v in man["symbols"].items()}
    for n in need:
        assert n in syms, f"preload manifest missing symbol {n}"
    for n in fn_syms:
        assert syms[n] & 1, f"{n} lost Thumb bit in preload manifest"
    lv_off = syms["zvc_ui_route_state"]
    bind_off = syms["zvc_ui_binding"]
    assert lv_off % 4 == 0 and lv_off + STATE_SIZE <= span, "route state outside preload span"
    assert bind_off % 4 == 0 and bind_off + BINDING_SIZE <= span, \
        "zvc_ui_binding outside preload span"
    assert DEFERRED_BASE % 0x1000 == 0, "deferred base not page aligned"

    lines = [
        "/* Generated by src/lut_view_v2/build.py from preload_manifest.json; do not edit. */\n",
        "#pragma once\n\n",
        f'#define LV_PRELOAD_PATH "{DEVICE_PRELOAD_PATH}"\n',
        f"#define LV_DEF_BASE 0x{DEFERRED_BASE:08x}u\n",
        f"#define LV_DEF_SPAN 0x{span:x}u\n",
        f"#define LV_LIVE_ROUTE_OFF 0x{lv_off:x}u\n",
        f"#define LV_LIVE_BIND_OFF 0x{bind_off:x}u\n",
        f"#define LV_ROUTE_SIZE {STATE_SIZE}u\n",
        f"#define LV_BIND_SIZE {BINDING_SIZE}u\n",
        f"#define LV_ARMED_OFF 0x{ARMED_OFF:x}u\n",
        f"#define LV_FN_ON_ACTION 0x{syms['lv_on_action']:x}u\n",
        f"#define LV_FN_ON_EXIT 0x{syms['lv_on_exit']:x}u\n",
        f"#define LV_FN_ON_CURSOR 0x{syms['lv_on_cursor']:x}u\n",
        f"#define LV_FN_ON_SETVIS 0x{syms['lv_on_setvis']:x}u\n",
        f"#define LV_FN_ON_RENDER 0x{syms['lv_on_render']:x}u\n",
        f"#define LV_FN_PAGE7_ENTRIES 0x{syms['zvc_ui_page7_entries']:x}u\n",
        f"#define LV_LOAD_SEG_COUNT {len(segs)}u\n",
        f"#define LV_RELOC_COUNT {len(relocs)}u\n\n",
        "typedef struct { unsigned int foff; unsigned int vaddr; "
        "unsigned int filesz; } LvLoadSeg;\n\n",
        f"static const LvLoadSeg lv_load_segs[LV_LOAD_SEG_COUNT] = {{\n",
    ]
    lines.append(",\n".join(
        f"    {{ 0x{s['foff']:x}u, 0x{s['vaddr']:x}u, 0x{s['filesz']:x}u }}"
        for s in segs) + "\n};\n\n")
    lines.append("static const unsigned int lv_reloc_offs[LV_RELOC_COUNT] = {\n    ")
    lines.append(", ".join(f"0x{o:x}u" for o in relocs) + "\n};\n")
    LOADER_CFG.write_text("".join(lines), encoding="utf-8")

    embed = {
        "file": man["file"],
        "bytes": man["bytes"],
        "md5": man["md5"],
        "sha256": man["sha256"],
        "span": elf["span"],
        "segments": elf["segments"],
        "reloc_offsets": elf["reloc_offsets"],
        "state_size": man["state_size"],
        "binding_size": man["binding_size"],
        "symbols": {k: man["symbols"][k] for k in need},
    }
    loader = {
        "base": hex(DEFERRED_BASE),
        "span": hex(span),
        "segment_count": len(segs),
        "reloc_count": len(relocs),
    }
    return embed, loader


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    image = FW.read_bytes()
    verify_site(image)

    pre_embed, loader_info = load_preload()

    zig = zig_path()
    for cmd in build_commands(zig):
        subprocess.run(cmd, check=True)

    syms, blob, code_len, cell_va, wrap_va, stage = verify_elf(ELF)
    assert BLOB_MIN <= len(blob) <= BLOB_MAX, \
        f"shell blob size {len(blob)} out of {BLOB_MIN}..{BLOB_MAX}"
    # 五个 cell 构建态必须为 0（zvc_boot 运行期写 wrapper/preload 地址）。
    for name, va in cell_va.items():
        off = va - BLOB_VA
        assert blob[off:off + 4] == b"\x00\x00\x00\x00", f"{name} cell must build as 0"
    # 加载状态与暂存区构建态必须全零。
    for name, off, n in (("lv_ctl", stage["ctl_va"] - BLOB_VA, 4),
                         ("lv_stage_bind", stage["bind_off"], BINDING_SIZE),
                         ("lv_stage_state", stage["state_off"], STATE_SIZE)):
        assert blob[off:off + n] == bytes(n), f"{name} must build as zero"
    # 每条回跳字面量必须是「运行期 VA | 1」。
    for s in SITES:
        rt = resume_va(s)
        assert rt & 1, f"{s['name']} resume literal lost thumb bit"
        assert blob.count(rt.to_bytes(4, "little")) == 1, \
            f"{s['name']} trampoline resume literal missing or duplicated"
        assert blob.count(s["resume_off"].to_bytes(4, "little")) == 0, \
            f"{s['name']} module-relative resume offset leaked"

    sites_out = []
    for s in SITES:
        orig = bytes.fromhex(s["orig"])
        patch = bytes.fromhex("dff800f0") + (syms[s["sym"]]["value"] | 1).to_bytes(4, "little")
        sites_out.append({
            "name": s["name"],
            "va": hex(s["va"]),
            "original": s["orig"],
            "patch": patch.hex(),
            "patch_len": len(patch),
            "orig_len": len(orig),
            "resume": hex(resume_va(s)),
            "resume_off": hex(s["resume_off"]),
        })

    manifest = {
        "layout": "shell-v2",
        "vu2_base": hex(VU2_BASE),
        "cave_off": hex(CAVE_OFF),
        "blob_va": hex(BLOB_VA),
        "blob_len": len(blob),
        "blob_md5": hashlib.md5(blob).hexdigest(),
        "sites": sites_out,
        "symbols": {k: hex(syms[k]["value"]) for k in sorted(syms) if k in REQUIRED_SYMS},
        "wrapper_vas": {k: hex(v) for k, v in sorted(wrap_va.items())},
        "cell_vas": {k: hex(v) for k, v in sorted(cell_va.items())},
        "code_len": code_len,
        "cells_off": hex(code_len),
        "ctl_va": hex(stage["ctl_va"]),
        "stage_bind_va": hex(stage["bind_va"]),
        "stage_bind_off": hex(stage["bind_off"]),
        "stage_bind_size": BINDING_SIZE,
        "stage_state_va": hex(stage["state_va"]),
        "stage_state_off": hex(stage["state_off"]),
        "stage_state_size": STATE_SIZE,
        "loader_va": hex(stage["loader_va"]),
        "loader_len": stage["loader_len"],
        "loader": loader_info,
        "preload": pre_embed,
        # 通用路由状态契约（preload zvc_ui_route_state；armed 固定在偏移 0）。
        "state_size": STATE_SIZE,
        "preload_route_symbol": "zvc_ui_route_state",
        "armed_off": ARMED_OFF,
    }
    MANIFEST.write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    for key in ("layout", "blob_va", "blob_len", "blob_md5", "code_len"):
        print(f"{key}: {manifest[key]}")
    print(f"loader: base={loader_info['base']} span={loader_info['span']} "
          f"stage_bind=+{manifest['stage_bind_off']} "
          f"stage_state=+{manifest['stage_state_off']}")
    for s in sites_out:
        print(f"site {s['name']}: {s['va']} orig={s['original']} patch={s['patch']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
