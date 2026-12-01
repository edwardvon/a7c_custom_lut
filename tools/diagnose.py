#!/usr/bin/env python3
"""Collect read-only diagnostic status for A7C Custom LUT."""
import json
from pathlib import Path
import sys

from camera_install import (
    CameraError, DEVICE_DIR, DISABLED, FILES, LOCK, PRELOAD, UnknownResult,
    camera_for, parser,
)


def _safe_shell(camera, command):
    try:
        return {"ok": True, "output": camera.shell(command)}
    except (CameraError, UnknownResult) as exc:
        return {"ok": False, "error": str(exc)}


def collect_diagnostics(camera):
    modules = _safe_shell(camera, "cat /proc/modules")
    if modules.get("ok"):
        zvc_lines = [line for line in modules["output"].splitlines() if "zvc" in line]
        lsmod_zvc = {"ok": True, "loaded": bool(zvc_lines), "output": "\n".join(zvc_lines)}
    else:
        lsmod_zvc = modules

    report = {
        "version_txt": _safe_shell(camera, "cat /version.txt"),
        "preload": _safe_shell(camera, f"cat {PRELOAD}"),
        "device_dir": _safe_shell(camera, f"ls -la {DEVICE_DIR}"),
        "md5": {},
        "flags": {
            "disabled": _safe_shell(camera, f"ls -la {DISABLED}"),
            "maintenance_lock": _safe_shell(camera, f"ls -ld {LOCK}"),
            "boot_guard": _safe_shell(camera, f"ls -la {DEVICE_DIR}/boot.guard"),
        },
        "lsmod_zvc": lsmod_zvc,
        "boot_log": _safe_shell(camera, "cat /tmp/zvc_boot.log"),
        # E01：确认真值落盘且原子临时文件已清理。A7C 的 busybox 没有 od，
        # 用 xxd -p 输出连续十六进制（实测 2026-12-01：od/hexdump 均 applet not found）。
        "zvc_cfg": {
            "ls": _safe_shell(camera, f"ls -la {DEVICE_DIR}/zvc.cfg {DEVICE_DIR}/zvc.cfg.new"),
            "hex": _safe_shell(camera, f"busybox xxd -p {DEVICE_DIR}/zvc.cfg"),
        },
    }
    for name in (*FILES, "zvc.cfg"):
        path = f"{DEVICE_DIR}/{name}"
        report["md5"][name] = _safe_shell(camera, f"busybox md5sum {path}")
    return report


def main():
    p = parser(__doc__)
    p.add_argument("--output", type=Path, help="Optional JSON file path to save the diagnostic report")
    args = p.parse_args()
    try:
        report = collect_diagnostics(camera_for(args))
    except (CameraError, UnknownResult, OSError, ValueError) as exc:
        p.exit(1, f"{exc}\n")
    text = json.dumps(report, ensure_ascii=False, indent=2) + "\n"
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(text, encoding="utf-8")
        print(f"Diagnostics saved to {args.output}")
    else:
        sys.stdout.write(text)


if __name__ == "__main__":
    main()
