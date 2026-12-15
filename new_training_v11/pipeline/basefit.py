"""Diagnostic refit of stage 1-2 (matrix_q10 + gamma96) against a target.

The released pipeline freezes the style pack's matrix and gamma and only fits
coef8 + the 405 grid.  This module answers the P1 question "is the frozen base the
bottleneck?" by holding coef8/grid fixed and least-squares fitting a continuous
3x3 matrix and a monotone 96-knot curve so the frozen downstream reproduces the
target.  The result is rounded to the on-camera integer tables and handed back to
the normal fit, which re-fits coef8 + grid on top of the new base.

Diagnostic only: nothing here changes the default frozen-pack path, and nothing is
written to the camera.
"""
from __future__ import annotations

import numpy as np
from scipy.ndimage import map_coordinates

import edit_truth as ET
import grid405 as G

MATRIX_LIMIT = 4096          # schema: matrix entries are int16 in [-4096, 4096]
GAMMA_LIMIT = 1023           # schema: gamma96 is 10-bit


def _gamma_curve(g: np.ndarray) -> np.ndarray:
    """Project raw parameters onto a monotone [0, 1] curve of 96 knots."""
    return np.maximum.accumulate(np.clip(np.asarray(g, np.float64), 0.0, 1.0))


def _apply_gamma_continuous(x: np.ndarray, g: np.ndarray) -> np.ndarray:
    xs = np.r_[0.0, ET.gamma_axis()]
    ys = np.r_[0.0, g]
    return np.sign(x) * np.interp(np.abs(x), xs, ys)


def _apply_grid_lattice(rgb, grid, grid_model):
    """Same math as ``grid405.apply_grid`` but via fast trilinear map_coordinates."""
    ycc = np.asarray(rgb, np.float64) @ G.M_RGB2YCC.T
    z = G.compress_ycc(ycc) if grid_model == "nonlinear" else ycc
    coords = z.copy()
    if grid_model == "nonlinear":
        coords[:, 1:] *= G.CHROMA_COMPAND_SCALE
    pts = np.empty((3, coords.shape[0]), np.float64)
    pts[0] = np.clip(coords[:, 0], 0.0, 1.0) * 4.0
    pts[1] = np.clip(coords[:, 1] + 0.5, 0.0, 1.0) * 8.0
    pts[2] = np.clip(coords[:, 2] + 0.5, 0.0, 1.0) * 8.0
    lattice = np.asarray(grid, np.float64).reshape(5, 9, 9, 3)
    delta = np.empty_like(coords)
    for c in range(3):
        delta[:, c] = map_coordinates(lattice[..., c], pts, order=1, mode="nearest")
    shifted = z + delta / 256.0
    out_ycc = G.expand_ycc(shifted) if grid_model == "nonlinear" else shifted
    return np.clip(out_ycc @ G.M_YCC2RGB.T, 0.0, 1.0)


def forward(lin, matrix_q10, gamma_curve, coef8, grid, grid_model=G.DEFAULT_GRID_MODEL):
    """Stages 1-4 for a matrix in q10 units and a *normalized* 96-knot gamma curve.

    ``lin`` is in 14-bit front-end units; ``gamma_curve`` is the monotone [0, 1]
    curve (do not divide it by 1023 again).
    """
    d = np.asarray(lin, np.float64).reshape(-1, 3) / ET.FULL14
    m = np.asarray(matrix_q10, np.float64).reshape(3, 3) / 1024.0
    rgb = _apply_gamma_continuous(d @ m.T, np.asarray(gamma_curve, np.float64))
    return _apply_grid_lattice(ET.chroma_quantized(rgb, coef8), grid, grid_model)


def fit_matrix_gamma(lin, target, matrix_q10, gamma96, coef8, grid, *,
                     grid_model: str = G.DEFAULT_GRID_MODEL,
                     fit_matrix: bool = True, fit_gamma: bool = True,
                     sample: int = 1200, max_nfev: int | None = None,
                     seed: int = 0) -> dict:
    """Continuous least-squares refit of (matrix, gamma); returns rounded integers.

    ``lin`` is in 14-bit front-end units (the same domain ``ET.student_prefix``
    consumes).  ``target`` is display sRGB in [0, 1].
    """
    from scipy.optimize import least_squares

    d = np.asarray(lin, np.float64).reshape(-1, 3)
    t_all = np.asarray(target, np.float64).reshape(-1, 3)
    lum = t_all @ ET.MODEL_LUMA
    keep = np.flatnonzero((lum > 0.02) & (lum < 0.98))
    if keep.size < 1000:
        keep = np.arange(len(t_all))
    rng = np.random.default_rng(seed)
    idx = rng.choice(keep, size=min(sample, keep.size), replace=False)
    x, t = d[idx], t_all[idx]

    m0 = np.asarray(matrix_q10, np.float64).ravel()
    g0 = _gamma_curve(np.asarray(gamma96, np.float64) / GAMMA_LIMIT)
    n_matrix = 9 if fit_matrix else 0
    n_gamma = 96 if fit_gamma else 0
    if n_matrix + n_gamma == 0:
        raise ValueError("fit_matrix and fit_gamma are both off")
    if max_nfev is None:
        max_nfev = max(40 * (n_matrix + n_gamma + 1), 1000)

    def unpack(p):
        m = p[:n_matrix] if fit_matrix else m0
        g = _gamma_curve(p[n_matrix:n_matrix + n_gamma]) if fit_gamma else g0
        return m, g

    def resid(p):
        m, g = unpack(p)
        return (forward(x, m, g, coef8, grid, grid_model) - t).ravel()

    p0 = np.r_[m0 if fit_matrix else [], g0 if fit_gamma else []]
    lo = np.r_[np.full(n_matrix, -MATRIX_LIMIT), np.zeros(n_gamma)]
    hi = np.r_[np.full(n_matrix, MATRIX_LIMIT), np.ones(n_gamma)]
    before = float(np.sqrt(np.mean(resid(p0) ** 2)))
    res = least_squares(resid, p0, bounds=(lo, hi), method="trf",
                        diff_step=1e-5, max_nfev=max_nfev)
    m, g = unpack(res.x)
    m_int = np.clip(np.rint(m), -MATRIX_LIMIT, MATRIX_LIMIT).astype(np.int64)
    g_int = np.clip(np.rint(_gamma_curve(g) * GAMMA_LIMIT), 0, GAMMA_LIMIT).astype(np.int64)
    return dict(
        matrix_q10=m_int, gamma96=g_int,
        before=before, after=float(np.sqrt(np.mean(res.fun ** 2))),
        nfev=int(res.nfev), message=str(res.message),
        matrix_delta=[int(v) for v in (m_int - np.asarray(matrix_q10, np.int64))],
        gamma_max_abs=int(np.abs(g_int - np.asarray(gamma96, np.int64)).max()),
    )
