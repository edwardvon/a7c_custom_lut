"""coef8(t) polynomial helpers shared by the WB-pack and external-look trainers.

Both trainers express coef8 as a low-order polynomial in the 1-D WB coordinate
``t``.  ``fit_coef8_wb.py`` (in-camera WB packs) picks between coefficient-space
regression and the pixel-space joint fit implemented here.

The same helpers are the reserved extension point for external looks
(``fit_target.py``): a multi-WB external target would pool per-point
``cam`` / ``tgt3`` samples and call ``joint_poly`` once for all WB points
instead of fitting a single coef8.  Nothing on the external-look path calls
them yet; external looks stay single-WB until that requirement appears.
"""
from __future__ import annotations

import numpy as np

import edit_truth as ET


def design(t, deg):
    """Vandermonde row(s) ``[1, t, ..., t^deg]`` for a scalar or array of t."""
    t = np.atleast_1d(np.asarray(t, np.float64))
    return np.stack([t ** k for k in range(deg + 1)], 1)


def stage2_of(cam, mq10, g96):
    """camera-linear RGB in 0..1 -> frozen stage-2 output (matrix then gamma)."""
    return ET.apply_gamma96(ET.apply_matrix(cam, mq10), g96)


def joint_poly(pts, mq10, g96, deg, init, sample, seed=0):
    """Fit the polynomial's 8*(deg+1) coefficients directly on pooled pixels.

    The two-stage recipe fits coef8 at each WB point and then regresses those
    coefficients on ``t``; that minimises error in coefficient space, not in the
    pixels the camera actually sees.  Here every point contributes its own
    stage-2 input and stage-3 target, while the polynomial is shared, so the
    solve is a single least-squares over all WB points.
    """
    from scipy.optimize import least_squares
    rng = np.random.default_rng(seed)
    data = []
    for p in pts:
        s2, tgt = stage2_of(p["cam"], mq10, g96), p["tgt3"]
        if len(s2) > sample:
            idx = rng.choice(len(s2), size=sample, replace=False)
            s2, tgt = s2[idx], tgt[idx]
        data.append((design(p["t"], deg), s2, tgt))
    shape = (deg + 1, 8)

    def resid(flat):
        poly = flat.reshape(shape)
        parts = []
        for x, s2, tgt in data:
            c = (x @ poly).ravel()
            params = np.r_[c[:4] / 256.0, c[4:] / 128.0]
            parts.append((ET._chroma(s2, params, clip=False) - tgt).ravel())
        return np.concatenate(parts)

    # Coefficient slopes may be negative even when the gain at every observed
    # point is positive, so bound every entry uniformly in integer units.
    lo = np.full((deg + 1, 8), -512.0)
    hi = np.full((deg + 1, 8), 512.0)
    res = least_squares(resid, np.clip(np.asarray(init, np.float64), lo, hi).ravel(),
                        bounds=(lo.ravel(), hi.ravel()), method="trf", max_nfev=200)
    return res.x.reshape(shape), float(np.sqrt(np.mean(res.fun ** 2)))


def stage3_rms(p, poly, deg, mq10, g96):
    """Rounded-coefficient stage-3 error at one WB point (grid-free)."""
    coef = np.rint(design(p["t"], deg) @ np.asarray(poly)).ravel().astype(np.int64)
    s2 = stage2_of(p["cam"], mq10, g96)
    pred = ET.chroma_quantized(s2, coef)
    return float(np.sqrt(np.mean((pred - p["tgt3"]) ** 2)))
