#!/usr/bin/env python3
"""Compare the parsed Edit legacy teacher against an Edit-exported 16-bit TIF.

The TIF is 16-bit sRGB-encoded, values are 14-bit << 2 (``value % 4 == 0``), so
``TIF / 4`` lives in the same 0..16383 encoded domain as ``Look.render()``.

The teacher is evaluated on 8x8 CFA block means (the front end cannot render at
full sensor resolution without the full decoder).  TIF blocks are averaged in the
same encoded domain; blocks with visible texture are masked out so the
non-commutativity of averaging and the tone curve does not dominate.

Read-only: nothing is written to the camera.

    python new_training/A_target/compare_tif_teacher.py ARW [--tif FILE] [--style Standard] [--out DIR]
"""
import argparse
import json
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
REPO = ROOT.parent
for _p in (ROOT, REPO / "tools", REPO / "tools" / "look"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import edit_truth as ET  # noqa: E402


def read_tif14(path):
    """16-bit RGB TIF -> float 14-bit encoded, (H, W, 3)."""
    import tifffile
    a = tifffile.imread(str(path))
    if a.ndim != 3 or a.shape[2] != 3:
        raise SystemExit(f"expected (H, W, 3) TIF, got {a.shape}")
    if a.dtype != np.uint16:
        raise SystemExit(f"expected uint16 TIF, got {a.dtype}")
    return a.astype(np.float32) / 4.0


def block_mean(a, s):
    h, w = a.shape[0] // s * s, a.shape[1] // s * s
    return a[:h, :w].reshape(h // s, s, w // s, s, a.shape[2]).mean(axis=(1, 3))


def block_std(a, s):
    """Per-block max over channels of the spatial std (texture in the encoded domain)."""
    h, w = a.shape[0] // s * s, a.shape[1] // s * s
    rows = []
    for y in range(h // s):
        blk = a[y * s:(y + 1) * s, :w].reshape(s, w // s, s, a.shape[2])
        rows.append(blk.std(axis=(0, 2)).max(axis=-1))
    return np.stack(rows)


def metrics(name, pred, target, mask=None):
    """pred / target are 14-bit encoded; to8() expects the 0..1 normalization."""
    p, q = pred / ET.FULL14, target / ET.FULL14
    if mask is not None:
        p, q = p[mask], q[mask]
    a, b = ET.to8(p), ET.to8(q)
    d = ET.delta_e76(a, b)
    return dict(stage=name, mae8=float(np.abs(a - b).mean()),
                median8=float(np.median(np.abs(a - b))), de76_mean=float(d.mean()),
                de76_p95=float(np.percentile(d, 95)), de76_p99=float(np.percentile(d, 99)))


def trimmed_mae(diff, keep=0.9):
    a = np.abs(diff).ravel()
    a.sort()
    return float(a[:max(1, int(a.size * keep))].mean())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("arw")
    ap.add_argument("--tif", help="16-bit TIF exported by Edit (default: same stem .TIF)")
    ap.add_argument("--style", default="Standard")
    ap.add_argument("--scale", type=int, default=8)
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
    # Match the TIF crop exactly: raw rows/cols 12.., 6000x4000 before block averaging.
    R.CROP = dict(left=12, top=12, width=6000, height=4000)

    tif_path = Path(args.tif) if args.tif else Path(args.arw).with_suffix(".TIF")
    tif14 = read_tif14(tif_path)
    blocks = block_mean(tif14, args.scale)
    flat = block_std(tif14, args.scale) <= args.flat_std

    version, sha = ET.edit_build()
    lin, look, looks = ET.load(args.arw, args.style, scale=args.scale)
    render = np.asarray(look.render(np.asarray(lin, np.float64)), np.float32)

    if render.shape != blocks.shape:
        raise SystemExit(f"shape mismatch: teacher {render.shape} vs TIF blocks {blocks.shape}")

    # Coarse block-offset search, trimmed mean so texture edges do not dominate.
    best = (0, 0, float("inf"))
    H, W = render.shape[:2]
    for dy in range(-args.max_offset, args.max_offset + 1):
        for dx in range(-args.max_offset, args.max_offset + 1):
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
    rend = render[ry, rx]
    tgt = blocks[ty, tx]
    mflat = flat[ty, tx]

    bias = (ET.to8(rend[mflat] / ET.FULL14) - ET.to8(tgt[mflat] / ET.FULL14)).mean(axis=0)
    rows = [metrics("all blocks", rend, tgt),
            metrics("flat blocks", rend, tgt, mflat)]

    print(f"ARW  {args.arw}")
    print(f"TIF  {tif_path}  {tif14.shape}  {version} tables (sha {sha[:12]}...)")
    print(f"teacher {render.shape}  scale {args.scale}  offset dy={dy} dx={dx} (blocks)")
    print(f"flat blocks: {int(mflat.sum())}/{mflat.size} ({100.0 * mflat.mean():.1f}%), "
          f"block std <= {args.flat_std} (14-bit)")
    print(f"mean bias R/G/B on flat blocks (8-bit): {bias[0]:+.2f} {bias[1]:+.2f} {bias[2]:+.2f}")
    print()
    print(f"{'stage':24s} {'MAE8':>8s} {'med8':>7s} {'dE76 mean':>10s} {'p95':>8s} {'p99':>8s}")
    for r in rows:
        print(f"{r['stage']:24s} {r['mae8']:8.3f} {r['median8']:7.3f} {r['de76_mean']:10.3f} "
              f"{r['de76_p95']:8.3f} {r['de76_p99']:8.3f}")
    print("\nTIF is 16-bit sRGB-encoded, teacher and TIF both normalized to 0..16383; "
          "MAE8 is on the 0..255 scale (14-bit / 64).")
    print(f"note: TIF was exported by a different Edit build; tables are {version}.")

    if args.out:
        out.mkdir(parents=True, exist_ok=True)
        data = dict(arw=args.arw, tif=str(tif_path), style=args.style, scale=args.scale,
                    edit_version=version, edit_arm64_sha256=sha,
                    offset_blocks=[dy, dx], flat_std=args.flat_std,
                    flat_blocks=dict(used=int(mflat.sum()), total=int(mflat.size)),
                    bias8=[round(float(v), 4) for v in bias], stages=rows)
        path = out / f"tifcmp_{Path(args.arw).stem}_{args.style}.json"
        path.write_text(json.dumps(data, indent=2), encoding="utf-8")
        print("wrote", path)


if __name__ == "__main__":
    main()
