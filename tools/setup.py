#!/usr/bin/env python3
"""Interactive one-click installer for A7C Custom LUT.

Defaults to the payloads in prebuilt/. Every action starts with a read-only
residue scan so a repeated install of the same generation is skipped and
leftovers are surfaced before anything is written.

    python tools/setup.py                    # interactive menu (choose USB / Wi-Fi first)
    python tools/setup.py --mode install     # persistent install
    python tools/setup.py --mode runtime     # activate for this boot only
    python tools/setup.py --mode check       # read-only report
    python tools/setup.py --mode cleanup     # purge everything

Persistent / runtime details live in persist.py and runtime.py.
"""
import argparse
import atexit
import os
from pathlib import Path
import sys
import time
import traceback

from camera_install import (
    CameraError, PRELOAD, PRELOAD_LINE, ROOT, UnknownResult, Progress,
    add_transport_args, camera_for, cleanup, cli_errors, close_log, log, open_log,
    read_payloads, release_of, result_banner, trace,
)
import persist
import runtime

# One shell round trip per scan: service-mode exec costs ~10 s each.
# Markers come first and text files are followed by a blank echo: /version.txt
# and /etc/ld.so.preload may lack a trailing newline.
SCAN = (
    "(echo @VER; cat /version.txt; echo; "
    "echo @ENTRIES; busybox ls -1A /setting/zvc; echo; "
    "echo @RELEASES; busybox ls -1A /setting/zvc/releases; echo; "
    "echo @PRELOAD; cat /etc/ld.so.preload; echo; "
    "echo @MODULE; grep '^zvc_fl4 ' /proc/modules; echo; "
    "echo @FLAGS; ls -d /setting/zvc/.maintenance-lock /setting/zvc/a7c_boot.guard "
    "/setting/zvc/a7c_boot.guard.new /setting/zvc/a7c.disable; echo; "
    "echo @TMP; ls -d /tmp/zvc_boot.log /tmp/zvc.boot.lock"
    ") 2>/dev/null; echo @END"
)
MARKERS = ("@VER", "@ENTRIES", "@RELEASES", "@PRELOAD", "@MODULE", "@FLAGS", "@TMP", "@END")


def resolved_transport(args):
    transport = getattr(args, "transport", "auto")
    if transport == "auto":
        return "wifi" if (getattr(args, "ip", "") or os.environ.get("CAM_IP")) else "svc"
    return transport


def scan_device(camera, batched):
    """Read version, /setting/zvc entries, preload, module and flags."""
    if batched:
        return _normalize(_split(camera.shell(SCAN)))
    sections = {
        "@VER": _lines(lambda: camera.cat("/version.txt")),
        "@ENTRIES": _lines(lambda: camera.shell("busybox ls -1A /setting/zvc 2>/dev/null || true")),
        "@RELEASES": _lines(lambda: camera.shell("busybox ls -1A /setting/zvc/releases 2>/dev/null || true")),
        "@PRELOAD": _lines(lambda: camera.shell("cat /etc/ld.so.preload 2>/dev/null || true")),
        "@MODULE": _lines(lambda: camera.shell("grep '^zvc_fl4 ' /proc/modules 2>/dev/null || true")),
        "@FLAGS": _lines(lambda: camera.shell(
            "ls -d /setting/zvc/.maintenance-lock /setting/zvc/a7c_boot.guard "
            "/setting/zvc/a7c_boot.guard.new /setting/zvc/a7c.disable 2>/dev/null || true")),
        "@TMP": _lines(lambda: camera.shell(
            "ls -d /tmp/zvc_boot.log /tmp/zvc.boot.lock 2>/dev/null || true")),
    }
    return _normalize(sections)


def _lines(read):
    try:
        return [line.strip() for line in read().splitlines() if line.strip()]
    except (CameraError, UnknownResult, ValueError):
        return []


def _split(text):
    sections, key = {}, None
    for raw in text.splitlines():
        line = raw.strip()
        if line in MARKERS:
            key = line
            sections.setdefault(key, [])
        elif key and line:
            sections[key].append(line)
    return sections


def _normalize(sections):
    return {
        "version": (sections.get("@VER") or [""])[0],
        "entries": sections.get("@ENTRIES", []),
        "releases": sections.get("@RELEASES", []),
        "preload": sections.get("@PRELOAD", []),
        "module": bool(sections.get("@MODULE")),
        "flags": [path.rsplit("/", 1)[-1] for path in sections.get("@FLAGS", [])],
        "tmp": sections.get("@TMP", []),
    }


def analyze(state, generation):
    auto_start = any(line.strip() == PRELOAD_LINE.decode() for line in state["preload"])
    leftovers = [
        entry for entry in state["entries"]
        if entry.startswith(("backup-", "stage-", ".install-")) or entry == ".maintenance-lock"
    ]
    return {
        "installed": bool(state["entries"]),
        "same_generation": bool(generation) and generation in state["releases"],
        "auto_start": auto_start,
        "module_loaded": state["module"],
        "leftovers": leftovers,
        "residue": (auto_start and not state["releases"]) or bool(leftovers),
        "runtime_residue": bool(state["tmp"]),
    }


def report(state, found):
    log(f"/version.txt = {state['version'] or '(读不到)'}")
    log(f"/setting/zvc 条目: {', '.join(state['entries']) or '(无)'}")
    log(f"releases: {', '.join(state['releases']) or '(无)'}")
    log("preload zvc 行: " + ("存在（开机自动启动）" if found["auto_start"] else "不存在（手动/未安装）"))
    if found["module_loaded"]:
        log("zvc_fl4: 当前已加载（运行期状态，重启即消失）")
    if state["flags"]:
        log(f"控制文件: {', '.join(state['flags'])}")
    if found["runtime_residue"]:
        log(f"/tmp 运行残留: {', '.join(state['tmp'])}")
    if found["residue"]:
        log("[!] 发现安装残留：preload 指向的库可能已删除，或存在备份/临时目录。建议先执行“一键清理”。")
    if ".maintenance-lock" in state["entries"]:
        log("[!] .maintenance-lock 仍在：上一次安装可能中断，确认没有其他维护进程后再操作。")


RISK_INSTALL = """
风险提示（持久化安装）：
  * 会写入相机 /setting 分区与 /etc/ld.so.preload，属于持久化改动；
  * 安装前会删除 /setting/zvc 下的旧代际、备份与临时目录（保留 zvc.cfg 与 a7c_looks.bin）；
  * 中途失败会尝试回滚，但请保持 USB/Wi-Fi 连接稳定，不要断电；
  * 安装完成后需手动关机再开机生效，不要用 busybox reboot。
""".strip()

RISK_RUNTIME = """
风险提示（测试安装--拔电池恢复）：
  * 不写 preload，仅对当前这次开机生效，重启后恢复原厂 UI；
  * 仍会把 release 文件写入 /setting/zvc（--skip-preload），属于持久化写入；
  * 激活会清掉 a7c.disable、启动守卫等标记；
  * 若 preload 已有 zvc 行，请改用持久化安装或先执行清理。
""".strip()

RISK_CLEANUP = """
风险提示（一键清理）：
  * 会删除 /setting/zvc 整个目录（含 install.json、zvc.cfg、a7c_looks.bin 与全部备份）；
  * 会移除 /etc/ld.so.preload 中的 zvc 行，并删除 /tmp 下的运行日志；
  * 清理不可撤销，需要重新安装才能恢复自定义 LUT；
  * 清理后请关机再开机回到原厂状态。
""".strip()

CHANNEL_MENU = """
请选择与相机的连接通道：
  1) USB 服务模式（默认；每次命令约 10 s，画面会在相册/服务态之间切换）
  2) Wi-Fi（TCP 7777；要求相机已联网且 agent 正在运行）
  q) 退出
"""


def choose_transport(args):
    """Interactive channel picker; sets args.transport / args.ip in place."""
    current = getattr(args, "ip", "") or os.environ.get("CAM_IP", "")
    print(CHANNEL_MENU)
    if current:
        print(f"检测到已有 IP：{current}（选 2 后可直接回车使用）")
    while True:
        try:
            answer = input("请选择 [1-2/q]: ").strip().lower()
        except EOFError:
            return None
        if answer == "q":
            return None
        if answer in ("", "1"):
            args.transport = "svc"
            print("已选择 USB 服务模式；USB 线连接好后继续。", flush=True)
            return "svc"
        if answer == "2":
            default = current or getattr(args, "ip", "")
            try:
                ip = input(f"相机 IP{'（默认 ' + default + '）' if default else ''}: ").strip()
            except EOFError:
                return None
            ip = ip or default
            if not ip:
                print("Wi-Fi 通道需要相机 IP；也可以用 --ip 或环境变量 CAM_IP 预先提供。")
                continue
            args.transport = "wifi"
            args.ip = ip
            print(f"已选择 Wi-Fi：{ip}:{getattr(args, 'port', 7777)}", flush=True)
            return "wifi"
        print("无效选项，请输入 1、2 或 q。")


MENU = """
请选择操作：
  1) 完整安装（持久化，默认，使用 prebuilt/）
  2) 测试安装--拔电池恢复
  3) 只读体检（不写入相机）
  4) 一键清理（删除安装与残留）
  5) 切换连接通道（USB / Wi-Fi）
  q) 退出
"""


def confirm(args, risk):
    print()
    print(risk)
    print()
    if args.yes:
        log("--yes：跳过人工确认")
        return True
    print("输入 yes 继续，其它任意输入取消：", flush=True)
    try:
        answer = input("> ").strip()
    except EOFError:
        return False
    if answer.lower() != "yes":
        log("已取消，未做任何改动。")
        return False
    return True


def choose_mode():
    print(MENU)
    choices = {"1": "install", "2": "runtime", "3": "check", "4": "cleanup",
               "5": "channel", "q": None}
    while True:
        try:
            answer = input("请选择 [1-5/q]: ").strip().lower()
        except EOFError:
            return None
        if answer in choices:
            return choices[answer]
        print("无效选项，请输入 1、2、3、4、5 或 q。")


def install_flow(camera, args, payloads, found, runtime_only):
    local = release_of(payloads)
    total = sum(len(data) for data in payloads.values())
    log(f"构建包代际 {local}，{len(payloads)} 个文件共 {total} 字节")

    if runtime_only:
        if found["auto_start"]:
            log("[x] preload 已含 zvc 行：测试安装会变成开机自启动。请先“一键清理”或改选完整安装。")
            return 1
        if not confirm(args, RISK_RUNTIME):
            return 0
        progress = Progress((*persist.DEFAULT_STEPS, "为当前这次开机激活"))
        persist.install(camera, payloads, args.replace_bundle, skip_preload=True,
                        progress=progress)
        progress.step("为当前这次开机激活", hint="仅对本次开机生效，不写 preload")
        runtime.run(camera)
        progress.done()
        result_banner("激活完成（运行期 / 仅本次开机）", (
            "自定义 LUT 菜单现在已生效，无需重启，也不需要关机。",
            "本次开机有效；关机或重启后自动恢复原厂 UI。",
            "如需长期使用，请重新运行并选择“完整安装（持久化）”。",
        ))
        return 0

    if found["same_generation"] and found["auto_start"] and not args.reinstall:
        log("设备已是相同代际且开机自启动，跳过安装。需要强制重写请加 --reinstall。")
        return 0
    if found["installed"] and not found["same_generation"]:
        log("[!] 设备上是不同代际的安装，本次会替换为本地构建包。")
    if found["residue"]:
        log("[!] 检测到安装残留，安装过程会顺带清掉旧条目与失效 preload 行。")
    if resolved_transport(args) != "wifi":
        log("[!] USB 服务模式：载荷用批量 FileControl 一次会话上传到 /tmp，但备份旧文件、"
            "目录清理与同步仍要多次终端往返（每次约 10 s），安装期间相机会反复在相册/服务态"
            "之间切换；有 Wi-Fi 通道时可在启动时改选 Wi-Fi（或加 --ip / 设置 CAM_IP）。")
    if not confirm(args, RISK_INSTALL):
        return 0

    log("写入 release 与 /etc/ld.so.preload（持久化）")
    status = persist.install(camera, payloads, args.replace_bundle, skip_preload=False,
                             progress=Progress(persist.DEFAULT_STEPS))
    if status == "unchanged":
        result_banner("无需改动：相机上已是目标版本（持久化）", (
            "文件与安装清单一致，本次没有写入任何内容。",
            "开机自启动已处于启用状态。",
        ))
    else:
        result_banner("安装完成（持久化 / 开机自启动）", (
            "已写入 /setting/zvc，并把插件加入 /etc/ld.so.preload。",
            "下一步：结束服务会话、断开 USB，然后手动关机再开机。",
            "开机后自定义 LUT 菜单自动生效（不要用 busybox reboot）。",
        ))
    return 0


def check_flow(camera, args, state):
    log("只读体检：不会写入相机")
    failures = []
    # Reuse the version already read by the scan: one svc round trip saved.
    persist.check_version(camera, args.expect_version, failures, version=state["version"])
    if failures:
        log("体检未通过。")
        return 1
    log("体检通过。")
    return 0


def cleanup_flow(camera, args, state, found):
    if not found["installed"] and not found["auto_start"] and not found["runtime_residue"]:
        log("扫描未发现 /setting/zvc、preload zvc 行或 /tmp 运行残留，无需清理。")
        return 0
    log("预览待删除内容（只读，尚未改动设备）")
    preview = cleanup(camera, dry_run=True)
    manifest = preview["manifest"]
    if manifest:
        log(f"安装清单: schema={manifest.get('schema')} generation={manifest.get('generation')} "
            f"created={manifest.get('created')}")
    elif found["installed"]:
        log("未找到可用安装清单；/setting/zvc 下的全部条目都会被当作残留。")
    if preview["removed"]:
        for path in preview["removed"]:
            note = ""
            if "/backup-" in path:
                note = "  （旧文件备份，仅供回滚，可安全删除）"
            elif "/stage-" in path or "/.install-" in path:
                note = "  （中断安装残留）"
            log(f"  将删除 {path}{note}")
    else:
        log("  /setting/zvc 下没有可删除条目。")
    log(f"  将移除 {PRELOAD} 中的 zvc 行: {'是' if preview['preload'] else '否'}")
    if state["tmp"]:
        log(f"  将删除 /tmp 运行残留: {', '.join(state['tmp'])}")
    if not preview["removed"] and not preview["preload"]:
        log("没有需要清理的内容。")
        return 0
    if not confirm(args, RISK_CLEANUP):
        return 0
    log("开始清理")
    persist.disable(camera, purge=True)
    log("清理完成：关机再开机后回到原厂状态。")
    return 0


def build_parser():
    p = argparse.ArgumentParser(description=__doc__,
                                formatter_class=argparse.RawDescriptionHelpFormatter)
    add_transport_args(p)
    p.add_argument("--mode", choices=("menu", "install", "runtime", "check", "cleanup"),
                   default="menu", help="skip the menu and run one action")
    p.add_argument("--payload-dir", type=Path, default=ROOT / "prebuilt",
                   help="payload directory with manifest.json (default: prebuilt/)")
    p.add_argument("--reinstall", action="store_true",
                   help="rewrite the payloads even when the same generation is installed")
    p.add_argument("--replace-bundle", action="store_true",
                   help="overwrite the resident a7c_looks.bin with the bundled copy")
    p.add_argument("--yes", action="store_true", help="skip the typed confirmation")
    return p


def main(argv=None):
    p = build_parser()
    args = p.parse_args(argv)
    open_log(ROOT / "tmp" / f"setup-{time.strftime('%Y%m%d-%H%M%S')}.log")
    atexit.register(close_log)
    interactive = args.mode == "menu"
    if interactive and not sys.stdin.isatty():
        p.exit(2, "menu needs an interactive terminal; use --mode install|runtime|check|cleanup\n")
    if interactive and choose_transport(args) is None:
        log("退出。")
        return 0
    mode = args.mode
    payloads = None

    def load_payloads():
        nonlocal payloads
        if payloads is None:
            try:
                payloads = read_payloads(args.payload_dir)
            except (OSError, ValueError, KeyError) as exc:
                raise ValueError(
                    f"cannot load payloads from {args.payload_dir}: {exc} "
                    "(rebuild with python tools/build_all.py --prebuilt)"
                ) from exc
        return payloads

    with cli_errors(p, "先运行 python tools/persist.py status 保存现场，再重试。"):
        while True:
            if interactive:
                mode = choose_mode()
                if mode is None:
                    log("退出。")
                    return 0
                if mode == "channel":
                    if choose_transport(args) is None:
                        log("退出。")
                        return 0
                    continue

            transport = resolved_transport(args)
            log(f"通道: {transport}；开始只读扫描（不写入相机）")
            try:
                data = load_payloads() if mode in ("install", "runtime") else None
                camera = camera_for(args)
                state = scan_device(camera, batched=transport != "jiritsu")
                found = analyze(state, release_of(data) if data else "")
                report(state, found)
                if mode == "check":
                    code = check_flow(camera, args, state)
                elif mode == "cleanup":
                    code = cleanup_flow(camera, args, state, found)
                else:
                    code = install_flow(camera, args, data, found,
                                        runtime_only=(mode == "runtime"))
            except (CameraError, UnknownResult, ValueError, OSError, KeyError) as exc:
                if not interactive:
                    raise
                trace("".join(traceback.format_exception(type(exc), exc, exc.__traceback__)))
                log(f"[x] 操作失败: {exc}", error=True)
                if mode in ("install", "runtime") and getattr(exc, "rolled_back", False):
                    log("回滚已完成，相机保持安装前状态；不会自动重试。", error=True)
                    try:
                        answer = input("输入 r 重试本次安装，其它键返回菜单: ").strip().lower()
                    except EOFError:
                        answer = ""
                    if answer == "r":
                        log("按你的确认重试本次安装。")
                        continue
                log("返回菜单；输入 q 退出。")
                continue

            if not interactive:
                return code
            log(f"操作结束（返回码 {code}）；返回菜单，输入 q 退出。")


if __name__ == "__main__":
    sys.exit(main())
