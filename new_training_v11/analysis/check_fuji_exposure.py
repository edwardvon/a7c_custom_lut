# -*- coding: utf-8 -*-
"""核对富士系是否过曝：比较待检目录 / 参考目录的输出与该槽训练目标的高光裁切与亮度。

只读：DSC09374 同一帧、scale=4，逐槽统计
  Y    = 平均显示亮度（Rec709 加权后的编码值均值）
  hi%  = 任一通道 >=0.98（过曝/削顶）的像素占比
  wht% = 三通道都 >=0.95（白死）的像素占比
  p99  = 亮度编码值的 99 分位

默认 DIR=v11、REF=v8；审 v12 用
  python -B check_fuji_exposure.py --dir final_v12_v2 --ref final_v11_v2
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))
import compare as CV  # noqa: E402
from pipeline.targets import edit_display01  # noqa: E402
import pipeline_model_a7c as PA  # noqa: E402
import edit_truth as ET  # noqa: E402

GRID = REPO / "tmp" / "grid_nz"
V11 = GRID / "final_v11_v2"
V8 = GRID / "final_v8_v2"
FRAME = REPO / "new_training_v11" / "vendor" / "recovered" / "shots" / "DSC09374.ARW"
LUMA = np.array([0.2126, 0.7152, 0.0722])


def stats(rgb, mask):
    px = rgb[mask]
    lum = px @ LUMA
    return {
        "Y": float(lum.mean()),
        "p99": float(np.percentile(lum, 99)),
        "hi98": float((px.max(1) >= 0.98).mean() * 100),
        "wht95": float((px.min(1) >= 0.95).mean() * 100),
    }


def load_recipe(d, lid):
    p = d / f"{lid}.json"
    if not p.exists():
        return None, None
    r = json.loads(p.read_text(encoding="utf-8"))
    fp = d / f"{lid}.fit.json"
    fit = json.loads(fp.read_text(encoding="utf-8")) if fp.exists() else {}
    return r, fit


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dir", default=str(V11), help="待检配方目录")
    ap.add_argument("--ref", default=str(V8), help="参考配方目录（不存在则留空）")
    ap.add_argument("--slots", default="9-16")
    args = ap.parse_args()
    cur = Path(args.dir) if Path(args.dir).is_absolute() else GRID / args.dir
    ref = Path(args.ref) if Path(args.ref).is_absolute() else GRID / args.ref
    if not ref.exists():
        ref = None
    a, b = args.slots.split("-")
    slots = range(int(a), int(b) + 1)

    lin, look, _ = ET.load(FRAME, "Standard", scale=CV.SCALE)
    lin = np.asarray(lin, np.float64)
    flat = (lin / ET.FULL14).reshape(-1, 3)
    mask = flat.max(axis=1) > 0.01
    src = np.clip(edit_display01(lin, look).reshape(-1, 3), 0, 1)
    s = stats(src, mask)
    print(f"SOURCE Edit Standard           Y {s['Y']:.3f}  p99 {s['p99']:.3f}  "
          f"hi98 {s['hi98']:.2f}%  wht95 {s['wht95']:.2f}%")
    print(f"dir {cur.name}  ref {ref.name if ref else '-'}")
    print(f"{'slot':<14s} {'cur Y':>6s} {'p99':>5s} {'hi98':>6s} {'wht95':>6s} | "
          f"{'ref Y':>6s} {'p99':>5s} {'hi98':>6s} {'wht95':>6s} | "
          f"{'tgt Y':>7s} {'p99':>5s} {'hi98':>6s} {'cur-ref EV':>9s}")
    for slot, (lid, name, zv_id, (kind, path)) in enumerate(CV.LOOKS, start=1):
        if slot not in slots:
            continue
        r, fit = load_recipe(cur, lid)
        if r is None:
            print(f"{slot:>2d} {lid:<12s} missing")
            continue
        gm = fit.get("grid_model") or r.get("grid_model", "nonlinear")
        out = np.clip(PA.forward_recipe(flat, r, grid_model=gm), 0, 1)
        so = stats(out, mask)
        tgt = np.clip(CV.target_a7c(kind, path, fit, lin, look).reshape(-1, 3), 0, 1)
        st = stats(tgt, mask)
        rref, _ = load_recipe(ref, lid) if ref else (None, None)
        if rref is not None:
            rfit = json.loads((ref / f"{lid}.fit.json").read_text(encoding="utf-8"))
            ogm = rfit.get("grid_model") or rref.get("grid_model", "nonlinear")
            oref = np.clip(PA.forward_recipe(flat, rref, grid_model=ogm), 0, 1)
            sr = stats(oref, mask)
            ev = float(np.log2(max(so["Y"] / sr["Y"], 1e-6)) * 2.2)
            refstr = (f"{sr['Y']:6.3f} {sr['p99']:5.3f} {sr['hi98']:5.2f}% "
                      f"{sr['wht95']:5.2f}%")
        else:
            ev, refstr = float("nan"), f"{'-':>26s}"
        print(f"{slot:>2d} {lid:<12s} {so['Y']:6.3f} {so['p99']:5.3f} "
              f"{so['hi98']:5.2f}% {so['wht95']:5.2f}% | {refstr} | "
              f"{st['Y']:7.3f} {st['p99']:5.3f} {st['hi98']:5.2f}% {ev:+9.2f}",
              flush=True)


if __name__ == "__main__":
    main()
