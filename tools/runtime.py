#!/usr/bin/env python3
"""Runtime-only flow: activate / recon / import.

activate  clear stale flags and run the installed boot loader once for the
          current boot. The install must come from ``persist.py install
          --skip-preload`` so nothing starts on its own after a reboot.
recon     same boot loader with --recon: verify pid, view base and gates
          without injecting anything.
import    push a ZVLOOK01 bundle plus the freestanding load_looks loader to
          /tmp and commit it to the resident module (Wi-Fi / JIRITSU / svc).
          Nothing outside /tmp is written; one import per cold boot.

Persistent changes live in persist.py.
"""
import argparse
from pathlib import Path

from camera_install import (
    CameraError, DEVICE_DIR, DISABLED, GUARD, GUARD_TMP, PRELOAD, PRELOAD_LINE,
    add_transport_args, camera_for, cli_errors, maintenance_lock,
    preload_has_line, read_manifest,
)
import hot_import

BOOT = f"{DEVICE_DIR}/zvc_boot.elf"
LOG = "/tmp/zvc_boot.log"


def clear_flag(camera, path, label):
    if camera.digest(path) is not None:
        camera.remove(path)
        print(f"Cleared stale {label} {path}")


def check_install(camera):
    if camera.shell("grep -q '^zvc_fl4 ' /proc/modules && echo loaded || echo fresh") == "loaded":
        raise CameraError(
            "zvc_fl4 已在本次开机加载，补丁位点不再是原厂字节，无法重复激活；"
            "请手动关机再开机（不要用 busybox reboot），然后重新执行运行期激活。"
        )
    if preload_has_line(camera):
        raise CameraError(
            f"{PRELOAD} still contains {PRELOAD_LINE.decode()}; the plugin would auto-start "
            "on boot. Run persist.py uninstall --remove-preload first."
        )
    if camera.shell(f"if [ -x {BOOT} ]; then echo ok; else echo missing; fi") != "ok":
        raise CameraError(f"{BOOT} is missing; run persist.py install --skip-preload first")
    manifest = read_manifest(camera)
    files = (manifest or {}).get("files")
    recorded = files.get(BOOT) if isinstance(files, dict) else None
    expected = recorded.get("md5") if isinstance(recorded, dict) else None
    if expected and camera.digest(BOOT) != expected:
        raise CameraError(
            f"{BOOT} does not match the install manifest; "
            "reinstall with persist.py install --skip-preload"
        )


def run(camera, recon=False):
    camera.check()
    check_install(camera)
    if not recon:
        clear_flag(camera, DISABLED, "disable flag")
        clear_flag(camera, GUARD, "boot guard")
        clear_flag(camera, GUARD_TMP, "temporary boot guard")

    command = f"{BOOT} --recon" if recon else BOOT
    with maintenance_lock(camera):
        camera.shell(f": > {LOG}")
        error = None
        try:
            output = camera.shell(command)
        except CameraError as exc:
            error = exc
            output = ""
        log = camera.shell(f"if [ -f {LOG} ]; then cat {LOG}; fi")

    if output:
        print(output)
    if log:
        print(log)
    if error is not None:
        raise error

    marker = "read-only checks passed" if recon else "release active"
    if marker not in log:
        raise CameraError("boot loader did not report success; see the log above")
    if recon:
        print("Recon complete; nothing was injected.")
    else:
        print("Activation finished for this boot; reboot restores the factory UI.")


def cmd_activate(args):
    run(camera_for(args), recon=False)


def cmd_recon(args):
    run(camera_for(args), recon=True)


def cmd_import(args):
    try:
        hot_import.import_bundle(args)
    except (hot_import.HotImportError, CameraError, OSError) as exc:
        args.parser.exit(1, f"error: {exc}\n")


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__)
    subs = p.add_subparsers(dest="command", required=True)

    sp = subs.add_parser("activate", help="Activate the installed release for the current boot")
    add_transport_args(sp)
    sp.set_defaults(func=cmd_activate, parser=sp,
                    hint=f"Check {LOG} and the UI before retrying.")

    sp = subs.add_parser("recon", help="Run the boot loader in read-only check mode")
    add_transport_args(sp)
    sp.set_defaults(func=cmd_recon, parser=sp,
                    hint=f"Check {LOG} before retrying.")

    sp = subs.add_parser("import", help="Hot-import a ZVLOOK01 looks bundle")
    sp.add_argument("bundle", type=Path, help="local ZVLOOK01 .bin to import")
    sp.add_argument(
        "--transport", choices=("auto", "wifi", "jiritsu", "svc"), default="auto",
        help="host channel: wifi = TCP 7777 agent, svc = USB service-mode terminal, "
             "jiritsu = USB file mailbox (local dev only), auto = wifi if an IP is set else svc",
    )
    sp.add_argument("--ip", default="", help="camera IP for Wi-Fi (or CAM_IP)")
    sp.add_argument("--port", type=int, default=7777)
    sp.add_argument("--timeout", type=float, default=30.0, help="socket timeout in seconds")
    sp.add_argument("--jiritsu-root", type=Path, default=hot_import.ROOT.parent,
                    help="directory containing the a7c_jiritsu package (default: project parent)")
    sp.add_argument("--pmca-script", type=Path,
                    default=hot_import.ROOT.parent / "Sony-PMCA-RE-master" / "pmca_control.py",
                    help="pmca_control.py used by --transport svc (default: project parent)")
    sp.add_argument("--loader", type=Path,
                    default=hot_import.ROOT / "src" / "fl4_kmod" / "build" / "load_looks.elf",
                    help="freestanding loader pushed to the camera")
    sp.add_argument("--keep", action="store_true", help="leave both /tmp files on the camera")
    sp.set_defaults(func=cmd_import, parser=sp, hint="")

    args = p.parse_args(argv)
    with cli_errors(args.parser, args.hint):
        args.func(args)


if __name__ == "__main__":
    main()
