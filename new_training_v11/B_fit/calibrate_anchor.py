#!/usr/bin/env python3
"""Calibrate each cube's exposure anchor (white point) with a pre-error sweep.

A ``.cube`` look is only defined together with the camera-linear code its author
treated as 1.0.  Getting that anchor wrong shifts the look's tone/contrast and
drags coef8 into a corner, so it is measured once per cube instead of being
re-tuned inside every fit: coef8 stays at ``ET.IDENTITY_COEF``, the grid is
skipped, and only the target render changes with the anchor.  The anchor with the
lowest train+dev ΔE00 wins; test is reported but never used for the choice.

    python new_training/B_fit/calibrate_anchor.py --out tmp/grid_nz/anchor_calib.json
"""
from __future__ import annotations

import argparse
import json
import sys
import warnings
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
REPO = ROOT.parent
for _p in (HERE, ROOT, REPO / "tools", REPO / "tools" / "look"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import edit_truth as ET  # noqa: E402
import fit_18  # noqa: E402
import look_layout  # noqa: E402
from pipeline import metrics as M  # noqa: E402
from pipeline.params import default_pack_path, load_pack  # noqa: E402
from pipeline.split import split_groups  # noqa: E402
from pipeline.targets import make_target  # noqa: E402

# The input-space notice is expected here: this sweep chooses the anchor it asks for.
warnings.filterwarnings("ignore", message=".*--cube-input=.*")

CUBE_INPUT = {"cube_pp": "prophoto", "cube": "display"}


def _load(arws, style, scale):
    """Load every ARW once; return stacked camera-linear pixels + scene labels."""
    lin, groups = [], []
    for arw in arws:
        lin14, _look, _looks = ET.load(arw, style, scale=scale)
        flat = np.asarray(lin14, np.float64).reshape(-1, 3)
        lin.append(flat)
        groups.append(np.full(len(flat), str(Path(arw).resolve())))
    return np.vstack(lin), np.concatenate(groups)


def _curve(lin, prefix, cube, cube_input, anchors, splits, counts, lo, hi):
    """Pre-error (identity coef, no grid) for every candidate anchor."""
    rows = []
    for anchor in anchors:
        target = make_target(cube_path=str(cube), cube_input=cube_input,
                             white=anchor).render(lin)
        mask = M.luma_mask(target, lo, hi)
        row = dict(anchor=anchor)
        for key in ("train", "dev", "test"):
            sel = splits[key][mask[splits[key]]]
            row[key] = float(M.evaluate(prefix[sel], target[sel])["de00_mean"])
        row["fit"] = (row["train"] * counts["train"] + row["dev"] * counts["dev"]) \
            / (counts["train"] + counts["dev"])
        rows.append(row)
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=str(REPO / "tmp" / "grid_nz" / "anchor_calib.json"))
    ap.add_argument("--slots", default="", help="comma separated 1..18, default all")
    ap.add_argument("--arw", nargs="+", default=fit_18.DEFAULT_ARWS)
    ap.add_argument("--style", default="Standard")
    ap.add_argument("--pack", default=None)
    ap.add_argument("--scale", type=int, default=8, help="front-end downscale")
    ap.add_argument("--anchors", default="0.10,0.14,0.18,0.22,0.26,0.30,0.36,0.45,0.60,1.0",
                    help="candidate white anchors; 1.0 is the legacy no-anchor render")
    ap.add_argument("--sample", type=int, default=250000,
                    help="pixels sampled per run (stratified split keeps all scenes)")
    ap.add_argument("--seed", type=int, default=0)
    ap.add_argument("--mask-lo", type=float, default=0.02)
    ap.add_argument("--mask-hi", type=float, default=0.98)
    args = ap.parse_args()

    anchors = [float(v) for v in args.anchors.split(",")]
    pack_path = args.pack or default_pack_path(args.style)
    pack = load_pack(pack_path, args.style)
    arws = [str(Path(p).resolve()) for p in args.arw]
    wanted = {int(x) for x in args.slots.split(",") if x.strip()}

    lin, groups = _load(arws, args.style, args.scale)
    rng = np.random.default_rng(args.seed)
    if args.sample and len(lin) > args.sample:
        keep = np.sort(rng.choice(len(lin), args.sample, replace=False))
        lin, groups = lin[keep], groups[keep]
    splits = split_groups(groups, seed=args.seed)
    counts = {k: len(v) for k, v in splits.items()}
    prefix = ET.student_prefix(lin, pack.matrix_q10, pack.gamma96, ET.IDENTITY_COEF)
    print(f"pixels {len(lin)}  train/dev/test {counts['train']}/{counts['dev']}/{counts['test']}",
          flush=True)

    cubes = {}
    for slot, lid, name, src in look_layout.LAYOUT:
        if wanted and slot not in wanted:
            continue
        kind, path = src
        if kind not in CUBE_INPUT:
            print(f"[{slot:2d}] {name:14s} skip ({kind}: anchor does not apply)", flush=True)
            continue
        rows = _curve(lin, prefix, path, CUBE_INPUT[kind], anchors, splits, counts,
                      args.mask_lo, args.mask_hi)
        best = min(rows, key=lambda r: r["fit"])
        cubes[lid] = dict(slot=slot, name=name, kind=kind, cube=str(path),
                          input_space=CUBE_INPUT[kind], anchor=best["anchor"],
                          curve=rows)
        print(f"[{slot:2d}] {name:14s} anchor {best['anchor']:.3f}  "
              f"fit {best['fit']:.4f}  train {best['train']:.4f}  "
              f"dev {best['dev']:.4f}  test {best['test']:.4f}", flush=True)

    out = Path(args.out).resolve()
    if REPO not in out.parents:
        raise SystemExit(f"--out must stay under {REPO}")
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(dict(style=args.style, anchors=anchors,
                                   selected_by="train+dev ΔE00 (identity coef, no grid)",
                                   packs=str(pack_path),
                                   cubes=cubes), indent=2) + "\n", encoding="utf-8")
    print(f"wrote {out}")


if __name__ == "__main__":
    main()
