#!/usr/bin/env python3
"""Clean, ordered rebuild of every payload followed by a boot gate check.

Each builder wipes its own ``src/*/build`` directory first, so no stale object
or manifest can survive between sessions.  After zvc_boot.elf is linked the
script compares the byte count and CRC32 baked into the boot image with the
current companion payloads; a mismatch means a module was rebuilt after the
boot image and is reported as such.

Usage:
    python tools/build_all.py               # clean rebuild + verify
    python tools/build_all.py --no-clean    # keep build dirs, still verify
    python tools/build_all.py --prebuilt    # verify, then refresh prebuilt/
"""

import argparse
import json
import shutil
import subprocess
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

BUILDS = (
    ("page7_menu", ROOT / "src" / "page7_menu" / "shim" / "build.py"),
    # preload must precede lut_view_v2: the shell loader header is generated
    # from preload_manifest.json (segments/relocs/symbols).
    ("preload", ROOT / "src" / "zvc_boot" / "build_preload.py"),
    ("lut_view_v2", ROOT / "src" / "lut_view_v2" / "build.py"),
    ("fl4_kmod", ROOT / "src" / "fl4_kmod" / "build_fl4.py"),
    ("zvc_boot", ROOT / "src" / "zvc_boot" / "build_boot.py"),
)

# LUTSEL plan header derives from lut_view_v2 manifest + shipped library.
GEN_LUTSEL = ROOT / "tools" / "gen_lutsel_plan.py"

OUTPUTS = {
    "zvc_fl4.ko": ROOT / "src" / "fl4_kmod" / "build" / "zvc_fl4.ko",
    "page7.bin": ROOT / "src" / "zvc_boot" / "build" / "page7.bin",
    "lut_view.bin": ROOT / "src" / "lut_view_v2" / "build" / "lut_view_v2.bin",
    "zvc_boot.elf": ROOT / "src" / "zvc_boot" / "build" / "zvc_boot.elf",
    "libzvc_preload.so": ROOT / "src" / "zvc_boot" / "build" / "libzvc_preload.so",
}
BOOT_MANIFEST = ROOT / "src" / "zvc_boot" / "build" / "boot_manifest.json"
BOOT_KEYS = {"P7": "page7.bin", "VIEW": "lut_view.bin",
             "PRELOAD": "libzvc_preload.so"}


def gate(path):
    data = path.read_bytes()
    return {"bytes": len(data), "crc32": f"{zlib.crc32(data) & 0xFFFFFFFF:08x}"}


def clean():
    for _, script in BUILDS:
        build_dir = script.parent / "build"
        if build_dir.is_dir():
            shutil.rmtree(build_dir)


def run(script):
    print(f"==> {script.relative_to(ROOT)}", flush=True)
    subprocess.run([sys.executable, str(script)], cwd=ROOT, check=True)


def verify_ui_modules():
    print("==> tools/check_ui_modules.py", flush=True)
    subprocess.run([sys.executable, str(ROOT / "tools" / "check_ui_modules.py")],
                   cwd=ROOT, check=True)


def verify():
    missing = [str(p.relative_to(ROOT)) for p in (*OUTPUTS.values(), BOOT_MANIFEST)
               if not p.is_file()]
    if missing:
        raise SystemExit("build outputs missing:\n  " + "\n  ".join(missing))

    boot = json.loads(BOOT_MANIFEST.read_text(encoding="utf-8"))
    if not boot.get("payload_ready"):
        raise SystemExit("zvc_boot.elf was linked without payloads; rerun the chain")

    stale = []
    payloads = boot.get("payloads") or {}
    for key, name in BOOT_KEYS.items():
        if payloads.get(key) != gate(OUTPUTS[name]):
            stale.append(name)
    if stale:
        raise SystemExit(
            "boot gate mismatch: zvc_boot.elf was linked against different "
            f"payloads ({', '.join(stale)}).\n"
            "The boot image is stale; rerun this script without --no-clean.")

    print("boot gates match current payloads: " + ", ".join(BOOT_KEYS.values()))


def main():
    parser = argparse.ArgumentParser(description="clean rebuild + boot gate check")
    parser.add_argument("--no-clean", action="store_true",
                        help="keep existing src/*/build directories")
    parser.add_argument("--prebuilt", action="store_true",
                        help="refresh prebuilt/ after verification")
    args = parser.parse_args()

    if not args.no_clean:
        clean()
    verify_ui_modules()
    for _, script in BUILDS:
        run(script)
        if script.parent == ROOT / "src" / "lut_view_v2":
            run(GEN_LUTSEL)
    verify()

    if args.prebuilt:
        run(ROOT / "tools" / "make_prebuilt.py")


if __name__ == "__main__":
    main()
