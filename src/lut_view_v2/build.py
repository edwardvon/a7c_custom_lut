"""构建 A7C 微调面板 v2 blob。

与 v1 相同：blob 直接链接到运行期 VMA（无 ASLR），产物里的 movw/movt 与
绝对字面量已是最终地址，安装器原样写入，不回放任何重定位。

v2 新增断言：
  - LvState 大小 <= 2048 B（st_size），active 字位于 blob+8 且构建态为 0；
  - armed 字位于 blob+0x554 且构建态为 0（M8.6 入口门控）；
  - look_id 表位于 blob+0x558（19×4 B）且构建态全 0（C03，安装器写入）；
  - blob <= 8632 B（page7 rbig hole 起点 0x9E6260，不可越过）；
  - lv_patch_rows 落在 [g_lv+0x100, g_lv+0x2EE0)（M7 payload 的硬上界）。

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

# 现场实测（2026-11-28，本 boot）：viewUnified2 r-xp 基址 0x16529000，无 ASLR。
VU2_BASE = 0x16529000
CAVE_OFF = 0x9E40A8          # 12000 B 连续零区起点（对真实 ELF 实测全零）
CAVE_SIZE = 12000
BLOB_VA = VU2_BASE + CAVE_OFF

STATE_LIMIT = 2048           # LvState 契约上限
ROWS_LO = 0x100              # lv_patch_rows 允许区间（相对 g_lv）
ROWS_HI = 0x2EE0             # M7 payload 写死的上界（11904）
ARMED_OFF = 0x554            # LvState.armed（M8.6 入口门控，见 lv_state.h 断言）
LOOK_IDS_OFF = 0x558         # LvState.look_id（C03，见 lv_state.h 断言）
LOOK_IDS_COUNT = 19          # = NUM_SLOTS
BLOB_MAX = 8632              # 0x9E6260 - CAVE_OFF：page7 rbig hole 的起点，不可越过

# ViewCreativeStyle 入口站点（模块内偏移 / 原字节实测 / 重放后回跳偏移）。
# 原字节由 tmp/m8v2/probe_elf.py 对真实固件逐字节读取：action/cursor 8 B 签名
# 全镜像唯一；exit 10 B 出现 2 次、render 8 B 出现 10 次，故用 12 B 签名校验；
# setvis 8 B 出现 82 次，用 14 B 签名。
SITES = (
    {"name": "action", "va": 0x86F2E4, "orig": "b0b5044600af1629",
     "resume_off": 0x86F2EC, "sym": "lv_tramp_action"},
    {"name": "exit", "va": 0x86DD2C, "orig": "b0b5044600afd0f854012146",
     "resume_off": 0x86DD36, "sym": "lv_tramp_exit"},
    {"name": "cursor", "va": 0x86C9E8, "orig": "98b50c4600af062a",
     "resume_off": 0x86C9F0, "sym": "lv_tramp_cursor"},
    {"name": "render", "va": 0x86CAD8, "orig": "2de9f04f85b000af8b469149",
     "resume_off": 0x86CAE0, "sym": "lv_tramp_render"},
    # 行可见性原语 set_vis(view,row,on)：模块内唯一，调用点全部在 action 0 体内
    # 0x86E126..0x86E392（原生先全隐藏、再按 mode 显示）。原字节 8 B 不唯一，
    # 用 14 B 签名定位；重放前 8 B 后回 0x86E0D4（mov r5,r2）。
    {"name": "setvis", "va": 0x86E0CC, "orig": "b0b582b0044600af1546d0f85801",
     "resume_off": 0x86E0D4, "sym": "lv_tramp_setvis"},
)


def resume_va(s: dict) -> int:
    """回跳地址 = 运行期 VA | 1（bx 用 bit0 选 Thumb；漏加基址会执行 ARM 态）。"""
    return (VU2_BASE + s["resume_off"]) | 1


FW = ROOT / "source" / "viewUnified2.so"

REQUIRED_SYMS = ({"g_lv", "lv_on_action", "lv_on_exit", "lv_on_cursor",
                  "lv_on_render", "lv_patch_rows", "lv_reload_bundle"}
                 | {s["sym"] for s in SITES})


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
    cobj = OUT / "lut_view.o"
    sobj = OUT / "lut_view_hooks.o"
    # 对照实验：ZVC_CFG_IO=0 构建剔除 UI 线程 /setting I/O 的同构 blob。
    cfg_flags = []
    if os.environ.get("ZVC_CFG_IO") is not None:
        cfg_flags = [f"-DLV_CFG_IO={os.environ['ZVC_CFG_IO']}"]
    resume_flags = [f"-DLV_RESUME_{s['name'].upper()}={resume_va(s):#x}"
                    for s in SITES]
    return [
        common + cfg_flags + [str(HERE / "lut_view.c"), "-o", str(cobj)],
        common + resume_flags + [str(HERE / "lut_view_hooks.S"), "-o", str(sobj)],
        [str(zig), "ld.lld", "-m", "armelf_linux_eabi", "-static",
         "-T", str(HERE / "link.ld"), "-e", "lv_tramp_action",
         "-o", str(ELF), str(cobj), str(sobj)],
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


def verify_elf(path: Path) -> tuple[dict[str, dict], bytes, int]:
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
        lv = next(s for s in elf.iter_sections() if s.name == ".lv_data")
        # 代码区起点 = .lv_data 结束（g_lv 只有 752 B，但 g_child_orig 等快照也在
        # .lv_data 里，运行期会被 patch_names 改写，不能当代码校验）。
        data_size = lv["sh_addr"] - BLOB_VA + lv["sh_size"]
        assert 0 < data_size <= STATE_LIMIT, f".lv_data {data_size} B exceeds contract"
        assert lv["sh_addr"] == BLOB_VA, ".lv_data must start at blob offset 0"
        for name in REQUIRED_SYMS:
            assert name in syms, f"missing symbol {name}"
        assert syms["g_lv"]["value"] == BLOB_VA, hex(syms["g_lv"]["value"])
        assert syms["g_lv"]["size"] <= STATE_LIMIT, \
            f"LvState {syms['g_lv']['size']} B exceeds {STATE_LIMIT} B contract"
        assert syms["g_lv"]["size"] == LOOK_IDS_OFF + LOOK_IDS_COUNT * 4, \
            (f"LvState {syms['g_lv']['size']} B != look_id_off+count*4 "
             f"({LOOK_IDS_OFF + LOOK_IDS_COUNT * 4})")
        funcs = {"lv_on_action", "lv_on_exit", "lv_on_cursor", "lv_on_render",
                 "lv_patch_rows", *(s["sym"] for s in SITES)}
        for name in funcs:
            v = syms[name]["value"]
            assert BLOB_VA < v < BLOB_VA + CAVE_SIZE, f"{name} outside blob: {v:#x}"
        pr = syms["lv_patch_rows"]["value"]
        assert BLOB_VA + ROWS_LO <= pr < BLOB_VA + ROWS_HI, \
            f"lv_patch_rows at {pr:#x} outside [{BLOB_VA + ROWS_LO:#x},{BLOB_VA + ROWS_HI:#x})"
    blob = BLOB.read_bytes()
    return syms, blob, data_size


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    image = FW.read_bytes()
    verify_site(image)

    zig = zig_path()
    for cmd in build_commands(zig):
        subprocess.run(cmd, check=True)

    syms, blob, data_size = verify_elf(ELF)
    assert 300 <= len(blob) <= BLOB_MAX, f"blob size {len(blob)} out of 300..{BLOB_MAX}"
    assert blob[:4] == LUT_MAGIC_BYTES, "LvState magic missing at offset 0"
    # active 位于 blob+8，且构建态必须为 0（由安装器/菜单 payload 单独置 1）。
    assert blob[8:12] == b"\x00\x00\x00\x00", "g_lv.active must build as 0 at blob+8"
    # armed 同理：构建态必须是 0，只在确认自定义「微调量」后由菜单 payload 置 1。
    assert blob[ARMED_OFF:ARMED_OFF + 4] == b"\x00\x00\x00\x00", \
        "g_lv.armed must build as 0"
    # look_id 构建态必须全 0（由安装器从 bundle 写入；槽 0 = 关闭恒 0）。
    ids_end = LOOK_IDS_OFF + LOOK_IDS_COUNT * 4
    assert blob[LOOK_IDS_OFF:ids_end] == bytes(LOOK_IDS_COUNT * 4), \
        "g_lv.look_id must build as all-zero"
    # 每条回跳字面量必须是「运行期 VA | 1」；模块内偏移出现即说明又漏加基址。
    for s in SITES:
        rt = resume_va(s)
        assert rt & 1, f"{s['name']} resume literal lost thumb bit"
        assert blob.count(rt.to_bytes(4, "little")) == 1, \
            f"{s['name']} trampoline resume literal missing or duplicated"
        assert blob.count(s["resume_off"].to_bytes(4, "little")) == 0, \
            f"{s['name']} module-relative resume offset leaked (would jump to 0x00..)"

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
        "vu2_base": hex(VU2_BASE),
        "cave_off": hex(CAVE_OFF),
        "blob_va": hex(BLOB_VA),
        "blob_len": len(blob),
        "blob_md5": hashlib.md5(blob).hexdigest(),
        "sites": sites_out,
        "symbols": {k: hex(syms[k]["value"]) for k in sorted(syms) if k in REQUIRED_SYMS},
        "state_size": syms["g_lv"]["size"],
        # .lv_data 总长度：安装器用它在「状态区已按运行期改写」时校验其后代码区。
        "data_size": data_size,
        "active_word_va": hex(BLOB_VA + 8),
        # M8.6 入口门控：菜单 payload 按此偏移写 LvState.armed（见 lv_state.h 断言）。
        "armed_off": ARMED_OFF,
        # 安装器按已加载 look 数写 num_slots（LvState +0x18，见 lv_state.h 断言）。
        "num_slots_off": 0x18,
        "num_slots_default": 19,
        # 阶段 4：测试期由安装器写预览槽/焦点/值（LvState 偏移见 lv_state.h 断言）。
        "preview_sel_off": 0x14,
        "focus_row_off": 0x1C,
        "adjust_off": 0x20,
        "adjust_stride": 6,
        "sharpness_off": 0x104,
        # 槽名表：安装器 --names 写入（LvState 偏移见 lv_state.h 断言）。
        "names_off": 0x2F4,
        "names_stride": 32,
        "names_count": 19,
        # 稳定 look id（C03）：安装器从 --names-from bundle 的 id 字段写（见 lv_state.h 断言）。
        "ids_off": LOOK_IDS_OFF,
        "ids_stride": 4,
        "ids_count": LOOK_IDS_COUNT,
    }
    MANIFEST.write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    for key in ("blob_va", "blob_len", "blob_md5", "state_size"):
        print(f"{key}: {manifest[key]}")
    for s in sites_out:
        print(f"site {s['name']}: {s['va']} orig={s['original']} patch={s['patch']}")
    return 0


LUT_MAGIC_BYTES = (0x4C555432).to_bytes(4, "little")

if __name__ == "__main__":
    sys.exit(main())
