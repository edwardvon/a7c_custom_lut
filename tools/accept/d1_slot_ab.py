#!/usr/bin/env python3
"""D1：18 槽参考态 A/B 逐槽 ΔE00。

对同一场景、同一构图，分别用 v2 包与 v1 包各拍 18 张（`slot01.jpg` … `slot18.jpg`），
本脚本按槽配对，比较 ROI 内逐像素 ΔE00，输出逐槽与总体结论。

判定（docs/30-色彩与训练/19 §2.2 D1）：总体均值 ≤ 1.5，单槽均值 ≤ 2.5。

用法：
  python tools/accept/d1_slot_ab.py --v2 tmp/accept/D1/v2 --v1 tmp/accept/D1/v1
  python tools/accept/d1_slot_ab.py --v2 ... --v1 ... --box 0.2,0.2,0.8,0.8 --step 4
"""
from __future__ import annotations

import argparse
import csv
import re
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageOps

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "new_training"))
sys.path.insert(0, str(ROOT / "new_training" / "pipeline"))

import grid405 as G  # noqa: E402
from metrics import delta_e00_from_lab  # noqa: E402

MEAN_LIMIT = 1.5
SLOT_LIMIT = 2.5


def load_rgb8(path: Path) -> np.ndarray:
    with Image.open(path) as im:
        return np.asarray(ImageOps.exif_transpose(im).convert("RGB"), dtype=np.uint8)


def roi(img: np.ndarray, box: tuple[float, float, float, float]) -> np.ndarray:
    h, w = img.shape[:2]
    x0, y0, x1, y1 = box
    return img[int(h * y0):int(h * y1), int(w * x0):int(w * x1)]


def slot_of(path: Path) -> int | None:
    m = re.search(r"slot[-_ ]?(\d+)", path.stem, re.I) or re.match(r"(\d+)", path.stem)
    return int(m.group(1)) if m else None


def pair_slots(directory: Path) -> dict[int, Path]:
    out: dict[int, Path] = {}
    for p in sorted(directory.iterdir()):
        if p.suffix.lower() not in (".jpg", ".jpeg"):
            continue
        n = slot_of(p)
        if n is not None:
            out[n] = p
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description="D1：18 槽参考态 A/B ΔE00")
    ap.add_argument("--v2", required=True, type=Path, help="v2 包照片目录")
    ap.add_argument("--v1", required=True, type=Path, help="v1 包照片目录")
    ap.add_argument("--box", default="0.2,0.2,0.8,0.8", help="ROI 比例 x0,y0,x1,y1")
    ap.add_argument("--step", type=int, default=4, help="像素抽样步长（默认 4）")
    ap.add_argument("--csv", type=Path, help="逐槽结果 CSV")
    ap.add_argument("--allow-missing", action="store_true", help="缺槽跳过而不报错")
    args = ap.parse_args()

    box = tuple(float(v) for v in args.box.split(","))
    if len(box) != 4:
        ap.error("--box 需要 4 个比例值")

    a, b = pair_slots(args.v2), pair_slots(args.v1)
    slots = sorted(set(a) | set(b))
    if not slots:
        print("未找到 slotNN.jpg 命名的照片", file=sys.stderr)
        return 2

    rows, missing = [], []
    for n in slots:
        if n not in a or n not in b:
            missing.append(n)
            if not args.allow_missing:
                print(f"缺少槽 {n:02d}: v2={n in a} v1={n in b}", file=sys.stderr)
                return 2
            continue
        i2, i1 = roi(load_rgb8(a[n]), box), roi(load_rgb8(b[n]), box)
        if i2.shape != i1.shape:
            print(f"槽 {n:02d} 尺寸不一致: v2={i2.shape[:2]} v1={i1.shape[:2]}", file=sys.stderr)
            return 2
        s = args.step
        p2 = i2[::s, ::s].reshape(-1, 3)
        p1 = i1[::s, ::s].reshape(-1, 3)
        d00 = delta_e00_from_lab(G.srgb_to_lab(p2), G.srgb_to_lab(p1))
        rows.append(dict(slot=n, pixels=int(d00.size),
                         mean=float(d00.mean()),
                         p95=float(np.percentile(d00, 95)),
                         ok=float(d00.mean()) <= SLOT_LIMIT))

    overall = float(np.mean([r["mean"] for r in rows]))
    worst = max(rows, key=lambda r: r["mean"])
    passed = overall <= MEAN_LIMIT and worst["mean"] <= SLOT_LIMIT

    print(f"{'槽':>3} {'像素':>9} {'ΔE00均值':>9} {'p95':>7}  判定")
    for r in rows:
        print(f"{r['slot']:>3} {r['pixels']:>9} {r['mean']:>9.3f} {r['p95']:>7.3f}  "
              f"{'OK' if r['ok'] else 'FAIL'}")
    if missing:
        print(f"缺槽（已跳过）: {missing}")
    print(f"\n总体均值 {overall:.3f}（≤{MEAN_LIMIT}），最差槽 {worst['slot']:02d} "
          f"{worst['mean']:.3f}（≤{SLOT_LIMIT}）→ {'PASS' if passed else 'FAIL'}")

    if args.csv:
        args.csv.parent.mkdir(parents=True, exist_ok=True)
        with args.csv.open("w", newline="", encoding="utf-8") as f:
            w = csv.DictWriter(f, fieldnames=["slot", "pixels", "mean", "p95", "ok"])
            w.writeheader()
            w.writerows(rows)
        print(f"CSV: {args.csv}")
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
