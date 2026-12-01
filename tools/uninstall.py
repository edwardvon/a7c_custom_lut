#!/usr/bin/env python3
"""Disable Custom LUT; optionally remove its preload entry or purge /setting/zvc."""
from secrets import token_hex

from camera_install import (
    CameraError, DEVICE_DIR, DISABLED, PRELOAD, PRELOAD_LINE, UnknownResult,
    camera_for, cleanup, maintenance_lock, md5, parser, remove_preload_entry,
)


def disable(camera, remove_preload=False, purge=False):
    camera.check()
    if purge:
        report = cleanup(camera)
        for path in report["removed"]:
            print(f"Removed {path}", flush=True)
        if report["preload"]:
            print(f"Removed {PRELOAD_LINE.decode()} from {PRELOAD}", flush=True)
        if report["manifest"] is None and not report["removed"]:
            print("Nothing to clean.")
        print("Custom LUT removed; reboot to return to the factory UI.")
        return
    if camera.shell(f"if [ -d {DEVICE_DIR} ]; then echo yes; else echo no; fi") == "no":
        raise CameraError(f"{DEVICE_DIR} does not exist; Custom LUT is not installed")
    with maintenance_lock(camera):
        disable_locked(camera, remove_preload)
    print("Custom LUT disabled for the next startup. Camera files and settings preserved.")


def disable_locked(camera, remove_preload):
    original = camera.digest(DISABLED)
    if original is None:
        camera.shell(f"(set -C; : > {DISABLED})")
    camera.verify(DISABLED, original if original is not None else md5(b""))
    camera.shell("sync")
    if remove_preload:
        remove_preload_entry(camera, backup=f"{DEVICE_DIR}/preload-{token_hex(4)}.bak")


def main():
    p = parser(__doc__)
    p.add_argument("--remove-preload", action="store_true", help="Also remove the plugin's preload entry")
    p.add_argument("--purge", action="store_true", help="Remove /setting/zvc entirely (implies --remove-preload)")
    args = p.parse_args()
    try:
        disable(camera_for(args), args.remove_preload, args.purge)
    except (UnknownResult, CameraError, OSError, ValueError) as exc:
        p.exit(1, f"{exc}\n")


if __name__ == "__main__":
    main()
