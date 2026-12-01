#!/usr/bin/env python3
"""Remove an installed A7C Custom LUT and every file it left behind.

The install manifest (/setting/zvc/install.json) is used as the checklist;
without a usable manifest every entry under /setting/zvc is removed. The
preload line is dropped from /etc/ld.so.preload as well. Use --dry-run first
when the camera is still healthy.
"""
from camera_install import (
    CameraError, PRELOAD, UnknownResult, camera_for, cleanup, parser,
)


def main():
    p = parser(__doc__)
    p.add_argument("--dry-run", action="store_true", help="List what would be removed and change nothing")
    args = p.parse_args()
    try:
        camera = camera_for(args)
        camera.check()
        report = cleanup(camera, args.dry_run)
    except (UnknownResult, CameraError, OSError, ValueError) as exc:
        p.exit(1, f"{exc}\n")

    verb = "Would remove" if args.dry_run else "Removed"
    manifest = report["manifest"]
    if manifest is None:
        print("No usable install manifest; treating every entry under the device directory as residue.")
    else:
        print(f"Manifest {manifest.get('schema')} generation {manifest.get('generation')}")
    for path in report["removed"]:
        print(f"{verb} {path}")
    if report["preload"]:
        print(f"{verb} the zvc line from {PRELOAD}")
    if not report["removed"] and not report["preload"]:
        print("Nothing to clean.")
    elif not args.dry_run:
        print("Custom LUT removed; reboot to return to the factory UI.")


if __name__ == "__main__":
    main()
