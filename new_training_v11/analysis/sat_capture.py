# -*- coding: utf-8 -*-
"""sat_capture.py — 饱和输入靶探针拍摄驱动（PC Remote 后台快门 + Wi-Fi fl4_ctl）。

流程（对应 docs/14 §6.13）：
  1. 读取相机 /tmp/sat_fl4_ctl.elf 状态，确认 8 条探针已导入；
  2. sel 0 基线 x2 -> sel 1..8 各 x2 -> 收尾 sel 0 并确认；
  3. 每帧触发 Imaging Edge Remote 后台快门，等到完整 JPG 落盘后按标签重命名到
     tmp/grid_model_audit/sat_probe/shots/，并写 manifest.json。
"""
import glob
import json
import os
import shutil
import sys
import time

import numpy as np
from PIL import Image

ROOT = r"e:\coding\sony\a7c_custom_lut"
sys.path.insert(0, os.path.join(ROOT, "tools"))
sys.path.insert(0, r"e:\coding\sony\pcremote")
import hot_import as H  # noqa: E402
import remote_shoot as R  # noqa: E402

CAM_IP = "192.168.157.209"
CTL = "/tmp/sat_fl4_ctl.elf"
SHOTS_SRC = os.path.join(ROOT, "tmp", "shots")
OUT_DIR = os.path.join(ROOT, "tmp", "grid_model_audit", "sat_probe", "shots")
MANIFEST = os.path.join(OUT_DIR, "manifest.json")

# (sel, 探针标签, 说明)；每项拍 2 帧 _a/_b
PLAN = [
    (0, "sel0", "stock baseline"),
    (1, "p0", "probe-0 ZERO (0,0,0)"),
    (2, "p1", "probe-1 Y+24 (24,0,0)"),
    (3, "p2", "probe-2 CR-24 (0,0,-24)"),
    (4, "p3", "probe-3 CB-24 (0,-24,0)"),
    (5, "p4", "probe-4 CR-48 (0,0,-48)"),
    (6, "p5", "probe-5 CB-48 (0,-48,0)"),
    (7, "p6", "probe-6 CR+24 (0,0,24)"),
    (8, "p7", "probe-7 CB+24 (0,24,0)"),
]


def jpg_set():
    return set(glob.glob(os.path.join(SHOTS_SRC, "DSC*.JPG")))


def remote(shell, cmd):
    out = shell.run(f"{CTL} {cmd}").decode("utf-8", "replace").strip()
    print(f"[dev] {cmd} -> {out}", flush=True)
    if "rc=0x00000000" not in out:
        raise RuntimeError(f"fl4_ctl {cmd} 失败: {out}")


def wait_new_jpg(before, timeout=180):
    t0 = time.time()
    while time.time() - t0 < timeout:
        cand = jpg_set() - before
        for p in sorted(cand, key=os.path.getmtime, reverse=True):
            try:
                if os.path.getsize(p) < 1_000_000:
                    continue
                with Image.open(p) as im:
                    im.load()
                return p
            except Exception:
                continue
        time.sleep(2.0)
    return None


def shoot_one(label, note, shell, records):
    # 先触发快门，再等待新 JPG 完整落盘
    before = jpg_set()
    R.shot_bg(1, delay=3.0)
    new = wait_new_jpg(before)
    if new is None:
        raise RuntimeError(f"{label}: 180s 内未等到完整 JPG")
    base = os.path.splitext(os.path.basename(new))[0]
    dst_jpg = os.path.join(OUT_DIR, f"{label}.jpg")
    shutil.move(new, dst_jpg)
    arw = os.path.join(SHOTS_SRC, base + ".ARW")
    arw_name = None
    if os.path.exists(arw):
        dst_arw = os.path.join(OUT_DIR, f"{label}.arw")
        shutil.move(arw, dst_arw)
        arw_name = os.path.basename(dst_arw)
    rec = {
        "label": label,
        "note": note,
        "src_base": base,
        "jpg": os.path.basename(dst_jpg),
        "arw": arw_name,
        "bytes": os.path.getsize(dst_jpg),
        "time": time.strftime("%Y-%m-%d %H:%M:%S"),
    }
    records.append(rec)
    with open(MANIFEST, "w", encoding="utf-8") as f:
        json.dump(records, f, ensure_ascii=False, indent=2)
    print(f"[+] {label} <- {base} ({rec['bytes']/1e6:.1f} MB)", flush=True)


def main():
    os.makedirs(OUT_DIR, exist_ok=True)
    shell = H.WiFiShell(CAM_IP, 7777, 30)
    records = []
    try:
        for sel, tag, note in PLAN:
            remote(shell, f"sel {sel}")
            time.sleep(1.5)
            remote(shell, "stat")
            for suffix in ("a", "b"):
                shoot_one(f"{tag}_{suffix}", f"sel={sel} {note}", shell, records)
        # 收尾复位到 stock 并确认
        remote(shell, "sel 0")
        time.sleep(1.0)
        remote(shell, "stat")
        print("[+] 完成，已停在 sel 0", flush=True)
    finally:
        shell.close()


if __name__ == "__main__":
    main()
