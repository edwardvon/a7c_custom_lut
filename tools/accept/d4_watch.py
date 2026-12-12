#!/usr/bin/env python3
"""D4：30 分钟取景/连拍稳定性监视。

每隔 `--interval` 秒通过 Wi-Fi agent 读一次相机状态：可达性、uptime、
`zvc_fl4` 是否仍在 `/proc/modules`、DCIM 中 JPEG 数量、内核错误计数。
不写入相机，只读。

用法：
  python tools/accept/d4_watch.py --ip 192.168.157.209 --minutes 30
  （另开一台终端，按清单完成 30 分钟取景与 20 张连拍）
"""
from __future__ import annotations

import argparse
import csv
import datetime as dt
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_CAM = ROOT.parent / "a7c_wifi_agent" / "cam.py"

CMD = (
    "cat /proc/uptime; "
    "busybox grep zvc_fl4 /proc/modules; "
    "busybox find /DCIM -iname '*.JPG' 2>/dev/null | busybox wc -l; "
    "busybox dmesg | busybox tail -1; "
    "busybox dmesg | busybox grep -Eic 'oops|panic|bug:|segfault'"
)


def run_remote(cam: Path, ip: str, port: int, timeout: int) -> str | None:
    try:
        p = subprocess.run(
            [sys.executable, str(cam), "--ip", ip, "--port", str(port),
             "--timeout", str(timeout), "run", CMD],
            capture_output=True, text=True, timeout=timeout + 5,
        )
    except subprocess.TimeoutExpired:
        return None
    return p.stdout if p.returncode == 0 else None


def parse(out: str) -> dict:
    lines = [ln.strip() for ln in out.splitlines() if ln.strip()]
    rec = dict(uptime=None, module=None, shots=None, errors=None, dmesg="")
    try:
        rec["uptime"] = float(lines[0].split()[0])
    except (IndexError, ValueError):
        pass
    for ln in lines[1:]:
        if ln.startswith("zvc_fl4"):
            parts = ln.split()
            rec["module"] = parts[1] if len(parts) > 1 else "?"
        elif ln.isdigit():
            if rec["shots"] is None:
                rec["shots"] = int(ln)
            else:
                rec["errors"] = int(ln)
        elif "zvc_fl4" in ln or "error" in ln.lower() or "panic" in ln.lower():
            rec["dmesg"] = ln
    return rec


def main() -> int:
    ap = argparse.ArgumentParser(description="D4：相机稳定性只读监视")
    ap.add_argument("--ip", required=True)
    ap.add_argument("--port", type=int, default=7777)
    ap.add_argument("--minutes", type=float, default=30)
    ap.add_argument("--interval", type=float, default=30)
    ap.add_argument("--timeout", type=int, default=15)
    ap.add_argument("--cam", type=Path, default=DEFAULT_CAM)
    ap.add_argument("--log", type=Path, default=ROOT / "tmp" / "accept" / "D4" / "watch.csv")
    args = ap.parse_args()

    args.log.parent.mkdir(parents=True, exist_ok=True)
    end = time.time() + args.minutes * 60
    fails = 0
    records = []
    print(f"监视 {args.ip}，{args.minutes:g} 分钟，每 {args.interval:g} s 一次；日志 {args.log}")

    while time.time() < end:
        ts = dt.datetime.now().strftime("%H:%M:%S")
        out = run_remote(args.cam, args.ip, args.port, args.timeout)
        if out is None:
            fails += 1
            records.append(dict(time=ts, ok=0, uptime="", module="", shots="",
                                errors="", dmesg="unreachable"))
            print(f"[{ts}] 不可达（连续 {fails} 次）")
            if fails >= 3:
                print("连续 3 次不可达，请检查相机/网络；退出。", file=sys.stderr)
                break
        else:
            fails = 0
            r = parse(out)
            records.append(dict(time=ts, ok=1, uptime=r["uptime"], module=r["module"],
                                shots=r["shots"], errors=r["errors"], dmesg=r["dmesg"]))
            print(f"[{ts}] uptime={r['uptime']} module={r['module']} "
                  f"shots={r['shots']} errors={r['errors']}")
        time.sleep(max(1.0, args.interval))

    with args.log.open("w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=["time", "ok", "uptime", "module", "shots",
                                          "errors", "dmesg"])
        w.writeheader()
        w.writerows(records)

    ok = [r for r in records if r["ok"]]
    lost = [r for r in records if not r["ok"]]
    shots = [r["shots"] for r in ok if isinstance(r["shots"], int)]
    print(f"\n采样 {len(records)} 次，不可达 {len(lost)} 次；"
          f"JPEG {shots[0] if shots else '?'} → {shots[-1] if shots else '?'} "
          f"（Δ{shots[-1] - shots[0] if len(shots) > 1 else 0}）")
    return 0 if lost == [] and records else 1


if __name__ == "__main__":
    raise SystemExit(main())
