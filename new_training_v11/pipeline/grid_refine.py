"""ΔE00 refinement of the 405 grid (port of the legacy ``refine_grid_de00``).

The IRLS grid fit in :mod:`grid405` minimizes a *linear* residual in YCbCr with
ΔE76 only used as an IRLS weight and as the regularizer selector.  CIEDE2000 is
not a quadratic form in YCbCr, so a least-squares solution can leave a systematic
ΔE00 error on high-chroma pixels even when the linear residual is small.  This
step takes the integer grid produced by ``fit_grid_checked`` (+ the integer
search) and refines it against ΔE00 directly:

    min_g  mean_i w_i * ΔE00(srgb(post_i(g)), target_i)   s.t.  |g - g0| <= r

The Jacobian is analytic: trilinear design (constant, built on the *input*
lattice coordinates) -> YCbCr shift -> RGB -> L*a*b*, with the ΔE00 gradient
taken by 3-point central differences in L*a*b* space.  Clipped output channels
are dropped from the Jacobian so the optimum is not pushed into a clip wall.

Only train pixels are optimised; the result is accepted only when it improves
ΔE00 on dev (never on train alone), mirroring ``fit_grid_checked``.
"""
from __future__ import annotations

import numpy as np
from scipy.optimize import minimize

import grid405 as G
from .metrics import delta_e00_from_lab

_M_RGB2XYZ = np.array([[0.4124564, 0.3575761, 0.1804375],
                       [0.2126729, 0.7151522, 0.0721750],
                       [0.0193339, 0.1191920, 0.9503041]], dtype=np.float64)
_WHITE = np.array([0.95047, 1.0, 1.08883], dtype=np.float64)
_EPS = (6.0 / 29.0) ** 3
_LAB_F_W = np.array([[0.0, 116.0, 0.0],
                     [500.0, -500.0, 0.0],
                     [0.0, 200.0, -200.0]], dtype=np.float64)


def srgb_to_lab_jac(rgb01: np.ndarray):
    """``(lab, J)`` with ``J[i] = d lab_i / d rgb_i`` for display sRGB in 0..1."""
    c = np.clip(np.asarray(rgb01, np.float64), 0.0, 1.0)
    lo = c <= 0.04045
    lin = np.where(lo, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)
    dlin = np.where(lo, 1.0 / 12.92, 2.4 / 1.055 * ((c + 0.055) / 1.055) ** 1.4)

    xyz = (lin @ _M_RGB2XYZ.T) / _WHITE
    cbrt = np.cbrt(xyz)
    f = np.where(xyz > _EPS, cbrt, xyz / (3.0 * (6.0 / 29.0) ** 2) + 4.0 / 29.0)
    df = np.where(xyz > _EPS, 1.0 / (3.0 * np.maximum(cbrt ** 2, 1e-12)),
                  1.0 / (3.0 * (6.0 / 29.0) ** 2))

    b = _M_RGB2XYZ / _WHITE[:, None]
    tmp = b[None, :, :] * dlin[:, None, :]
    tmp = df[:, :, None] * tmp
    jac = np.einsum("lp,npc->nlc", _LAB_F_W, tmp, optimize=True)
    # A clipped channel cannot move, so drop that derivative column.
    free = (np.asarray(rgb01) > 0.0) & (np.asarray(rgb01) < 1.0)
    jac = jac * free[:, None, :]
    lab = np.stack((116.0 * f[:, 1] - 16.0,
                    500.0 * (f[:, 0] - f[:, 1]),
                    200.0 * (f[:, 1] - f[:, 2])), axis=1)
    return lab, jac


def _de00_and_grad(lab: np.ndarray, target_lab: np.ndarray, eps: float = 1e-3):
    """ΔE00 and its gradient in L*a*b* (central differences, one vectorised pass)."""
    d = delta_e00_from_lab(lab, target_lab)
    grad = np.empty_like(lab)
    for k in range(3):
        p = lab.copy()
        m = lab.copy()
        p[:, k] += eps
        m[:, k] -= eps
        grad[:, k] = (delta_e00_from_lab(p, target_lab)
                      - delta_e00_from_lab(m, target_lab)) / (2.0 * eps)
    return d, grad


def _metrics(post_rgb: np.ndarray, target_rgb: np.ndarray) -> dict:
    pred8, tgt8 = G.to8(post_rgb), G.to8(target_rgb)
    d00 = delta_e00_from_lab(G.srgb_to_lab(pred8), G.srgb_to_lab(tgt8))
    d76 = G.delta_e76(pred8, tgt8)
    return dict(de00_mean=float(d00.mean()), de00_p95=float(np.percentile(d00, 95)),
                de00_max=float(d00.max()), de76_mean=float(d76.mean()),
                de76_p95=float(np.percentile(d76, 95)))


def refine_grid_de00(pre: np.ndarray, target: np.ndarray, grid: np.ndarray,
                     train: np.ndarray, dev: np.ndarray, *,
                     grid_model: str = G.DEFAULT_GRID_MODEL,
                     limits: np.ndarray | None = None,
                     sample_weight: np.ndarray | None = None,
                     maxiter: int = 60, max_delta: float = 6.0,
                     smooth: float = 0.0, samples: int = 60000, power: float = 1.0,
                     mix: float = 0.0,
                     min_tune_gain: float = 1e-4, seed: int = 0) -> dict:
    """Refine ``grid`` (405x3 int) against ΔE00, selected on dev.

    ``max_delta`` keeps every node within that many units of the input grid so the
    coarse (banding-relevant) shape survives; ``smooth`` adds a Laplacian ridge on
    the *change*; ``samples`` caps the pixels used per objective evaluation.
    ``power`` > 1 switches the objective from the plain mean ΔE00 to a power mean,
    which pulls the tail (the replay gate is ``de00_max``) instead of only the bulk;
    ``mix`` blends that tail term into the mean (0 = mean only, 1 = tail only).
    """
    if grid_model != "linear":
        raise ValueError("refine_grid_de00 supports the linear lattice only")
    limits = G._DEFAULT_LIMITS if limits is None else np.asarray(limits, int)
    grid0 = np.asarray(grid, np.int64).reshape(405, 3)
    pre01 = np.asarray(pre, np.float64)
    tgt01 = np.asarray(target, np.float64)

    train = np.asarray(train, np.int64)
    if samples and len(train) > samples:
        rng = np.random.default_rng(seed)
        train = np.sort(rng.choice(train, int(samples), replace=False))
    a, b = pre01[train], tgt01[train]

    z = a @ G.M_RGB2YCC.T
    design = G.build_grid_design(z, grid_model="linear")
    target_lab = G.srgb_to_lab(G.to8(b))
    weight = G.balanced_weights(target_lab) ** 2
    if sample_weight is not None:
        weight = weight * np.asarray(sample_weight, np.float64)[train]
    weight = weight / weight.mean()

    lap = None
    if smooth > 0.0:
        lap_m = G.build_laplacian_405()
        lap = (lap_m.T @ lap_m).tocsr()

    lo = np.maximum(np.asarray(grid0, np.float64) - float(max_delta), -limits)
    hi = np.minimum(np.asarray(grid0, np.float64) + float(max_delta), limits)
    bounds = list(zip(lo.ravel(), hi.ravel()))
    x0 = np.clip(np.asarray(grid0, np.float64).ravel(), lo.ravel(), hi.ravel())

    def objective(x):
        g = x.reshape(405, 3)
        shifted = z + (design @ g) / 256.0
        rgb = np.clip(shifted @ G.M_YCC2RGB.T, 0.0, 1.0)
        lab, j_lab_rgb = srgb_to_lab_jac(rgb)
        de00, g_lab = _de00_and_grad(lab, target_lab)
        wsum = float(np.sum(weight))
        mean_loss = float(np.sum(weight * de00) / wsum)
        if power == 1.0 or mix <= 0.0:
            loss, coef = mean_loss, weight / wsum
        else:
            tail = float((np.sum(weight * de00 ** power) / wsum) ** (1.0 / power))
            loss = (1.0 - mix) * mean_loss + mix * tail
            coef = ((1.0 - mix) * weight / wsum
                    + mix * tail ** (1.0 - power) * weight
                    * np.maximum(de00, 0.0) ** (power - 1.0) / wsum)

        j_lab_ycc = np.einsum("npc,cm->npm", j_lab_rgb, G.M_YCC2RGB, optimize=True)
        g_ycc = np.einsum("np,npk->nk", g_lab, j_lab_ycc, optimize=True)
        grad = (design.T @ (coef[:, None] * g_ycc)) / 256.0
        if lap is not None:
            d = g - grid0
            loss += 0.5 * smooth * float(np.sum(d * (lap @ d)))
            grad = grad + smooth * (lap @ d)
        return loss, np.asarray(grad).ravel()

    res = minimize(objective, x0, jac=True, method="L-BFGS-B", bounds=bounds,
                   options=dict(maxiter=int(maxiter), maxfun=int(maxiter) * 3,
                                ftol=1e-10, gtol=1e-7))
    cand = np.clip(np.rint(res.x.reshape(405, 3)), -limits, limits).astype(np.int64)

    before = dict(train=_metrics(G.apply_grid(a, grid0), b),
                  dev=_metrics(G.apply_grid(pre01[dev], grid0), tgt01[dev]))
    after = dict(train=_metrics(G.apply_grid(a, cand), b),
                 dev=_metrics(G.apply_grid(pre01[dev], cand), tgt01[dev]))
    gain = before["dev"]["de00_mean"] - after["dev"]["de00_mean"]
    # The replay gate is per-patch ΔE00, so the pixel max is reported but not
    # gated: it is set by a handful of outliers and moves against the bulk.
    accepted = bool(gain > float(min_tune_gain)
                    and after["dev"]["de00_p95"] <= before["dev"]["de00_p95"] + 0.02)
    return dict(grid=cand if accepted else grid0, accepted=accepted,
                tune_gain=float(gain), nit=int(res.nit), message=str(res.message),
                power=float(power), mix=float(mix),
                moved=int(np.count_nonzero(cand - grid0)),
                before=before, after=after)
