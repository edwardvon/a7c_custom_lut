#!/usr/bin/env python3
"""Clean, ordered rebuild of every payload followed by a generation check.

Each builder wipes its own ``src/*/build`` directory first, so no stale object
or manifest can survive between sessions.  After zvc_boot.elf is linked the
script recomputes ``sha256(zvc_fl4.ko | style_menu.bin | lut_view.bin)[:24]``
and compares it with the generation the boot image baked in; a mismatch means
a module was rebuilt after the boot image and is reported as such.

Usage:
    python tools/build_all.py               # clean rebuild + verify
    python tools/build_all.py --no-clean    # keep build dirs, still verify
    python tools/build_all.py --prebuilt    # verify, then refresh prebuilt/
"""

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

BUILDS = (
    ("style_menu", ROOT / "src" / "style_menu" / "build.py"),
    ("lut_view_v2", ROOT / "src" / "lut_view_v2" / "build.py"),
    ("fl4_kmod", ROOT / "src" / "fl4_kmod" / "build_fl4.py"),
    ("preload", ROOT / "src" / "zvc_boot" / "build_preload.py"),
    ("zvc_boot", ROOT / "src" / "zvc_boot" / "build_boot.py"),
)

COMPANIONS = ("zvc_fl4.ko", "style_menu.bin", "lut_view.bin")
OUTPUTS = {
    "zvc_fl4.ko": ROOT / "src" / "fl4_kmod" / "build" / "zvc_fl4.ko",
    "style_menu.bin": ROOT / "src" / "style_menu" / "build" / "style_menu.bin",
    "lut_view.bin": ROOT / "src" / "lut_view_v2" / "build" / "lut_view_v2.bin",
    "zvc_boot.elf": ROOT / "src" / "zvc_boot" / "build" / "zvc_boot.elf",
    "libzvc_preload.so": ROOT / "src" / "zvc_boot" / "build" / "libzvc_preload.so",
}
BOOT_MANIFEST = ROOT / "src" / "zvc_boot" / "build" / "boot_manifest.json"
BOOT_KEYS = {"KO": "zvc_fl4.ko", "MENU": "style_menu.bin", "VIEW": "lut_view.bin"}


def release_of(files):
    return hashlib.sha256(b"".join(files[n].read_bytes() for n in COMPANIONS)).hexdigest()[:24]


def crc32(path):
    return f"{zlib.crc32(path.read_bytes()) & 0xFFFFFFFF:08x}"


def clean():
    for _, script in BUILDS:
        build_dir = script.parent / "build"
        if build_dir.is_dir():
            shutil.rmtree(build_dir)


def run(script):
    print(f"==> {script.relative_to(ROOT)}", flush=True)
    subprocess.run([sys.executable, str(script)], cwd=ROOT, check=True)


def verify():
    missing = [str(p.relative_to(ROOT)) for p in (*OUTPUTS.values(), BOOT_MANIFEST)
               if not p.is_file()]
    if missing:
        raise SystemExit("build outputs missing:\n  " + "\n  ".join(missing))

    boot = json.loads(BOOT_MANIFEST.read_text(encoding="utf-8"))
    if not boot.get("payload_ready"):
        raise SystemExit("zvc_boot.elf was linked without payloads; rerun the chain")

    expected = release_of(OUTPUTS)
    if boot.get("release") != expected:
        stale = []
        payloads = boot.get("payloads") or {}
        for key, name in BOOT_KEYS.items():
            recorded = payloads.get(key)
            if recorded and recorded.get("crc32") != crc32(OUTPUTS[name]):
                stale.append(name)
        detail = f" (rebuilt after boot: {', '.join(stale)})" if stale else ""
        raise SystemExit(
            "generation mismatch: zvc_boot.elf embeds "
            f"{boot.get('release')} but current payloads hash to {expected}{detail}.\n"
            "The boot image is stale; rerun this script without --no-clean.")

    print(f"generation {expected}: boot and payloads agree")
    return expected


def main():
    parser = argparse.ArgumentParser(description="clean rebuild + generation check")
    parser.add_argument("--no-clean", action="store_true",
                        help="keep existing src/*/build directories")
    parser.add_argument("--prebuilt", action="store_true",
                        help="refresh prebuilt/ after verification")
    args = parser.parse_args()

    if not args.no_clean:
        clean()
    for _, script in BUILDS:
        run(script)
    verify()

    if args.prebuilt:
        run(ROOT / "tools" / "make_prebuilt.py")


if __name__ == "__main__":
    main()
