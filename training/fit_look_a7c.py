"""A7C full 4-stage look trainer -> camera-ready zve10-look/1 recipe (v1, 8 coefs).

Ported from the ZV-E10 blueprint trainer (ZV-E10-Custom-LUT/training/fit_look.py).
The optimization is unchanged; only the A7C contract differs:

  * 8 absolute chroma coefs (BT.601 identity [-42,-86,-42,-86,64,64,64,64]),
    not the blueprint's coef24 delta encoding;
  * no Standard-style chroma delta table;
  * output is validated by tools/look/look_schema.py: schema `zve10-look/1`,
    which load_looks.c accepts only as ver=1 / esz=2156.

Pipeline:
  1. Build train / tune / held-out samples (Sobol + 9x9x9 lattice).
  2. Jointly fit Stages 1-3 (3x3 Matrix + 8-term Chroma + 96-pt monotonic Gamma)
     via soft-L1 CIEDE2000 least squares, selecting the best quantized score.
  3. Fit Stage 4 (5x9x9 signed-7 residual grid) via IRLS + L-BFGS-B DE00 refine.
  4. Optionally run alternating joint polish (re-fit Stages 1-3, then the grid).
  5. Validate and write <output>.zvelook + <output>.fit.json.

Only the .cube input path is ported so far (the dcp / paired-TIFF loaders stay
in the blueprint repo).

Examples:
    python -B training/fit_look_a7c.py --cube ../tools/cubes/fuji-srgb/classic_chrome_sRGB.cube \
        --id classic-chrome --name "Classic Chrome" -o training/output/classic_chrome.zvelook
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

import numpy as np
from scipy.optimize import least_squares, minimize
from scipy.stats import qmc

HERE = Path(__file__).resolve().parent
for _p in (HERE.parent / "tools", HERE.parent / "tools" / "look"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import cube_parser as C
import evaluate_fit as E
import pipeline_model_a7c as P
from look_schema import SCHEMA, format_zvelook, validate_recipe

# 18 control knots on the 96-point Gamma axis; intermediate points are linearly interpolated.
CONTROL_KNOTS = np.array([0, 3, 7, 11, 15, 20, 25, 31, 36, 42, 48, 55, 62, 68, 74, 81, 88, 95])


def ciede2000_error(pred_rgb: np.ndarray, target_lab: np.ndarray) -> np.ndarray:
    return E.delta_e_2000(E.srgb_to_lab(np.clip(pred_rgb, 0.0, 1.0)), target_lab)


def balanced_weights(lab: np.ndarray) -> np.ndarray:
    """Inverse-density weighting across lightness x hue buckets so neutrals don't dominate."""
    light, a, b = lab.T
    chroma = np.hypot(a, b)
    hue = np.floor((np.arctan2(b, a) + np.pi) * 8.0 / (2.0 * np.pi)).astype(int) % 8
    key = np.minimum(np.maximum(light.astype(int), 0) // 12, 8) * 9 + np.where(chroma < 7.0, 0, hue + 1)
    w = np.bincount(key)[key] ** -0.22
    return np.clip(w / np.sqrt(np.mean(w ** 2)), 0.4, 3.0)


def invert_st_to_base_linear(st_srgb: np.ndarray, st_matrix_q10,
                             axis: np.ndarray = P.DEFAULT_GAMMA_AXIS) -> np.ndarray:
    """Invert the Standard (ST) Gamma + Matrix so ST(base_linear) == st_srgb exactly."""
    y_norm = np.r_[0.0, P.STOCK_GAMMA / 1023.0]
    x_norm = np.r_[0.0, axis]
    # Keep strictly increasing prefix for exact inversion.
    uniq_y, idx = np.unique(y_norm, return_index=True)
    uniq_x = x_norm[idx]
    linear_post_mat = np.interp(np.clip(st_srgb, 0.0, 1.0), uniq_y, uniq_x)
    inv_mat = np.linalg.inv(np.asarray(st_matrix_q10, dtype=np.float64).reshape(3, 3) / 1024.0)
    return linear_post_mat @ inv_mat.T


def apply_p3_cube(srgb: np.ndarray, cube: C.Cube) -> np.ndarray:
    """Apply a Display P3 3D .cube to sRGB [0..1] with constant-luminance gamut compression."""
    p3_lin = P.srgb_decode(srgb) @ P.SRGB_TO_P3.T
    p3_rgb = np.clip(P.srgb_encode(p3_lin), 0.0, 1.0)
    out_p3 = cube.sample(p3_rgb)
    linear = P.srgb_decode(out_p3) @ P.P3_TO_SRGB.T
    gray = np.clip(linear @ P.REC709_LUMA, 0.0, 1.0)[:, None]
    chroma = linear - gray
    limits = np.full_like(linear, np.inf)
    np.divide(np.where(chroma > 0.0, 1.0 - gray, -gray), chroma, out=limits, where=chroma != 0.0)
    scale = np.minimum(limits.min(axis=1), 1.0)[:, None]
    return np.clip(P.srgb_encode(gray + chroma * scale), 0.0, 1.0)


def build_synthetic_samples(seed: int = 20261126, fast: bool = False):
    """Build deterministic Sobol + 9x9x9 lattice sRGB samples split into train / tune / valid."""
    p_train, p_tune, p_valid = (10, 9, 10) if fast else (12, 10, 12)
    train_s = qmc.Sobol(3, scramble=True, seed=seed).random_base2(p_train)
    tune_s = qmc.Sobol(3, scramble=True, seed=seed + 1).random_base2(p_tune)
    valid_s = qmc.Sobol(3, scramble=True, seed=seed + 2).random_base2(p_valid)
    lattice = np.stack(np.meshgrid(*([np.linspace(0.0, 1.0, 9)] * 3), indexing="ij"), -1).reshape(-1, 3)
    train_s = np.vstack((train_s, lattice))
    all_srgb = np.vstack((train_s, tune_s, valid_s))
    n1 = len(train_s)
    n2 = n1 + len(tune_s)
    return all_srgb, np.arange(0, n1), np.arange(n1, n2), np.arange(n2, len(all_srgb))


# --------------------------------------------------------------------------- Stage 1-3 joint fit

def fit_native_stages(base: np.ndarray, target_rgb: np.ndarray, st_lab: np.ndarray,
                      axis: np.ndarray, luma: np.ndarray, seed_recipe: dict,
                      train: np.ndarray, tune: np.ndarray, *,
                      max_nfev: int = 180, initial_matrices=None,
                      seed_shear: bool = False, post_grid=None):
    """Jointly optimize 3x3 Matrix + 8 Chroma terms + 18 Gamma control knots."""
    base_tr = base[train]
    target_lab_tr = E.srgb_to_lab(target_rgb[train])
    weight_tr = balanced_weights(st_lab[train])
    base_tu = base[tune]
    target_lab_tu = E.srgb_to_lab(target_rgb[tune])

    stock = np.asarray(seed_recipe["gamma96"], dtype=np.float64) / 1023.0
    init_mat = np.asarray(seed_recipe["matrix"], dtype=np.float64).reshape(3, 3) / 1024.0
    seed_coef = P.reference_coef8(seed_recipe)
    init_gains = seed_coef[4:] / 128.0
    eye = np.eye(3)
    axis_full = np.r_[0.0, axis]

    lower = np.r_[np.full(9, -1.35), np.full(4, -1.0), np.full(4, 0.0), np.zeros(len(CONTROL_KNOTS))]
    upper = np.r_[np.full(9, 2.35), np.full(4, 255.0 / 256.0), np.full(4, 255.0 / 128.0), np.ones(len(CONTROL_KNOTS))]

    def unpack(x):
        y = np.maximum.accumulate(x[17:])
        return x[:9].reshape(3, 3), x[9:13], x[13:17], np.interp(axis, axis[CONTROL_KNOTS], y)

    def forward_x(x, sample):
        mat, shear, gains, curve = unpack(x)
        lin = sample @ mat.T
        rgb = np.sign(lin) * np.interp(np.abs(lin), axis_full, np.r_[0.0, curve])
        pred = P.apply_chroma_continuous(rgb, shear, gains, luma)
        if post_grid is not None:
            pred = post_grid(pred)
        return rgb, pred

    def objective(x):
        rgb, pred = forward_x(x, base_tr)
        mat, shear, gains, _ = unpack(x)
        color = ciede2000_error(pred, target_lab_tr) * weight_tr
        knots = x[17:]
        slope = np.diff(knots) / np.maximum(np.diff(stock[CONTROL_KNOTS]), 0.035)
        soft = np.r_[
            7.0 * (mat - eye).ravel(),
            9.0 * (mat.sum(axis=1).mean() - 1.0),
            8.0 * shear,
            5.0 * (gains - 1.0),
            110.0 * np.minimum(np.diff(knots), 0.0),
            2.5 * np.diff(slope),
            5.0 * (knots[-3:] - np.array([0.98, 1.0, 1.0])),
            750.0 * np.minimum(rgb @ (luma / 64.0) - 0.002, 0.0),
        ]
        return np.r_[color, soft]

    outcomes = []
    diagnostics = []
    seeds = (init_mat, eye) if initial_matrices is None else initial_matrices
    for mat_seed in seeds:
        shear_seed = seed_coef[:4] / 256.0 if seed_shear else np.zeros(4)
        init = np.clip(
            np.r_[mat_seed.ravel(), shear_seed, init_gains, np.clip(stock[CONTROL_KNOTS], 1e-5, 0.99999)],
            lower, upper,
        )
        res = least_squares(objective, init, bounds=(lower, upper), loss="soft_l1",
                            f_scale=2.5, max_nfev=max_nfev, ftol=1e-4)
        mat, shear, gains, curve = unpack(res.x)
        q_mat = np.clip(np.rint(mat.ravel() * 1024.0), -4096, 4096).astype(int)
        q_shear = np.clip(np.rint(shear * 256.0), -256, 255).astype(int)
        q_gains = np.clip(np.rint(gains * 128.0), 0, 255).astype(int)
        q_coef = np.r_[q_shear, q_gains].astype(int)
        q_gamma = np.maximum.accumulate(np.clip(np.rint(curve * 1023.0), 0, 1023).astype(int))

        pred_tu = P.forward_four_stage(base_tu, q_mat, q_coef, q_gamma, axis=axis, luma=luma)
        if post_grid is not None:
            pred_tu = post_grid(pred_tu)
        q_score = float(ciede2000_error(pred_tu, target_lab_tu).mean())
        diagnostics.append({"nfev": int(res.nfev), "status": int(res.status),
                            "message": res.message, "quantized_tune_de00": q_score})
        outcomes.append((q_score, q_mat.tolist(), q_coef.tolist(), q_gamma.tolist()))

    _, best_mat, best_coef, best_gamma = min(outcomes, key=lambda row: row[0])
    return best_mat, best_coef, best_gamma, diagnostics


# --------------------------------------------------------------------------- Stage 4 grid fit + refine

def fit_grid_irls(pre_rgb: np.ndarray, target_rgb: np.ndarray, st_lab: np.ndarray,
                  train: np.ndarray, tune: np.ndarray,
                  grid_model: str = P.DEFAULT_GRID_MODEL):
    """Multi-round IRLS 5x9x9 residual grid fit with 3D smoothness and dark/neutral protection."""
    a, b, c = pre_rgb[train], target_rgb[train], st_lab[train]
    a_ycc = a @ P.M_RGB2YCC.T
    b_ycc = b @ P.M_RGB2YCC.T
    z_a = P.compress_ycc(a_ycc) if grid_model == "nonlinear" else a_ycc
    z_b = P.compress_ycc(b_ycc) if grid_model == "nonlinear" else b_ycc
    design = P.build_grid_design(z_a, grid_model=grid_model)
    smooth = P.build_laplacian_405()
    smooth_gram = (smooth.T @ smooth).toarray()
    delta = (z_b - z_a) * 256.0
    b_lab = E.srgb_to_lab(b)
    base_weight = balanced_weights(c)

    ridge = np.full(405, 0.16)
    ridge[:81] = 0.32
    ridge[40] = 1.7
    limits = np.tile([40, 45, 45], (405, 1))
    limits[:81] = [20, 23, 23]
    limits[40] = [9, 12, 12]

    tune_lab = E.srgb_to_lab(target_rgb[tune])
    best = None
    for lam in (0.12, 0.22, 0.34, 0.49):
        robust = np.ones(len(a))
        for _ in range(3):
            weights = (base_weight ** 2) * robust
            lhs = (design.T @ design.multiply(weights[:, None])).toarray()
            lhs += (lam ** 2) * smooth_gram + np.diag(ridge ** 2)
            rhs = design.T @ (delta * weights[:, None])
            grid = np.clip(np.rint(np.linalg.solve(lhs, rhs)), -limits, limits).astype(int)
            d = ciede2000_error(P.apply_grid(a, grid, grid_model=grid_model), b_lab)
            robust = np.minimum(1.0, 3.0 / np.maximum(d, 1e-6))
        d_tu = ciede2000_error(P.apply_grid(pre_rgb[tune], grid, grid_model=grid_model), tune_lab)
        score = float(d_tu.mean() + 0.12 * np.percentile(d_tu, 95))
        if best is None or score < best[0]:
            best = (score, lam, grid)
    return best[1], best[2]


def refine_grid_de00(pre_rgb: np.ndarray, target_rgb: np.ndarray, st_lab: np.ndarray,
                     train: np.ndarray, tune: np.ndarray, initial_grid: np.ndarray,
                     maxiter: int = 50, grid_model: str = P.DEFAULT_GRID_MODEL):
    """Refine quantized 5x9x9 grid against regularized Huber-CIEDE2000 via L-BFGS-B."""
    src, dst = pre_rgb[train], target_rgb[train]
    target_lab = E.srgb_to_lab(dst)
    tune_lab = E.srgb_to_lab(target_rgb[tune])
    src_ycc = src @ P.M_RGB2YCC.T
    z = P.compress_ycc(src_ycc) if grid_model == "nonlinear" else src_ycc
    design = P.build_grid_design(z, grid_model=grid_model)
    base_weights = balanced_weights(st_lab[train]) ** 2
    roughness = P.build_laplacian_405()

    ridge = np.repeat(0.004, 405)
    ridge[:81] = 0.012
    ridge[40] = 0.10
    limits = np.tile([40, 45, 45], (405, 1))
    limits[:81] = [20, 23, 23]
    limits[40] = [9, 12, 12]
    step = 1.0 / 1024.0
    tau = 3.0

    def sample_loss(rgb):
        de = ciede2000_error(rgb, target_lab)
        return 2.0 * (tau ** 2) * (np.sqrt(1.0 + (de / tau) ** 2) - 1.0)

    def eval_tune(grid):
        d = ciede2000_error(P.apply_grid(pre_rgb[tune], grid, grid_model=grid_model), tune_lab)
        return float(d.mean() + 0.12 * np.percentile(d, 95))

    best_grid = initial_grid.copy()
    best_score = eval_tune(best_grid)
    trials = []
    for strength in (0.014, 0.050):
        def objective(flat):
            values = flat.reshape(405, 3)
            shifted = z + (design @ values) / 256.0
            out_ycc = P.expand_ycc(shifted) if grid_model == "nonlinear" else shifted
            rgb = out_ycc @ P.M_YCC2RGB.T
            change = roughness @ values
            cost = float(base_weights @ sample_loss(rgb) + strength * np.square(change).sum()
                         + np.sum(ridge[:, None] * (values ** 2)))
            grad_rgb = np.empty_like(rgb)
            for ch in range(3):
                rgb[:, ch] += step
                plus = sample_loss(rgb)
                rgb[:, ch] -= 2.0 * step
                minus = sample_loss(rgb)
                rgb[:, ch] += step
                grad_rgb[:, ch] = (plus - minus) * base_weights / (2.0 * step)
            grad_ycc = grad_rgb @ P.M_YCC2RGB
            grad_shifted = (grad_ycc * P.expand_ycc_deriv(shifted)
                            if grid_model == "nonlinear" else grad_ycc)
            grad = (design.T @ grad_shifted) / 256.0 + 2.0 * strength * (roughness.T @ change)
            grad += 2.0 * ridge[:, None] * values
            return cost, grad.ravel()

        res = minimize(
            objective,
            np.clip(initial_grid, -limits, limits).astype(np.float64).ravel(),
            jac=True,
            method="L-BFGS-B",
            bounds=list(zip(-limits.ravel(), limits.ravel())),
            options={"maxiter": maxiter, "ftol": 1e-7, "maxls": 12},
        )
        cand = np.rint(res.x.reshape(405, 3)).astype(int)
        score = eval_tune(cand)
        trials.append({"smoothing": strength, "iterations": int(res.nit), "tune_score": score})
        if score < best_score:
            best_score, best_grid = score, cand
    return best_grid, best_score, trials


# --------------------------------------------------------------------------- End-to-end orchestrator

def fit_look(base_linear: np.ndarray, st_srgb: np.ndarray, target_srgb: np.ndarray,
             train: np.ndarray, tune: np.ndarray, valid: np.ndarray, *,
             look_id: str, name: str, calib: dict, warm_start: dict | None = None,
             max_nfev: int = 180, refine_maxiter: int = 50,
             joint_polish_rounds: int = 0, no_grid: bool = False,
             grid_model: str = P.DEFAULT_GRID_MODEL):
    """Run the full 4-stage training pipeline and return (validated_recipe, report_dict)."""
    axis = P.build_gamma_axis(calib["gamma_axis_exponents"])
    luma = np.asarray(calib["chroma_luma_weights"], dtype=np.float64)
    st_lab = E.srgb_to_lab(st_srgb)

    seed = warm_start if warm_start is not None else {
        "matrix": calib["st_seed_matrix_q10"],
        "coef": calib["st_seed_coef"],
        "gamma96": P.STOCK_GAMMA.tolist(),
    }
    mono = float(np.quantile(np.ptp(target_srgb, axis=1), 0.9)) < 0.025
    st_mat_f = np.asarray(seed["matrix"], dtype=np.float64).reshape(3, 3) / 1024.0
    alt_mat = np.tile([0.28, 0.62, 0.10], (3, 1)) if mono else np.eye(3)

    # Subsample Stages 1-3 training points if huge, keeping runtime predictable.
    rng = np.random.default_rng(7411)
    train_native = rng.choice(train, min(len(train), 3000), replace=False) if len(train) > 3000 else train

    mat, coef, gamma96, native_diag = fit_native_stages(
        base_linear, target_srgb, st_lab, axis, luma, seed, train_native, tune,
        max_nfev=max_nfev, initial_matrices=(st_mat_f, alt_mat), seed_shear=True,
    )
    pre_rgb = P.forward_four_stage(base_linear, mat, coef, gamma96, axis=axis, luma=luma)
    native_valid_score = E.score(pre_rgb[valid], target_srgb[valid])

    grid = np.zeros((405, 3), dtype=int)
    grid_lam = None
    refine_trials = []
    if not no_grid:
        grid_lam, grid = fit_grid_irls(pre_rgb, target_srgb, st_lab, train, tune,
                                       grid_model=grid_model)
        if refine_maxiter > 0:
            grid, _, refine_trials = refine_grid_de00(
                pre_rgb, target_srgb, st_lab, train, tune, grid, maxiter=refine_maxiter,
                grid_model=grid_model,
            )
        for _ in range(joint_polish_rounds):
            polish_seed = {"matrix": mat, "coef": coef, "gamma96": gamma96}
            mat_p, coef_p, gamma_p, _ = fit_native_stages(
                base_linear, target_srgb, st_lab, axis, luma, polish_seed, train_native, tune,
                max_nfev=max_nfev,
                initial_matrices=(np.asarray(mat, dtype=np.float64).reshape(3, 3) / 1024.0,),
                seed_shear=True,
                post_grid=P.interpolate_grid(grid, grid_model=grid_model),
            )
            pre_p = P.forward_four_stage(base_linear, mat_p, coef_p, gamma_p, axis=axis, luma=luma)
            _, grid_p = fit_grid_irls(pre_p, target_srgb, st_lab, train, tune,
                                      grid_model=grid_model)
            if refine_maxiter > 0:
                grid_p, _, _ = refine_grid_de00(
                    pre_p, target_srgb, st_lab, train, tune, grid_p, maxiter=refine_maxiter,
                    grid_model=grid_model,
                )
            cur_tu = ciede2000_error(
                P.apply_grid(pre_rgb[tune], grid, grid_model=grid_model),
                E.srgb_to_lab(target_srgb[tune]),
            ).mean()
            new_tu = ciede2000_error(
                P.apply_grid(pre_p[tune], grid_p, grid_model=grid_model),
                E.srgb_to_lab(target_srgb[tune]),
            ).mean()
            if new_tu < cur_tu:
                mat, coef, gamma96, pre_rgb, grid = mat_p, coef_p, gamma_p, pre_p, grid_p

    final_pred = pre_rgb if no_grid else P.apply_grid(pre_rgb, grid, grid_model=grid_model)
    baseline_valid = E.score(st_srgb[valid], target_srgb[valid])
    final_valid = E.score(final_pred[valid], target_srgb[valid])

    grid_enabled = (not no_grid) and bool(np.any(grid != 0))
    recipe = validate_recipe({
        "schema": SCHEMA,
        "id": look_id,
        "name": name,
        "revision": 1,
        "matrix": [int(v) for v in mat],
        "coef": [int(v) for v in coef],
        "gamma96": [int(v) for v in gamma96],
        "grid_enabled": grid_enabled,
        "grid_1620": P.encode_grid_u32(grid) if grid_enabled else [],
        "defaults": {"contrast": 0, "highlights": 0, "shadows": 0, "fade": 0, "saturation": 0, "strength10": 10},
    })
    report = {
        "look_id": recipe["id"],
        "name": recipe["name"],
        "payload_sha256": recipe["payload_sha256"],
        "coef_encoding": "absolute-8",
        "sample_counts": {"train": int(len(train)), "tune": int(len(tune)), "valid": int(len(valid))},
        "monochrome_target": mono,
        "grid_enabled": grid_enabled,
        "grid_model": grid_model,
        "grid_nonzero_nodes": int(np.any(grid != 0, axis=1).sum()),
        "grid_lambda": grid_lam,
        "baseline_st_vs_target_valid": baseline_valid,
        "stages123_only_valid": native_valid_score,
        "final_4stage_valid": final_valid,
        "native_solver": native_diag,
        "grid_refine_trials": refine_trials,
        "actual_camera_accuracy_verified": False,
    }
    return recipe, report


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cube", type=Path, required=True, help="Path to a 3D .cube LUT file")
    parser.add_argument("--cube-space", choices=("srgb", "display-p3"), default="srgb",
                        help="Color space of the input .cube LUT (default: srgb)")
    parser.add_argument("--calibration", type=Path, default=None,
                        help="Optional calibration JSON (default: training/data/reference_calibration_a7c.json)")
    parser.add_argument("--warm-start", type=Path, default=None,
                        help="Seed the fit with reference values from an existing recipe")
    parser.add_argument("--id", required=True, help="Stable look_id (1..31 UTF-8 bytes, e.g. my-film)")
    parser.add_argument("--name", required=True, help="Display name shown on camera (1..63 UTF-8 bytes)")
    parser.add_argument("--fast", action="store_true", help="Faster preset (fewer samples/iterations)")
    parser.add_argument("--joint-polish", type=int, default=0, help="Alternating joint polish rounds (0..2)")
    parser.add_argument("--no-grid", action="store_true", help="Fit Stages 1-3 only (disable 5x9x9 residual grid)")
    parser.add_argument("--grid-model", choices=("nonlinear", "linear"), default=P.DEFAULT_GRID_MODEL,
                        help="Stage-4 grid model: nonlinear chroma companding (default) or legacy linear")
    parser.add_argument("-o", "--output", type=Path, required=True, help="Output .zvelook path")
    args = parser.parse_args()

    calib = P.load_reference_calibration(args.calibration)
    axis = P.build_gamma_axis(calib["gamma_axis_exponents"])
    warm = json.loads(args.warm_start.read_text(encoding="utf-8-sig")) if args.warm_start else None

    cube = C.parse_cube(args.cube)
    st_srgb, train, tune, valid = build_synthetic_samples(fast=args.fast)
    target_srgb = apply_p3_cube(st_srgb, cube) if args.cube_space == "display-p3" else np.clip(cube.sample(st_srgb), 0.0, 1.0)
    base_linear = invert_st_to_base_linear(st_srgb, calib["st_seed_matrix_q10"], axis)

    recipe, report = fit_look(
        base_linear, st_srgb, target_srgb, train, tune, valid,
        look_id=args.id, name=args.name, calib=calib, warm_start=warm,
        max_nfev=90 if args.fast else 180,
        refine_maxiter=25 if args.fast else 50,
        joint_polish_rounds=args.joint_polish,
        no_grid=args.no_grid,
        grid_model=args.grid_model,
    )

    out_path = args.output
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(format_zvelook(recipe), encoding="utf-8")
    report_path = out_path.with_suffix(".fit.json")
    report_path.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")

    b = report["baseline_st_vs_target_valid"]
    s3 = report["stages123_only_valid"]
    f4 = report["final_4stage_valid"]
    print(f"Saved {out_path} (sha256 {recipe['payload_sha256'][:12]}...)")
    print(f"Valid dE00: baseline {b['de00_mean']:.2f} -> stages1-3 {s3['de00_mean']:.2f} "
          f"-> 4-stage {f4['de00_mean']:.2f} (p95 {f4['de00_p95']:.2f})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
