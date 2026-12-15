#!/usr/bin/env python3
"""Fit coef8 + 405 grid on synthetic camera-RGB samples.

Real frames only validate: the grid is trained on a dense, stratified sampling of
the sRGB input gamut mapped back to camera RGB through the inverse stage-1 matrix.
This covers saturated/dark regions that the natural frames and paper cards miss.
One coef8 + grid only holds within the target's white balance: the Edit chain's
chroma stage works in a YCbCr space whose weights (``ycc_params``) change per shot,
so ``--tables`` from several illuminants measures that drift instead of removing it.

    python new_training/B_fit/fit_grid_synthetic.py --style Standard --samples 160000 \
        --out tmp/new_training

The table source (default baseline/iso100.arw) only supplies the Edit look tables;
no raw pixels from it enter the training set.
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


def srgb_to_linear(x):
    return np.where(x <= 0.04045, x / 12.92, ((x + 0.055) / 1.055) ** 2.4)


def hsv_to_srgb(h, s, v):
    """h degrees, s/v in [0, 1]; returns gamma-encoded sRGB."""
    hp = (h / 60.0) % 6.0
    c = v * s
    x = c * (1.0 - np.abs(hp % 2.0 - 1.0))
    m = v - c
    zero = np.zeros_like(c)
    r = np.select([hp < 1, hp < 2, hp < 3, hp < 4, hp < 5], [c, x, zero, zero, x], default=c)
    g = np.select([hp < 1, hp < 2, hp < 3, hp < 4, hp < 5], [x, c, c, x, zero], default=zero)
    b = np.select([hp < 1, hp < 2, hp < 3, hp < 4, hp < 5], [zero, zero, x, c, c], default=x)
    return np.column_stack((r, g, b)) + m[:, None]


def sample_camera(n, seed, inv_m):
    """Camera RGB (0..1) sampling the sRGB gamut, plus a dense neutral axis.

    Colors are drawn as HSV in gamma sRGB, linearized, then mapped back through
    ``inv_m``; samples that fall outside the camera cube (negative channels) are
    rejected.  Hue and value are stratified, saturation is a 50/50 low/high mix.
    """
    rng = np.random.default_rng(seed)
    out = []
    need = n
    while need > 0:
        n_gray = max(1, need // 8)
        g = np.exp(rng.uniform(np.log(0.002), np.log(0.98), n_gray))
        neut = g[:, None] * (inv_m @ np.ones(3))[None, :]
        m = need - n_gray
        hue = (rng.integers(0, 36, m) + rng.random(m)) * (360.0 / 36.0)
        sat = np.where(rng.random(m) < 0.5,
                       rng.uniform(0.0, 0.45, m), rng.uniform(0.45, 1.0, m))
        val = np.exp(rng.uniform(np.log(0.01), np.log(1.0), m))
        lin = srgb_to_linear(hsv_to_srgb(hue, sat, val))
        cam = lin @ inv_m.T
        cand = np.vstack((neut, cam))
        cand = cand[(cand.min(axis=1) >= 0.0) & (cand.max(axis=1) <= 1.0)]
        out.append(cand)
        need -= len(cand)
    return np.vstack(out)[:n]


def split(lum, frac, seed, max_train, max_tune):
    keep = np.flatnonzero((lum > 0.02) & (lum < 0.98))
    rng = np.random.default_rng(seed)
    rng.shuffle(keep)
    n_train = min(max_train, int(len(keep) * frac))
    train = keep[:n_train]
    tune = keep[n_train:n_train + min(max_tune, len(keep) - n_train)]
    return train, tune


def evaluate(arw, style, coef8, grid, grid_model, scale):
    lin, look, looks = ET.load(arw, style, scale=scale)
    mq10 = ET.matrix_q10(looks[style])
    g96 = ET.sample_gamma96(look.gamma)
    lin_flat = np.asarray(lin, np.float64).reshape(-1, 3)
    pre = ET.student_prefix(lin_flat, mq10, g96, coef8)
    full = np.asarray(look.render(lin), np.float64).reshape(-1, 3) / ET.FULL14
    post = G.apply_grid(pre, grid, grid_model)
    lum = full @ ET.MODEL_LUMA
    mask = (lum > 0.02) & (lum < 0.98)
    a, b, c = ET.to8(pre[mask]), ET.to8(post[mask]), ET.to8(full[mask])
    d_pre, d_post = ET.delta_e76(a, c), ET.delta_e76(b, c)
    return dict(arw=str(arw), pixels=int(mask.sum()),
                pre_mae8=float(np.abs(a - c).mean()), pre_de76=float(d_pre.mean()),
                grid_mae8=float(np.abs(b - c).mean()), grid_de76=float(d_post.mean()),
                grid_p95=float(np.percentile(d_post, 95)),
                grid_p99=float(np.percentile(d_post, 99)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--arw", default="baseline/iso100.arw", help="table source only (no raw pixels used)")
    ap.add_argument("--tables", nargs="*",
                    help="ARWs whose look tables generate the synthetic targets; "
                         "default is just --arw.  Concatenating several illuminants fits one "
                         "coef8 + grid that has to serve all of them.")
    ap.add_argument("--style", default="Standard")
    ap.add_argument("--samples", type=int, default=160000)
    ap.add_argument("--train-frac", type=float, default=0.67)
    ap.add_argument("--max-train", type=int, default=120000)
    ap.add_argument("--max-tune", type=int, default=60000)
    ap.add_argument("--seed", type=int, default=0)
    ap.add_argument("--grid-model", default=G.DEFAULT_GRID_MODEL)
    ap.add_argument("--lams", type=float, nargs="+", default=[0.12, 0.22, 0.34, 0.49])
    ap.add_argument("--scale", type=int, default=8, help="validation downscale")
    ap.add_argument("--validate", nargs="*", default=[
        "baseline/iso100.arw", "baseline/iso200.arw", "baseline/iso6400.arw",
        "baseline/iso100_lowlight.arw", "baseline/iso200_lowlight.arw",
        "baseline/iso6400_lowlight.arw",
        "tmp/shots/DSC09287.ARW", "tmp/shots/DSC09317.ARW", "tmp/shots/DSC09375.ARW"])
    ap.add_argument("--tag", help="suffix for the output file name (e.g. a white-balance group)")
    ap.add_argument("--out", help="output directory under the repository root (JSON)")
    args = ap.parse_args()
    if args.out:
        out = Path(args.out).resolve()
        if ET.REPO not in out.parents and out != ET.REPO:
            raise SystemExit(f"--out must stay under {ET.REPO}")

    import sony_render as R
    table_arws = args.tables or [args.arw]
    per_set = max(1, args.samples // len(table_arws))

    cams, s2s, tgt3s, fulls, tables = [], [], [], [], []
    n_sampled = n_valid = 0
    for i, arw in enumerate(table_arws):
        looks = R.load_looks(arw)
        look = R.Look(args.style, looks)
        mq10 = ET.matrix_q10(looks[args.style])
        m = np.asarray(mq10, np.float64).reshape(3, 3) / 1024.0
        g96 = ET.sample_gamma96(look.gamma)
        tables.append(dict(arw=str(arw), matrix_q10=[int(v) for v in mq10],
                           gamma96=[int(v) for v in g96]))

        n_i = per_set + (args.samples - per_set * len(table_arws) if i == 0 else 0)
        cam = sample_camera(n_i, args.seed + 1000 * i, np.linalg.inv(m))
        lin = (cam * ET.FULL14).reshape(-1, 1, 3)
        teacher = ET.teacher_stages(look, lin)
        tgt3 = np.stack([p.astype(np.float64) for p in teacher["rgb14"]], -1).reshape(-1, 3) / ET.FULL14
        full = np.asarray(look.render(lin), np.float64).reshape(-1, 3) / ET.FULL14

        # Samples whose teacher output hits the 14-bit rails cannot be represented by the
        # clipped model (or say nothing about the interior), so drop them before fitting.
        valid = ((tgt3.min(axis=1) > 0.0) & (tgt3.max(axis=1) < 1.0)
                 & (full.min(axis=1) > 0.0) & (full.max(axis=1) < 1.0))
        n_sampled += n_i
        n_valid += int(valid.sum())
        cams.append(cam[valid])
        tgt3s.append(tgt3[valid])
        fulls.append(full[valid])
        s2s.append(ET.apply_gamma96(ET.apply_matrix(cam[valid], mq10), g96))

    if n_valid < 10000:
        raise SystemExit(f"too few unclipped samples ({n_valid}); check the sampling range")
    tgt3, full, s2 = np.vstack(tgt3s), np.vstack(fulls), np.vstack(s2s)

    coef8, rms = ET.fit_coef8(s2, tgt3, sample=40000, seed=args.seed)
    pre = np.vstack([ET.student_prefix(c * ET.FULL14,
                                       np.asarray(t["matrix_q10"], np.int32),
                                       np.asarray(t["gamma96"], np.int32), coef8)
                     for c, t in zip(cams, tables)])
    n_clip = n_sampled - n_valid

    lum = full @ ET.MODEL_LUMA
    train, tune = split(lum, args.train_frac, args.seed, args.max_train, args.max_tune)
    lam, grid = G.fit_grid(pre, full, train, tune, grid_model=args.grid_model, lams=args.lams)
    post = G.apply_grid(pre, grid, args.grid_model)

    def score(idx):
        a, b = ET.to8(pre[idx]), ET.to8(post[idx])
        c = ET.to8(full[idx])
        d = ET.delta_e76(b, c)
        return dict(mae8=float(np.abs(b - c).mean()), de76=float(d.mean()),
                    p95=float(np.percentile(d, 95)), p99=float(np.percentile(d, 99)))

    train_score, tune_score = score(train), score(tune)
    version, sha = ET.edit_build()

    print(f"style {args.style}  table sources {len(table_arws)}  ({version}, sha {sha[:12]}...)")
    for t in tables:
        print(f"  {Path(t['arw']).name:34s} matrix_q10 {t['matrix_q10']}")
    print(f"synthetic {n_sampled} sampled  {n_valid} unclipped  "
          f"train {len(train)}  tune {len(tune)}")
    print("coef8:", [int(v) for v in coef8], f"rms {rms:.5f}")
    print(f"grid range [{int(grid.min())},{int(grid.max())}]  best lam {lam}")
    print(f"train MAE8 {train_score['mae8']:.3f} dE76 {train_score['de76']:.3f} "
          f"p95 {train_score['p95']:.3f} p99 {train_score['p99']:.3f}")
    print(f"tune  MAE8 {tune_score['mae8']:.3f} dE76 {tune_score['de76']:.3f} "
          f"p95 {tune_score['p95']:.3f} p99 {tune_score['p99']:.3f}")

    print("\nvalidation (real frames, no training pixels):")
    print(f"{'frame':34s} {'pixels':>9s} {'pre dE76':>9s} {'grid dE76':>10s} {'p95':>7s} {'p99':>7s}")
    rows = []
    for arw in args.validate:
        r = evaluate(arw, args.style, coef8, grid, args.grid_model, args.scale)
        rows.append(r)
        print(f"{Path(arw).name:34s} {r['pixels']:9d} {r['pre_de76']:9.3f} "
              f"{r['grid_de76']:10.3f} {r['grid_p95']:7.3f} {r['grid_p99']:7.3f}")

    if args.out:
        out.mkdir(parents=True, exist_ok=True)
        data = dict(style=args.style, table_sources=[t["arw"] for t in tables],
                    edit_version=version,
                    edit_arm64_sha256=sha, grid_model=args.grid_model, best_lam=lam,
                    samples=dict(sampled=n_sampled, unclipped=n_valid, clipped=n_clip,
                                 train=int(len(train)), tune=int(len(tune))),
                    table_sets=tables,
                    coef8=[int(v) for v in coef8], fit_rms=float(rms),
                    train=train_score, tune=tune_score,
                    grid=[[int(v) for v in row] for row in grid],
                    validation=rows)
        name = f"synthetic_{args.style}" + (f"_{args.tag}" if args.tag else "")
        path = out / f"{name}.json"
        path.write_text(json.dumps(data, indent=2), encoding="utf-8")
        print("wrote", path)


if __name__ == "__main__":
    main()
