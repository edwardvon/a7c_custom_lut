#!/usr/bin/env python3
"""Assemble a prebuilt/ payload directory from the current build outputs.

The result is exactly what tools/persist.py install expects: six payloads plus a
manifest.json holding each file's byte count and SHA-256.

Usage:
    python tools/make_prebuilt.py [--out prebuilt] [--bundle <look 包>]
    python tools/make_prebuilt.py --refresh   # re-seal manifest.json in place

--refresh never touches the payload files or needs src/*/build outputs. Use it
after dropping a tested ZVLOOK01 bundle over prebuilt/a7c_looks.bin.
"""

import argparse
import hashlib
import json
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import hot_import  # noqa: E402
from camera_install import BOOT_KEYS, BUNDLE, FILES  # noqa: E402

SOURCES = {
    "zvc_fl4.ko": ROOT / "src" / "fl4_kmod" / "build" / "zvc_fl4.ko",
    "style_menu.bin": ROOT / "src" / "style_menu" / "build" / "style_menu.bin",
    "lut_view.bin": ROOT / "src" / "lut_view_v2" / "build" / "lut_view_v2.bin",
    "zvc_boot.elf": ROOT / "src" / "zvc_boot" / "build" / "zvc_boot.elf",
    "libzvc_preload.so": ROOT / "src" / "zvc_boot" / "build" / "libzvc_preload.so",
}
BOOT_MANIFEST = ROOT / "src" / "zvc_boot" / "build" / "boot_manifest.json"


def check_boot(payloads):
    """Refuse to package payloads the boot image was not linked against."""
    if not BOOT_MANIFEST.is_file():
        raise SystemExit(f"missing {BOOT_MANIFEST.relative_to(ROOT)}; build zvc_boot first")
    boot = json.loads(BOOT_MANIFEST.read_text(encoding="utf-8"))
    elf = SOURCES["zvc_boot.elf"]
    if hashlib.sha256(elf.read_bytes()).hexdigest() != boot.get("sha256"):
        raise SystemExit("boot_manifest.json does not describe the current zvc_boot.elf; rebuild")
    if not boot.get("payload_ready"):
        raise SystemExit("zvc_boot.elf was linked without payloads; rebuild the chain")
    for key, name in BOOT_KEYS.items():
        data = payloads[name]
        recorded = boot.get("payloads", {}).get(key)
        expected = {"bytes": len(data),
                    "crc32": f"{zlib.crc32(data) & 0xFFFFFFFF:08x}"}
        if recorded != expected:
            raise SystemExit(
                f"stale zvc_boot.elf: its {name} gate is {recorded}, "
                f"current payload is {expected}.\nRun python tools/build_all.py")


def manifest_for(payloads):
    return {
        "files": {
            name: {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
            for name, data in payloads.items()
        },
    }


def write_manifest(out, manifest):
    (out / "manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
    )


def refresh(out):
    """Recompute manifest.json from the files already in *out*, without rebuilding."""
    order = (*SOURCES, BUNDLE)  # same key order as the normal assembly below
    missing = [str(out / name) for name in order if not (out / name).is_file()]
    if missing:
        raise SystemExit("missing prebuilt files:\n  " + "\n  ".join(missing))
    payloads = {name: (out / name).read_bytes() for name in order}
    try:
        _, digest = hot_import.check_bundle(payloads[BUNDLE])
    except hot_import.HotImportError as exc:
        raise SystemExit(f"{out / BUNDLE}: {exc}")
    check_boot(payloads)
    manifest = manifest_for(payloads)
    path = out / "manifest.json"
    old = None
    if path.is_file():
        try:
            old = json.loads(path.read_text(encoding="utf-8"))["files"][BUNDLE]["sha256"]
        except (ValueError, KeyError, TypeError):
            old = None
    write_manifest(out, manifest)
    print(f"{BUNDLE} sha256: {old or '(none)'} -> {manifest['files'][BUNDLE]['sha256']}")
    print(f"{BUNDLE} md5:    {hashlib.md5(payloads[BUNDLE]).hexdigest()}  "
          f"({len(payloads[BUNDLE])} B, catalog CRC32 {digest:08x})")
    print(f"  {path}")


def main():
    p = argparse.ArgumentParser(description="assemble prebuilt/ from build outputs")
    p.add_argument("--out", type=Path, default=ROOT / "prebuilt")
    p.add_argument("--bundle", type=Path,
                   default=ROOT / "looks" / "a7c_retrained18_newV3.2-gr4-v2-1209-18b3efbf.bin")
    p.add_argument("--refresh", action="store_true",
                   help="re-seal manifest.json from the files already in --out (no rebuild)")
    args = p.parse_args()

    if args.refresh:
        refresh(args.out)
        return

    missing = [str(s) for s in (*SOURCES.values(), args.bundle) if not s.is_file()]
    if missing:
        raise SystemExit("missing build outputs:\n  " + "\n  ".join(missing))

    payloads = {}
    for name, source in SOURCES.items():
        payloads[name] = source.read_bytes()

    bundle = args.bundle.read_bytes()
    payloads["a7c_looks.bin"] = bundle
    check_boot(payloads)

    args.out.mkdir(parents=True, exist_ok=True)
    for name, data in payloads.items():
        (args.out / name).write_bytes(data)

    manifest = manifest_for(payloads)
    write_manifest(args.out, manifest)

    for name in FILES:
        print(f"  {name:20s} {len(payloads[name]):7d} B  {args.out / name}")
    print(f"  {'manifest.json':20s} {len(FILES)} files")


if __name__ == "__main__":
    main()
