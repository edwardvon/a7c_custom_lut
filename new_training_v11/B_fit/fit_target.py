#!/usr/bin/env python3
"""Fit the frozen A7C model (coef8 + 405 grid) to an external target.

Targets (a target is required; the Edit teacher path was removed)
    external LUT    ``--cube file.cube [--cube-input display|linear|prophoto|camera]``
    DCP look        ``--dcp file.dcp [--dcp-kelvin K] [--dcp-tone color-only|full]``

Both are applied without a fitted teacher.  ``--dcp`` layers the DCP look on the
camera's own Edit render (``look.render`` from ``ET.load``, see ``docs/30-色彩与训练/14``);
``--cube`` keeps the scene-linear base verified in ``docs/archive/70-训练管线旧笔记/09`` v5.

Data split follows M4: whole scenes (one ARW each) go to train / dev / test.
``--scene-map`` folds several exposures of one scene into a single group.
coef8 and the grid are fitted on train, the grid regularizer is chosen on dev,
and test is reported once and never used for a decision.  Metrics are ΔE00
first, with ΔE76 kept for continuity.

By default only coef8 and the 405 grid are fitted; matrix_q10 / gamma96 / WB
axis come from the style pack and are never changed.  External targets are
single-WB: one coef8 is fitted for all frames.  A multi-WB external target would
pool per-frame ``cam``/``tgt3`` samples and go through
``pipeline/wb_poly.joint_poly`` instead; those helpers exist but this path
deliberately stays single-WB until that requirement appears.  ``--fit-matrix`` /
``--fit-gamma`` switch on the P1 headroom diagnostic: the base is refit, then
coef8 + grid are refit on top of it, and frozen vs retrained metrics are printed
side by side.  Nothing is written to the camera.

    python new_training/B_fit/fit_target.py --arw scene1.ARW scene2.ARW scene3.ARW \
        --cube tmp/cubes/warm.cube --out tmp/new_training/target
    python new_training/B_fit/fit_target.py --arw a.ARW b.ARW c.ARW \
        --dcp tmp/looks/fuji.dcp --out tmp/new_training/target --group fuji
"""
from __future__ import annotations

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
import render_wb  # noqa: E402
import calibrate_a7c as CAL  # noqa: E402
from pipeline import basefit  # noqa: E402
from pipeline.dcp import srgb_decode  # noqa: E402
from pipeline import intsearch  # noqa: E402
from pipeline import metrics as M  # noqa: E402
from pipeline.fit import fit_coef8, fit_grid_checked  # noqa: E402
from pipeline.grid_refine import refine_grid_de00  # noqa: E402
from pipeline.jointfit import polish_joint  # noqa: E402
from pipeline.forward import FrozenForward  # noqa: E402
from pipeline.manifest import build_manifest, git_state, sha256_file, write_manifest  # noqa: E402
from pipeline.params import default_pack_path, load_pack  # noqa: E402
from pipeline.replay import replay as run_replay, write_entry  # noqa: E402
from pipeline.split import split_groups  # noqa: E402
from pipeline.target_audit import audit_target  # noqa: E402
from pipeline.targets import make_target  # noqa: E402


def _scene_label(arw, scene_map):
    """Scene label for the split: explicit map first, else the resolved ARW path."""
    resolved = str(Path(arw).resolve())
    for key in (str(arw), resolved, Path(arw).name):
        if key in scene_map:
            return str(scene_map[key])
    return resolved


def _expand_paths(items):
    """Expand directories into their ARW files (recursive); keep explicit files."""
    out = []
    for item in items:
        p = Path(item)
        if p.is_dir():
            out.extend(sorted(q for q in p.rglob("*") if q.suffix.lower() == ".arw"))
        else:
            out.append(p)
    return out


def _is_protected(path, protect):
    """True when ``path`` resolves into the protect set (never fitted or split)."""
    return Path(path).resolve() in protect


_LOAD_CACHE: dict = {}


def _load_base_matrix(value):
    """Parse --base-matrix: JSON file (``matrix`` key) or 'a,b,c;d,e,f;g,h,i'."""
    if not value:
        return None
    text = str(value).strip()
    if text.startswith(("[[", "[")):
        rows = json.loads(text)
    else:
        p = Path(text)
        if p.exists():
            data = json.loads(p.read_text(encoding="utf-8"))
            rows = data["matrix"] if isinstance(data, dict) else data
        else:
            rows = [[float(v) for v in part.split(",")] for part in text.split(";")]
    return np.asarray(rows, np.float64)


def _load_cached(arw, style, scale):
    """ET.load memoised per process; used by batch drivers that fit many looks."""
    key = (str(Path(arw).resolve()), style, int(scale))
    if key not in _LOAD_CACHE:
        _LOAD_CACHE[key] = ET.load(arw, style, scale=scale)
    return _LOAD_CACHE[key]


def _synthetic_srgb(n: int, seed: int) -> np.ndarray:
    """Display-sRGB coverage samples: a scrambled Sobol cloud plus the 9x9x9 lattice.

    Real ARW pixels cover only the colours a few scenes contain, so the 405-node
    lattice is left unconstrained outside them.  These samples span the display
    gamut the look targets are defined on; the caller decodes them to the
    camera-linear domain the model consumes.
    """
    from scipy.stats import qmc

    m = max(n, 16)
    sobol = qmc.Sobol(3, scramble=True, seed=seed).random_base2(int(np.ceil(np.log2(m))))[:m]
    lattice = np.stack(np.meshgrid(*([np.linspace(0.0, 1.0, 9)] * 3),
                                   indexing="ij"), -1).reshape(-1, 3)
    return np.vstack([sobol, lattice])


def collect(arws, style, scale, target_obj, pack, forward, protect, scene_map=None,
            cache=False):
    scene_map = scene_map or {}
    frames = []
    for arw in arws:
        lin, look, looks = _load_cached(arw, style, scale) if cache else ET.load(
            arw, style, scale=scale)
        lin_flat = np.asarray(lin, np.float64).reshape(-1, 3)
        # DCP targets layer their look on the Edit render (docs/30-色彩与训练/14); cubes keep
        # the scene-linear base verified in docs/archive/70-训练管线旧笔记/09 v5.
        target01 = target_obj.render(lin, look=(look if target_obj.edit_base else None))
        t, off_axis, seed = pack.coef8_for(look.ycc_params)
        frames.append(dict(
            arw=str(arw), group=_scene_label(arw, scene_map), lin=lin_flat,
            s2=forward.stage2(lin_flat), target=target01, look=look,
            t=t, off_axis=off_axis, denom=pack.denom, seed_coef8=seed,
            matrix_ok=bool(np.array_equal(ET.matrix_q10(looks[style]), pack.matrix_q10)),
            gamma_ok=bool(np.array_equal(ET.sample_gamma96(look.gamma), pack.gamma96)),
            trainable=not _is_protected(arw, protect),
        ))
    return frames


def _frame_record(frame, coef8, grid, grid_model, matrix_q10, gamma96):
    pre = ET.student_prefix(frame["lin"], matrix_q10, gamma96, coef8)
    post = G.apply_grid(pre, grid, grid_model)
    mask = M.luma_mask(frame["target"])
    delta = np.asarray(coef8, np.int64) - np.asarray(frame["seed_coef8"], np.int64)
    return dict(
        arw=frame["arw"], t=frame["t"], off_axis=frame["off_axis"],
        off_rel=frame["off_axis"] / float(np.sqrt(frame["denom"])),
        matrix_ok=frame["matrix_ok"], gamma_ok=frame["gamma_ok"],
        trainable=frame["trainable"],
        seed_coef8=[int(v) for v in frame["seed_coef8"]],
        coef8_delta=[int(v) for v in delta], coef8_max_abs=int(np.abs(delta).max()),
        pre=M.evaluate(pre, frame["target"], mask),
        post=M.evaluate(post, frame["target"], mask),
    )


def _clip_coef(coef8, bounds):
    """Hard-clip coef8 to the experiment's (lo, hi) band in raw container units."""
    lo = np.rint(np.asarray(bounds[0], np.float64)).astype(np.int64)
    hi = np.rint(np.asarray(bounds[1], np.float64)).astype(np.int64)
    return np.clip(np.asarray(coef8, np.int64), lo, hi)


def _project_row_band(matrix_q10, band):
    """Rescale each matrix row so its sum lands inside the hard q10 band.

    ``matrix_q10`` 的元素与行和都以 q10 计（单位阵行和 1024，band 也是 q10 行和）。
    旧写法用 ``rs``（q10 行和）与 ``band/1024``（归一化）比较、再乘 1024，等价于
    把每个超出 1.19 的行都缩放到上限 1215，造成 18/18 槽矩阵行和顶死（docs/30-色彩与训练/31 F5）。
    """
    m = np.asarray(matrix_q10, np.float64).reshape(3, 3)
    rs = m.sum(axis=1)
    target = np.clip(rs, float(band[0]), float(band[1]))
    m = m * (target / rs)[:, None]
    return np.rint(m).reshape(-1).astype(np.int64)


def _stage2(lin, matrix_q10, gamma96):
    return ET.apply_gamma96(
        ET.apply_matrix(np.asarray(lin, np.float64) / ET.FULL14, matrix_q10), gamma96)


def _coef_prior(args):
    """Resolve the joint-polish coef8 soft prior from the CLI selection."""
    mode = getattr(args, "coef_prior", "gain1")
    if mode == "identity":
        ident = np.asarray(ET.IDENTITY_COEF, np.float64)
        return (ident[:4] / 256.0, ident[4:] / 128.0), (8.0, 5.0)
    if mode == "none":
        return None, None
    return None, (8.0, 5.0)


def _fit_stages(lin, target, train, dev, matrix_q10, gamma96, args, lams,
                sample_weight=None, polish=0, coef_bounds=None, fit_matrix=True,
                fit_coef=True, coef_fixed=None):
    """Fit coef8 then the 405 grid for one base (matrix + gamma).

    Only train pixels are fitted; dev only selects the grid regularizer.  With
    ``polish`` > 0 the three continuous stages are also refined jointly against
    balanced ΔE00 (the legacy trainer's step) before the final integer search.
    """
    stage2 = _stage2(lin, matrix_q10, gamma96)
    if fit_coef:
        coef8, fit_rms = fit_coef8(stage2[train], target[train], args.samples, args.seed)
        if coef_bounds is not None:
            coef8 = _clip_coef(coef8, coef_bounds)
    else:
        base_coef = ET.IDENTITY_COEF if coef_fixed is None else coef_fixed
        coef8, fit_rms = np.asarray(base_coef, np.int64).copy(), 0.0
    pre = ET.student_prefix(lin, matrix_q10, gamma96, coef8)
    neutral_anchor = getattr(args, "grid_neutral_anchor", 0.0)
    gres = fit_grid_checked(pre, target, train, dev, grid_model=args.grid_model, lams=lams,
                            sample_weight=sample_weight,
                            limits=getattr(args, "grid_limits", None),
                            deadband=getattr(args, "grid_deadband", 0),
                            neutral_anchor=neutral_anchor)
    polish_info = []
    coef_prior, coef_weight = _coef_prior(args)
    stage_weights = getattr(args, "stage_weights", None)
    matrix_weight = getattr(args, "matrix_prior_weight", 7.0)
    neutral_floor = getattr(args, "neutral_floor", None)
    for _ in range(polish):
        common = dict(
            grid_model=args.grid_model, sample=args.polish_samples, seed=args.seed,
            sample_weight=sample_weight, coef_bounds=coef_bounds,
            matrix_prior=getattr(args, "matrix_prior", None),
            row_band=getattr(args, "row_band", None),
            coef_prior=coef_prior, coef_weight=coef_weight, f_scale=args.f_scale,
            matrix_weight=matrix_weight, max_nfev=getattr(args, "polish_nfev", 180))
        if stage_weights:
            # P1: tone stage (matrix + gamma, L-heavy) then chroma stage (coef8,
            # C/H-heavy); each stage holds the other two blocks fixed.
            w_tone, w_chroma = stage_weights
            matrix_q10, _, gamma96, info = polish_joint(
                lin, target, train, matrix_q10, gamma96, coef8, gres["grid"],
                fit_matrix=fit_matrix, fit_coef=False, fit_gamma=True,
                comp_weight=w_tone, neutral_floor=neutral_floor, **common)
            _, coef8, _, info2 = polish_joint(
                lin, target, train, matrix_q10, gamma96, coef8, gres["grid"],
                fit_matrix=False, fit_coef=fit_coef, fit_gamma=False,
                comp_weight=w_chroma, neutral_floor=None, **common)
            info["tone"] = {k: info[k] for k in ("de00_before", "de00_after",
                                                 "matrix_delta", "gamma_max_abs")}
            info["chroma"] = info2
        else:
            matrix_q10, coef8, gamma96, info = polish_joint(
                lin, target, train, matrix_q10, gamma96, coef8, gres["grid"],
                fit_matrix=fit_matrix, fit_coef=fit_coef, fit_gamma=True,
                comp_weight=None, neutral_floor=neutral_floor, **common)
        if getattr(args, "row_band", None) is not None:
            matrix_q10 = _project_row_band(matrix_q10, args.row_band)
        polish_info.append(info)
        pre = ET.student_prefix(lin, matrix_q10, gamma96, coef8)
        gres = fit_grid_checked(pre, target, train, dev, grid_model=args.grid_model,
                                lams=lams, sample_weight=sample_weight,
                                limits=getattr(args, "grid_limits", None),
                                deadband=getattr(args, "grid_deadband", 0),
                                neutral_anchor=neutral_anchor)
    ires = None
    if not args.no_int_search and coef_fixed is None:
        ires = intsearch.refine(
            lin, target, train, matrix_q10, gamma96, coef8, gres["grid"],
            grid_model=args.grid_model, samples=args.milp_samples, rounds=args.milp_rounds,
            radius=args.milp_radius, time_limit=args.milp_time, seed=args.seed)
        if ires["accepted"]:
            coef8, gres["grid"], pre = ires["coef8"], ires["grid"], ires["pre"]
            if coef_bounds is not None:
                coef8 = _clip_coef(coef8, coef_bounds)
                pre = ET.student_prefix(lin, matrix_q10, gamma96, coef8)
            p8 = G.to8(G.apply_grid(pre[dev], gres["grid"], args.grid_model))
            t8 = G.to8(target[dev])
            d00 = M.delta_e00_from_lab(G.srgb_to_lab(p8), G.srgb_to_lab(t8))
            d76 = G.delta_e76(p8, t8)
            gres["tune"] = dict(
                score=float(d00.mean() + 0.12 * np.percentile(d00, 95)),
                de00_mean=float(d00.mean()),
                de00_p95=float(np.percentile(d00, 95)),
                de76_mean=float(d76.mean()),
                de76_p95=float(np.percentile(d76, 95)))
    if getattr(args, "refine_grid", 0):
        rres = refine_grid_de00(
            pre, target, gres["grid"], train, dev, grid_model=args.grid_model,
            limits=getattr(args, "grid_limits", None), sample_weight=sample_weight,
            maxiter=int(args.refine_grid),
            max_delta=float(getattr(args, "refine_grid_max_delta", 6.0)),
            smooth=float(getattr(args, "refine_grid_smooth", 0.0)),
            samples=int(getattr(args, "refine_grid_samples", 60000)),
            power=float(getattr(args, "refine_grid_power", 1.0)),
            mix=float(getattr(args, "refine_grid_mix", 0.0)),
            seed=args.seed)
        if rres["accepted"]:
            gres["grid"] = rres["grid"]
        gres["refine"] = {k: rres[k] for k in
                          ("accepted", "tune_gain", "nit", "moved", "power", "mix",
                           "before", "after")}
    return dict(coef8=coef8, fit_rms=fit_rms, pre=pre, gres=gres, grid=gres["grid"],
                train=train, dev=dev, ires=ires, matrix_q10=matrix_q10,
                gamma96=gamma96, polish=polish_info)


def _pooled_metrics(pre, target, grid, grid_model, splits):
    post = G.apply_grid(pre, grid, grid_model)
    lum_ok = M.luma_mask(target)

    def mask(idx):
        if idx is None:
            return lum_ok
        keep = np.zeros(len(target), bool)
        keep[idx] = True
        return keep & lum_ok

    out = {}
    for name, idx in (("all", None), ("train", splits["train"]),
                      ("dev", splits["dev"]), ("test", splits["test"])):
        m = mask(idx)
        out[name] = dict(pre=M.evaluate(pre, target, m),
                         post=M.evaluate(post, target, m))
        out[name]["qualify"] = M.qualify(out[name]["post"], out[name]["pre"])
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--arw", nargs="+", required=True,
                    help="ARWs whose pixels are fitted (a directory expands to its *.arw)")
    ap.add_argument("--style", default="Standard")
    ap.add_argument("--pack", help="style pack JSON (default tmp/new_training/wb/coef8_wb_<style>.json)")
    ap.add_argument("--cube", help="target 3D LUT (.cube)")
    ap.add_argument("--cube-input",
                    choices=("display", "linear", "camera", "prophoto"), default="display",
                    help="what the .cube expects: display sRGB (default), linear sRGB, "
                         "camera-linear (white-balanced, no sRGB assumption), or linear "
                         "ProPhoto with gamma-1.8 codes (DXO / Sony A7M5 looks)")
    ap.add_argument("--cube-base", choices=("linear", "edit"), default="linear",
                    help="cube target input base: linear = raw scene-linear render "
                         "(legacy), edit = the camera's Edit render (how a look LUT is "
                         "normally applied; much more saturated and brighter)")
    ap.add_argument("--dcp", help="target DCP")
    ap.add_argument("--dcp-base", choices=("raw", "edit"), default="edit",
                    help="dcp target input base: edit = layer the portable look on the "
                         "camera's Edit render (default; most accurate against LR, route 2), "
                         "raw = render the raw camera RGB with the DCP directly "
                         "(independent target, needs a DCP that carries its own tone curve)")
    ap.add_argument("--dcp-color-matrix", action="store_true",
                    help="raw base: run camera -> ColorMatrix -> XYZ D50 -> ProPhoto "
                         "(Adobe semantics) instead of the bridge convention where linear "
                         "ProPhoto equals the white-balanced camera RGB")
    ap.add_argument("--base-dcp", default=None,
                    help="raw DCP base: our camera's own Standard DCP paired with a "
                         "cross-camera target DCP (upstream --base-dcp idea).  Camera RGB "
                         "is mapped to linear scene ProPhoto with this DCP's ColorMatrix "
                         "and the target's BaselineExposureOffset is applied relative to "
                         "it, removing cross-camera base colour/exposure drift")
    ap.add_argument("--dcp-kelvin", type=float, default=5200.0,
                    help="illuminant used to blend dual-illuminant DCP tables")
    ap.add_argument("--dcp-tone", choices=("full", "color-only"), default=None,
                    help="full = apply ProfileToneCurve; color-only = hue/sat + look tables "
                         "(default: full for --dcp-base raw, color-only for edit)")
    ap.add_argument("--white-point", default="none",
                    help="exposure anchor for cube targets: none (legacy), auto "
                         "(mean of the style matrix white point), or a float such as "
                         "0.250015.  --dcp-base raw defaults to 0.250015; --dcp-base "
                         "edit is unaffected.")
    ap.add_argument("--base-matrix", default=None,
                    help="cube/LinearBase base: 3x3 matrix JSON from calibrate_base.py "
                         "(or 'a,b,c;d,e,f;g,h,i') mapping white-balanced camera RGB to "
                         "linear sRGB before the sRGB encode (default: none = identity)")
    ap.add_argument("--target-sat", type=float, default=1.0,
                    help="scale the target's chroma about Rec.709 luma after the look "
                         "(1.0 = off, >1 boosts saturation).  Applies to cube and DCP "
                         "targets alike.")
    ap.add_argument("--exposure-ev", type=float, default=0.0,
                    help="apply a linear exposure (EV) to the target output (>0 brightens); "
                         "works for DcpTarget where --white-point is inert")
    ap.add_argument("--schema", choices=("v1", "v2"), default="v2",
                    help="recipe schema (default v2: 24-item coef base+Delta1/2 with the "
                         "A7C cross-illuminant calibration); pass v1 to emit 8-coef entries")
    ap.add_argument("--calibration", default=str(CAL.DEFAULT_CALIB),
                    help="A7C v2 calibration JSON (default matches tools/look)")
    ap.add_argument("--group", help="run label (manifest + file name)")
    ap.add_argument("--scene-map",
                    help="JSON object mapping ARW path/name to a scene label; several "
                         "exposures of one scene then share one train/dev/test split")
    ap.add_argument("--protect", nargs="*", default=[],
                    help="ARWs (or a directory expanding to *.arw) evaluated but excluded "
                         "from fitting and from every split")
    ap.add_argument("--samples", type=int, default=40000, help="coef8 least-squares sample")
    ap.add_argument("--train-frac", type=float, default=0.6,
                    help="fraction of scene groups used for fitting")
    ap.add_argument("--dev-frac", type=float, default=0.2,
                    help="fraction of scene groups used to choose the grid regularizer")
    ap.add_argument("--max-train", type=int, default=120000)
    ap.add_argument("--max-dev", type=int, default=60000)
    ap.add_argument("--max-test", type=int, default=60000)
    ap.add_argument("--min-groups", type=int, default=3,
                    help="minimum distinct scene groups for train/dev/test")
    ap.add_argument("--min-pixels", type=int, default=1000,
                    help="minimum pixels per split after capping")
    ap.add_argument("--synthetic", type=int, default=0,
                    help="extra display-sRGB Sobol+lattice samples (0 = off); they are "
                         "appended to the training pixels so the 405 grid is constrained "
                         "outside the colours the ARW scenes happen to contain")
    ap.add_argument("--synthetic-weight", type=float, default=1.0,
                    help="least-squares weight of each synthetic sample relative to a real "
                         "pixel (real scenes dominate by pixel count otherwise)")
    ap.add_argument("--synthetic-chroma-weight", type=float, default=0.0,
                    help="extra weight for saturated synthetic samples: 1 + k*(C*/ref)^2 "
                         "(0 = off)")
    ap.add_argument("--synthetic-chroma-ref", type=float, default=50.0,
                    help="CIELAB C* at which the extra weight equals "
                         "--synthetic-chroma-weight")
    ap.add_argument("--seed", type=int, default=0)
    ap.add_argument("--lams", default="0.12,0.22,0.34,0.49")
    ap.add_argument("--grid-model", default=G.DEFAULT_GRID_MODEL)
    ap.add_argument("--no-int-search", action="store_true",
                    help="skip the C-stage joint integer search (coef8 + 405 grid)")
    ap.add_argument("--refine-grid", type=int, default=0,
                    help="ΔE00 refinement of the integer 405 grid after the integer "
                         "search (L-BFGS-B iterations; 0 = off).  Train fits, dev accepts")
    ap.add_argument("--refine-grid-max-delta", type=float, default=6.0,
                    help="each refined node stays within this many grid units of the "
                         "IRLS/integer-search result (default 6)")
    ap.add_argument("--refine-grid-smooth", type=float, default=0.0,
                    help="Laplacian ridge on the grid *change* during ΔE00 refinement "
                         "(0 = off; raises the coarse shape's stability)")
    ap.add_argument("--refine-grid-samples", type=int, default=60000,
                    help="train pixels per ΔE00 objective evaluation")
    ap.add_argument("--refine-grid-power", type=float, default=1.0,
                    help="power mean of ΔE00 (>1 pulls the tail, i.e. de00_max; "
                         "1 = plain mean)")
    ap.add_argument("--refine-grid-mix", type=float, default=0.0,
                    help="blend of the tail term into the mean objective "
                         "(0 = mean only, 1 = tail only)")
    ap.add_argument("--milp-samples", type=int, default=512,
                    help="train pixels used for the +-1 response / MILP surrogate")
    ap.add_argument("--milp-rounds", type=int, default=3,
                    help="trust-region rounds of the integer search")
    ap.add_argument("--milp-radius", type=int, default=1,
                    help="initial integer trust radius (1..2)")
    ap.add_argument("--milp-time", type=float, default=20.0,
                    help="seconds per MILP solve")
    ap.add_argument("--scale", type=int, default=8, help="front-end downscale")
    ap.add_argument("--fit-matrix", action="store_true",
                    help="P1 diagnostic: refit matrix_q10 against the target")
    ap.add_argument("--fit-gamma", action="store_true",
                    help="P1 diagnostic: refit gamma96 against the target")
    ap.add_argument("--base-rounds", type=int, default=2,
                    help="base <-> coef8/grid alternating rounds when the base is refit")
    ap.add_argument("--base-samples", type=int, default=1200,
                    help="pixels used by the continuous matrix/gamma fit")
    ap.add_argument("--base-max-nfev", type=int, default=None,
                    help="max_nfev for the continuous matrix/gamma fit")
    ap.add_argument("--stock-matrix", action="store_true",
                    help="experiment: keep stage-1 at the style pack matrix (stock) and "
                         "let gamma + coef8 + grid absorb the look")
    ap.add_argument("--coef-shear", type=int, default=None,
                    help="experiment: hard-clip the four shears to +-this (e.g. 110)")
    ap.add_argument("--coef-gain", default=None,
                    help="experiment: hard-clip the four gains to LO,HI (e.g. 90,150)")
    ap.add_argument("--coef-identity", action="store_true",
                    help="hold coef8 at the identity stage; gamma + grid carry the look")
    ap.add_argument("--coef-fixed", default=None,
                    help="hold coef8 at these 8 integers, e.g. 0,0,0,0,128,128,128,128 "
                         "(external plugin neutral); gamma + grid carry the look")
    ap.add_argument("--coef-dev", type=int, default=None,
                    help="clip coef8 to identity +-this raw value (fine-tune band)")
    ap.add_argument("--coef-prior", default="gain1", choices=["gain1", "identity", "none"],
                    help="joint-polish coef8 soft-prior anchor: gain1 = shear 0 / gain 1.0 "
                         "(current default), identity = ET.IDENTITY_COEF (gain 0.5), "
                         "none = drop the shear/gain prior entirely")
    ap.add_argument("--f-scale", type=float, default=2.5,
                    help="soft-L1 scale for the joint polish residuals (default 2.5)")
    ap.add_argument("--grid-deadband", type=int, default=0,
                    help="snap grid residuals with |v| <= this to 0 after fitting "
                         "(1-2 keeps the look almost intact and cuts the non-zero count)")
    ap.add_argument("--grid-limits", type=float, default=None,
                    help="scale the 405 grid node clip so the largest channel limit is "
                         "this (stock profile max is 45; 63 is the container maximum)")
    ap.add_argument("--matrix-band", default="900,1215",
                    help="row-sum band for the fitted stage-1 matrix (q10, default "
                         "900,1215 = stock 1056 +-15%%; 'off' disables).  The joint "
                         "polish is also pulled toward the style pack matrix.")
    ap.add_argument("--matrix-prior-weight", type=float, default=7.0,
                    help="soft-prior strength pulling the fitted matrix to the style pack "
                         "(default 7.0; P0 recommends 12-15 with a tight --matrix-band)")
    ap.add_argument("--stage-weights", default="",
                    help="P1 two-stage polish: 'L,C,H;L,C,H' component weights for the "
                         "tone stage (matrix+gamma) and the chroma stage (coef8).  "
                         "Empty = one joint pass (production)")
    ap.add_argument("--neutral-floor", type=float, default=None,
                    help="P2: minimum ΔE00 weight for neutral targets in the tone stage "
                         "(0.4 is the balanced_weights floor; try 1.0)")
    ap.add_argument("--grid-neutral-anchor", type=float, default=0.0,
                    help="P3: ridge pulling the 5 neutral-axis grid nodes to zero residual "
                         "(0 = off; try 2-6)")
    ap.add_argument("--polish-rounds", type=int, default=1,
                    help="joint ΔE00 polish of matrix+coef8+gamma per base round "
                         "(needs --fit-matrix and --fit-gamma); 0 disables")
    ap.add_argument("--polish-samples", type=int, default=3000,
                    help="train pixels used by the joint polish")
    ap.add_argument("--polish-nfev", type=int, default=180,
                    help="max_nfev per joint polish pass (raise for P1 two-stage runs)")
    ap.add_argument("--highlight-weight", type=float, default=1.0,
                    help="extra least-squares weight for pixels whose target display "
                         "luma is >= --highlight-luma (1.0 disables)")
    ap.add_argument("--highlight-luma", type=float, default=0.8,
                    help="display-luma threshold for --highlight-weight, 0..1")
    ap.add_argument("--out", help="output directory under the repository root")
    ap.add_argument("--cache-loads", action="store_true",
                    help="memoise ARW loads in this process (batch drivers only)")
    args = ap.parse_args()
    if args.stage_weights:
        parts = [tuple(float(v) for v in p.split(","))
                 for p in args.stage_weights.split(";")]
        if len(parts) != 2 or any(len(p) != 3 for p in parts):
            raise SystemExit("--stage-weights wants 'L,C,H;L,C,H'")
        args.stage_weights = parts

    pack_path = args.pack or default_pack_path(args.style)
    pack = load_pack(pack_path, args.style)
    forward = FrozenForward(pack, args.grid_model)
    lams = tuple(float(v) for v in args.lams.split(","))
    arw_paths = _expand_paths(args.arw)
    protect_paths = _expand_paths(args.protect)
    protect = {Path(p).resolve() for p in protect_paths}
    scene_map = {}
    if args.scene_map:
        scene_map = json.loads(Path(args.scene_map).read_text(encoding="utf-8"))

    if args.white_point in (None, "", "none"):
        white = None
    elif args.white_point == "auto":
        white = float(np.mean(ET.white_for_matrix(pack.matrix_q10)))
    else:
        white = float(args.white_point)
    target_obj = make_target(args.cube, args.cube_input, args.cube_base, args.dcp,
                             args.dcp_kelvin, args.dcp_tone, white, args.dcp_base,
                             args.dcp_color_matrix,
                             dcp_base_dcp=args.base_dcp, sat=args.target_sat,
                             exposure_ev=args.exposure_ev,
                             base_matrix=_load_base_matrix(args.base_matrix))
    dcp_tone = args.dcp_tone or ("full" if args.dcp_base == "raw" else "color-only")
    if args.base_dcp:
        print(f"base-dcp pairing: {args.base_dcp}")
    if args.base_matrix:
        print(f"base-matrix: {args.base_matrix}")
    if white is not None:
        print(f"white-point anchor: {white:.6f} (target input divided by it)")
    if args.target_sat != 1.0:
        print(f"target saturation scale: {args.target_sat:.3f} (chroma about Rec.709 luma)")
    if args.exposure_ev != 0.0:
        print(f"target exposure: {args.exposure_ev:+.3f} EV (linear scale on output)")
    # Protect frames are loaded as well so they can be replayed; ``collect`` marks
    # them trainable=False and the split below only sees the pool.
    all_paths, seen = [], set()
    for p in [*arw_paths, *protect_paths]:
        resolved = Path(p).resolve()
        if resolved not in seen:
            seen.add(resolved)
            all_paths.append(p)
    frames = collect(all_paths, args.style, args.scale, target_obj, pack, forward, protect,
                     scene_map, cache=args.cache_loads)
    target_desc = target_obj.describe()
    audit = audit_target(target_obj)
    target_desc["audit"] = audit
    for _msg in audit["notes"]:
        print(f"target audit NOTE: {_msg}", flush=True)
    for _msg in audit["warnings"]:
        print(f"target audit WARNING: {_msg}", flush=True)
    if audit["ok"]:
        print("target audit: OK", flush=True)
    pool = [f for f in frames if f["trainable"]]
    if not pool:
        raise SystemExit("no trainable frames (all --arw were also --protect)")

    lin = np.vstack([f["lin"] for f in pool])
    target = np.vstack([f["target"] for f in pool])
    groups = np.concatenate([np.full(len(f["lin"]), f["group"]) for f in pool])
    splits = split_groups(groups, train_frac=args.train_frac, dev_frac=args.dev_frac,
                          seed=args.seed, min_groups=args.min_groups)
    caps = dict(train=args.max_train, dev=args.max_dev, test=args.max_test)
    cap_rng = np.random.default_rng(args.seed)
    for key, cap in caps.items():
        # Pixels are concatenated in ARW order, so slicing would keep only the first
        # scene of each split; sample instead so every group contributes.
        if cap and len(splits[key]) > cap:
            splits[key] = np.sort(cap_rng.choice(splits[key], cap, replace=False))
        if len(splits[key]) < args.min_pixels:
            raise SystemExit(f"{key} split has {len(splits[key])} pixels < "
                             f"--min-pixels {args.min_pixels}; add scene groups")

    # Synthetic coverage joins the training set only: dev still picks the grid
    # regularizer and test still reports held-out real frames.
    n_real = len(lin)
    train_fit = splits["train"]
    sample_weight = None
    if args.synthetic:
        srgb = _synthetic_srgb(args.synthetic, args.seed)
        # Display white (linear 1.0) is the target's white; the model consumes
        # camera-linear, whose white sits at ``white`` of full scale (1.0 when
        # no anchor is set).  Skipping this scale biases synthetic targets bright.
        scale01 = 1.0 if white is None else white
        syn_lin = srgb_decode(srgb) * scale01 * ET.FULL14
        lin = np.vstack([lin, syn_lin])
        # Synthetic colours still go through the same target; an Edit-based DCP
        # target reuses the first real frame's look for their render.
        ref_look = pool[0]["look"] if target_obj.edit_base else None
        target = np.vstack([target, target_obj.render(syn_lin, look=ref_look)])
        train_fit = np.concatenate([train_fit, np.arange(n_real, len(lin))])
        sample_weight = np.ones(len(lin))
        sample_weight[n_real:] = args.synthetic_weight
        if args.synthetic_chroma_weight:
            # Boost saturated synthetic colours: real frames only cover a dark,
            # low-chroma region, so the high-chroma DXO/Fuji behaviour needs its
            # own emphasis.  Weight = 1 + k * (C* / ref)^2 on the display samples.
            lab = G.srgb_to_lab(np.clip(srgb, 0.0, 1.0) * 255.0)
            chroma = np.hypot(lab[:, 1], lab[:, 2])
            sample_weight[n_real:] *= 1.0 + args.synthetic_chroma_weight * (
                chroma / args.synthetic_chroma_ref) ** 2
    if args.highlight_weight != 1.0:
        luma = target @ np.array([0.2126, 0.7152, 0.0722])
        boost = np.where(luma >= args.highlight_luma, args.highlight_weight, 1.0)
        sample_weight = boost if sample_weight is None else sample_weight * boost

    fit_matrix = args.fit_matrix and not args.stock_matrix
    coef_fixed = None
    if args.coef_fixed:
        coef_fixed = np.asarray([int(v) for v in args.coef_fixed.split(",")], np.int64)
        if coef_fixed.size != 8:
            raise SystemExit("--coef-fixed needs exactly 8 comma separated integers")
        lo = np.r_[np.full(4, -256), np.zeros(4)]
        hi = np.full(8, 255)
        if np.any(coef_fixed < lo) or np.any(coef_fixed > hi):
            raise SystemExit(f"--coef-fixed out of container range: {coef_fixed.tolist()}")
    fit_coef = not (args.coef_identity or coef_fixed is not None)
    if args.coef_prior == "identity":
        print("joint coef prior: identity (shear/256, gain/128 of ET.IDENTITY_COEF)")
    elif args.coef_prior == "none":
        print("joint coef prior: dropped (no shear/gain soft term)")
    coef_bounds = None
    if args.coef_dev is not None:
        dev = int(args.coef_dev)
        ident = np.asarray(ET.IDENTITY_COEF, np.float64)
        coef_bounds = (ident - dev, ident + dev)
        print(f"coef global dev: identity +-{dev}")
    elif args.coef_shear is not None or args.coef_gain is not None:
        shear = 255 if args.coef_shear is None else int(args.coef_shear)
        gain = ([0, 255] if args.coef_gain is None
                else [int(v) for v in args.coef_gain.split(",")])
        coef_bounds = (np.r_[np.full(4, -shear), np.full(4, gain[0])],
                       np.r_[np.full(4, shear), np.full(4, gain[1])])
        print(f"coef bounds: shear +-{shear}  gain {gain[0]}..{gain[1]}")
    if args.coef_identity:
        print("coef8 fixed at identity (grid + gamma carry the look)")
    if coef_fixed is not None:
        print(f"coef8 fixed at {coef_fixed.tolist()} (external neutral; grid + gamma carry the look)")
    grid_limits_max = args.grid_limits
    args.grid_limits = None
    if grid_limits_max is not None:
        args.grid_limits = np.maximum(
            1, np.rint(G._DEFAULT_LIMITS * (float(grid_limits_max) / 45.0))).astype(int)
        print(f"grid limits max {int(args.grid_limits.max())} (per-node scaled from 45)")
    if args.stock_matrix:
        print("stage-1 matrix fixed at the style pack value (stock)")
    # The matrix is a colour-adaptation stage, not a gain knob: when it is fitted,
    # anchor it to the stock pack and keep its row sums in band so it cannot
    # absorb exposure/contrast (the v8 2.0557x domain hack is not reproducible here).
    args.matrix_prior = np.asarray(pack.matrix_q10, np.float64)
    args.row_band = None
    if args.matrix_band and args.matrix_band != "off":
        lo, hi = (float(v) for v in args.matrix_band.split(","))
        args.row_band = (lo, hi)
    retrain = fit_matrix or args.fit_gamma or args.stock_matrix
    # gamma is always part of the polish; the matrix only when it is being fitted.
    polish = args.polish_rounds if (args.fit_gamma or args.stock_matrix) else 0
    # The joint polish supersedes the alternating RGB base fit, so one pass suffices.
    rounds = 1 if polish else (args.base_rounds if retrain else 1)
    matrix_q10 = np.asarray(pack.matrix_q10, np.int64).copy()
    gamma96 = np.asarray(pack.gamma96, np.int64).copy()
    steps = []
    frozen = None

    result = _fit_stages(lin, target, train_fit, splits["dev"],
                         matrix_q10, gamma96, args, lams, sample_weight, polish=polish,
                         coef_bounds=coef_bounds, fit_matrix=fit_matrix, fit_coef=fit_coef,
                         coef_fixed=coef_fixed)
    pooled = _pooled_metrics(result["pre"][:n_real], target[:n_real], result["grid"],
                             args.grid_model, splits)
    if retrain:
        frozen = dict(matrix_q10=matrix_q10.copy(), gamma96=gamma96.copy(),
                      coef8=result["coef8"].copy(), fit_rms=result["fit_rms"],
                      grid_range=[int(result["grid"].min()), int(result["grid"].max())],
                      pooled=pooled)
    matrix_q10, gamma96 = result["matrix_q10"], result["gamma96"]

    for _ in range(rounds - 1):
        bf = basefit.fit_matrix_gamma(
            lin[train_fit], target[train_fit], matrix_q10, gamma96,
            result["coef8"], result["grid"],
            grid_model=args.grid_model, fit_matrix=fit_matrix,
            fit_gamma=args.fit_gamma, sample=args.base_samples,
            max_nfev=args.base_max_nfev, seed=args.seed)
        matrix_q10, gamma96 = bf["matrix_q10"], bf["gamma96"]
        result = _fit_stages(lin, target, train_fit, splits["dev"],
                             matrix_q10, gamma96, args, lams, sample_weight, polish=polish,
                             coef_bounds=coef_bounds, fit_matrix=fit_matrix,
                             fit_coef=fit_coef, coef_fixed=coef_fixed)
        matrix_q10, gamma96 = result["matrix_q10"], result["gamma96"]
        pooled = _pooled_metrics(result["pre"][:n_real], target[:n_real],
                                 result["grid"], args.grid_model, splits)
        steps.append(dict(
            before_rms=bf["before"], after_rms=bf["after"], nfev=bf["nfev"],
            message=bf["message"],
            matrix_delta=bf["matrix_delta"], gamma_max_abs=bf["gamma_max_abs"],
            matrix_q10=[int(v) for v in matrix_q10],
            gamma96=[int(v) for v in gamma96],
            coef8=[int(v) for v in result["coef8"]],
            grid_range=[int(result["grid"].min()), int(result["grid"].max())],
            polish=result["polish"],
            pooled_post=pooled["all"]["post"]))

    coef8, fit_rms = result["coef8"], result["fit_rms"]
    grid, gres = result["grid"], result["gres"]
    label = args.group or target_desc["kind"]

    coef24 = reference_t = None
    if args.schema == "v2":
        calib = CAL.load_calibration(args.calibration)
        reference_t = list(calib["reference_t"])
        base_model = [int(c) - int(t) for c, t in zip(coef8, CAL.rot_model(reference_t))]
        coef24 = base_model + list(calib["delta1"]) + list(calib["delta2"])

    try:
        rep = run_replay(
            matrix_q10=matrix_q10, coef8=coef8, gamma96=gamma96, grid=grid,
            lin=lin[:n_real], target=target[:n_real], splits=splits,
            grid_model=args.grid_model,
            look_id=(args.group or args.style)[:31],
            name=f"A7C {args.style} targetfit", expected=pooled,
            coef24=coef24, reference_t=reference_t)
    except ValueError as exc:
        rep = dict(passed=False, error=str(exc))
    entry = rep.pop("entry", None)

    records = [_frame_record(f, coef8, grid, args.grid_model, matrix_q10, gamma96)
               for f in frames]

    # The protect set is a fixed reference: replay every held-out frame through the
    # same runtime chain render_wb.py uses for the deployed package, but with the
    # parameters fitted here.  It never enters the fit or the split.
    protect_replay = []
    for f in frames:
        if f["trainable"]:
            continue
        scores = render_wb.score_frame(f["lin"], matrix_q10, gamma96, coef8, grid,
                                       f["target"], args.grid_model)
        protect_replay.append(dict(
            arw=f["arw"], t=f["t"], off_axis=f["off_axis"],
            off_rel=f["off_axis"] / float(np.sqrt(f["denom"])),
            seed_coef8=[int(v) for v in f["seed_coef8"]],
            coef8=[int(v) for v in coef8], **scores))

    recipe = dict(fit_order="coef8 -> 405 grid", grid_model=args.grid_model,
                  scale=args.scale, samples=args.samples, train_frac=args.train_frac,
                  dev_frac=args.dev_frac, max_train=args.max_train,
                  max_dev=args.max_dev, max_test=args.max_test, seed=args.seed,
                  min_groups=args.min_groups, min_pixels=args.min_pixels,
                  synthetic=args.synthetic, lams=list(lams), group=args.group,
                  protect=args.protect,
                  protect_replay="render_wb.score_frame",
                  cube_input=args.cube_input, cube_base=args.cube_base,
                  dcp_kelvin=args.dcp_kelvin,
                  dcp_base=args.dcp_base, dcp_color_matrix=args.dcp_color_matrix,
                  base_dcp=args.base_dcp,
                  base_matrix=args.base_matrix,
                  target_sat=args.target_sat, exposure_ev=args.exposure_ev,
                  dcp_tone=dcp_tone, fit_matrix=fit_matrix,
                  stock_matrix=args.stock_matrix,
                  coef_bounds=(None if coef_bounds is None else
                               [[float(v) for v in coef_bounds[0]],
                                [float(v) for v in coef_bounds[1]]]),
                  coef_identity=args.coef_identity, coef_dev=args.coef_dev,
                  coef_fixed=(None if coef_fixed is None else coef_fixed.tolist()),
                  refine_grid=args.refine_grid,
                  refine_grid_max_delta=args.refine_grid_max_delta,
                  refine_grid_power=args.refine_grid_power,
                  refine_grid_mix=args.refine_grid_mix,
                  refine=gres.get("refine"),
                  coef_prior=args.coef_prior, f_scale=args.f_scale,
                  grid_limits_max=(None if args.grid_limits is None
                                   else int(args.grid_limits.max())),
                  grid_deadband=args.grid_deadband,
                  fit_gamma=args.fit_gamma, base_rounds=rounds,
                  base_samples=args.base_samples, polish_rounds=polish,
                  polish_samples=args.polish_samples,
                  int_search=not args.no_int_search, milp_samples=args.milp_samples,
                  milp_rounds=args.milp_rounds, milp_radius=args.milp_radius,
                  milp_time=args.milp_time)
    m3 = np.asarray(matrix_q10, np.int64).reshape(3, 3)
    off = ~np.eye(3, dtype=bool)
    stock3 = np.asarray(pack.matrix_q10, np.int64).reshape(3, 3)
    fit = dict(matrix_q10=[int(v) for v in matrix_q10],
               matrix_nz=int(np.count_nonzero(m3)),
               matrix_offdiag_nz=int(np.count_nonzero(m3[off])),
               matrix_moved_nz=int(np.count_nonzero(m3 - stock3)),
               grid_nz=int(np.count_nonzero(grid)),
               grid_n=int(int(np.asarray(grid).size)),
               gamma96=[int(v) for v in gamma96],
               coef8=coef8, fit_rms=fit_rms, grid=grid,
               grid_range=[int(grid.min()), int(grid.max())],
               best_lam=gres["best_lam"], grid_model=gres["grid_model"],
               chosen=gres["chosen"], tune=gres["tune"],
               refine=gres.get("refine"),
               alternatives=gres["alternatives"], polish=result["polish"])
    if result["ires"] is not None:
        ir = result["ires"]
        fit["integer_search"] = dict(
            accepted=ir["accepted"], samples=ir["samples"],
            before=ir["before"], after=ir["after"], history=ir["history"])
    if retrain:
        fit["base"] = dict(
            retrained=True, fit_matrix=args.fit_matrix, fit_gamma=args.fit_gamma,
            rounds=rounds, base_samples=args.base_samples,
            matrix_q10=[int(v) for v in matrix_q10],
            gamma96=[int(v) for v in gamma96],
            frozen=dict(matrix_q10=[int(v) for v in frozen["matrix_q10"]],
                        gamma96=[int(v) for v in frozen["gamma96"]],
                        coef8=[int(v) for v in frozen["coef8"]],
                        fit_rms=frozen["fit_rms"],
                        grid_range=frozen["grid_range"],
                        pooled=frozen["pooled"]),
            steps=steps)
    metrics = dict(pooled)
    if protect_replay:
        metrics["protect"] = protect_replay

    data_block = dict(
        split="scene-group (one ARW per group; pixels never cross splits)",
        train_frac=args.train_frac, dev_frac=args.dev_frac, seed=args.seed,
        min_groups=args.min_groups,
        groups=splits["groups"], synthetic=int(args.synthetic),
        synthetic_weight=float(args.synthetic_weight),
        highlight_weight=float(args.highlight_weight),
        highlight_luma=float(args.highlight_luma),
        pixels={k: int(len(splits[k])) for k in ("train", "dev", "test")})
    provenance = dict(
        git=git_state(),
        inputs={str(f["arw"]): sha256_file(f["arw"]) for f in frames},
        target=dict(path=target_desc.get("path"),
                    sha256=(sha256_file(target_desc["path"])
                            if target_desc.get("path") else None)),
        pack=dict(path=str(Path(pack_path).resolve()), sha256=sha256_file(pack_path),
                  edit_arm64_sha256=pack.edit_sha),
        entry_sha256=rep.get("entry_sha256"),
    )
    data = build_manifest(style=args.style, pack=pack, target=target_desc, recipe=recipe,
                          data=data_block, frames=records, fit=fit, metrics=metrics,
                          replay=rep, provenance=provenance)

    version = pack.edit_version or "unknown"
    print(f"style {args.style}  pack {Path(pack_path).name}  hash {pack.hash()[:12]}  edit {version}")
    print(f"target {target_desc['kind']} {args.cube or args.dcp}")
    print(f"frames {len(frames)} (trainable {len(pool)})  pixels {len(target)}")
    print("split " + "  ".join(
        f"{k}={len(splits[k])} px/{len(splits['groups'][k])} groups"
        for k in ("train", "dev", "test")))
    print("coef8:", [int(v) for v in coef8], f"rms {fit_rms:.5f}")
    if retrain:
        what = ("matrix+gamma" if fit_matrix and args.fit_gamma
                else "matrix" if fit_matrix else "gamma (matrix fixed at stock)")
        print(f"base refit ({what}) x{rounds - 1}  [frozen -> retrained]")
        print(f"  test post dE00 {frozen['pooled']['test']['post']['de00_mean']:.3f} -> "
              f"{pooled['test']['post']['de00_mean']:.3f}  "
              f"(p95 {frozen['pooled']['test']['post']['de00_p95']:.3f} -> "
              f"{pooled['test']['post']['de00_p95']:.3f})")
        print(f"  grid range {frozen['grid_range']} -> {fit['grid_range']}")
        print(f"  coef8 {frozen['coef8'].tolist()} -> {[int(v) for v in coef8]}")
        print(f"  matrix_q10 {[int(v) for v in frozen['matrix_q10']]} -> "
              f"{[int(v) for v in matrix_q10]}")
        print(f"  gamma96 max |delta| {int(np.abs(gamma96 - pack.gamma96).max())}")
    for r in records:
        tag = "" if r["trainable"] else " [protect]"
        print(f"  {Path(r['arw']).name:28s} t={r['t']:6.3f} off={r['off_rel'] * 100:4.1f}% "
              f"seed dmax={r['coef8_max_abs']:2d}{tag}")
    tn = gres["tune"]
    print(f"grid range [{fit['grid_range'][0]},{fit['grid_range'][1]}]  lam {gres['best_lam']}  "
          f"chosen {gres['chosen']}  dev dE00 {tn.get('de00_mean', 0.0):.3f} "
          f"p95 {tn.get('de00_p95', 0.0):.3f}  (dE76 {tn.get('de76_mean', 0.0):.3f})")
    print(f"matrix nz {fit['matrix_nz']}/9 (off-diag {fit['matrix_offdiag_nz']}/6, "
          f"moved {fit['matrix_moved_nz']})  grid nz {fit['grid_nz']}/{fit['grid_n']} "
          f"({100.0 * fit['grid_nz'] / fit['grid_n']:.1f}%)")
    if result["ires"] is not None:
        ir = result["ires"]
        print(f"int search {'accepted' if ir['accepted'] else 'no gain'}  "
              f"{len(ir['history'])} round(s)  train dE00 "
              f"{ir['before']['de00_mean']:.4f} -> {ir['after']['de00_mean']:.4f}")
    if "refine" in gres:
        rf = gres["refine"]
        b, a = rf["before"]["dev"], rf["after"]["dev"]
        print(f"grid dE00 refine {'accepted' if rf['accepted'] else 'no gain'}  "
              f"dev dE00 {b['de00_mean']:.4f} -> {a['de00_mean']:.4f}  "
              f"p95 {b['de00_p95']:.4f} -> {a['de00_p95']:.4f}  "
              f"max {b['de00_max']:.2f} -> {a['de00_max']:.2f}  "
              f"(train {rf['before']['train']['de00_mean']:.4f} -> "
              f"{rf['after']['train']['de00_mean']:.4f})  "
              f"moved {rf['moved']} nodes  nit {rf['nit']}  p {rf.get('power', 1.0):g}")
    for key in ("train", "dev", "test"):
        b = pooled[key]
        print(f"{key:5s} pre dE00 {b['pre']['de00_mean']:.3f} -> post "
              f"{b['post']['de00_mean']:.3f}  p95 {b['post']['de00_p95']:.3f}  "
              f"qualify {'PASS' if b['qualify']['passed'] else 'FAIL'}")
    if protect_replay:
        print("protect replay (render_wb chain, not fitted)")
        for p in protect_replay:
            print(f"  {Path(p['arw']).name:28s} t={p['t']:6.3f} "
                  f"off={p['off_rel'] * 100:4.1f}%  pre dE00 {p['pre_de00']:6.3f}  "
                  f"grid dE00 {p['grid_de00']:6.3f}  p95 {p['grid_de00_p95']:6.3f}  "
                  f"px {p['pixels']}")
    if "error" in rep:
        print(f"replay FAIL  {rep['error']}")
    else:
        print(f"replay {'PASS' if rep['passed'] else 'FAIL'}  entry {rep['entry_bytes']} B  "
              f"crc {rep['crc32']:08x}  equal {rep['equal']}  "
              f"max d dE00 {rep['max_de00_delta']}")
    print(f"\n{'frame':28s} {'pre dE00':>9s} {'post dE00':>9s} {'post p95':>8s} {'pixels':>8s}")
    for r in records:
        print(f"{Path(r['arw']).name:28s} {r['pre']['de00_mean']:9.3f} "
              f"{r['post']['de00_mean']:9.3f} {r['post']['de00_p95']:8.3f} "
              f"{r['post']['pixels']:8d}")

    if args.out:
        path = write_manifest(Path(args.out) / f"targetfit_{args.style}_{label}.json", data)
        print("wrote", path)
        if entry is not None:
            epath = write_entry(Path(args.out) / f"pack_{args.style}_{label}.zvelook.bin", entry)
            print("wrote", epath)


if __name__ == "__main__":
    main()
