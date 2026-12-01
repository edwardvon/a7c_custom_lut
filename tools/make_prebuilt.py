"""Assemble a prebuilt/ payload directory from the current build outputs.

The result is exactly what tools/install.py expects: six payloads plus a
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


def main():
    p = argparse.ArgumentParser(description="assemble prebuilt/ from build outputs")
    p.add_argument("--out", type=Path, default=ROOT / "prebuilt")
    p.add_argument("--bundle", type=Path, default=ROOT / "looks" / "default-18.bin")
    args = p.parse_args()

    missing = [str(s) for s in (*SOURCES.values(), args.bundle) if not s.is_file()]
    if missing:
        raise SystemExit("missing build outputs:\n  " + "\n  ".join(missing))

    payloads = {}
    args.out.mkdir(parents=True, exist_ok=True)
    for name, source in SOURCES.items():
        data = source.read_bytes()
        (args.out / name).write_bytes(data)
        payloads[name] = data

    bundle = args.bundle.read_bytes()
    (args.out / "a7c_looks.bin").write_bytes(bundle)
    payloads["a7c_looks.bin"] = bundle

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
