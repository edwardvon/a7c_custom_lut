#!/usr/bin/env python3
"""Assemble a prebuilt/ payload directory from the current build outputs.

The result is exactly what tools/persist.py install expects: four persistent
payloads plus a manifest.json holding each file's byte count and SHA-256.
zvc_fl4.ko and a7c_looks.bin are no longer installed to /setting/zvc; they are
staged for manual SD deployment under prebuilt/sd/7CM/LUTSEL/ (LUTSEL loads
B:/7CM/LUTSEL/zvc_fl4.ko and falls back to B:/7CM/LUTSEL/a7c_looks.bin).

Usage:
    python tools/make_prebuilt.py [--out prebuilt] [--bundle <look 包>]
    python tools/make_prebuilt.py --refresh   # validate/refresh manifest in place

--refresh never touches payload files or needs src/*/build outputs; the SD
fallback bundle is validated from prebuilt/sd/7CM/LUTSEL/a7c_looks.bin.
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
    "page7.bin": ROOT / "src" / "zvc_boot" / "build" / "page7.bin",
    "lut_view.bin": ROOT / "src" / "lut_view_v2" / "build" / "lut_view_v2.bin",
    "zvc_boot.elf": ROOT / "src" / "zvc_boot" / "build" / "zvc_boot.elf",
    "libzvc_preload.so": ROOT / "src" / "zvc_boot" / "build" / "libzvc_preload.so",
}
# SD-only selector runtime files staged outside the persistent manifest.
SD_SOURCES = {
    "zvc_fl4.ko": ROOT / "src" / "fl4_kmod" / "build" / "zvc_fl4.ko",
}
SD_REL_DIR = Path("sd") / "7CM" / "LUTSEL"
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
    order = tuple(SOURCES)  # same key order as the normal assembly below
    missing = [str(out / name) for name in order if not (out / name).is_file()]
    sd_bundle = out / SD_REL_DIR / BUNDLE
    if not sd_bundle.is_file():
        missing.append(str(sd_bundle))
    if missing:
        raise SystemExit("missing prebuilt files:\n  " + "\n  ".join(missing))
    payloads = {name: (out / name).read_bytes() for name in order}
    sd_data = sd_bundle.read_bytes()
    try:
        _, digest = hot_import.check_bundle(sd_data)
    except hot_import.HotImportError as exc:
        raise SystemExit(f"{sd_bundle}: {exc}")
    check_boot(payloads)
    manifest = manifest_for(payloads)
    path = out / "manifest.json"
    write_manifest(out, manifest)
    print(f"{BUNDLE} md5: {hashlib.md5(sd_data).hexdigest()}  "
          f"({len(sd_data)} B, catalog CRC32 {digest:08x})  [SD {SD_REL_DIR / BUNDLE}]")
    print(f"  {path}")


def main():
    p = argparse.ArgumentParser(description="assemble prebuilt/ from build outputs")
    p.add_argument("--out", type=Path, default=ROOT / "prebuilt")
    p.add_argument("--bundle", type=Path,
                   default=ROOT / "looks" / "a7c_retrained18_newsrc_v17_hybrid_v2-1215-601b20c6.bin")
    p.add_argument("--refresh", action="store_true",
                   help="re-seal manifest.json from the files already in --out (no rebuild)")
    args = p.parse_args()

    if args.refresh:
        refresh(args.out)
        return

    missing = [str(s) for s in (*SOURCES.values(), *SD_SOURCES.values(),
                                args.bundle) if not s.is_file()]
    if missing:
        raise SystemExit("missing build outputs:\n  " + "\n  ".join(missing))

    payloads = {}
    for name, source in SOURCES.items():
        payloads[name] = source.read_bytes()

    bundle = args.bundle.read_bytes()
    try:
        _, digest = hot_import.check_bundle(bundle)
    except hot_import.HotImportError as exc:
        raise SystemExit(f"{args.bundle}: {exc}")
    check_boot(payloads)

    args.out.mkdir(parents=True, exist_ok=True)
    for name, data in payloads.items():
        (args.out / name).write_bytes(data)
    sd_dir = args.out / SD_REL_DIR
    sd_dir.mkdir(parents=True, exist_ok=True)
    for name, source in SD_SOURCES.items():
        data = source.read_bytes()
        (sd_dir / name).write_bytes(data)
        print(f"  {name:20s} {len(data):7d} B  {sd_dir / name}  (SD only)")
    (sd_dir / BUNDLE).write_bytes(bundle)
    print(f"  {BUNDLE:20s} {len(bundle):7d} B  {sd_dir / BUNDLE}  "
          f"(SD only, CRC32 {digest:08x})")

    manifest = manifest_for(payloads)
    write_manifest(args.out, manifest)

    for name in FILES:
        print(f"  {name:20s} {len(payloads[name]):7d} B  {args.out / name}")
    print(f"  {'manifest.json':20s} {len(FILES)} files")


if __name__ == "__main__":
    main()
