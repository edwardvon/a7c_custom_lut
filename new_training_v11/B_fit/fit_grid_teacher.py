#!/usr/bin/env python3
"""Fit the 405-node grid against the Edit legacy full render (teacher).

Pipeline on the same pixels the model sees (front_end_sony, DRO off):

    lin --matrix_q10--> --gamma96--> --coef8--> pre   (stages 1-3, no grid)
    lin ----------------------- Edit legacy chain --> full  (teacher)

The grid is fitted on ``pre -> full`` only, so stages 1-3 are untouched.  Pixels are split
deterministically into train / tune by a luminance mask and a seeded permutation; the tune
score picks the smoothness ``lam``.  Read-only: nothing is written to the camera.

    python new_training/B_fit/fit_grid_teacher.py ARW [--style Standard] [--scale 8] [--out DIR]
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
import grid405 as G  # noqa: E402


def split_pixels(full, frac, seed, max_train, max_tune):
    """Deterministic train / tune indices from a luminance mask plus a seeded permutation."""
    lum = full @ np.array([0.299, 0.587, 0.114])
    valid = np.flatnonzero((lum > 0.02) & (lum < 0.98))
    if valid.size < 2000:
        raise SystemExit(f"too few usable pixels ({valid.size}); check the ARW / scale")
    rng = np.random.default_rng(seed)
    perm = rng.permutation(valid)
    n_train = min(int(valid.size * frac), max_train)
    n_tune = min(valid.size - n_train, max_tune)
    if n_train < 500 or n_tune < 500:
        raise SystemExit(f"train/tune split too small: {n_train}/{n_tune}")
    return perm[:n_train], perm[n_train:n_train + n_tune]


def metrics(name, pred, target, idx=None):
    a, b = (G.to8(pred), G.to8(target)) if idx is None else (G.to8(pred[idx]), G.to8(target[idx]))
    d = G.delta_e76(a, b)
    return dict(stage=name, mae8=float(np.abs(a - b).mean()), de76_mean=float(d.mean()),
                de76_p95=float(np.percentile(d, 95)), de76_p99=float(np.percentile(d, 99)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("arw")
    ap.add_argument("--style", default="Standard")
    ap.add_argument("--scale", type=int, default=8)
    ap.add_argument("--grid-model", default=G.DEFAULT_GRID_MODEL, choices=("nonlinear", "linear"))
    ap.add_argument("--train-frac", type=float, default=0.5)
    ap.add_argument("--seed", type=int, default=0)
    ap.add_argument("--max-train", type=int, default=120000)
    ap.add_argument("--max-tune", type=int, default=60000)
    ap.add_argument("--lams", default="0.12,0.22,0.34,0.49")
    ap.add_argument("--out", help="output directory under the repository root (JSON)")
    args = ap.parse_args()
    if args.out:
        out = Path(args.out).resolve()
        if ET.REPO not in out.parents and out != ET.REPO:
            raise SystemExit(f"--out must stay under {ET.REPO}")
    lams = tuple(float(v) for v in args.lams.split(","))

    version, sha = ET.edit_build()
    lin, look, looks = ET.load(args.arw, args.style, scale=args.scale)
    mq10 = ET.matrix_q10(looks[args.style])
    g96 = ET.sample_gamma96(look.gamma)

    lin = np.asarray(lin, np.float64)
    lin_flat = lin.reshape(-1, 3)
    lin01 = lin_flat / ET.FULL14
    teacher = ET.teacher_stages(look, lin)

    s1 = ET.apply_matrix(lin01, mq10)
    s2 = ET.apply_gamma96(s1, g96)
    tgt3 = np.stack([p.astype(np.float64) for p in teacher["rgb14"]], -1).reshape(-1, 3) / ET.FULL14
    coef8, rms = ET.fit_coef8(s2, tgt3)

    pre = ET.student_prefix(lin_flat, mq10, g96, coef8)
    full = np.asarray(look.render(lin), np.float64).reshape(-1, 3) / ET.FULL14

    train, tune = split_pixels(full, args.train_frac, args.seed, args.max_train, args.max_tune)
    lam, grid = G.fit_grid(pre, full, train, tune, grid_model=args.grid_model, lams=lams)
    post = G.apply_grid(pre, grid, grid_model=args.grid_model)

    rows = [metrics("full pre-grid (all)", pre, full),
            metrics("full + grid  (all)", post, full),
            metrics("full pre-grid (tune)", pre, full, tune),
            metrics("full + grid  (tune)", post, full, tune)]

    print(f"Edit {version}  sha256 {sha[:12]}...  style {args.style}  {args.arw}")
    print("matrix_q10:", [int(v) for v in mq10])
    print("coef8:", [int(v) for v in coef8], f"(fit rms {rms:.4f})")
    print(f"pixels: {lin_flat.shape[0]} total, {len(train)} train, {len(tune)} tune, "
          f"best lam {lam}  grid_model {args.grid_model}")
    print()
    print(f"{'stage':24s} {'MAE8':>8s} {'dE76 mean':>10s} {'p95':>8s} {'p99':>8s}")
    for r in rows:
        print(f"{r['stage']:24s} {r['mae8']:8.3f} {r['de76_mean']:10.3f} "
              f"{r['de76_p95']:8.3f} {r['de76_p99']:8.3f}")
    used = np.count_nonzero(grid)
    print(f"\ngrid: {grid.shape[0]} nodes, {used} nonzero components, "
          f"range [{int(grid.min())}, {int(grid.max())}]")
    print("MAE8 is on the 0..255 scale (14-bit value / 64).")

    if args.out:
        out.mkdir(parents=True, exist_ok=True)
        data = dict(arw=args.arw, style=args.style, edit_version=version,
                    edit_arm64_sha256=sha, scale=args.scale,
                    grid_model=args.grid_model, best_lam=lam,
                    matrix_q10=[int(v) for v in mq10],
                    gamma96=[int(v) for v in g96],
                    coef8=[int(v) for v in coef8], fit_rms=rms,
                    pixels=dict(total=int(lin_flat.shape[0]), train=int(len(train)), tune=int(len(tune))),
                    grid=grid.astype(int).tolist(),
                    stages=rows)
        path = out / f"grid_{Path(args.arw).stem}_{args.style}.json"
        path.write_text(json.dumps(data, indent=2), encoding="utf-8")
        print("wrote", path)


if __name__ == "__main__":
    main()
