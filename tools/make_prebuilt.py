#!/usr/bin/env python3
"""Assemble a prebuilt/ payload directory from the current build outputs.

The result is exactly what tools/persist.py install expects: six payloads plus a
manifest.json holding each file's byte count, SHA-256 and the release
generation shared by releases/<gen>/ and the boot image.

Usage:
    python tools/make_prebuilt.py [--out prebuilt] [--bundle looks/default-18.bin]
"""

import argparse
import hashlib
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

from camera_install import FILES, release_of  # noqa: E402

SOURCES = {
    "zvc_fl4.ko": ROOT / "src" / "fl4_kmod" / "build" / "zvc_fl4.ko",
    "style_menu.bin": ROOT / "src" / "style_menu" / "build" / "style_menu.bin",
    "lut_view.bin": ROOT / "src" / "lut_view_v2" / "build" / "lut_view_v2.bin",
    "zvc_boot.elf": ROOT / "src" / "zvc_boot" / "build" / "zvc_boot.elf",
    "libzvc_preload.so": ROOT / "src" / "zvc_boot" / "build" / "libzvc_preload.so",
}
BOOT_MANIFEST = ROOT / "src" / "zvc_boot" / "build" / "boot_manifest.json"


def check_boot_release(payloads):
    """Refuse to package payloads the boot image was not linked against."""
    if not BOOT_MANIFEST.is_file():
        raise SystemExit(f"missing {BOOT_MANIFEST.relative_to(ROOT)}; build zvc_boot first")
    boot = json.loads(BOOT_MANIFEST.read_text(encoding="utf-8"))
    elf = SOURCES["zvc_boot.elf"]
    if hashlib.sha256(elf.read_bytes()).hexdigest() != boot.get("sha256"):
        raise SystemExit("boot_manifest.json does not describe the current zvc_boot.elf; rebuild")
    expected = release_of(payloads)
    if not boot.get("payload_ready"):
        raise SystemExit("zvc_boot.elf was linked without payloads; rebuild the chain")
    if boot.get("release") != expected:
        raise SystemExit(
            f"stale zvc_boot.elf: it embeds generation {boot.get('release')} "
            f"but the current payloads hash to {expected}.\n"
            "Run python tools/build_all.py")


def main():
    p = argparse.ArgumentParser(description="assemble prebuilt/ from build outputs")
    p.add_argument("--out", type=Path, default=ROOT / "prebuilt")
    p.add_argument("--bundle", type=Path, default=ROOT / "looks" / "default-18.bin")
    args = p.parse_args()

    missing = [str(s) for s in (*SOURCES.values(), args.bundle) if not s.is_file()]
    if missing:
        raise SystemExit("missing build outputs:\n  " + "\n  ".join(missing))

    payloads = {}
    for name, source in SOURCES.items():
        payloads[name] = source.read_bytes()

    bundle = args.bundle.read_bytes()
    payloads["a7c_looks.bin"] = bundle
    check_boot_release(payloads)

    args.out.mkdir(parents=True, exist_ok=True)
    for name, data in payloads.items():
        (args.out / name).write_bytes(data)

    manifest = {
        "generation": release_of(payloads),
        "files": {
            name: {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
            for name, data in payloads.items()
        },
    }
    (args.out / "manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
    )

    print(f"generation: {manifest['generation']}")
    for name in FILES:
        print(f"  {name:20s} {len(payloads[name]):7d} B  {args.out / name}")
    print(f"  {'manifest.json':20s} {len(FILES)} files")


if __name__ == "__main__":
    main()
