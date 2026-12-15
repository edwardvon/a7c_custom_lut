#!/usr/bin/env python3
"""Compare the four-stage model against the Edit legacy chain on the same ARW.

Reports, on the pixels the model sees (front_end_sony with DRO off):
  stage 1   model matrix_q10          vs Edit legacy LinearMatrix
  stage 1-2 + model gamma96           vs LinearMatrix -> MainGamma
  stage 3   fitted coef8              vs RGB2YCC -> AreaComp -> ChromaSuppress
  full      model prefix (no grid)    vs the whole Edit chain incl. YGamma/YCC2RGB

The last row is the residual the 405-node grid has to absorb (the model cannot express
YGamma in stages 1-3).  Read-only: nothing is written to the camera.

    python new_training/eval_edit_vs_model.py ARW [--style Standard] [--scale 8] [--out DIR]
"""
import argparse
import json
from pathlib import Path

import numpy as np

import edit_truth as ET


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("arw")
    ap.add_argument("--style", default="Standard")
    ap.add_argument("--scale", type=int, default=8)
    ap.add_argument("--no-full", action="store_true", help="skip the whole-chain render")
    ap.add_argument("--out", help="output directory under the repository root (JSON)")
    args = ap.parse_args()
    if args.out:
        out = Path(args.out).resolve()
        if ET.REPO not in out.parents and out != ET.REPO:
            raise SystemExit(f"--out must stay under {ET.REPO}")

    version, sha = ET.edit_build()
    lin, look, looks = ET.load(args.arw, args.style, scale=args.scale)
    mq10 = ET.matrix_q10(looks[args.style])
    g96 = ET.sample_gamma96(look.gamma)
    white = ET.white_for_matrix(mq10)

    lin = np.asarray(lin, np.float64)
    lin01 = lin / ET.FULL14
    teacher = ET.teacher_stages(look, lin)

    # stage 1: legacy LinearMatrix
    s1 = ET.apply_matrix(lin01, mq10)
    lm14 = np.stack([p.astype(np.float64) for p in teacher["lm14"]], -1)
    mae1_14 = float(np.abs(s1 * ET.FULL14 - lm14).mean())

    # stage 2: MainGamma vs the 96-point sampling
    s2 = ET.apply_gamma96(s1, g96)
    enc14 = np.stack([p.astype(np.float64) for p in teacher["enc14"]], -1)
    mae2_8 = float(np.abs(ET.to8(s2) - ET.to8(enc14 / ET.FULL14)).mean())

    # stage 3: fit the 8 chroma coefficients to RGB2YCC -> AreaComp -> ChromaSuppress
    tgt3 = np.stack([p.astype(np.float64) for p in teacher["rgb14"]], -1) / ET.FULL14
    coef8, rms = ET.fit_coef8(s2, tgt3)
    s3 = ET.chroma_quantized(s2.reshape(-1, 3), coef8).reshape(tgt3.shape)
    m3 = ET.summarize("stage 3 (coef8)", ET.to8(s3), ET.to8(tgt3))

    rows = [dict(stage="stage 1 (matrix_q10)", mae8=mae1_14 / 64.0, mae14=mae1_14),
            dict(stage="stage 2 (gamma96)", mae8=mae2_8),
            m3]

    if not args.no_full:
        full = np.asarray(look.render(lin), np.float64) / 64.0
        rows.append(ET.summarize("full (pre-grid)", ET.to8(s3), full))

    print(f"Edit {version}  sha256 {sha[:12]}...  style {args.style}  {args.arw}")
    print("matrix_q10:", [int(v) for v in mq10])
    print("white:", [round(float(v), 6) for v in white])
    print("gamma96 head:", [int(v) for v in g96[:12]], "tail:", [int(v) for v in g96[-4:]])
    print("coef8:", [int(v) for v in coef8], f"(fit rms {rms:.4f})")
    print()
    def cell(v):
        return f"{v:8.3f}" if v == v else f"{'-':>8s}"

    print(f"{'stage':24s} {'MAE8':>8s} {'dE76 mean':>10s} {'p95':>8s} {'p99':>8s}")
    for r in rows:
        print(f"{r['stage']:24s} {r['mae8']:8.3f} {cell(r.get('de76_mean', float('nan'))):>10s} "
              f"{cell(r.get('de76_p95', float('nan'))):>8s} {cell(r.get('de76_p99', float('nan'))):>8s}")
    print("\nMAE8 is on the 0..255 scale (14-bit value / 64).")

    if args.out:
        out.mkdir(parents=True, exist_ok=True)
        data = dict(arw=args.arw, style=args.style, edit_version=version, edit_arm64_sha256=sha,
                    matrix_q10=[int(v) for v in mq10],
                    white=[round(float(v), 6) for v in white],
                    gamma96=[int(v) for v in g96],
                    coef8=[int(v) for v in coef8], fit_rms=rms,
                    stages=rows)
        path = out / f"eval_{Path(args.arw).stem}_{args.style}.json"
        path.write_text(json.dumps(data, indent=2), encoding="utf-8")
        print("wrote", path)


if __name__ == "__main__":
    main()
