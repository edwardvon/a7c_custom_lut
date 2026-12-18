"""Image-level metrics on display sRGB (0..1)."""
from __future__ import annotations

import numpy as np

import grid405 as G

_HIST_EDGES = (0.0, 0.5, 1.0, 2.0, 4.0, 8.0, np.inf)


def evaluate(pred01: np.ndarray, target01: np.ndarray, mask=None) -> dict:
    """ΔE00 / ΔE76 / RGB RMSE plus neutral, hue-track and skin subsets.

    ΔE00 is the primary metric (M4 reports ΔE00, not ΔE76); ΔE76 is kept for
    continuity with the older manifests.  The hue track is the mean absolute
    Lab hue shift on chromatic pixels, and the neutral block reports L*a*b*C*
    residuals on near-neutral targets, where casts are most visible.
    """
    pred = np.asarray(pred01, np.float64).reshape(-1, 3)
    target = np.asarray(target01, np.float64).reshape(-1, 3)
    if mask is not None:
        pred, target = pred[mask], target[mask]
    a8, b8 = G.to8(pred), G.to8(target)
    d76 = G.delta_e76(a8, b8)
    lab_pred, lab_target = G.srgb_to_lab(a8), G.srgb_to_lab(b8)
    d00 = delta_e00_from_lab(lab_pred, lab_target)
    hist76, _ = np.histogram(d76, bins=_HIST_EDGES)
    hist00, _ = np.histogram(d00, bins=_HIST_EDGES)
    out = dict(
        pixels=int(len(d76)),
        mae8=float(np.abs(a8 - b8).mean()),
        rmse=float(np.sqrt(np.mean((pred - target) ** 2))),
        de76_mean=float(d76.mean()),
        de76_p95=float(np.percentile(d76, 95)),
        de76_p99=float(np.percentile(d76, 99)),
        de76_max=float(d76.max()) if len(d76) else 0.0,
        de76_hist=[float(v) / max(1, len(d76)) for v in hist76],
        de00_mean=float(d00.mean()) if len(d00) else 0.0,
        de00_p95=float(np.percentile(d00, 95)) if len(d00) else 0.0,
        de00_p99=float(np.percentile(d00, 99)) if len(d00) else 0.0,
        de00_max=float(d00.max()) if len(d00) else 0.0,
        de00_hist=[float(v) / max(1, len(d00)) for v in hist00],
    )
    neut = neutral_dark_mask(b8)
    out["neutral_dark"] = _subset(d00, neut)
    out["skin"] = _subset(d00, skin_mask(b8))
    out["hue_track"] = hue_track(lab_pred, lab_target)
    out["neutral_lab"] = neutral_lab(lab_pred, lab_target)
    out["lab_shift"] = lab_shift(lab_pred, lab_target)
    out["sat_ratio"] = sat_ratio(lab_pred, lab_target)
    out["endpoints"] = endpoint_stats(pred, target)
    return out


def endpoint_stats(pred01: np.ndarray, target01: np.ndarray,
                   hi: float = 0.995, lo: float = 0.005) -> dict:
    """Highlight clip / shadow crush fractions on display sRGB 0..1.

    ``high_clip`` = share of pixels with any channel >= hi (blown to white);
    ``dark_crush`` = share of pixels with all channels <= lo (crushed to black).
    Reported for both prediction and target so the long-tail fidelity gap
    (docs/30-色彩与训练/31 §7 "端点削波是系统性缺口") is visible in every manifest.
    """
    p = np.asarray(pred01, np.float64).reshape(-1, 3)
    t = np.asarray(target01, np.float64).reshape(-1, 3)

    def one(x: np.ndarray) -> dict:
        if not len(x):
            return dict(high_clip=0.0, dark_crush=0.0)
        return dict(high_clip=float((x >= hi).any(axis=1).mean()),
                    dark_crush=float((x <= lo).all(axis=1).mean()))

    pp, tt = one(p), one(t)
    return dict(pred=pp, target=tt,
                high_clip_diff=pp["high_clip"] - tt["high_clip"],
                dark_crush_diff=pp["dark_crush"] - tt["dark_crush"])



def _subset(d: np.ndarray, mask: np.ndarray):
    if not mask.any():
        return dict(pixels=0, de00_mean=None, coverage=0.0)
    return dict(pixels=int(mask.sum()), de00_mean=float(d[mask].mean()),
                coverage=float(mask.mean()))


def delta_e00_from_lab(lab1: np.ndarray, lab2: np.ndarray) -> np.ndarray:
    """CIEDE2000 between two (N, 3) L*a*b* arrays (kL = kC = kH = 1)."""
    L1, a1, b1 = np.asarray(lab1, np.float64).T
    L2, a2, b2 = np.asarray(lab2, np.float64).T
    c1 = np.hypot(a1, b1)
    c2 = np.hypot(a2, b2)
    cbar = 0.5 * (c1 + c2)
    cbar7 = cbar ** 7
    g = 0.5 * (1.0 - np.sqrt(cbar7 / (cbar7 + 25.0 ** 7)))
    a1p, a2p = (1.0 + g) * a1, (1.0 + g) * a2
    c1p, c2p = np.hypot(a1p, b1), np.hypot(a2p, b2)

    def hue(a, b):
        return np.degrees(np.arctan2(b, a)) % 360.0

    h1p, h2p = hue(a1p, b1), hue(a2p, b2)
    d_l = L2 - L1
    d_c = c2p - c1p
    d_h = h2p - h1p
    d_h = np.where(d_h > 180.0, d_h - 360.0, np.where(d_h < -180.0, d_h + 360.0, d_h))
    zero = (c1p * c2p) == 0.0
    d_h = np.where(zero, 0.0, d_h)
    d_big_h = 2.0 * np.sqrt(c1p * c2p) * np.sin(np.radians(d_h) / 2.0)

    lbar = 0.5 * (L1 + L2)
    cbarp = 0.5 * (c1p + c2p)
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

    l_term = d_l / s_l
    c_term = d_c / s_c
    h_term = d_big_h / s_h
    return np.sqrt(l_term ** 2 + c_term ** 2 + h_term ** 2 + r_t * c_term * h_term)


def hue_track(pred_lab: np.ndarray, target_lab: np.ndarray,
              min_chroma: float = 10.0) -> dict:
    """Mean absolute Lab hue shift on pixels the target renders as chromatic."""
    lab = np.asarray(target_lab, np.float64)
    chroma = np.hypot(lab[:, 1], lab[:, 2])
    keep = chroma > min_chroma
    if not keep.any():
        return dict(pixels=0, mean_abs_deg=None, p95_abs_deg=None)
    hp = np.degrees(np.arctan2(np.asarray(pred_lab)[keep, 2], np.asarray(pred_lab)[keep, 1]))
    ht = np.degrees(np.arctan2(lab[keep, 2], lab[keep, 1]))
    delta = np.abs((hp - ht + 180.0) % 360.0 - 180.0)
    return dict(pixels=int(keep.sum()), mean_abs_deg=float(delta.mean()),
                p95_abs_deg=float(np.percentile(delta, 95)),
                max_abs_deg=float(delta.max()))


def neutral_lab(pred_lab: np.ndarray, target_lab: np.ndarray,
                chroma: float = 3.0) -> dict:
    """L*a*b*C* residuals on near-neutral targets."""
    lab_t = np.asarray(target_lab, np.float64)
    lab_p = np.asarray(pred_lab, np.float64)
    keep = np.hypot(lab_t[:, 1], lab_t[:, 2]) <= chroma
    if not keep.any():
        return dict(pixels=0, coverage=0.0, dL=None, da=None, db=None, dC=None)
    c_t = np.hypot(lab_t[keep, 1], lab_t[keep, 2])
    c_p = np.hypot(lab_p[keep, 1], lab_p[keep, 2])
    return dict(pixels=int(keep.sum()), coverage=float(keep.mean()),
                dL=float(np.abs(lab_p[keep, 0] - lab_t[keep, 0]).mean()),
                da=float(np.abs(lab_p[keep, 1] - lab_t[keep, 1]).mean()),
                db=float(np.abs(lab_p[keep, 2] - lab_t[keep, 2]).mean()),
                dC=float(np.abs(c_p - c_t).mean()))


def lab_shift(pred_lab: np.ndarray, target_lab: np.ndarray) -> dict:
    """Signed global Lab shift (pred - target), plus |dL| and dC for exposure checks.

    Complements ``neutral_lab``: this block is over every masked pixel, so it
    catches an overall brightness/cast drift even when neutrals are fine.
    """
    p = np.asarray(pred_lab, np.float64)
    t = np.asarray(target_lab, np.float64)
    if not len(p):
        return dict(pixels=0, dL=None, da=None, db=None, dC=None, abs_dL=None)
    c_p = np.hypot(p[:, 1], p[:, 2])
    c_t = np.hypot(t[:, 1], t[:, 2])
    d = p - t
    return dict(pixels=int(len(p)),
                dL=float(d[:, 0].mean()), abs_dL=float(np.abs(d[:, 0]).mean()),
                da=float(d[:, 1].mean()), db=float(d[:, 2].mean()),
                dC=float((c_p - c_t).mean()))


def sat_ratio(pred_lab: np.ndarray, target_lab: np.ndarray,
              min_chroma: float = 10.0) -> dict:
    """Chroma ratio pred/target on pixels the target renders as chromatic.

    1.0 = same saturation; 0.5 = candidate is half as saturated (the "0.54x"
    column in the external report).  Only chromatic targets are used so the
    ratio is not dominated by near-neutral pixels.
    """
    p = np.asarray(pred_lab, np.float64)
    t = np.asarray(target_lab, np.float64)
    c_p = np.hypot(p[:, 1], p[:, 2])
    c_t = np.hypot(t[:, 1], t[:, 2])
    keep = c_t > min_chroma
    if not keep.any():
        return dict(pixels=0, coverage=0.0, ratio=None, median=None)
    return dict(pixels=int(keep.sum()), coverage=float(keep.mean()),
                ratio=float(c_p[keep].mean() / c_t[keep].mean()),
                median=float(np.median(c_p[keep] / np.maximum(c_t[keep], 1e-6))))


def qualify(candidate: dict, baseline: dict, tol: float = 1e-4) -> dict:
    """Fixed-tolerance acceptance: no reported metric may regress by > ``tol``.

    Mirrors M4's per-round rule: the tolerance does not accumulate across rounds
    and each metric is compared against the same baseline.
    """
    checks = {}
    for key in ("de00_mean", "de00_p95", "de00_max", "rmse"):
        a, b = candidate.get(key), baseline.get(key)
        if a is None or b is None:
            continue
        checks[key] = dict(candidate=float(a), baseline=float(b),
                           passed=bool(float(a) <= float(b) + tol))
    checks["passed"] = all(v["passed"] for v in checks.values()) if checks else False
    return checks


def neutral_dark_mask(rgb8: np.ndarray, max_spread: float = 3.0,
                      max_y: float = 60.0) -> np.ndarray:
    """Near-neutral, dark pixels: where chroma casts are most visible."""
    spread = rgb8.max(axis=1) - rgb8.min(axis=1)
    y = rgb8 @ np.array([0.299, 0.587, 0.114])
    return (spread <= max_spread) & (y <= max_y)


def skin_mask(rgb8: np.ndarray) -> np.ndarray:
    """Coarse BT.601 YCbCr skin box, only for a directional check."""
    r, g, b = rgb8.T
    cb = 128.0 - 0.168736 * r - 0.331264 * g + 0.5 * b
    cr = 128.0 + 0.5 * r - 0.418688 * g - 0.081312 * b
    return (cb >= 77.0) & (cb <= 127.0) & (cr >= 133.0) & (cr <= 173.0)


def luma_mask(target01: np.ndarray, lo: float = 0.02, hi: float = 0.98) -> np.ndarray:
    target = np.asarray(target01, np.float64).reshape(-1, 3)
    return (target @ np.array([0.299, 0.587, 0.114]) > lo) & \
           (target @ np.array([0.299, 0.587, 0.114]) < hi)
