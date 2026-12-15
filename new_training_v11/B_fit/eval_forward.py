#!/usr/bin/env python3
"""Cross-model offline evaluation of fitted looks (camera-domain robustness).

Fitting and replay share one forward, so they can only prove *in-model*
convergence.  The neutral probe bundle (2026-12-06) confirmed the camera's
405-grid stage works on full-range 8-bit BT.601 YUV codes *after* gamma, with
no chroma companding; that is the ``full601_yuv`` domain and the default below.
The other four variants stay only as a cross-check / regression guard.

This script re-renders every fitted recipe under five camera-side hypotheses and
compares each against the look's own target (the Edit/cube/DCP reference the
recipe was fitted to):

    full601_yuv      full601 + delta in YCbCr (CALIBRATED; equals grid405 "linear")
    nonlinear        full601 + companded chroma + delta in YCbCr (old, disproven)
    full601_rgb      full601 coords + delta added to RGB
    limited601_yuv   limited BT.601 coords (A7C II reference) + YCbCr delta
    limited601_rgb   limited BT.601 coords + RGB delta

Deliberately *not* modelled: gamma96 resampling onto the camera's native 9-seg
axes, the firmware's trilinear/tetrahedral choice, grid logical->physical
permutation on the device, JPEG/video rendering, DRO and lens correction.
``--camera-model none`` restores the old UNCALIBRATED report.

    python new_training/B_fit/eval_forward.py --fit-dir tmp/zve10port18_linear/out
"""
from __future__ import annotations

import argparse
import json
import sys
import warnings
import zlib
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
import look_layout  # noqa: E402
from pipeline import metrics as M  # noqa: E402
from pipeline import replay  # noqa: E402
from pipeline.targets import make_target  # noqa: E402

DEFAULT_ARWS = [
    "baseline/iso100.arw",
    "baseline/iso200.arw",
    "baseline/iso6400.arw",
    "baseline/iso100_lowlight.arw",
    "baseline/iso200_lowlight.arw",
    "baseline/iso6400_lowlight.arw",
    "tmp/shots/DSC09287.ARW",
    "tmp/shots/DSC09317.ARW",
    "tmp/shots/DSC09375.ARW",
]

VARIANTS = {
    "nonlinear": dict(limited=False, compand=True, delta="yuv",
                      label="full601 + companded chroma + YCbCr delta (old default)"),
    "full601_yuv": dict(limited=False, compand=False, delta="yuv",
                        label="full601 + YCbCr delta (ZVE10 pipeline_model / new linear fit)"),
    "full601_rgb": dict(limited=False, compand=False, delta="rgb",
                        label="full601 coords + delta added to RGB"),
    "limited601_yuv": dict(limited=True, compand=False, delta="yuv",
                           label="limited601 coords (A7C II reference) + YCbCr delta"),
    "limited601_rgb": dict(limited=True, compand=False, delta="rgb",
                           label="limited601 coords + delta added to RGB"),
}

SHORT = {
    "nonlinear": "nl", "full601_yuv": "ful_y", "full601_rgb": "ful_r",
    "limited601_yuv": "lim_y", "limited601_rgb": "lim_r",
}

UNMODELLED = [
    "gamma96 resampled onto the camera's native 9-segment axes (stub_fl4.c)",
    "firmware interpolation order (trilinear vs tetrahedral) and clamping",
    "grid logical->physical permutation actually applied on the device",
    "in-camera JPEG/video tone, DRO and lens correction",
]


# --------------------------------------------------------------------------- variants

def _coords_limited(ycc):
    """Full601 YCbCr -> A7C II limited-code coordinates (see zve10_grid_forward)."""
    out = np.empty_like(ycc)
    out[:, 0] = (ycc[:, 0] - 16.0 / 255.0) * 255.0 / 219.0
    out[:, 1:] = ycc[:, 1:] * 255.0 / 224.0
    return out


def _uncoords_limited(coords):
    out = np.empty_like(coords)
    out[:, 0] = coords[:, 0] * 219.0 / 255.0 + 16.0 / 255.0
    out[:, 1:] = coords[:, 1:] * 224.0 / 255.0
    return out


def apply_variant(pre, grid, name):
    v = VARIANTS[name]
    if v["compand"]:
        z = G.compress_ycc(pre @ G.M_RGB2YCC.T)
        delta = (G.build_grid_design(z, "nonlinear") @ grid) / 256.0
        return np.clip(G.expand_ycc(z + delta) @ G.M_YCC2RGB.T, 0.0, 1.0)
    ycc = pre @ G.M_RGB2YCC.T
    coords = _coords_limited(ycc) if v["limited"] else ycc
    delta = (G.build_trilinear_matrix(coords) @ grid) / 256.0
    if v["delta"] == "rgb":
        return np.clip(pre + delta, 0.0, 1.0)
    out = _uncoords_limited(coords + delta) if v["limited"] else coords + delta
    return np.clip(out @ G.M_YCC2RGB.T, 0.0, 1.0)


def measure(out, target):
    a8, b8 = G.to8(out), G.to8(target)
    d76 = G.delta_e76(a8, b8)
    lp, lt = G.srgb_to_lab(a8), G.srgb_to_lab(b8)
    d00 = M.delta_e00_from_lab(lp, lt)
    hp = np.degrees(np.arctan2(lp[:, 2], lp[:, 1]))
    ht = np.degrees(np.arctan2(lt[:, 2], lt[:, 1]))
    dh = np.abs((hp - ht + 180.0) % 360.0 - 180.0)
    return dict(
        pixels=int(len(d00)),
        de00_mean=float(d00.mean()),
        de00_p95=float(np.percentile(d00, 95)),
        de76_mean=float(d76.mean()),
        de76_p95=float(np.percentile(d76, 95)),
        hue_gt15_pct=float((dh > 15.0).mean() * 100.0),
    )


# --------------------------------------------------------------------------- inputs

def target_from_desc(desc):
    base = desc.get("base") or {}
    white = base.get("white_point")
    with warnings.catch_warnings():
        warnings.simplefilter("ignore")
        if desc["kind"] == "dcp":
            # Old manifests predate the ``dcp_base`` key and were all raw renders.
            return make_target(dcp_path=desc["path"], dcp_kelvin=desc["kelvin"],
                               dcp_tone=desc["tone"], white=white,
                               dcp_base=desc.get("dcp_base", "raw"))
        return make_target(cube_path=desc["path"], cube_input=desc["input_space"],
                           white=white)


def load_frames(arws, style, scale, max_pixels):
    frames = []
    for arw in arws:
        lin, look, _ = ET.load(arw, style, scale=scale)
        lin = np.asarray(lin, np.float64)
        flat = lin.reshape(-1, 3)
        if len(flat) > max_pixels:
            rng = np.random.default_rng(zlib.crc32(str(arw).encode()) & 0xFFFFFFFF)
            idx = np.sort(rng.choice(len(flat), max_pixels, replace=False))
        else:
            idx = np.arange(len(flat))
        frames.append(dict(arw=str(arw), lin3=lin, lin=flat[idx], idx=idx, look=look))
        print(f"loaded {Path(arw).name}: {len(flat)} px, evaluate {len(idx)}", flush=True)
    return frames


def load_params(recipe_path, export):
    """Use the packed recipe bytes (quantized + permuted) when available."""
    if not recipe_path.exists():
        grid = np.asarray(export["grid"], np.int64)
        return dict(grid=grid, source="export")
    recipe = json.loads(recipe_path.read_text(encoding="utf-8"))
    if not recipe.get("grid_enabled"):
        raise ValueError(f"{recipe_path.name}: grid disabled")
    for key, ref in (("matrix", export["matrix_q10"]), ("coef", export["coef8"]),
                     ("gamma96", export["gamma96"])):
        if not np.array_equal(np.asarray(recipe[key]), np.asarray(ref)):
            raise ValueError(f"{recipe_path.name}: {key} differs from export")
    return dict(grid=replay.unpack_grid(recipe["grid_1620"]), source="packed")


def evaluate_look(manifest, recipe_path, frames, variants):
    export = manifest["export"]
    params = load_params(recipe_path, export)
    mat = np.asarray(export["matrix_q10"], np.float64)
    gam = np.asarray(export["gamma96"], np.float64)
    coef = np.asarray(export["coef8"], np.int64)
    grid = params["grid"]
    target_obj = target_from_desc(manifest["target"])

    pools = {name: ([], []) for name in variants}
    for fr in frames:
        look = fr["look"] if target_obj.edit_base else None
        target = np.asarray(target_obj.render(fr["lin3"], look=look), np.float64)
        target = np.clip(target.reshape(-1, 3), 0.0, 1.0)[fr["idx"]]
        pre = ET.student_prefix(fr["lin"], mat, gam, coef)
        keep = M.luma_mask(target)
        for name in variants:
            out = apply_variant(pre, grid, name)
            pools[name][0].append(out[keep])
            pools[name][1].append(target[keep])
    return {name: measure(np.concatenate(pools[name][0]),
                          np.concatenate(pools[name][1]))
            for name in variants}


# --------------------------------------------------------------------------- report

def certify(metrics, camera_model, thresholds):
    if camera_model == "none":
        return dict(certified=False, verdict="UNCALIBRATED",
                    reason="已显式关闭定标域（--camera-model none）；dE 仅作参考，不能作为验收。")
    m = metrics[camera_model]
    checks = {
        "de00_mean": m["de00_mean"] <= thresholds["de00_mean"],
        "de00_p95": m["de00_p95"] <= thresholds["de00_p95"],
        "hue_gt15_pct": m["hue_gt15_pct"] <= thresholds["hue_gt15_pct"],
    }
    ok = all(checks.values())
    return dict(certified=bool(ok), verdict="PASS" if ok else "FAIL",
                camera_model=camera_model, checks=checks)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--fit-dir", required=True,
                    help="directory holding targetfit_<style>_<look>.json")
    ap.add_argument("--out", default=None,
                    help="report path (default <fit-dir>/forward_eval.json)")
    ap.add_argument("--slots", default="", help="comma separated 1..18, default all")
    ap.add_argument("--arw", nargs="+", default=DEFAULT_ARWS)
    ap.add_argument("--style", default="Standard")
    ap.add_argument("--scale", type=int, default=8)
    ap.add_argument("--max-pixels", type=int, default=40000,
                    help="pixels sampled per frame for the cross-model metrics")
    ap.add_argument("--camera-model", choices=["none", *VARIANTS], default="full601_yuv",
                    help="calibrated grid domain; 'none' marks the run UNCALIBRATED")
    ap.add_argument("--max-de00-mean", type=float, default=2.0)
    ap.add_argument("--max-de00-p95", type=float, default=5.0)
    ap.add_argument("--max-hue-pct", type=float, default=15.0)
    args = ap.parse_args()

    fit_dir = Path(args.fit_dir).resolve()
    out_path = Path(args.out).resolve() if args.out else fit_dir / "forward_eval.json"
    arws = [str(Path(p).resolve()) for p in args.arw]
    wanted = {int(x) for x in args.slots.split(",") if x.strip()}
    thresholds = dict(de00_mean=args.max_de00_mean, de00_p95=args.max_de00_p95,
                      hue_gt15_pct=args.max_hue_pct)
    variants = list(VARIANTS)

    frames = load_frames(arws, args.style, args.scale, args.max_pixels)
    rows = []
    for slot, lid, name, _src in look_layout.LAYOUT:
        if wanted and slot not in wanted:
            continue
        path = fit_dir / f"targetfit_{args.style}_{lid}.json"
        if not path.exists():
            print(f"skip slot {slot} {lid}: {path.name} missing", flush=True)
            continue
        manifest = json.loads(path.read_text(encoding="utf-8"))
        metrics = evaluate_look(manifest, fit_dir / f"{lid}.json", frames, variants)
        means = {k: metrics[k]["de00_mean"] for k in variants}
        spread = dict(
            de00_mean=max(means.values()) - min(means.values()),
            de00_p95=max(metrics[k]["de00_p95"] for k in variants)
            - min(metrics[k]["de00_p95"] for k in variants),
            hue_gt15_pct=max(metrics[k]["hue_gt15_pct"] for k in variants)
            - min(metrics[k]["hue_gt15_pct"] for k in variants),
        )
        worst = max(means, key=means.get)
        fit_model = manifest.get("fit", {}).get("grid_model")
        verdict = certify(metrics, args.camera_model, thresholds)
        rows.append(dict(
            slot=slot, look=lid, name=name, fit_grid_model=fit_model,
            params=load_params(fit_dir / f"{lid}.json", manifest["export"])["source"],
            metrics=metrics, spread=spread, worst_model=worst,
            in_domain=("nonlinear" if fit_model == "nonlinear" else "full601_yuv"),
            certification=verdict))
        print(f"[{slot:2d}] {lid:16s} fit={fit_model or '?':9s} "
              + "  ".join(f"{SHORT[k]} {metrics[k]['de00_mean']:4.2f}"
                          for k in variants)
              + f"  spread {spread['de00_mean']:4.2f}  worst {worst}", flush=True)

    per_model = {
        k: dict(de00_mean_avg=float(np.mean([r["metrics"][k]["de00_mean"] for r in rows])),
                de00_mean_max=float(np.max([r["metrics"][k]["de00_mean"] for r in rows])),
                de00_p95_max=float(np.max([r["metrics"][k]["de00_p95"] for r in rows])),
                hue_gt15_pct_max=float(np.max([r["metrics"][k]["hue_gt15_pct"] for r in rows])))
        for k in variants
    } if rows else {}
    report = dict(
        fit_dir=str(fit_dir), style=args.style, scale=args.scale,
        max_pixels=args.max_pixels, frames=[f["arw"] for f in frames],
        variants=VARIANTS,
        unmodelled=UNMODELLED,
        camera_model=None if args.camera_model == "none" else args.camera_model,
        status="UNCALIBRATED" if args.camera_model == "none" else "CALIBRATED",
        thresholds=thresholds,
        certification=dict(
            certified=bool(rows) and all(r["certification"]["certified"] for r in rows),
            verdict=("UNCALIBRATED" if args.camera_model == "none"
                     else ("PASS" if rows and all(r["certification"]["certified"] for r in rows)
                           else "FAIL")),
            reason=("已显式关闭定标域（--camera-model none）；dE 仅作参考，不能作为验收。"
                    if args.camera_model == "none" else None)),
        per_model=per_model,
        looks=rows,
    )
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(report, ensure_ascii=False, indent=1), encoding="utf-8")

    print("\nper-model (max over looks):")
    for k in variants:
        v = per_model[k]
        print(f"  {k:14s} dE00 mean avg {v['de00_mean_avg']:5.2f} max {v['de00_mean_max']:5.2f}  "
              f"p95 max {v['de00_p95_max']:5.2f}  hue>15 max {v['hue_gt15_pct_max']:5.1f}%")
    if rows:
        spread_max = max(r["spread"]["de00_mean"] for r in rows)
        print(f"\nmax cross-model dE00-mean spread: {spread_max:.2f}")
    print(f"\nstatus: {report['status']}  verdict: {report['certification']['verdict']}")
    if report["certification"]["reason"]:
        print(report["certification"]["reason"])
    print(f"report -> {out_path}")


if __name__ == "__main__":
    main()
