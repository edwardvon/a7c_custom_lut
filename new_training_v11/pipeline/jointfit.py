"""Joint ΔE00 polish of matrix + coef8 + gamma with the 405 grid frozen.

The staged fit (`basefit` -> `fit_coef8` -> `fit_grid_checked`) minimises RGB
least squares on each stage in turn.  On a full-gamut external target that lands
in a much worse local optimum than the legacy A7C trainer, which optimises the
three continuous stages *together* against balanced CIEDE2000 with soft
constraints.  This module is that joint step, restricted to the new pipeline's
camera-linear domain: ``lin14 / 16383 -> matrix -> 96-point gamma -> coef8 ->
frozen grid``.

Only the train pixels are used; the caller re-fits the grid afterwards.
"""
from __future__ import annotations

import numpy as np
from scipy.optimize import least_squares

import edit_truth as ET
import grid405 as G

# The 96-point gamma is optimised through 18 control knots (interpolated between).
CONTROL_KNOTS = np.array([0, 3, 7, 11, 15, 20, 25, 31, 36, 42, 48, 55, 62, 68,
                          74, 81, 88, 95])

_SRGB_M = np.array([[0.4124564, 0.3575761, 0.1804375],
                    [0.2126729, 0.7151522, 0.0721750],
                    [0.0193339, 0.1191920, 0.9503041]])
_D65 = np.array([0.95047, 1.0, 1.08883])


def lab01(rgb01: np.ndarray) -> np.ndarray:
    """Continuous CIEDE2000-ready Lab from display sRGB in [0, 1] (no 8-bit step)."""
    c = np.clip(np.asarray(rgb01, np.float64), 0.0, 1.0)
    c = np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)
    xyz = c @ _SRGB_M.T / _D65
    f = np.where(xyz > (6 / 29) ** 3, np.cbrt(xyz), xyz / (3 * (6 / 29) ** 2) + 4 / 29)
    return np.stack((116 * f[..., 1] - 16,
                     500 * (f[..., 0] - f[..., 1]),
                     200 * (f[..., 1] - f[..., 2])), -1)


def _delta_e00_parts(lab_a: np.ndarray, lab_b: np.ndarray):
    """CIEDE2000 (kL = kC = kH = 1) split into its L / C / H terms."""
    L1, a1, b1 = lab_a.T
    L2, a2, b2 = lab_b.T
    c1, c2 = np.hypot(a1, b1), np.hypot(a2, b2)
    cbar7 = (0.5 * (c1 + c2)) ** 7
    g = 0.5 * (1.0 - np.sqrt(cbar7 / (cbar7 + 25.0 ** 7)))
    a1p, a2p = (1.0 + g) * a1, (1.0 + g) * a2
    c1p, c2p = np.hypot(a1p, b1), np.hypot(a2p, b2)
    h1p = np.degrees(np.arctan2(b1, a1p)) % 360.0
    h2p = np.degrees(np.arctan2(b2, a2p)) % 360.0
    d_l, d_c = L2 - L1, c2p - c1p
    d_h = h2p - h1p
    d_h = np.where(d_h > 180.0, d_h - 360.0, np.where(d_h < -180.0, d_h + 360.0, d_h))
    zero = (c1p * c2p) == 0.0
    d_h = np.where(zero, 0.0, d_h)
    d_big_h = 2.0 * np.sqrt(c1p * c2p) * np.sin(np.radians(d_h) / 2.0)
    lbar, cbarp = 0.5 * (L1 + L2), 0.5 * (c1p + c2p)
    hbar = h1p + h2p
    wrap = np.abs(h1p - h2p) > 180.0
    hbar = np.where(wrap, np.where(hbar < 360.0, (hbar + 360.0) / 2.0, (hbar - 360.0) / 2.0),
                    hbar / 2.0)
    hbar = np.where(zero, h1p + h2p, hbar)
    t = (1.0 - 0.17 * np.cos(np.radians(hbar - 30.0))
         + 0.24 * np.cos(np.radians(2.0 * hbar))
         + 0.32 * np.cos(np.radians(3.0 * hbar + 6.0))
         - 0.20 * np.cos(np.radians(4.0 * hbar - 63.0)))
    d_theta = 30.0 * np.exp(-(((hbar - 275.0) / 25.0) ** 2))
    cbarp7 = cbarp ** 7
    r_c = 2.0 * np.sqrt(cbarp7 / (cbarp7 + 25.0 ** 7))
    s_l = 1.0 + 0.015 * (lbar - 50.0) ** 2 / np.sqrt(20.0 + (lbar - 50.0) ** 2)
    s_c = 1.0 + 0.045 * cbarp
    s_h = 1.0 + 0.015 * cbarp * t
    r_t = -np.sin(np.radians(2.0 * d_theta)) * r_c
    l_term, c_term, h_term = d_l / s_l, d_c / s_c, d_big_h / s_h
    return l_term, c_term, h_term, r_t


def _delta_e00(lab_a: np.ndarray, lab_b: np.ndarray,
               comp_weight=None) -> np.ndarray:
    """CIEDE2000, optionally with per-component weights (wL, wC, wH)."""
    l_term, c_term, h_term, r_t = _delta_e00_parts(lab_a, lab_b)
    if comp_weight is None:
        return np.sqrt(l_term ** 2 + c_term ** 2 + h_term ** 2 + r_t * c_term * h_term)
    w_l, w_c, w_h = (float(v) for v in comp_weight)
    return np.sqrt(w_l * l_term ** 2 + w_c * c_term ** 2 + w_h * h_term ** 2
                   + r_t * np.sqrt(w_c * w_h) * c_term * h_term)


def polish_joint(lin, target, train, matrix_q10, gamma96, coef8, grid, *,
                 grid_model: str = "nonlinear", sample: int = 3000,
                 max_nfev: int = 180, seed: int = 0, sample_weight=None,
                 fit_matrix: bool = True, fit_coef: bool = True, fit_gamma: bool = True,
                 coef_bounds=None,
                 matrix_prior=None, row_band=None, coef_prior=None,
                 coef_weight=(8.0, 5.0), f_scale: float = 2.5,
                 comp_weight=None, matrix_weight: float = 7.0,
                 neutral_floor=None):
    """Refine matrix, coef8 and gamma jointly against weighted ΔE00.

    ``grid`` is held fixed (applied after coef8); the caller re-fits it on the
    returned stages.  Returns ``(matrix_q10, coef8, gamma96, info)``.

    Experiment switches (all default to the production behaviour):
      ``fit_matrix=False``  keep stage 1 fixed at ``matrix_q10`` and refine only
                            gamma + coef8 (the "matrix near stock" test);
      ``fit_coef=False``    hold coef8 at ``coef8`` (fine-tune stage removed);
      ``coef_bounds``       ``(lo, hi)`` 8-vectors (raw coef8 units) hard-clipping
                            the four shears / four gains;
      ``matrix_prior``      soft prior pulled toward this q10 matrix instead of
                            identity (used when the matrix is still fitted);
      ``coef_prior``        ``(shear4, gain4)`` anchor for the coef8 soft prior in
                            normalised units (shear/256, gain/128).  The default
                            ``None`` anchors shear 0 and gain 1.0;
      ``coef_weight``       ``(shear_w, gain_w)`` soft prior strengths, or ``None``
                            to drop both terms (matrix/gamma still constrained);
      ``f_scale``           soft-L1 scale for the whole residual vector.
    """
    cam_all = np.asarray(lin, np.float64) / ET.FULL14
    tgt_all = np.asarray(target, np.float64)
    train = np.asarray(train, np.int64)
    extra = None if sample_weight is None else np.asarray(sample_weight, np.float64)
    if len(train) > sample:
        rng = np.random.default_rng(seed)
        if extra is None:
            train = rng.choice(train, sample, replace=False)
        else:
            p = extra[train]
            train = rng.choice(train, sample, replace=False, p=p / p.sum())
    cam, tgt = cam_all[train], tgt_all[train]

    tgt_lab = lab01(tgt)
    weight = G.balanced_weights(G.srgb_to_lab(G.to8(tgt)))
    if extra is not None:
        weight = weight * extra[train]
    lum_mask = tgt @ np.array([0.299, 0.587, 0.114]) > 0.002
    weight = weight * lum_mask
    if neutral_floor is not None:
        # P2: keep neutral targets from being de-emphasised by inverse density.
        lab8 = G.srgb_to_lab(G.to8(tgt))
        neutral = np.hypot(lab8[:, 1], lab8[:, 2]) < 7.0
        weight = np.where(neutral, np.maximum(weight, float(neutral_floor)), weight)

    axis = ET.gamma_axis()
    axis_full = np.r_[0.0, axis]
    knots0 = np.asarray(gamma96, np.float64)[CONTROL_KNOTS] / 1023.0
    mat0 = np.asarray(matrix_q10, np.float64).reshape(3, 3) / 1024.0
    c = np.asarray(coef8, np.float64)
    n_mat = 9 if fit_matrix else 0
    n_coef = 8 if fit_coef else 0
    n_gamma = len(CONTROL_KNOTS) if fit_gamma else 0
    base = n_mat + n_coef
    init = np.r_[mat0.ravel() if fit_matrix else [],
                 c[:4] / 256.0 if fit_coef else [],
                 c[4:] / 128.0 if fit_coef else [],
                 np.clip(knots0, 1e-5, 0.99999) if fit_gamma else []]

    eye = np.eye(3)
    if coef_bounds is None:
        c_lo, c_hi = np.full(8, -256.0), np.full(8, 255.0)
    else:
        c_lo, c_hi = np.asarray(coef_bounds[0], np.float64), \
            np.asarray(coef_bounds[1], np.float64)
    coef_lo = np.r_[c_lo[:4] / 256.0, c_lo[4:] / 128.0][:n_coef]
    coef_hi = np.r_[c_hi[:4] / 256.0, c_hi[4:] / 128.0][:n_coef]
    bound_lo = np.r_[np.full(n_mat, -1.35), coef_lo, np.zeros(n_gamma)]
    bound_hi = np.r_[np.full(n_mat, 2.35), coef_hi, np.ones(n_gamma)]
    init = np.clip(init, bound_lo, bound_hi)

    def unpack(x):
        mat = x[:9].reshape(3, 3) if fit_matrix else mat0
        if fit_coef:
            shear, gains = x[n_mat:n_mat + 4], x[n_mat + 4:n_mat + 8]
        else:
            shear, gains = c[:4] / 256.0, c[4:] / 128.0
        if fit_gamma:
            curve = np.interp(axis, axis[CONTROL_KNOTS],
                              np.maximum.accumulate(x[base:]))
        else:
            curve = np.interp(axis, axis[CONTROL_KNOTS], knots0)
        return mat, shear, gains, curve

    def forward(x):
        mat, shear, gains, curve = unpack(x)
        lin_f = cam @ mat.T
        rgb = np.sign(lin_f) * np.interp(np.abs(lin_f), axis_full, np.r_[0.0, curve])
        pred = ET._chroma(rgb, np.r_[shear, gains], clip=False)
        return rgb, G.apply_grid(pred, grid, grid_model)

    def objective(x):
        mat, shear, gains, _ = unpack(x)
        rgb, pred = forward(x)
        color = _delta_e00(lab01(pred), tgt_lab, comp_weight) * weight
        stock = np.asarray(gamma96, np.float64)[CONTROL_KNOTS] / 1023.0
        prior = eye if matrix_prior is None else (
            np.asarray(matrix_prior, np.float64).reshape(3, 3) / 1024.0)
        if not fit_matrix:
            mat_soft = np.zeros(0)
        else:
            rs = mat.sum(axis=1)
            if row_band is None:
                band = np.array([9.0 * (rs.mean() - 1.0)])
            else:
                band = 40.0 * (np.minimum(rs - row_band[0] / 1024.0, 0.0)
                               + np.maximum(rs - row_band[1] / 1024.0, 0.0))
            mat_soft = np.r_[float(matrix_weight) * (mat - prior).ravel(), band]
        if coef_weight is None:
            coef_soft = np.zeros(0)
        else:
            shear_ref, gain_ref = ((np.zeros(4), np.ones(4)) if coef_prior is None
                                   else (np.asarray(coef_prior[0], np.float64),
                                         np.asarray(coef_prior[1], np.float64)))
            coef_soft = np.r_[float(coef_weight[0]) * (shear - shear_ref),
                              float(coef_weight[1]) * (gains - gain_ref)]
        if fit_gamma:
            knots = x[base:]
            slope = np.diff(knots) / np.maximum(np.diff(stock), 0.035)
            gamma_soft = np.r_[110.0 * np.minimum(np.diff(knots), 0.0),
                               2.5 * np.diff(slope),
                               5.0 * (knots[-3:] - np.array([0.98, 1.0, 1.0]))]
        else:
            gamma_soft = np.zeros(0)
        soft = np.r_[
            mat_soft,
            coef_soft,
            gamma_soft,
            750.0 * np.minimum(rgb @ ET.MODEL_LUMA - 0.002, 0.0),
        ]
        return np.r_[color, soft]

    res = least_squares(objective, init, bounds=(bound_lo, bound_hi), loss="soft_l1",
                        f_scale=f_scale, max_nfev=max_nfev, ftol=1e-4)
    mat, shear, gains, curve = unpack(res.x)
    matrix_new = np.clip(np.rint(mat.ravel() * 1024.0), -4096, 4096).astype(np.int64)
    coef_new = np.r_[np.clip(np.rint(shear * 256.0), -256, 255),
                     np.clip(np.rint(gains * 128.0), 0, 255)].astype(np.int64)
    coef_new = np.clip(coef_new, np.rint(c_lo), np.rint(c_hi)).astype(np.int64)
    if fit_gamma:
        curve96 = np.interp(axis, axis[CONTROL_KNOTS],
                            np.maximum.accumulate(res.x[base:]))
        gamma_new = np.maximum.accumulate(
            np.clip(np.rint(curve96 * 1023.0), 0, 1023).astype(np.int64))
    else:
        gamma_new = np.asarray(gamma96, np.int64).copy()

    # 诊断口径与优化目标一致：同批 train 像素、同一 camera-linear 域（cam 已是
    # lin/FULL14），before/after 都经同一冻结网格。旧写法把已归一化的 cam 再交给
    # ET.student_prefix（内部再 /FULL14）导致 ΔE 虚高 20 倍，且 before 不含网格、
    # after 含网格，两者不可比（docs/30-色彩与训练/31 E2）。
    def _diag_chain(mat_q10, gam96, coef_arr):
        mat = np.asarray(mat_q10, np.float64).reshape(3, 3) / 1024.0
        lin_f = cam @ mat.T
        curve = np.r_[0.0, np.asarray(gam96, np.float64) / 1023.0]
        rgb = np.sign(lin_f) * np.interp(np.abs(lin_f), axis_full, curve)
        cc = np.asarray(coef_arr, np.float64)
        pred = ET._chroma(rgb, np.r_[cc[:4] / 256.0, cc[4:] / 128.0], clip=False)
        return G.apply_grid(pred, grid, grid_model)

    before = _delta_e00(lab01(_diag_chain(matrix_q10, gamma96, coef8)), tgt_lab)
    after = _delta_e00(lab01(_diag_chain(matrix_new, gamma_new, coef_new)), tgt_lab)
    info = dict(nfev=int(res.nfev), status=int(res.status), message=res.message,
                de00_before=float(before.mean()), de00_after=float(after.mean()),
                matrix_delta=int(np.abs(matrix_new - np.asarray(matrix_q10)).max()),
                gamma_max_abs=int(np.abs(gamma_new - np.asarray(gamma96)).max()))
    return matrix_new, coef_new, gamma_new, info
