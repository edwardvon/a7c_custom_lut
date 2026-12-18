#!/usr/bin/env python3
"""405-node (5x9x9) residual grid math and teacher fitting for the A7C model.

Self-contained copy of the lattice math in ``training/pipeline_model_a7c.py``: the old
package imports ``a7c_grid_forward`` (not checked in), and ``new_training`` is meant to stay
independent of it.  The constants and formulas are identical:

    RGB <-> full-range BT.601 YCbCr (firmware integer weights 306/601/117), 5x9x9
    trilinear lattice with 8-corner weights, residual added in YCbCr with a /256 scale.

The default ``nonlinear`` lattice (chroma companding) was validated on the A7C
by the saturated-input grid probes (2026-12-15, docs/30-色彩与训练/14 §6.13): local gain
g = dC_out/d rises with input |chroma| on both Cb/Cr axes, and the exact
finite-difference prediction with the constants below matches all valid probe
rows (MAE 0.014-0.024, R2 0.90-0.99) while fixed scaling fails (MAE 0.060-0.157).
The 405 grid works on full-range 8-bit BT.601 YUV codes *after* the gamma stage,
Y = Y/255 with 5 nodes 0/.25/.5/.75/1, chroma 9 nodes 0,32,...,255 with neutral
128, each word step adding 1/256 of the normalised signal, with chroma
compressed before the lattice and expanded after it.  ``linear`` (no chroma
companding, the 2026-12-06 probe-based guess) is kept for legacy comparison.

The fit targets the Edit legacy chain's *full* output on the same pixels the model sees
(``front_end_sony`` with DRO off): IRLS with 3D smoothness and a ridge term, integer grid.

Grid value limits follow the old pipeline (dark nodes and the neutral node are tighter):
    [40, 45, 45] everywhere, [20, 23, 23] for the first 81 (Y=0) nodes,
    [9, 12, 12] for node 40 (the Y=0, Cb=Cr=0 neutral node).
"""
from __future__ import annotations

import numpy as np
from scipy.sparse import csr_matrix

FULL14 = 16383.0

# Full-range BT.601 RGB <-> YCbCr (Y in [0, 1], Cb/Cr in [-0.5, 0.5]).
# 0.299/0.587/0.114 == the firmware's integer weights 306/601/117 / 1024.
M_RGB2YCC = np.array([
    [0.299, 0.587, 0.114],
    [-0.168736, -0.331264, 0.500000],
    [0.500000, -0.418688, -0.081312],
], dtype=np.float64)
M_YCC2RGB = np.linalg.inv(M_RGB2YCC)

# Device-validated domain (2026-12-15, docs/30-色彩与训练/14 §6.13): saturated-input probes
# confirm chroma companding on the A7C; see the module docstring.
DEFAULT_GRID_MODEL = "nonlinear"
CHROMA_COMPAND_A = np.array([0.2601, 0.2539], dtype=np.float64)
CHROMA_COMPAND_K = np.array([2.7235, 2.7382], dtype=np.float64)
CHROMA_COMPAND_SCALE = 0.5 / (np.log1p(CHROMA_COMPAND_K / CHROMA_COMPAND_A * 0.5) / CHROMA_COMPAND_K)

_DEFAULT_LIMITS = np.tile([40, 45, 45], (405, 1))
_DEFAULT_LIMITS[:81] = [20, 23, 23]
_DEFAULT_LIMITS[40] = [9, 12, 12]


# --------------------------------------------------------------------------- 8-bit metrics

def to8(norm: np.ndarray) -> np.ndarray:
    """Model-domain [0, 1] (1.0 == 14-bit 16383) to the 0..255 scale used for MAE."""
    return np.clip(np.asarray(norm, np.float64) * (FULL14 / 64.0), 0.0, 255.0)


def srgb_to_lab(rgb8: np.ndarray) -> np.ndarray:
    c = np.asarray(rgb8, np.float64) / 255.0
    c = np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)
    m = np.array([[0.4124564, 0.3575761, 0.1804375],
                  [0.2126729, 0.7151522, 0.0721750],
                  [0.0193339, 0.1191920, 0.9503041]])
    xyz = c @ m.T / np.array([0.95047, 1.0, 1.08883])
    f = np.where(xyz > (6 / 29) ** 3, np.cbrt(xyz), xyz / (3 * (6 / 29) ** 2) + 4 / 29)
    return np.stack((116 * f[..., 1] - 16,
                     500 * (f[..., 0] - f[..., 1]),
                     200 * (f[..., 1] - f[..., 2])), -1)


def delta_e76(a8: np.ndarray, b8: np.ndarray) -> np.ndarray:
    return np.linalg.norm(srgb_to_lab(a8) - srgb_to_lab(b8), axis=-1)


def balanced_weights(lab: np.ndarray) -> np.ndarray:
    """Inverse-density weighting over lightness x hue buckets so neutrals don't dominate."""
    light, a, b = lab.T
    chroma = np.hypot(a, b)
    hue = np.floor((np.arctan2(b, a) + np.pi) * 8.0 / (2.0 * np.pi)).astype(int) % 8
    key = np.minimum(np.maximum(light.astype(int), 0) // 12, 8) * 9 + np.where(chroma < 7.0, 0, hue + 1)
    w = np.bincount(key)[key] ** -0.22
    return np.clip(w / np.sqrt(np.mean(w ** 2)), 0.4, 3.0)


# --------------------------------------------------------------------------- grid math

def _validate_grid_model(grid_model: str) -> str:
    if grid_model not in ("nonlinear", "linear"):
        raise ValueError(f"unsupported grid_model {grid_model!r}; expected 'nonlinear' or 'linear'")
    return grid_model


def compress_ycc(ycc: np.ndarray) -> np.ndarray:
    out = np.asarray(ycc, dtype=np.float64).copy()
    chroma = out[:, 1:]
    out[:, 1:] = np.sign(chroma) * np.log1p(
        CHROMA_COMPAND_K / CHROMA_COMPAND_A * np.abs(chroma)) / CHROMA_COMPAND_K
    return out


def expand_ycc(z: np.ndarray) -> np.ndarray:
    out = np.asarray(z, dtype=np.float64).copy()
    chroma = out[:, 1:]
    out[:, 1:] = np.sign(chroma) * CHROMA_COMPAND_A / CHROMA_COMPAND_K * np.expm1(
        CHROMA_COMPAND_K * np.abs(chroma))
    return out


def _grid_lattice_coords(z: np.ndarray, grid_model: str) -> np.ndarray:
    if grid_model == "nonlinear":
        coords = np.asarray(z, dtype=np.float64).copy()
        coords[:, 1:] *= CHROMA_COMPAND_SCALE
        return coords
    return np.asarray(z, dtype=np.float64)


def build_trilinear_matrix(ycc: np.ndarray) -> csr_matrix:
    """Sparse (N, 405) trilinear design on the 5(Y) x 9(Cb) x 9(Cr) lattice."""
    n = ycc.shape[0]
    u = np.clip(ycc[:, 0], 0.0, 1.0) * 4.0
    v = np.clip(ycc[:, 1] + 0.5, 0.0, 1.0) * 8.0
    w = np.clip(ycc[:, 2] + 0.5, 0.0, 1.0) * 8.0
    i0 = np.minimum(np.floor(u).astype(int), 3)
    j0 = np.minimum(np.floor(v).astype(int), 7)
    k0 = np.minimum(np.floor(w).astype(int), 7)
    du, dv, dw = u - i0, v - j0, w - k0

    rows = np.repeat(np.arange(n), 8)
    cols = np.empty((n, 8), dtype=int)
    vals = np.empty((n, 8), dtype=np.float64)
    idx = 0
    for a, wa in ((0, 1.0 - du), (1, du)):
        for b, wb in ((0, 1.0 - dv), (1, dv)):
            for c, wc in ((0, 1.0 - dw), (1, dw)):
                cols[:, idx] = (i0 + a) * 81 + (j0 + b) * 9 + (k0 + c)
                vals[:, idx] = wa * wb * wc
                idx += 1
    return csr_matrix((vals.ravel(), (rows, cols.ravel())), shape=(n, 405))


def build_grid_design(z: np.ndarray, grid_model: str = DEFAULT_GRID_MODEL) -> csr_matrix:
    _validate_grid_model(grid_model)
    return build_trilinear_matrix(_grid_lattice_coords(z, grid_model))


def build_laplacian_405() -> csr_matrix:
    """First-order 3D neighbor-difference regularizer on the 5x9x9 lattice."""
    r_list, c_list, v_list = [], [], []
    row = 0
    for i in range(5):
        for j in range(9):
            for k in range(9):
                p = i * 81 + j * 9 + k
                for di, dj, dk in ((1, 0, 0), (0, 1, 0), (0, 0, 1)):
                    ni, nj, nk = i + di, j + dj, k + dk
                    if ni < 5 and nj < 9 and nk < 9:
                        q = ni * 81 + nj * 9 + nk
                        r_list.extend([row, row])
                        c_list.extend([p, q])
                        v_list.extend([1.0, -1.0])
                        row += 1
    return csr_matrix((v_list, (r_list, c_list)), shape=(row, 405))


def apply_grid(rgb: np.ndarray, grid_405x3: np.ndarray,
               grid_model: str = DEFAULT_GRID_MODEL) -> np.ndarray:
    """Apply a 405x3 residual grid to RGB in [0, 1]; output clipped to [0, 1]."""
    _validate_grid_model(grid_model)
    ycc = np.asarray(rgb, np.float64) @ M_RGB2YCC.T
    z = compress_ycc(ycc) if grid_model == "nonlinear" else ycc
    delta = (build_grid_design(z, grid_model=grid_model)
             @ np.asarray(grid_405x3, np.float64)) / 256.0
    shifted = z + delta
    out_ycc = expand_ycc(shifted) if grid_model == "nonlinear" else shifted
    return np.clip(out_ycc @ M_YCC2RGB.T, 0.0, 1.0)


def _apply_from_design(z: np.ndarray, design: csr_matrix, grid_405x3: np.ndarray,
                       grid_model: str) -> np.ndarray:
    """Same math as ``apply_grid`` but reusing a prebuilt design matrix."""
    shifted = z + (design @ np.asarray(grid_405x3, np.float64)) / 256.0
    out_ycc = expand_ycc(shifted) if grid_model == "nonlinear" else shifted
    return np.clip(out_ycc @ M_YCC2RGB.T, 0.0, 1.0)


# --------------------------------------------------------------------------- fitting

def fit_grid(pre_rgb: np.ndarray, target_rgb: np.ndarray, train: np.ndarray, tune: np.ndarray,
             *, grid_model: str = DEFAULT_GRID_MODEL, lams=(0.12, 0.22, 0.34, 0.49),
             rounds: int = 3, limits: np.ndarray | None = None,
             sample_weight: np.ndarray | None = None,
             deadband: int = 0, neutral_anchor: float = 0.0,
             metric_fn=None) -> tuple[float, np.ndarray]:
    """Fit the 405x3 integer grid that maps ``pre_rgb`` to ``target_rgb``.

    ``train``/``tune`` index rows of the two arrays.  For each smoothness ``lam`` the weight
    is the balanced inverse-density weight times an IRLS robust term (3/max(ΔE, eps)); the
    best ``lam`` is chosen by the tune score ``mean(ΔE) + 0.12 * p95``.  ``metric_fn``
    defaults to ΔE76 for backward compatibility; the pipeline passes ΔE00 so lam selection
    matches acceptance (docs/30-色彩与训练/31 E9/F8).

    ``neutral_anchor`` > 0 adds a ridge pulling the five neutral-axis nodes
    (Cb = Cr = 0) toward a zero residual, i.e. identity on the grey axis.

    Returns ``(best_lam, grid)`` with ``grid`` an int array of shape (405, 3).
    """
    _validate_grid_model(grid_model)
    limits = _DEFAULT_LIMITS if limits is None else np.asarray(limits, int)
    a, b = np.asarray(pre_rgb, np.float64)[train], np.asarray(target_rgb, np.float64)[train]

    a_ycc = a @ M_RGB2YCC.T
    b_ycc = b @ M_RGB2YCC.T
    if grid_model == "nonlinear":
        z_a, z_b = compress_ycc(a_ycc), compress_ycc(b_ycc)
    else:
        z_a, z_b = a_ycc, b_ycc

    design = build_grid_design(z_a, grid_model=grid_model)
    smooth_gram = (build_laplacian_405().T @ build_laplacian_405()).toarray()
    delta = (z_b - z_a) * 256.0
    target_lab = srgb_to_lab(to8(b))
    base_weight = balanced_weights(target_lab)
    extra = (np.ones(len(a)) if sample_weight is None
             else np.asarray(sample_weight, np.float64)[train])

    ridge = np.full(405, 0.16)
    ridge[:81] = 0.32
    ridge[40] = 1.7
    if neutral_anchor:
        # The 5 neutral-axis nodes are indices 40, 121, 202, 283, 364.
        ridge[40::81] = float(neutral_anchor)

    pre_tune = np.asarray(pre_rgb, np.float64)[tune]
    if grid_model == "nonlinear":
        z_tune = compress_ycc(pre_tune @ M_RGB2YCC.T)
    else:
        z_tune = pre_tune @ M_RGB2YCC.T
    design_tune = build_grid_design(z_tune, grid_model=grid_model)
    target_tune = np.asarray(target_rgb, np.float64)[tune]

    metric = metric_fn or delta_e76
    best = None
    for lam in lams:
        robust = np.ones(len(a))
        for _ in range(rounds):
            weights = (base_weight ** 2) * robust * extra
            lhs = (design.T @ design.multiply(weights[:, None])).toarray()
            lhs += (lam ** 2) * smooth_gram + np.diag(ridge ** 2)
            rhs = design.T @ (delta * weights[:, None])
            grid = np.clip(np.rint(np.linalg.solve(lhs, rhs)), -limits, limits).astype(int)
            if deadband:
                # Snap negligible residuals to exactly 0 so the stored grid stays sparse.
                grid = np.where(np.abs(grid) <= deadband, 0, grid)

            d = metric(to8(_apply_from_design(z_a, design, grid, grid_model)), to8(b))
            robust = np.minimum(1.0, 3.0 / np.maximum(d, 1e-6))

        d_tune = metric(to8(_apply_from_design(z_tune, design_tune, grid, grid_model)),
                        to8(target_tune))
        score = float(d_tune.mean() + 0.12 * np.percentile(d_tune, 95))
        if best is None or score < best[0]:
            best = (score, float(lam), grid)
    return best[1], best[2]
