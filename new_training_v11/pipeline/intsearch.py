"""Integer refinement of coef8 + the 405 grid (stage C).

The continuous fit rounds every lattice node on its own, so the rounding errors of
neighbouring nodes never cancel.  This module implements the M4 recipe adapted to the
A7C container:

1. measure the +-1 unit response of every deployable integer direction around the
   current parameters -- grid responses are analytic from the trilinear design, coef8
   responses are finite differences;
2. solve a signed MILP on the sampled pixels (L1 surrogate, integer step bounded by a
   trust region) for a joint update;
3. accept the step only when the real train metric improves, then refresh the
   linearization at the accepted point.

Only train pixels are used.  Nothing is written to the camera.
"""
from __future__ import annotations

import numpy as np
from scipy.optimize import Bounds, LinearConstraint, milp
from scipy.sparse import csr_matrix, hstack, identity, vstack

import edit_truth as ET
import grid405 as G

from . import metrics as M
from .fit import COEF_HI, COEF_LO

GRID_LO = -G._DEFAULT_LIMITS
GRID_HI = G._DEFAULT_LIMITS


def _expand_deriv(z: np.ndarray, grid_model: str) -> np.ndarray:
    """d expand_ycc(z) / dz for the companded chroma channels."""
    d = np.ones_like(z, dtype=np.float64)
    if grid_model == "nonlinear":
        d[:, 1:] = G.CHROMA_COMPAND_A * np.exp(G.CHROMA_COMPAND_K * np.abs(z[:, 1:]))
    return d


def _post(lin_s: np.ndarray, matrix_q10, gamma96, coef8, grid, grid_model):
    pre = ET.student_prefix(lin_s, matrix_q10, gamma96, coef8)
    return pre, G.apply_grid(pre, grid, grid_model)


def responses(lin: np.ndarray, matrix_q10, gamma96, coef8, grid, idx: np.ndarray,
              grid_model: str) -> tuple[np.ndarray, np.ndarray]:
    """Per-unit response of the final RGB to each integer parameter.

    Layout: ``[coef8 (8) | grid node 0 (c,r) ...]`` = 1223 columns.
    Grid columns use the exact trilinear design; coef8 columns use +-1 finite
    differences (central when both sides are inside the container).
    """
    lin_s = np.asarray(lin, np.float64)[idx]
    coef8 = np.asarray(coef8, np.int64)
    pre, post = _post(lin_s, matrix_q10, gamma96, coef8, grid, grid_model)
    n = len(lin_s)
    jac = np.zeros((n, 3, 8 + 405 * 3), dtype=np.float64)

    ycc = pre @ G.M_RGB2YCC.T
    z = G.compress_ycc(ycc) if grid_model == "nonlinear" else ycc
    design = G.build_grid_design(z, grid_model=grid_model).toarray() / 256.0
    deriv = _expand_deriv(z, grid_model)
    for c in range(3):
        factor = deriv[:, c][:, None] * G.M_YCC2RGB[:, c][None, :]
        jac[:, :, 8 + c::3] = design[:, None, :] * factor[:, :, None]

    for j in range(8):
        sides = []
        for sign in (-1, 1):
            moved = coef8.copy()
            moved[j] = min(max(moved[j] + sign, COEF_LO[j]), COEF_HI[j])
            step = int(moved[j] - coef8[j])
            if step != 0:
                sides.append((step, moved))
        weight = 0.5 if len(sides) == 2 else 1.0
        for step, moved in sides:
            _, post_j = _post(lin_s, matrix_q10, gamma96, moved, grid, grid_model)
            jac[:, :, j] += weight * (post_j - post) / step

    # the final RGB is clipped: a saturated channel has no local response
    jac *= ((post > 0.0) & (post < 1.0))[:, :, None]
    return jac, post


def _weights(target_s: np.ndarray) -> np.ndarray:
    w = G.balanced_weights(G.srgb_to_lab(G.to8(target_s))) ** 2
    return w / w.mean()


def milp_step(jac: np.ndarray, residual: np.ndarray, weights: np.ndarray,
              current: np.ndarray, lo: np.ndarray, hi: np.ndarray,
              radius: int, time_limit: float) -> tuple[np.ndarray, dict] | None:
    """Signed integer step minimising the L1 surrogate under a trust region."""
    n = residual.shape[0]
    rows = n * 3
    jk = jac.reshape(rows, -1)
    active = np.flatnonzero(np.abs(jk).max(axis=0) > 1e-12)
    if active.size == 0:
        return None

    dlo = np.maximum(lo[active] - current[active], -radius).astype(np.float64)
    dhi = np.minimum(hi[active] - current[active], radius).astype(np.float64)
    movable = dhi > dlo
    active, dlo, dhi = active[movable], dlo[movable], dhi[movable]
    if active.size == 0:
        return None

    a = jk[:, active]
    eye = identity(rows, format="csr", dtype=np.float64)
    a_ub = vstack([hstack([a, -eye], format="csr"),
                   hstack([-a, -eye], format="csr")], format="csr")
    b_ub = np.r_[-residual.ravel(), residual.ravel()]

    c = np.r_[np.zeros(active.size), np.repeat(weights, 3) / float(rows)]
    integrality = np.r_[np.ones(active.size, np.int64), np.zeros(rows, np.int64)]
    bounds = Bounds(np.r_[dlo, np.zeros(rows)], np.r_[dhi, np.full(rows, np.inf)])
    constraint = LinearConstraint(csr_matrix(a_ub), -np.inf, b_ub)

    res = milp(c, integrality=integrality, bounds=bounds, constraints=constraint,
               options={"time_limit": float(time_limit), "mip_rel_gap": 0.01,
                        "presolve": True, "disp": False})
    info = dict(status=int(res.status), message=str(res.message),
                objective=None if res.fun is None else float(res.fun),
                mip_gap=None if getattr(res, "mip_gap", None) is None else float(res.mip_gap),
                active=int(active.size))
    if res.x is None:
        return None
    step = np.zeros(len(current), dtype=np.int64)
    step[active] = np.rint(res.x[:active.size]).astype(np.int64)
    return step, info


def train_score(lin: np.ndarray, target: np.ndarray, train: np.ndarray, matrix_q10,
                gamma96, coef8, grid, grid_model: str) -> tuple[float, dict]:
    pre = ET.student_prefix(np.asarray(lin, np.float64)[train], matrix_q10, gamma96, coef8)
    pred8 = G.to8(G.apply_grid(pre, grid, grid_model))
    tgt = np.asarray(target, np.float64)[train]
    keep = M.luma_mask(tgt)
    d00 = M.delta_e00_from_lab(G.srgb_to_lab(pred8[keep]), G.srgb_to_lab(G.to8(tgt)[keep]))
    d76 = G.delta_e76(pred8[keep], G.to8(tgt)[keep])
    info = dict(de00_mean=float(d00.mean()), de00_p95=float(np.percentile(d00, 95)),
                de76_mean=float(d76.mean()))
    return float(d00.mean() + 0.12 * np.percentile(d00, 95)), info


def refine(lin: np.ndarray, target: np.ndarray, train: np.ndarray, matrix_q10,
           gamma96, coef8, grid, *, grid_model: str = G.DEFAULT_GRID_MODEL,
           samples: int = 512, rounds: int = 2, radius: int = 1,
           time_limit: float = 20.0, seed: int = 0) -> dict:
    """Joint integer refinement; returns the accepted coef8/grid and a step history."""
    coef8 = np.asarray(coef8, np.int64).copy()
    grid = np.asarray(grid, np.int64).copy()
    train = np.asarray(train)
    target = np.asarray(target, np.float64)
    rng = np.random.default_rng(seed)
    valid = train[M.luma_mask(target[train])]
    pool = valid if len(valid) else train
    size = int(min(samples, len(pool)))
    sel = rng.choice(pool, size=size, replace=False)

    score, current = train_score(lin, target, train, matrix_q10, gamma96, coef8, grid,
                                 grid_model)
    initial = dict(current)
    final = dict(current)
    history = []
    accepted = False
    r = int(radius)

    for rnd in range(rounds):
        jac, post = responses(lin, matrix_q10, gamma96, coef8, grid, sel, grid_model)
        residual = post - target[sel]
        weights = _weights(target[sel])
        step_out = milp_step(jac, residual, weights, np.r_[coef8, grid.ravel()],
                             np.r_[COEF_LO, GRID_LO.ravel()],
                             np.r_[COEF_HI, GRID_HI.ravel()], r, time_limit)
        if step_out is None:
            history.append(dict(round=rnd, status="no_active"))
            break
        step, entry = step_out
        if not np.any(step):
            history.append(dict(round=rnd, radius=r, **entry))
            break

        cand_coef8 = np.clip(coef8 + step[:8], COEF_LO, COEF_HI)
        cand_grid = np.clip(grid + step[8:].reshape(405, 3), GRID_LO, GRID_HI)
        cand_score, cand_info = train_score(lin, target, train, matrix_q10, gamma96,
                                            cand_coef8, cand_grid, grid_model)
        improved = bool(cand_score < score - 1e-6)
        entry.update(dict(round=rnd, radius=r, accepted=improved,
                          score_before=score, score_after=cand_score,
                          de00_before=current["de00_mean"],
                          de00_after=cand_info["de00_mean"],
                          de76_before=current["de76_mean"],
                          de76_after=cand_info["de76_mean"],
                          changed=int(np.count_nonzero(step)),
                          coef8_delta=step[:8].tolist(),
                          grid_changed=int(np.count_nonzero(step[8:]))))
        history.append(entry)
        if improved:
            coef8, grid = cand_coef8, cand_grid
            score, current = cand_score, dict(cand_info)
            final = dict(cand_info)
            accepted = True
        elif r > 1:
            r = 1
        else:
            break

    pre = ET.student_prefix(np.asarray(lin, np.float64), matrix_q10, gamma96, coef8)
    return dict(accepted=accepted, coef8=coef8, grid=grid, pre=pre, samples=size,
                before=initial, after=final, history=history)
