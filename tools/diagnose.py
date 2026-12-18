#!/usr/bin/env python3
"""A7C Custom LUT 只读诊断（不写设备）。

汇总安装清单、preload、启动日志与 M2/M3 状态（packs/、活动包、微调与包选择
记忆、Wi-Fi 暂存目录、Wi-Fi agent 是否仍在 preload 中），并给出 [OK]/[WARN]
摘要。默认输出人类可读报告；--json 输出完整 JSON；--output 保存 JSON。

例：
    python tools/diagnose.py --transport wifi --ip 192.168.23.209
    python tools/diagnose.py --transport wifi --ip 192.168.23.209 --json --output tmp/diag.json
"""
import argparse
import json
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))

import persist
from camera_install import (DEVICE_DIR, FILES, LUT_DATA_DIR,
                            add_transport_args, camera_for, cli_errors)

_safe_shell = persist._safe_shell

STATE_FILES = ("look.conf", "a7c.cfg", "last-sd-lut", "look_adj.bin", "pack_sel.bin")


def collect(camera):
    report = persist.collect_diagnostics(camera)
    m2 = {
        "packs": _safe_shell(camera, f"busybox ls -la {LUT_DATA_DIR}/packs"),
        "import": _safe_shell(camera, f"busybox ls -la {LUT_DATA_DIR}/import"),
        "look_conf": _safe_shell(camera, f"busybox cat {LUT_DATA_DIR}/look.conf"),
        "active_pack": _safe_shell(camera, f"busybox cat {LUT_DATA_DIR}/last-sd-lut"),
        "state": _safe_shell(
            camera,
            f"busybox ls -la " + " ".join(f"{LUT_DATA_DIR}/{name}" for name in STATE_FILES)),
        "state_md5": {
            name: _safe_shell(camera, f"busybox md5sum {LUT_DATA_DIR}/{name}")
            for name in STATE_FILES
        },
        "wifi_agent_dir": _safe_shell(camera, "busybox ls -la /setting/wifi_agent"),
    }
    report["m2"] = m2
    return report


def summarize(report):
    lines = []

    def add(ok, text):
        lines.append(f"[{'OK' if ok else 'WARN'}] {text}")

    def output(section):
        return (section or {}).get("output", "") if isinstance(section, dict) else ""

    preload = output(report.get("preload"))
    preload_lines = [line.strip() for line in preload.splitlines() if line.strip()]
    zvc_on = any("/setting/zvc/libzvc_preload.so" in line for line in preload_lines)
    add(zvc_on, f"preload 自启动行 {'存在' if zvc_on else '缺失'}：{preload_lines or '(空)'}")
    others = [line for line in preload_lines if "/setting/zvc/" not in line]
    if others:
        add(True, f"preload 其他条目保留：{others}")
    guard_ok = bool(output(report.get("flags", {}).get("boot_guard")))
    add(guard_ok, f"boot guard {'存在' if guard_ok else '缺失'}")
    disabled = output(report.get("flags", {}).get("disabled"))
    if disabled:
        add(False, "a7c.disable 存在：下次开机将旁路自定义 LUT")

    modules = output(report.get("lsmod_zvc"))
    add(bool(modules), f"zvc 模块：{modules.splitlines()[0] if modules else '未加载'}")

    md5_out = {name: output(report.get("md5", {}).get(name))
               for name in (*FILES, "a7c.cfg")}
    missing = [name for name, value in md5_out.items() if not value]
    add(not missing, f"载荷文件缺失：{missing or '无'}")

    m2 = report.get("m2", {})
    packs = [line for line in output(m2.get("packs")).splitlines() if ".bin" in line]
    add(bool(packs), f"LUT 数据目录 {LUT_DATA_DIR}/packs：{len(packs)} 个包")
    conf_ok = m2.get("look_conf", {}).get("ok") if isinstance(m2.get("look_conf"), dict) else True
    conf = output(m2.get("look_conf")).strip()
    if not conf_ok:
        add(False, "未找到 look.conf（LUTSEL 将回退 SD 单包 B:/7CM/LUTSEL/a7c_looks.bin）")
    elif conf:
        add(True, f"活动包指针 look.conf：{conf}")
    else:
        add(True, "look.conf 为空：显式原厂关闭（LUTSEL 不加载 FL4）")
    import_dir = output(m2.get("import"))
    add(True, f"Wi-Fi 暂存目录 import：{'有内容' if import_dir.strip() else '空/未创建'}")
    wifi_dir = output(m2.get("wifi_agent_dir"))
    add(True, f"Wi-Fi agent 目录：{'存在' if wifi_dir.strip() else '不存在'}")
    return "\n".join(lines)


def main(argv=None):
    p = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    add_transport_args(p)
    p.add_argument("--json", action="store_true", help="输出完整 JSON 而不是摘要")
    p.add_argument("--output", type=Path, help="把 JSON 报告保存到该文件")
    args = p.parse_args(argv)
    with cli_errors(p, hint="确认相机在线（Wi-Fi 7777 或 USB 服务模式）后重试。"):
        report = collect(camera_for(args))
    report["generated"] = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(
            json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        print(f"诊断报告已保存：{args.output}")
    if args.json:
        sys.stdout.write(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    else:
        print(summarize(report))


if __name__ == "__main__":
    main()
