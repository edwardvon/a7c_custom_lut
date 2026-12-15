#!/usr/bin/env python3
"""Calibrate the A7C 3x3 base matrix for ``LinearBase`` from ARW + Edit ST TIFF pairs.

``LinearBase`` currently assumes white-balanced camera RGB is already linear sRGB
(``srgb_encode(camera01 / white)``).  Following the upstream
``training/calibrate_model.py`` idea, this script fits a row-sum-1 3x3 matrix
camera-linear -> linear sRGB against the camera's own Standard (ST) 16-bit TIFF
exports (values are 14-bit display codes << 2), with a per-pair spatial holdout.

The ST TIFF is the full Standard render (MainGamma tone curve + chroma stages), so
a bare 3x3 can only correct colour mixing, not the tone curve.  The script therefore
reports the residual split and only recommends activating the matrix when the
holdout ΔE00 improves consistently across pairs; otherwise ``matrix`` is identity
and ``recommended`` is false.  Activate with ``fit_target.py --base-matrix JSON``;
it only affects the ``LinearBase`` path (cube targets), never the Edit/DCP bases.

Read-only: reads ``baseline/*.arw`` and same-stem ``.TIF``, writes one JSON under
the repository root.

    python new_training_v11/B_fit/calibrate_base.py
    python new_training_v11/B_fit/calibrate_base.py --arw baseline/iso100.arw
"""
from __future__ import annotations

import argparse
import hashlib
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
from pipeline import metrics as M  # noqa: E402
from pipeline.dcp import srgb_decode, srgb_encode  # noqa: E402
from pipeline.targets import RAW_WHITE  # noqa: E402


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _read_tif_uncompressed(path: Path) -> np.ndarray:
    """Minimal uncompressed 16-bit RGB TIFF reader (used when tifffile is absent)."""
    from PIL import Image
    with Image.open(path) as im:
        t = im.tag_v2
        w, h = int(t[256]), int(t[257])
        bits = tuple(t[258]) if isinstance(t[258], (tuple, list)) else (int(t[258]),)
        comp = int(t.get(259, 1))
        spp = int(t.get(277, 3))
        planar = int(t.get(284, 1))
        offsets = t.get(273)
        counts = t.get(279)
    if comp != 1 or planar != 1 or bits != (16, 16, 16) or spp != 3:
        raise SystemExit(f"unsupported TIFF layout at {path}: compression={comp} "
                         f"bits={bits} spp={spp} planar={planar}")
    offsets = [offsets] if isinstance(offsets, int) else list(offsets)
    counts = [counts] if isinstance(counts, int) else list(counts)
    with open(path, "rb") as f:
        endian = "<" if f.read(2) == b"II" else ">"
        chunks = []
        for off, cnt in zip(offsets, counts):
            f.seek(int(off))
            buf = np.frombuffer(f.read(int(cnt)), dtype=endian + "u2")
            chunks.append(buf.reshape(-1, w, spp))
    a = np.concatenate(chunks, axis=0)
    return np.ascontiguousarray(a[:h])


def read_tif14(path: Path) -> np.ndarray:
    """16-bit RGB TIF -> float 14-bit display codes, (H, W, 3)."""
    try:
        import tifffile
        a = tifffile.imread(str(path))
    except ImportError:
        a = _read_tif_uncompressed(path)
    if a.ndim != 3 or a.shape[2] != 3 or a.dtype != np.uint16:
        raise SystemExit(f"expected (H, W, 3) uint16 TIF at {path}, got {a.shape} {a.dtype}")
    return a.astype(np.float32) / 4.0


def block_mean(a: np.ndarray, s: int) -> np.ndarray:
    h, w = a.shape[0] // s * s, a.shape[1] // s * s
    return a[:h, :w].reshape(h // s, s, w // s, s, a.shape[2]).mean(axis=(1, 3))


def block_std(a: np.ndarray, s: int) -> np.ndarray:
    """Per-block max over channels of the spatial std (texture in the encoded domain)."""
    h, w = a.shape[0] // s * s, a.shape[1] // s * s
    rows = []
    for y in range(h // s):
        blk = a[y * s:(y + 1) * s, :w].reshape(s, w // s, s, a.shape[2])
        rows.append(blk.std(axis=(0, 2)).max(axis=-1))
    return np.stack(rows)


def trimmed_mae(diff: np.ndarray, keep: float = 0.9) -> float:
    a = np.abs(diff).ravel()
    a.sort()
    return float(a[:max(1, int(a.size * keep))].mean())


def score(pred01: np.ndarray, tgt01: np.ndarray) -> dict:
    """ΔE00 / ΔE76 on display sRGB 0..1."""
    a8 = np.clip(np.asarray(pred01, np.float64), 0.0, 1.0) * 255.0
    b8 = np.clip(np.asarray(tgt01, np.float64), 0.0, 1.0) * 255.0
    d76 = ET.delta_e76(a8, b8)
    d00 = M.delta_e00_from_lab(ET.srgb_to_lab(a8), ET.srgb_to_lab(b8))
    return dict(pixels=int(len(d00)), mae8=float(np.abs(a8 - b8).mean()),
                de76_mean=float(d76.mean()),
                de00_mean=float(d00.mean()),
                de00_p95=float(np.percentile(d00, 95)),
                de00_p99=float(np.percentile(d00, 99)))


def find_tif(arw: Path) -> Path | None:
    """Same-stem .TIF/.tif next to the ARW (case-insensitive)."""
    for q in sorted(arw.parent.iterdir()):
        if q.is_file() and q.stem.lower() == arw.stem.lower() and q.suffix.lower() == ".tif":
            return q
    return None


def collect_pair(arw: Path, tif: Path, style: str, scale: int, white: float,
                 flat_std: float, max_offset: int):
    """Load one ARW+TIF pair, align on blocks, return (X, Y, tgt, train_mask, info)."""
    import sony_render as R
    R.CROP = dict(left=12, top=12, width=6000, height=4000)

    tif14 = read_tif14(tif)
    blocks = block_mean(tif14, scale)
    std_map = block_std(tif14, scale)

    lin, _look, _looks = ET.load(str(arw), style, scale=scale)
    lin = np.asarray(lin, np.float64)
    if lin.shape != blocks.shape:
        raise SystemExit(f"shape mismatch for {arw.name}: raw {lin.shape} vs TIF {blocks.shape}")

    # Normalized camera-linear (LinearBase without matrix) in display sRGB, used only
    # for block alignment against the TIF.
    cam = np.clip(lin / (ET.FULL14 * white), 0.0, 1.0)
    approx = srgb_encode(cam)
    tgt01 = np.clip(blocks / ET.FULL14, 0.0, 1.0)

    best = (0, 0, float("inf"))
    H, W = approx.shape[:2]
    for dy in range(-max_offset, max_offset + 1):
        for dx in range(-max_offset, max_offset + 1):
            ry = slice(max(0, dy), H + min(0, dy))
            rx = slice(max(0, dx), W + min(0, dx))
            ty = slice(max(0, -dy), H + min(0, -dy))
            tx = slice(max(0, -dx), W + min(0, -dx))
            err = trimmed_mae(approx[ry, rx] - tgt01[ty, tx])
            if err < best[2]:
                best = (dy, dx, err)
    dy, dx, _ = best
    ry = slice(max(0, dy), H + min(0, dy))
    rx = slice(max(0, dx), W + min(0, dx))
    ty = slice(max(0, -dy), H + min(0, -dy))
    tx = slice(max(0, -dx), W + min(0, -dx))
    cam = cam[ry, rx]
    tgt_disp = tgt01[ty, tx]
    std = std_map[ty, tx]

    # Unclipped, non-too-dark blocks; decoded linear target values.  High-ISO
    # pairs (iso6400) are noisy, so relax the flat threshold until we have enough
    # samples, recording the threshold actually used.
    base_keep = ((tgt_disp.max(axis=-1) < 0.98)
                 & (tgt_disp.min(axis=-1) > 0.02)
                 & (cam.max(axis=-1) < 0.98))
    used_std = flat_std
    for factor in (1.0, 2.0, 4.0, 8.0):
        used_std = flat_std * factor
        keep = base_keep & (std <= used_std)
        if int(keep.sum()) >= 1000:
            break
    X = cam[keep]
    Y = srgb_decode(tgt_disp[keep])
    rng = np.random.default_rng(sum(map(ord, arw.stem)))
    train = rng.random(len(X)) < 0.8
    info = dict(arw=str(arw), tif=str(tif),
                arw_sha256=sha256_file(arw), tif_sha256=sha256_file(tif),
                offset_blocks=[int(dy), int(dx)], flat_std_used=used_std,
                flat_blocks=int((std <= used_std).sum()), total_blocks=int(std.size),
                samples=int(len(X)), train_samples=int(train.sum()),
                holdout_samples=int((~train).sum()))
    return X, Y, tgt_disp[keep], train, info


def _rows_from_ab(ab: np.ndarray) -> np.ndarray:
    """6 params [a0,b0,a1,b1,a2,b2] -> 3x3 rows [a_i, b_i, 1-a_i-b_i] (row sum 1)."""
    p = np.asarray(ab, np.float64).reshape(3, 2)
    a, b = p[:, 0], p[:, 1]
    return np.column_stack((a, b, 1.0 - a - b))


def rowsum1_linear_fit(X: np.ndarray, Y: np.ndarray, passes: int = 2,
                       keep: float = 0.95) -> np.ndarray:
    """Row-sum=1 constrained 3x3 least squares (row-vector: Y ~ X @ M.T).

    Preserves neutrals: the white anchor already fixes exposure, so the base matrix
    must only rotate/mix colour, never brighten (row sums = 1).
    """
    d = np.column_stack((X[:, 0] - X[:, 2], X[:, 1] - X[:, 2]))
    keep_mask = np.ones(len(X), dtype=bool)
    ab = np.zeros(6)
    for p in range(passes + 1):
        ab_list = []
        for out in range(3):
            rhs = Y[:, out] - X[:, 2]
            coef, *_ = np.linalg.lstsq(d[keep_mask], rhs[keep_mask], rcond=None)
            ab_list.append(coef)
        ab = np.concatenate(ab_list)
        if p == passes:
            break
        resid = np.abs(X @ _rows_from_ab(ab).T - Y).max(axis=1)
        keep_mask = resid <= np.percentile(resid, keep * 100.0)
    return _rows_from_ab(ab)


def display_fit(X: np.ndarray, tgt: np.ndarray, init: np.ndarray,
                max_nfev: int = 80) -> np.ndarray:
    """Refit the 3x3 directly in display sRGB (what LinearBase renders), soft-L1 loss.

    The linear-domain lstsq is only the initial guess: Standard's tone curve means a
    linear 3x3 fit is biased by the gamma/contrast difference.  Row sums stay 1.
    """
    from scipy.optimize import least_squares

    def resid(ab):
        M3 = _rows_from_ab(ab)
        return (srgb_encode(np.clip(X @ M3.T, 0.0, 1.0)) - tgt).ravel()

    ab0 = init[:, :2].reshape(-1)
    res = least_squares(resid, ab0, loss="soft_l1", f_scale=0.10,
                        max_nfev=max_nfev, method="trf")
    return _rows_from_ab(res.x)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--arw", nargs="*", default=None,
                    help="ARW files (default: all baseline/*.arw with a same-stem .TIF)")
    ap.add_argument("--baseline-dir", default=str(REPO / "baseline"))
    ap.add_argument("--style", default="Standard")
    ap.add_argument("--scale", type=int, default=8)
    ap.add_argument("--white", type=float, default=float(RAW_WHITE))
    ap.add_argument("--flat-std", type=float, default=60.0,
                    help="max per-block spatial std (14-bit) still counted as flat")
    ap.add_argument("--max-offset", type=int, default=2, help="block offset search radius")
    ap.add_argument("--max-fit-samples", type=int, default=30000,
                    help="per-pair subsample cap so every scene contributes evenly")
    ap.add_argument("--min-gain", type=float, default=0.02,
                    help="minimum pooled holdout ΔE00 improvement to recommend the matrix")
    ap.add_argument("--max-pair-regress", type=float, default=0.25,
                    help="max allowed per-pair holdout ΔE00 regression")
    ap.add_argument("--out", default=str(ROOT / "calibration" / "a7c_base_matrix.json"),
                    help="output JSON under the repository root")
    args = ap.parse_args()

    out = Path(args.out).resolve()
    if REPO not in out.parents and out != REPO:
        raise SystemExit(f"--out must stay under {REPO}")

    if args.arw:
        pairs = []
        for item in args.arw:
            arw = Path(item)
            tif = find_tif(arw)
            if tif is None:
                raise SystemExit(f"no same-stem .TIF found for {arw}")
            pairs.append((arw, tif))
    else:
        base = Path(args.baseline_dir)
        pairs = []
        for arw in sorted(base.glob("*.arw")):
            tif = find_tif(arw)
            if tif is not None:
                pairs.append((arw, tif))
    if not pairs:
        raise SystemExit("no ARW+TIF pairs found")

    rng = np.random.default_rng(0)
    collected = []
    fit_x, fit_y, fit_t = [], [], []
    print(f"{'pair':22s} {'offset':>9s} {'flat':>6s} {'samples':>8s} "
          f"{'std':>6s}", flush=True)
    for arw, tif in pairs:
        X, Y, tgt, train, info = collect_pair(arw, tif, args.style, args.scale, args.white,
                                              args.flat_std, args.max_offset)
        if int(train.sum()) < 500:
            raise SystemExit(f"too few flat training samples for {arw.name}: {int(train.sum())}")
        collected.append((X, Y, tgt, train, info))
        Xt, Yt, tt = X[train], Y[train], tgt[train]
        if len(Xt) > args.max_fit_samples:
            idx = rng.choice(len(Xt), args.max_fit_samples, replace=False)
            fit_x.append(Xt[idx]); fit_y.append(Yt[idx]); fit_t.append(tt[idx])
        else:
            fit_x.append(Xt); fit_y.append(Yt); fit_t.append(tt)
        print(f"{arw.stem:22s} {info['offset_blocks']!s:>9s} "
              f"{info['flat_blocks']:6d} {info['samples']:8d} "
              f"{info['flat_std_used']:6.0f}", flush=True)

    X = np.vstack(fit_x)
    Y = np.vstack(fit_y)
    tgt = np.vstack(fit_t)
    M_lin = rowsum1_linear_fit(X, Y)
    M_fit = display_fit(X, tgt, M_lin)

    def holdout_scores(M3):
        before, after = [], []
        for Xp, Yp, tp, train, _info in collected:
            ho = ~train
            before.append(score(srgb_encode(Xp[ho]), tp[ho]))
            after.append(score(srgb_encode(np.clip(Xp[ho] @ M3.T, 0.0, 1.0)), tp[ho]))
        return before, after

    ho_before, ho_after = holdout_scores(M_fit)
    pooled_before = float(np.mean([s["de00_mean"] for s in ho_before]))
    pooled_after = float(np.mean([s["de00_mean"] for s in ho_after]))
    gain = pooled_before - pooled_after
    worst_regress = float(max(a["de00_mean"] - b["de00_mean"]
                              for a, b in zip(ho_after, ho_before)))
    recommend = bool(gain > args.min_gain and worst_regress <= args.max_pair_regress)
    M_selected = M_fit if recommend else np.eye(3)

    rows = []
    print()
    print(f"{'pair':22s} {'holdout ΔE00 before':>20s} {'after':>8s} {'delta':>8s}", flush=True)
    for (Xp, Yp, tp, train, info), hb, ha in zip(collected, ho_before, ho_after):
        rows.append(dict(arw=info["arw"], tif=info["tif"],
                         arw_sha256=info["arw_sha256"], tif_sha256=info["tif_sha256"],
                         offset_blocks=info["offset_blocks"],
                         flat_std_used=info["flat_std_used"],
                         flat_blocks=info["flat_blocks"], total_blocks=info["total_blocks"],
                         samples=info["samples"], holdout_samples=info["holdout_samples"],
                         holdout_before=hb, holdout_after=ha))
        print(f"{Path(info['arw']).stem:22s} {hb['de00_mean']:20.3f} "
              f"{ha['de00_mean']:8.3f} {ha['de00_mean'] - hb['de00_mean']:+8.3f}", flush=True)

    data = dict(
        schema="a7c-base-matrix/1",
        description="A7C LinearBase 3x3 matrix: white-balanced camera-linear -> linear sRGB "
                    "fitted to Edit Standard (ST) 16-bit TIFF pairs (row sums = 1)",
        style=args.style, white_point=args.white, scale=args.scale,
        flat_std=args.flat_std, max_offset=args.max_offset,
        recommended=recommend,
        selected=("fitted" if recommend else "identity"),
        reason=("holdout ΔE00 improved consistently" if recommend else
                "ST TIFF residual is dominated by the Standard tone curve / per-pair "
                "variance; 3x3 colour mixing does not improve holdout ΔE00 enough"),
        matrix=[[round(float(v), 8) for v in row] for row in M_selected],
        matrix_fitted=[[round(float(v), 8) for v in row] for row in M_fit],
        matrix_linear_init=[[round(float(v), 8) for v in row] for row in M_lin],
        row_sums=[round(float(v), 6) for v in M_fit.sum(axis=1)],
        gate=dict(min_gain=args.min_gain, max_pair_regress=args.max_pair_regress,
                  pooled_holdout_before=round(pooled_before, 4),
                  pooled_holdout_after=round(pooled_after, 4),
                  gain=round(gain, 4), worst_pair_regress=round(worst_regress, 4)),
        pairs=rows,
        aggregate=dict(train_samples=int(len(X)),
                       train_before=score(srgb_encode(X), tgt),
                       train_after=score(srgb_encode(np.clip(X @ M_fit.T, 0.0, 1.0)), tgt)),
    )
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(data, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    print()
    print("fitted matrix (row-vector @ M.T):")
    for row, rs in zip(M_fit, data["row_sums"]):
        print("  [" + " ".join(f"{v:8.5f}" for v in row) + f"]  row sum {rs:.4f}")
    print(f"pooled holdout ΔE00: {pooled_before:.3f} -> {pooled_after:.3f} "
          f"(gain {gain:+.3f}, worst pair regress {worst_regress:+.3f})")
    print(f"decision: {'USE fitted matrix' if recommend else 'KEEP identity'} "
          f"(selected={data['selected']})")
    print("wrote", out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
