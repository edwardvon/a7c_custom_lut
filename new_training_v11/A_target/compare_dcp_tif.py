#!/usr/bin/env python3
"""Compare the offline raw+DCP render against a Lightroom-exported 16-bit TIF.

Path A of the new training pipeline renders target frames from a known ARW plus
a target DCP.  Before those frames are trusted as a fitting target they must be
checked against the reference: the same ARW developed in Lightroom with the same
DCP.  This prints the residual for every render variant

    raw camera RGB -> [ColorMatrix -> XYZ D50 ->] linear ProPhoto
        -> HueSatMap / LookTable [/ ProfileToneCurve] -> display sRGB

so the correct convention (bridge identity base vs Adobe ColorMatrix) and the
tone handling can be decided from evidence rather than assumption.

TIF is 16-bit sRGB-encoded with values = 14-bit << 2, matching
``compare_tif_teacher.py``; blocks are averaged at ``--scale`` and aligned by a
small block offset search.

Read-only: nothing is written to the camera.

    python new_training/A_target/compare_dcp_tif.py ARW --dcp PROFILE.dcp [--tif FILE]
"""
import argparse
import json
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
REPO = ROOT.parent
for _p in (HERE, ROOT, REPO / "tools", REPO / "tools" / "look"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import edit_truth as ET  # noqa: E402
from compare_tif_teacher import (  # noqa: E402
    block_mean, block_std, metrics, read_tif14, trimmed_mae)
from pipeline.targets import make_target  # noqa: E402


VARIANTS = (
    ("bridge identity + full tone", False, "full"),
    ("bridge identity + color", False, "color-only"),
    ("ColorMatrix + full tone", True, "full"),
    ("ColorMatrix + color", True, "color-only"),
)


def align(render, blocks, flat, max_offset):
    """Small block-offset search; returns (render, blocks, flat-mask, offset)."""
    best = (0, 0, float("inf"))
    H, W = render.shape[:2]
    for dy in range(-max_offset, max_offset + 1):
        for dx in range(-max_offset, max_offset + 1):
            ry = slice(max(0, dy), H + min(0, dy))
            rx = slice(max(0, dx), W + min(0, dx))
            ty = slice(max(0, -dy), H + min(0, -dy))
            tx = slice(max(0, -dx), W + min(0, -dx))
            err = trimmed_mae(render[ry, rx] - blocks[ty, tx])
            if err < best[2]:
                best = (dy, dx, err)
    dy, dx, _ = best
    ry = slice(max(0, dy), H + min(0, dy))
    rx = slice(max(0, dx), W + min(0, dx))
    ty = slice(max(0, -dy), H + min(0, -dy))
    tx = slice(max(0, -dx), W + min(0, -dx))
    return render[ry, rx], blocks[ty, tx], flat[ty, tx], (dy, dx)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("arw")
    ap.add_argument("--dcp", required=True, help="target DCP rendered offline")
    ap.add_argument("--tif", help="16-bit TIF developed in Lightroom (default: same stem)")
    ap.add_argument("--style", default="Standard")
    ap.add_argument("--scale", type=int, default=8)
    ap.add_argument("--kelvin", type=float, default=5200.0)
    ap.add_argument("--flat-std", type=float, default=60.0,
                    help="max per-block spatial std (14-bit) still counted as flat")
    ap.add_argument("--max-offset", type=int, default=2, help="block offset search radius")
    ap.add_argument("--out", help="output directory under the repository root (JSON)")
    args = ap.parse_args()
    if args.out:
        out = Path(args.out).resolve()
        if ET.REPO not in out.parents and out != ET.REPO:
            raise SystemExit(f"--out must stay under {ET.REPO}")

    import sony_render as R
    R.CROP = dict(left=12, top=12, width=6000, height=4000)   # A7C, same as the teacher

    tif_path = Path(args.tif) if args.tif else Path(args.arw).with_suffix(".TIF")
    tif14 = read_tif14(tif_path)
    blocks = block_mean(tif14, args.scale)
    flat = block_std(tif14, args.scale) <= args.flat_std

    lin3, look, _ = ET.load(args.arw, args.style, scale=args.scale)
    shape = blocks.shape
    rows = []

    def add(name, render01):
        render = (np.asarray(render01, np.float64).reshape(shape) * ET.FULL14)
        r, t, mflat, offset = align(render, blocks, flat, args.max_offset)
        full = metrics("all", r, t)
        onflat = metrics("flat", r, t, mflat)
        bias = (ET.to8(r[mflat] / ET.FULL14) - ET.to8(t[mflat] / ET.FULL14)).mean(axis=0)
        rows.append(dict(variant=name, offset=offset, flat_blocks=int(mflat.sum()),
                         mae8=full["mae8"], de76=full["de76_mean"],
                         de76_p95=full["de76_p95"],
                         flat_de76=onflat["de76_mean"], flat_de76_p95=onflat["de76_p95"],
                         bias8=bias.round(4).tolist()))

    add("Edit render", np.asarray(look.render(np.asarray(lin3, np.float64)),
                                  np.float64) / ET.FULL14)
    for name, use_cm, tone in VARIANTS:
        target = make_target(None, dcp_path=args.dcp, dcp_kelvin=args.kelvin,
                             dcp_tone=tone, dcp_base="raw", dcp_color_matrix=use_cm)
        add(name, target.render(lin3, look=look))

    print(f"ARW  {args.arw}")
    print(f"TIF  {tif_path}  {tif14.shape}  blocks {blocks.shape}  scale {args.scale}")
    print(f"flat blocks {int(flat.sum())}/{flat.size} ({100.0 * flat.mean():.1f}%) "
          f"std <= {args.flat_std}")
    print()
    print(f"{'variant':28s} {'off(blk)':>9s} {'MAE8':>7s} {'dE76':>7s} {'p95':>7s} "
          f"{'| flat dE76':>12s} {'flat p95':>9s} {'bias8 R/G/B':>18s}")
    for r in rows:
        b = r["bias8"]
        print(f"{r['variant']:28s} {str(tuple(r['offset'])):>9s} {r['mae8']:7.3f} "
              f"{r['de76']:7.3f} {r['de76_p95']:7.3f} {r['flat_de76']:12.3f} "
              f"{r['flat_de76_p95']:9.3f} {b[0]:+6.2f}{b[1]:+6.2f}{b[2]:+6.2f}")
    print("\nTIF and renders are both normalized to the 0..16383 encoded domain; "
          "MAE8 is on the 0..255 scale (14-bit / 64).")

    if args.out:
        out.mkdir(parents=True, exist_ok=True)
        data = dict(arw=args.arw, tif=str(tif_path), dcp=args.dcp, style=args.style,
                    scale=args.scale, kelvin=args.kelvin, flat_std=args.flat_std,
                    flat_blocks=dict(used=int(flat.sum()), total=int(flat.size)),
                    rows=rows)
        path = out / f"dcptif_{Path(args.arw).stem}.json"
        path.write_text(json.dumps(data, indent=2), encoding="utf-8")
        print("wrote", path)


if __name__ == "__main__":
    main()
