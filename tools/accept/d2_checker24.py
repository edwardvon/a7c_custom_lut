#!/usr/bin/env python3
"""D2：24 色卡实测 ΔE00（3 光源 × 2 白平衡 × 3 强度档）。

每张照片中色卡占 `--box` 指定区域，按 6×4 网格取每格中心 `--inner` 比例的
中位 RGB，与 ColorChecker Classic 24 的 sRGB 参考值算 ΔE00。
可选 `--baseline` 指向 v1 包照片目录，按文件名配对并给出改善百分比。

判定（docs/30-色彩与训练/19 §2.2 D2）：每个条件 ΔE00 均值 ≤ 2.5，或相对基线改善 ≥ 30%。

文件名约定：`<光源>_<白平衡>_<强度>.jpg`，例如 `day_awb_s10.jpg`；
脚本不解析语义，仅按文件名配对与报表。

用法：
  python tools/accept/d2_checker24.py --dir tmp/accept/D2/v2 --baseline tmp/accept/D2/v1
"""
from __future__ import annotations

import argparse
import csv
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageOps

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "new_training"))
sys.path.insert(0, str(ROOT / "new_training" / "pipeline"))

import grid405 as G  # noqa: E402
from metrics import delta_e00_from_lab  # noqa: E402

ABS_LIMIT = 2.5
REL_GAIN = 0.30

# ColorChecker Classic 24，sRGB 8-bit 近似值（BabelColor 平均）。
# 参考 Lab 由同一 sRGB 变换推出，避免 D50/D65 混用引入的系统偏差。
CHECKER_SRGB = [
    (115, 82, 68), (194, 150, 130), (98, 122, 157), (87, 108, 67),
    (133, 128, 177), (103, 189, 170), (214, 126, 44), (80, 91, 166),
    (193, 90, 99), (94, 60, 108), (157, 188, 64), (224, 163, 46),
    (56, 61, 150), (70, 148, 73), (175, 54, 60), (231, 199, 31),
    (187, 86, 149), (8, 133, 161), (243, 243, 242), (200, 200, 200),
    (160, 160, 160), (122, 122, 121), (85, 85, 85), (52, 52, 52),
]
CHECKER_LAB = G.srgb_to_lab(np.array(CHECKER_SRGB, dtype=np.uint8))


def load_rgb8(path: Path) -> np.ndarray:
    with Image.open(path) as im:
        return np.asarray(ImageOps.exif_transpose(im).convert("RGB"), dtype=np.uint8)


def sample_patches(img: np.ndarray, box: tuple[float, float, float, float],
                   cols: int, rows: int, inner: float) -> np.ndarray:
    h, w = img.shape[:2]
    x0, y0, x1, y1 = (box[0] * w, box[1] * h, box[2] * w, box[3] * h)
    cw, ch = (x1 - x0) / cols, (y1 - y0) / rows
    out = []
    for r in range(rows):
        for c in range(cols):
            cx, cy = x0 + (c + 0.5) * cw, y0 + (r + 0.5) * ch
            hw, hh = cw * inner / 2, ch * inner / 2
            px = img[int(cy - hh):int(cy + hh) + 1, int(cx - hw):int(cx + hw) + 1]
            if px.size == 0:
                raise ValueError("色卡网格超出图像范围")
            out.append(np.median(px.reshape(-1, 3), axis=0))
    return np.array(out, dtype=np.uint8)


def analyze(path: Path, box, cols, rows, inner):
    lab = G.srgb_to_lab(sample_patches(load_rgb8(path), box, cols, rows, inner))
    d00 = delta_e00_from_lab(lab, CHECKER_LAB)
    return d00


def collect(directory: Path) -> dict[str, Path]:
    return {p.stem: p for p in sorted(directory.iterdir())
            if p.suffix.lower() in (".jpg", ".jpeg")}


def main() -> int:
    ap = argparse.ArgumentParser(description="D2：24 色卡 ΔE00")
    ap.add_argument("--dir", required=True, type=Path, help="待测照片目录（v2）")
    ap.add_argument("--baseline", type=Path, help="v1 照片目录（按文件名配对）")
    ap.add_argument("--box", default="0.05,0.05,0.95,0.95", help="色卡区域比例 x0,y0,x1,y1")
    ap.add_argument("--cols", type=int, default=6)
    ap.add_argument("--rows", type=int, default=4)
    ap.add_argument("--inner", type=float, default=0.5, help="每格中心取样比例")
    ap.add_argument("--csv", type=Path, help="逐条件 CSV")
    ap.add_argument("--patches-csv", type=Path, help="逐色块 CSV")
    args = ap.parse_args()

    box = tuple(float(v) for v in args.box.split(","))
    if len(box) != 4:
        ap.error("--box 需要 4 个比例值")

    cur = collect(args.dir)
    if not cur:
        print(f"目录中没有 JPEG: {args.dir}", file=sys.stderr)
        return 2
    base = collect(args.baseline) if args.baseline else {}

    rows_out, patch_rows, failed = [], [], []
    for stem, path in cur.items():
        d = analyze(path, box, args.cols, args.rows, args.inner)
        b = analyze(base[stem], box, args.cols, args.rows, args.inner) if stem in base else None
        gain = None if b is None else float((b.mean() - d.mean()) / b.mean()) if b.mean() else 0.0
        ok = float(d.mean()) <= ABS_LIMIT or (gain is not None and gain >= REL_GAIN)
        rows_out.append(dict(condition=stem, mean=float(d.mean()), max=float(d.max()),
                             worst=int(d.argmax()) + 1,
                             baseline=None if b is None else float(b.mean()),
                             gain=None if gain is None else gain, ok=ok))
        if not ok:
            failed.append(stem)
        for i, v in enumerate(d):
            patch_rows.append(dict(condition=stem, patch=i + 1, de00=float(v)))

    print(f"{'条件':<22} {'ΔE00均值':>9} {'最大':>7} {'最差块':>5} "
          f"{'基线':>7} {'改善':>7}  判定")
    for r in rows_out:
        base_s = "-" if r["baseline"] is None else f"{r['baseline']:.3f}"
        gain_s = "-" if r["gain"] is None else f"{r['gain'] * 100:+.1f}%"
        print(f"{r['condition']:<22} {r['mean']:>9.3f} {r['max']:>7.3f} "
              f"{r['worst']:>5} {base_s:>7} {gain_s:>7}  {'OK' if r['ok'] else 'FAIL'}")
    print(f"\n{len(rows_out)} 个条件，失败 {len(failed)} 个 → {'PASS' if not failed else 'FAIL'}")

    if args.csv:
        args.csv.parent.mkdir(parents=True, exist_ok=True)
        with args.csv.open("w", newline="", encoding="utf-8") as f:
            w = csv.DictWriter(f, fieldnames=list(rows_out[0]))
            w.writeheader()
            w.writerows(rows_out)
        print(f"CSV: {args.csv}")
    if args.patches_csv:
        args.patches_csv.parent.mkdir(parents=True, exist_ok=True)
        with args.patches_csv.open("w", newline="", encoding="utf-8") as f:
            w = csv.DictWriter(f, fieldnames=["condition", "patch", "de00"])
            w.writeheader()
            w.writerows(patch_rows)
        print(f"逐色块 CSV: {args.patches_csv}")
    return 0 if not failed else 1


if __name__ == "__main__":
    raise SystemExit(main())
