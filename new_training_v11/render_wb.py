#!/usr/bin/env python3
"""Render an ARW with the deployed 1-D WB model (runtime chain).

This is the inference path that firmware will run, kept in Python as a reference:

    ycc_params --project--> t --polynomial--> coef8(8 ints)
    ARW --front end--> linear14 --matrix_q10--> gamma96--> student_prefix(coef8)
        --shared 405 grid--> output

Nothing is fitted here; the stage-1/2 tables, axis, polynomial and grid all come
from the JSON written by ``fit_coef8_wb.py --shared-grid``, so the only per-shot
input is ``ycc_params``.  Each frame is scored against the Edit teacher on the
same pixels.

    python new_training/render_wb.py baseline/iso100.arw tmp/shots/DSC09317.ARW \
        --out-json tmp/new_training/wb/render_check.json
"""
import argparse
import json
from pathlib import Path

import numpy as np

import edit_truth as ET
import grid405 as G
from pipeline import metrics as M

def load_model(path, style):
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    if data.get("style") != style:
        raise SystemExit(f"model style {data.get('style')!r} != {style!r}")
    shared = data.get("shared_grid")
    if not shared:
        raise SystemExit("model has no shared_grid; rerun fit_coef8_wb.py --shared-grid")
    table = data.get("table")
    if not table:
        raise SystemExit("model has no table; rerun fit_coef8_wb.py")
    axis = data["axis"]
    y_day = np.asarray(axis["y_day"], np.float64)
    direction = np.asarray(axis["direction"], np.float64)
    deg = int(data["deployed_deg"])
    poly = np.asarray(data["models"][str(deg)]["poly"], np.float64)
    return dict(y_day=y_day, direction=direction,
                denom=float(axis["denom"]), deg=deg, poly=poly,
                matrix_q10=np.asarray(table["matrix_q10"], np.int32),
                gamma96=np.asarray(table["gamma96"], np.int32),
                grid=np.asarray(shared["grid"], np.int64),
                edit_version=data.get("edit_version"),
                edit_sha=data.get("edit_arm64_sha256"))


def coeffs_for(model, ycc):
    delta = np.asarray(ycc, np.float64) - model["y_day"]
    t = float(delta @ model["direction"] / model["denom"])
    off = float(np.linalg.norm(delta - t * model["direction"]))
    t_pow = np.array([t ** k for k in range(model["deg"] + 1)])
    coef = np.rint(t_pow @ model["poly"]).ravel().astype(np.int64)
    return t, off, coef


def score_frame(lin_flat, matrix_q10, gamma96, coef8, grid, target01,
                grid_model="nonlinear"):
    """Run one frame through the runtime chain and score it against a reference.

    ``lin_flat`` is camera-linear (N, 3); ``target01`` is display sRGB (N, 3) in
    0..1.  The chain is the deployed one: stage-2 tables -> coef8 -> shared grid.
    """
    pre = ET.student_prefix(lin_flat, matrix_q10, gamma96, coef8)
    post = G.apply_grid(pre, grid, grid_model)
    target01 = np.asarray(target01, np.float64).reshape(-1, 3)
    mask = M.luma_mask(target01)
    a, b, c = ET.to8(pre[mask]), ET.to8(post[mask]), ET.to8(target01[mask])
    d_pre, d_post = ET.delta_e76(a, c), ET.delta_e76(b, c)
    e_pre = M.delta_e00_from_lab(G.srgb_to_lab(a), G.srgb_to_lab(c))
    e_post = M.delta_e00_from_lab(G.srgb_to_lab(b), G.srgb_to_lab(c))
    return dict(pixels=int(mask.sum()),
                pre_mae8=float(np.abs(a - c).mean()), pre_de76=float(d_pre.mean()),
                pre_de00=float(e_pre.mean()),
                grid_mae8=float(np.abs(b - c).mean()), grid_de76=float(d_post.mean()),
                grid_de00=float(e_post.mean()),
                grid_p95=float(np.percentile(d_post, 95)),
                grid_p99=float(np.percentile(d_post, 99)),
                grid_de00_p95=float(np.percentile(e_post, 95)))


def evaluate(arw, style, model, scale):
    lin, look, looks = ET.load(arw, style, scale=scale)
    ycc = np.asarray(look.ycc_params, np.float64)
    t, off, coef = coeffs_for(model, ycc)
    lin_flat = np.asarray(lin, np.float64).reshape(-1, 3)
    full = np.asarray(look.render(lin), np.float64).reshape(-1, 3) / ET.FULL14
    scores = score_frame(lin_flat, model["matrix_q10"], model["gamma96"], coef,
                         model["grid"], full)
    return dict(arw=str(arw), t=t, off_axis=off,
                off_rel=off / float(np.sqrt(model["denom"])), coef8=[int(v) for v in coef],
                matrix_ok=bool(np.array_equal(ET.matrix_q10(looks[style]), model["matrix_q10"])),
                gamma_ok=bool(np.array_equal(ET.sample_gamma96(look.gamma), model["gamma96"])),
                **scores)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("arws", nargs="+", help="ARWs to render through the deployed model")
    ap.add_argument("--style", default="Standard")
    ap.add_argument("--model", help="model JSON (default tmp/new_training/wb/coef8_wb_<style>.json)")
    ap.add_argument("--scale", type=int, default=8, help="evaluation downscale")
    ap.add_argument("--out-json", help="write per-frame results under the repository root")
    args = ap.parse_args()
    model_path = args.model or f"tmp/new_training/wb/coef8_wb_{args.style}.json"
    out = None
    if args.out_json:
        out = Path(args.out_json).resolve()
        if ET.REPO not in out.parents and out != ET.REPO:
            raise SystemExit(f"--out-json must stay under {ET.REPO}")

    model = load_model(model_path, args.style)
    print(f"style {args.style}  poly deg {model['deg']}  grid {model['grid'].shape} "
          f"range [{int(model['grid'].min())},{int(model['grid'].max())}]  "
          f"edit {model['edit_version']}")

    rows = []
    for arw in args.arws:
        r = evaluate(arw, args.style, model, args.scale)
        rows.append(r)
        flags = "" if (r["matrix_ok"] and r["gamma_ok"]) else \
            f"  [matrix_ok={r['matrix_ok']} gamma_ok={r['gamma_ok']}]"
        print(f"{Path(arw).name:26s} t={r['t']:6.3f} off={r['off_rel'] * 100:4.1f}% "
              f"coef {r['coef8']}  pre dE76 {r['pre_de76']:5.3f}  "
              f"grid dE76 {r['grid_de76']:5.3f}{flags}")

    if out:
        out.parent.mkdir(parents=True, exist_ok=True)
        out.write_text(json.dumps(dict(style=args.style, model=str(model_path),
                                       edit_version=model["edit_version"],
                                       edit_arm64_sha256=model["edit_sha"],
                                       frames=rows), indent=2), encoding="utf-8")
        print("wrote", out)


if __name__ == "__main__":
    main()
