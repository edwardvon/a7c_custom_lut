"""Fit order follows the M4 pipeline: freeze the camera model, fit coef8, then the grid.

    target pixels -> least-squares coef8 (continuous, then integer) -> 405 grid
    (IRLS + smoothness) -> integer tune check against the unregularized solution

The matrix and gamma are never fitted here; they belong to the style pack.
"""
from __future__ import annotations

import numpy as np

import edit_truth as ET
import grid405 as G
from pipeline import metrics as M


# ``zve10-look/1`` container limits: four signed 9-bit shears, four unsigned gains.
COEF_LO = np.array([-256] * 4 + [0] * 4, np.int64)
COEF_HI = np.full(8, 255, np.int64)


def fit_coef8(stage2: np.ndarray, target: np.ndarray, sample: int = 20000,
              seed: int = 0) -> tuple[np.ndarray, float]:
    """Least-squares 8-coefficient chroma fit on the pooled pixels.

    The result is clipped into the on-camera container range so the reported
    metrics always describe a parameter set the camera can actually hold.
    """
    coef, rms = ET.fit_coef8(stage2, target, sample=sample, seed=seed)
    return np.clip(np.asarray(coef, np.int64), COEF_LO, COEF_HI), rms


def _de00(a8: np.ndarray, b8: np.ndarray) -> np.ndarray:
    """ΔE00 on 8-bit display sRGB，与验收指标一致（docs/30-色彩与训练/31 E9/F8）。"""
    return M.delta_e00_from_lab(G.srgb_to_lab(a8), G.srgb_to_lab(b8))


def _tune_score(grid: np.ndarray, pre: np.ndarray, target: np.ndarray,
                tune: np.ndarray, grid_model: str) -> dict:
    # 统一用 ΔE00 选 lam / 选 regularized vs continuous_round；旧实现用 ΔE76 选、
    # 验收用 ΔE00，两者可能给出不同排序（docs/30-色彩与训练/31 E9/F8）。
    a8 = G.to8(G.apply_grid(pre[tune], grid, grid_model))
    b8 = G.to8(target[tune])
    d00 = _de00(a8, b8)
    d76 = G.delta_e76(a8, b8)
    return dict(score=float(d00.mean() + 0.12 * np.percentile(d00, 95)),
                de00_mean=float(d00.mean()),
                de00_p95=float(np.percentile(d00, 95)),
                de76_mean=float(d76.mean()),
                de76_p95=float(np.percentile(d76, 95)))


def _round_continuous(pre: np.ndarray, target: np.ndarray, train: np.ndarray,
                      grid_model: str, sample_weight: np.ndarray | None = None,
                      limits: np.ndarray | None = None,
                      neutral_anchor: float = 0.0) -> np.ndarray:
    """Unregularized weighted least squares on the same design, rounded to ints."""
    a = np.asarray(pre, np.float64)[train]
    b = np.asarray(target, np.float64)[train]
    a_ycc = a @ G.M_RGB2YCC.T
    b_ycc = b @ G.M_RGB2YCC.T
    if grid_model == "nonlinear":
        z_a, z_b = G.compress_ycc(a_ycc), G.compress_ycc(b_ycc)
    else:
        z_a, z_b = a_ycc, b_ycc
    design = G.build_grid_design(z_a, grid_model=grid_model)
    delta = (z_b - z_a) * 256.0
    weights = G.balanced_weights(G.srgb_to_lab(G.to8(b))) ** 2
    if sample_weight is not None:
        weights = weights * np.asarray(sample_weight, np.float64)[train]
    ridge = np.full(405, 0.16)
    ridge[:81] = 0.32
    ridge[40] = 1.7
    if neutral_anchor:
        ridge[40::81] = float(neutral_anchor)
    lhs = (design.T @ design.multiply(weights[:, None])).toarray() + np.diag(ridge ** 2)
    rhs = design.T @ (delta * weights[:, None])
    continuous = np.linalg.solve(lhs, rhs)
    lim = G._DEFAULT_LIMITS if limits is None else np.asarray(limits, int)
    return np.clip(np.rint(continuous), -lim, lim).astype(int)


def fit_grid_checked(pre: np.ndarray, target: np.ndarray, train: np.ndarray,
                     tune: np.ndarray, *, grid_model: str = G.DEFAULT_GRID_MODEL,
                     lams=(0.12, 0.22, 0.34, 0.49),
                     sample_weight: np.ndarray | None = None,
                     limits: np.ndarray | None = None, deadband: int = 0,
                     neutral_anchor: float = 0.0) -> dict:
    """Fit the integer grid; fall back to the rounded continuous solution only if it
    beats the regularized grid on tune by more than 1e-4 ΔE00.

    ``limits`` raises/lowers the per-node residual clip (default: grid405's stock
    profile).  Passing a wider profile lets the grid carry more of the look, so
    coef8 can stay a fine adjustment.  ``neutral_anchor`` pulls the neutral-axis
    grid nodes toward a zero residual (identity across greys).
    """
    lam, grid = G.fit_grid(pre, target, train, tune, grid_model=grid_model, lams=lams,
                           sample_weight=sample_weight, limits=limits, deadband=deadband,
                           neutral_anchor=neutral_anchor, metric_fn=_de00)
    fit_score = _tune_score(grid, pre, target, tune, grid_model)

    rounded = _round_continuous(pre, target, train, grid_model, sample_weight, limits,
                                neutral_anchor=neutral_anchor)
    if deadband:
        rounded = np.where(np.abs(rounded) <= deadband, 0, rounded)
    round_score = _tune_score(rounded, pre, target, tune, grid_model)

    chosen = "regularized"
    if round_score["score"] < fit_score["score"] - 1e-4:
        grid, chosen = rounded, "continuous_round"
    tune = round_score if chosen != "regularized" else fit_score
    return dict(grid=grid, best_lam=float(lam), grid_model=grid_model,
                chosen=chosen, tune=tune,
                alternatives=dict(regularized=fit_score,
                                  continuous_round=round_score))
