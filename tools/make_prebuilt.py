#!/usr/bin/env python3
"""Assemble a prebuilt/ payload directory from the current build outputs.

The result is the single distribution tree used by tools/persist.py install
and SD deployment:

- four persistent flash payloads + manifest.json ("files": bytes + SHA-256)
- SD runtime files under prebuilt/sd/7CM/ (recorded in manifest "sd_files"):
  LUTSEL/{zvc_fl4.ko, a7c_looks.bin}
  MODS/{LUTSEL.7CM, LUTMGR.7CM, LCDCAL.7CM, PHONELINK.7CM, SHELL.7CM}
  （DLNARAW 已合并进 PHONELINK，不再单独发布）
  （W1：发布 SD 不再包含 WIFI.7CM，wifi_shell 仅保留为开发可选工具；
   独立 Wi-Fi Shell Lite 模块 wifi_shell_lite 以 SHELL.7CM 发布）
  WEB/{INDEX.HTM, APP.JS, STYLE.CSS}

zvc_fl4.ko and a7c_looks.bin are not installed to /setting/zvc; LUTSEL loads
B:/7CM/LUTSEL/zvc_fl4.ko and falls back to B:/7CM/LUTSEL/a7c_looks.bin. The UI
modules are built into build/ui_mods/ by tools/build_ui_mod.py and mapped to
their 8.3 uppercase SD names here. The WEB files are copied from
src/mods/lutmgr/web/.

Usage:
    python tools/make_prebuilt.py [--out prebuilt] [--bundle <look 包>]
    python tools/make_prebuilt.py --refresh   # validate/refresh manifest in place

--refresh never touches payload files or needs src/*/build / build/ui_mods
outputs; it validates the files already in --out and re-seals manifest.json.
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
from build_ui_mod import MAGIC as MOD_MAGIC  # noqa: E402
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
# SD UI modules: id (build/ui_mods/<id>.7CM) -> 8.3 uppercase SD file name.
MOD_SOURCES = {
    "LUTSEL.7CM": ROOT / "build" / "ui_mods" / "lutsel.7CM",
    "LUTMGR.7CM": ROOT / "build" / "ui_mods" / "lutmgr.7CM",
    "LCDCAL.7CM": ROOT / "build" / "ui_mods" / "lcd_cal.7CM",
    "PHONELINK.7CM": ROOT / "build" / "ui_mods" / "phonelink.7CM",
    "SHELL.7CM": ROOT / "build" / "ui_mods" / "wifi_shell_lite.7CM",
}
MODS_REL_DIR = Path("sd") / "7CM" / "MODS"
WEB_SOURCES = {
    "INDEX.HTM": ROOT / "src" / "mods" / "lutmgr" / "web" / "index.html",
    "APP.JS": ROOT / "src" / "mods" / "lutmgr" / "web" / "app.js",
    "STYLE.CSS": ROOT / "src" / "mods" / "lutmgr" / "web" / "style.css",
}
WEB_REL_DIR = Path("sd") / "7CM" / "WEB"
BOOT_MANIFEST = ROOT / "src" / "zvc_boot" / "build" / "boot_manifest.json"

# Manifest entries for the SD tree (relative posix paths from prebuilt/).
SD_MANIFEST_FILES = (
    (SD_REL_DIR / "zvc_fl4.ko").as_posix(),
    (SD_REL_DIR / BUNDLE).as_posix(),
    *((MODS_REL_DIR / name).as_posix() for name in MOD_SOURCES),
    *((WEB_REL_DIR / name).as_posix() for name in WEB_SOURCES),
)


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


def _record(data):
    return {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}


def manifest_for(payloads, sd_files=None):
    manifest = {
        "files": {name: _record(data) for name, data in payloads.items()},
    }
    if sd_files:
        manifest["sd_files"] = {
            rel: _record(data) for rel, data in sd_files.items()
        }
    return manifest


def write_manifest(out, manifest):
    (out / "manifest.json").write_text(
        json.dumps(manifest, indent=2) + "\n", encoding="utf-8"
    )


def check_sd_bundle(data, label):
    try:
        _, digest = hot_import.check_bundle(data)
    except hot_import.HotImportError as exc:
        raise SystemExit(f"{label}: {exc}")
    return digest


def check_ui_modules(sd_files):
    for name in MOD_SOURCES:
        rel = (MODS_REL_DIR / name).as_posix()
        data = sd_files[rel]
        if len(data) < 48 or not data.startswith(MOD_MAGIC):
            raise SystemExit(f"{rel}: not a valid .7CM module container")


def refresh(out):
    """Recompute manifest.json from the files already in *out*, without rebuilding."""
    order = tuple(SOURCES)  # same key order as the normal assembly below
    missing = [str(out / name) for name in order if not (out / name).is_file()]
    missing += [str(out / rel) for rel in SD_MANIFEST_FILES
                if not (out / rel).is_file()]
    if missing:
        raise SystemExit("missing prebuilt files:\n  " + "\n  ".join(missing))
    payloads = {name: (out / name).read_bytes() for name in order}
    sd_files = {rel: (out / rel).read_bytes() for rel in SD_MANIFEST_FILES}
    sd_bundle_rel = (SD_REL_DIR / BUNDLE).as_posix()
    digest = check_sd_bundle(sd_files[sd_bundle_rel], sd_bundle_rel)
    check_ui_modules(sd_files)
    check_boot(payloads)
    manifest = manifest_for(payloads, sd_files)
    path = out / "manifest.json"
    write_manifest(out, manifest)
    print(f"{BUNDLE} md5: {hashlib.md5(sd_files[sd_bundle_rel]).hexdigest()}  "
          f"({len(sd_files[sd_bundle_rel])} B, catalog CRC32 {digest:08x})  "
          f"[SD {SD_REL_DIR / BUNDLE}]")
    print(f"  {path} ({len(payloads)} payload files, {len(sd_files)} SD files)")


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
                                *MOD_SOURCES.values(), *WEB_SOURCES.values(),
                                args.bundle) if not s.is_file()]
    if missing:
        raise SystemExit("missing build outputs:\n  " + "\n  ".join(missing))

    payloads = {}
    for name, source in SOURCES.items():
        payloads[name] = source.read_bytes()

    bundle = args.bundle.read_bytes()
    digest = check_sd_bundle(bundle, str(args.bundle))
    check_boot(payloads)

    args.out.mkdir(parents=True, exist_ok=True)
    for name, data in payloads.items():
        (args.out / name).write_bytes(data)

    sd_files = {}
    sd_dir = args.out / SD_REL_DIR
    sd_dir.mkdir(parents=True, exist_ok=True)
    for name, source in SD_SOURCES.items():
        data = source.read_bytes()
        (sd_dir / name).write_bytes(data)
        sd_files[(SD_REL_DIR / name).as_posix()] = data
        print(f"  {name:20s} {len(data):7d} B  {sd_dir / name}  (SD only)")
    (sd_dir / BUNDLE).write_bytes(bundle)
    sd_files[(SD_REL_DIR / BUNDLE).as_posix()] = bundle
    print(f"  {BUNDLE:20s} {len(bundle):7d} B  {sd_dir / BUNDLE}  "
          f"(SD only, CRC32 {digest:08x})")

    mods_dir = args.out / MODS_REL_DIR
    mods_dir.mkdir(parents=True, exist_ok=True)
    for name, source in MOD_SOURCES.items():
        data = source.read_bytes()
        if len(data) < 48 or not data.startswith(MOD_MAGIC):
            raise SystemExit(f"{source}: not a valid .7CM module container")
        (mods_dir / name).write_bytes(data)
        sd_files[(MODS_REL_DIR / name).as_posix()] = data
        print(f"  {name:20s} {len(data):7d} B  {mods_dir / name}  (SD MODS)")

    web_dir = args.out / WEB_REL_DIR
    web_dir.mkdir(parents=True, exist_ok=True)
    for name, source in WEB_SOURCES.items():
        data = source.read_bytes()
        (web_dir / name).write_bytes(data)
        sd_files[(WEB_REL_DIR / name).as_posix()] = data
        print(f"  {name:20s} {len(data):7d} B  {web_dir / name}  (SD WEB)")

    manifest = manifest_for(payloads, sd_files)
    write_manifest(args.out, manifest)

    for name in FILES:
        print(f"  {name:20s} {len(payloads[name]):7d} B  {args.out / name}")
    print(f"  {'manifest.json':20s} {len(FILES)} payload files, "
          f"{len(SD_MANIFEST_FILES)} SD files")


if __name__ == "__main__":
    main()
