"""A7C 4-stage forward colour pipeline (Matrix -> 96-pt Gamma -> 8-term Chroma -> 5x9x9 Grid).

Ported from the ZV-E10 blueprint (ZV-E10-Custom-LUT/training/pipeline_model.py).
Everything that A7C shares with the blueprint is kept byte-for-byte; only the
A7C-specific inputs differ:
  * the 405-node permutation/axis tables come from a7c_grid_forward.py;
  * default chroma luma weights are the A7C static values [19.25, 37.5, 7.25]
    (av-cam 8xint16 @0x9268D0, first three, /4);
  * the default calibration JSON is training/data/reference_calibration_a7c.json.

The 96-point Gamma axis is unchanged: A7C's look module builds its axis from
FL_SEG=(2,2,4,3,4,4,3,4,3) through the segment order {0,1,3,2,5,4,7,6,8}, which
evaluates to exactly the blueprint's DEFAULT_GAMMA_AXIS (2,2,3,4,4,4,4,3,3).
"""
from __future__ import annotations

import json
import struct
from pathlib import Path

import numpy as np
from scipy.ndimage import map_coordinates
from scipy.sparse import csr_matrix

import a7c_grid_forward as G

DATA_DIR = Path(__file__).resolve().parent / "data"

# Standard 96-point 10-bit Gamma curve (matches src/fl4_kmod/stub_fl4.c).
STOCK_GAMMA = np.array([
    15, 30, 47, 63, 80, 97, 113, 129, 145, 160, 174, 188,
    201, 214, 226, 239, 250, 262, 273, 285, 296, 307, 318, 329,
    340, 351, 361, 372, 383, 393, 403, 413, 431, 448, 464, 479,
    493, 506, 518, 531, 542, 554, 565, 577, 588, 599, 609, 620,
    640, 658, 675, 691, 706, 720, 734, 746, 758, 769, 779, 788,
    797, 806, 814, 821, 850, 877, 898, 914, 929, 942, 953, 961,
    972, 982, 989, 996, 1003, 1009, 1016, 1023, 1023, 1023, 1023, 1023,
    1023, 1023, 1023, 1023, 1023, 1023, 1023, 1023, 1023, 1023, 1023, 1023,
], dtype=np.int32)

DEFAULT_EXPONENTS = (2, 2, 3, 4, 4, 4, 4, 3, 3)
DEFAULT_LUMA = np.array([19.25, 37.5, 7.25], dtype=np.float64)

# Exact BT.601 identity for Sony's (R-G, B-G) chroma stage:
# Cr = 0.5*(R-G) - 0.081312*(B-G) => shear=-0.162624 (~ -42/256), gain=0.5 (64/128)
# Cb = 0.5*(B-G) - 0.168736*(R-G) => shear=-0.337472 (~ -86/256), gain=0.5 (64/128)
IDENTITY_COEF = np.array([-42, -86, -42, -86, 64, 64, 64, 64], dtype=np.int32)

# Full-range BT.601 RGB <-> YCbCr (Y in [0, 1], Cb/Cr in [-0.5, 0.5]).
M_RGB2YCC = np.array([
    [0.299000, 0.587000, 0.114000],
    [-0.168736, -0.331264, 0.500000],
    [0.500000, -0.418688, -0.081312],
], dtype=np.float64)
M_YCC2RGB = np.linalg.inv(M_RGB2YCC)

# Standard ProPhoto RGB (D50) <-> linear sRGB (D65) with Bradford chromatic adaptation.
PROPHOTO_TO_SRGB = np.array([
    [2.03419304, -0.72742007, -0.30676621],
    [-0.22882779, 1.23175049, -0.00292270],
    [-0.00856542, -0.15327260, 1.16183802],
], dtype=np.float64)
SRGB_TO_PROPHOTO = np.linalg.inv(PROPHOTO_TO_SRGB)

# Standard linear sRGB (D65) <-> linear Display P3 (D65).
SRGB_TO_P3 = np.array([
    [0.82246197, 0.17753803, 0.00000000],
    [0.03319420, 0.96680580, 0.00000000],
    [0.01708263, 0.07239744, 0.91051993],
], dtype=np.float64)
P3_TO_SRGB = np.linalg.inv(SRGB_TO_P3)

REC709_LUMA = np.array([0.2126, 0.7152, 0.0722], dtype=np.float64)


def build_gamma_axis(exponents=DEFAULT_EXPONENTS) -> np.ndarray:
    """Reconstruct the 96-point normalized linear input axis from 9 segment exponents."""
    starts = (0, 32, 64, 128, 256, 512, 1024, 2048, 4096)
    widths = (32, 32, 64, 128, 256, 512, 1024, 2048, 4096)
    axis_codes = [
        min(8191, start + (width >> exp) * k) * 256
        for start, width, exp in zip(starts, widths, exponents)
        for k in range(1, (1 << exp) + 1)
    ]
    return np.asarray(axis_codes, dtype=np.float64) / (128.0 * 16383.0)


DEFAULT_GAMMA_AXIS = build_gamma_axis(DEFAULT_EXPONENTS)


def load_reference_calibration(path: Path | None = None) -> dict:
    """Load the A7C reference front-end calibration."""
    target = Path(path) if path is not None else (DATA_DIR / "reference_calibration_a7c.json")
    return json.loads(target.read_text(encoding="utf-8"))


# --------------------------------------------------------------------------- color helpers

def srgb_decode(rgb: np.ndarray) -> np.ndarray:
    x = np.clip(np.asarray(rgb, dtype=np.float64), 0.0, 1.0)
    return np.where(x <= 0.04045, x / 12.92, ((x + 0.055) / 1.055) ** 2.4)


def srgb_encode(linear: np.ndarray) -> np.ndarray:
    x = np.clip(np.asarray(linear, dtype=np.float64), 0.0, 1.0)
    return np.where(x <= 0.0031308, x * 12.92, 1.055 * np.power(np.maximum(x, 0.0), 1.0 / 2.4) - 0.055)


def rgb_to_hsv(rgb: np.ndarray) -> np.ndarray:
    """Vectorized RGB [0..1] -> HSV (H in [0, 360), S in [0, 1], V in [0, 1])."""
    rgb = np.atleast_2d(np.asarray(rgb, dtype=np.float64))
    r, g, b = rgb[:, 0], rgb[:, 1], rgb[:, 2]
    mx = np.maximum(np.maximum(r, g), b)
    mn = np.minimum(np.minimum(r, g), b)
    diff = mx - mn
    h = np.zeros_like(mx)
    nz = diff > 1e-12
    mask_r = nz & (mx == r)
    mask_g = nz & (~mask_r) & (mx == g)
    mask_b = nz & (~mask_r) & (~mask_g)
    h[mask_r] = (60.0 * ((g[mask_r] - b[mask_r]) / diff[mask_r])) % 360.0
    h[mask_g] = (60.0 * ((b[mask_g] - r[mask_g]) / diff[mask_g]) + 120.0) % 360.0
    h[mask_b] = (60.0 * ((r[mask_b] - g[mask_b]) / diff[mask_b]) + 240.0) % 360.0
    s = np.divide(diff, mx, out=np.zeros_like(mx), where=mx > 1e-12)
    return np.column_stack((h, s, mx))


def hsv_to_rgb(hsv: np.ndarray) -> np.ndarray:
    """Vectorized HSV (H in [0, 360), S, V in [0, 1]) -> RGB [0..1]."""
    hsv = np.atleast_2d(np.asarray(hsv, dtype=np.float64))
    h = np.mod(hsv[:, 0], 360.0) / 60.0
    s = np.clip(hsv[:, 1], 0.0, 1.0)
    v = np.clip(hsv[:, 2], 0.0, 1.0)
    c = v * s
    x = c * (1.0 - np.abs(np.mod(h, 2.0) - 1.0))
    m = v - c
    sector = np.floor(h).astype(int) % 6
    r = np.select(
        [sector == 0, sector == 1, sector == 2, sector == 3, sector == 4, sector == 5],
        [c, x, 0.0, 0.0, x, c],
    ) + m
    g = np.select(
        [sector == 0, sector == 1, sector == 2, sector == 3, sector == 4, sector == 5],
        [x, c, c, x, 0.0, 0.0],
    ) + m
    b = np.select(
        [sector == 0, sector == 1, sector == 2, sector == 3, sector == 4, sector == 5],
        [0.0, 0.0, x, c, c, x],
    ) + m
    return np.column_stack((r, g, b))


# --------------------------------------------------------------------------- grid chroma companding
# Effective nonlinear chroma companding for the 5x9x9 grid (upstream Issue #4).
DEFAULT_GRID_MODEL = "nonlinear"
CHROMA_COMPAND_A = np.array([0.2601, 0.2539], dtype=np.float64)
CHROMA_COMPAND_K = np.array([2.7235, 2.7382], dtype=np.float64)
CHROMA_COMPAND_SCALE = 0.5 / (np.log1p(CHROMA_COMPAND_K / CHROMA_COMPAND_A * 0.5) / CHROMA_COMPAND_K)


# --------------------------------------------------------------------------- 4-stage primitives

def apply_gamma96(linear: np.ndarray, gamma96: np.ndarray, axis: np.ndarray = DEFAULT_GAMMA_AXIS) -> np.ndarray:
    """Signed odd-symmetric per-channel piecewise-linear 96-point Gamma."""
    x = np.r_[0.0, np.asarray(axis, dtype=np.float64)]
    y = np.r_[0.0, np.asarray(gamma96, dtype=np.float64) / 1023.0]
    return np.sign(linear) * np.interp(np.abs(linear), x, y)


def apply_chroma_continuous(rgb: np.ndarray, shear: np.ndarray, gains: np.ndarray,
                            luma: np.ndarray = DEFAULT_LUMA) -> np.ndarray:
    """Continuous 4-shear + 4-gain chroma stage used during optimization."""
    lum = rgb @ (np.asarray(luma, dtype=np.float64) / 64.0)
    rg = rgb[:, 0] - rgb[:, 1]
    bg = rgb[:, 2] - rgb[:, 1]
    cr = rg + np.where(bg < 0.0, shear[2], shear[0]) * bg
    cb = bg + np.where(rg < 0.0, shear[3], shear[1]) * rg
    cr = np.clip(cr * np.where(cr < 0.0, gains[3], gains[1]), -0.5, 0.5)
    cb = np.clip(cb * np.where(cb < 0.0, gains[2], gains[0]), -0.5, 0.5)
    return np.clip(
        lum[:, None] + np.column_stack((1.402 * cr, -0.7141 * cr - 0.3441 * cb, 1.772 * cb)),
        0.0,
        1.0,
    )


def apply_chroma_quantized(rgb: np.ndarray, coef8: np.ndarray, luma: np.ndarray = DEFAULT_LUMA) -> np.ndarray:
    """Quantized 8-term chroma stage matching zve10-look/1 coef encoding."""
    c = np.asarray(coef8, dtype=np.int64)
    shear = c[:4].astype(np.float64) / 256.0
    gains = c[4:].astype(np.float64) / 128.0
    return apply_chroma_continuous(rgb, shear, gains, luma)


def build_trilinear_matrix(ycc: np.ndarray) -> csr_matrix:
    """Sparse (N, 405) trilinear interpolation matrix on the 5(Y) x 9(Cb) x 9(Cr) lattice."""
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


def compress_ycc(ycc: np.ndarray) -> np.ndarray:
    """Apply Issue #4 nonlinear chroma companding to full-range BT.601 YCbCr."""
    out = np.asarray(ycc, dtype=np.float64).copy()
    chroma = out[:, 1:]
    out[:, 1:] = np.sign(chroma) * np.log1p(
        CHROMA_COMPAND_K / CHROMA_COMPAND_A * np.abs(chroma)) / CHROMA_COMPAND_K
    return out


def expand_ycc(z: np.ndarray) -> np.ndarray:
    """Invert Issue #4 nonlinear chroma companding back to full-range BT.601 YCbCr."""
    out = np.asarray(z, dtype=np.float64).copy()
    chroma = out[:, 1:]
    out[:, 1:] = np.sign(chroma) * CHROMA_COMPAND_A / CHROMA_COMPAND_K * np.expm1(
        CHROMA_COMPAND_K * np.abs(chroma))
    return out


def expand_ycc_deriv(z: np.ndarray) -> np.ndarray:
    """Elementwise derivative d(expand_ycc(z))/dz (1 for Y, A*exp(K*|z_c|) for Cb/Cr)."""
    z_arr = np.asarray(z, dtype=np.float64)
    deriv = np.ones_like(z_arr)
    deriv[:, 1:] = CHROMA_COMPAND_A * np.exp(CHROMA_COMPAND_K * np.abs(z_arr[:, 1:]))
    return deriv


def _validate_grid_model(grid_model: str) -> str:
    if grid_model not in ("nonlinear", "linear"):
        raise ValueError(f"unsupported grid_model {grid_model!r}; expected 'nonlinear' or 'linear'")
    return grid_model


def _grid_lattice_coords(z: np.ndarray, grid_model: str) -> np.ndarray:
    """Map grid working coordinates to the [0, 1] x [-0.5, 0.5]^2 lattice domain."""
    if grid_model == "nonlinear":
        coords = np.asarray(z, dtype=np.float64).copy()
        coords[:, 1:] *= CHROMA_COMPAND_SCALE
        return coords
    return np.asarray(z, dtype=np.float64)


def build_grid_design(z: np.ndarray, grid_model: str = DEFAULT_GRID_MODEL) -> csr_matrix:
    """Build sparse (N, 405) trilinear design matrix in the selected grid model domain."""
    _validate_grid_model(grid_model)
    return build_trilinear_matrix(_grid_lattice_coords(z, grid_model))


def apply_grid(rgb: np.ndarray, grid_405x3: np.ndarray,
               grid_model: str = DEFAULT_GRID_MODEL) -> np.ndarray:
    """Apply a 405x3 signed-7 YCbCr residual grid to sRGB [0..1]."""
    _validate_grid_model(grid_model)
    ycc = rgb @ M_RGB2YCC.T
    z = compress_ycc(ycc) if grid_model == "nonlinear" else ycc
    delta = (build_grid_design(z, grid_model=grid_model)
             @ np.asarray(grid_405x3, dtype=np.float64)) / 256.0
    shifted = z + delta
    out_ycc = expand_ycc(shifted) if grid_model == "nonlinear" else shifted
    return np.clip(out_ycc @ M_YCC2RGB.T, 0.0, 1.0)


def interpolate_grid(grid_405x3: np.ndarray, grid_model: str = DEFAULT_GRID_MODEL):
    """Return a callable applying a fixed 405x3 grid via scipy.ndimage.map_coordinates."""
    _validate_grid_model(grid_model)
    volume = np.asarray(grid_405x3, dtype=np.float64).reshape(5, 9, 9, 3)

    def _apply(rgb: np.ndarray) -> np.ndarray:
        ycc = rgb @ M_RGB2YCC.T
        z = compress_ycc(ycc) if grid_model == "nonlinear" else ycc
        lattice = _grid_lattice_coords(z, grid_model)
        coords = (np.clip(lattice + [0.0, 0.5, 0.5], 0.0, 1.0) * [4.0, 8.0, 8.0]).T
        offset = np.stack([
            map_coordinates(volume[..., k], coords, order=1, prefilter=False, mode="nearest")
            for k in range(3)
        ], axis=1)
        shifted = z + offset / 256.0
        out_ycc = expand_ycc(shifted) if grid_model == "nonlinear" else shifted
        return np.clip(out_ycc @ M_YCC2RGB.T, 0.0, 1.0)

    return _apply


def encode_grid_u32(grid_405x3: np.ndarray) -> list[int]:
    """Encode logical 405x3 signed-7 grid into 405 packed u32 words (grid_1620)."""
    arr = np.asarray(grid_405x3, dtype=int)
    if arr.shape != (405, 3):
        raise ValueError(f"expected (405, 3) grid, got {arr.shape}")
    packed_bytes = G.encode_packed([list(map(int, row)) for row in arr])
    return list(struct.unpack("<405I", packed_bytes))


def decode_grid_u32(words: list[int] | np.ndarray) -> np.ndarray:
    """Decode 405 packed u32 words (grid_1620) back to logical 405x3 signed-7."""
    if len(words) != 405:
        raise ValueError(f"expected 405 u32 words, got {len(words)}")
    raw = struct.pack("<405I", *(int(w) for w in words))
    return np.asarray(G.decode_packed(raw), dtype=int)


def forward_four_stage(base_rgb: np.ndarray, matrix_q10, coef8, gamma96,
                       grid_405x3: np.ndarray | None = None,
                       axis: np.ndarray = DEFAULT_GAMMA_AXIS,
                       luma: np.ndarray = DEFAULT_LUMA,
                       grid_model: str = DEFAULT_GRID_MODEL) -> np.ndarray:
    """Run the full 4-stage A7C forward model from pre-style linear RGB -> sRGB [0..1]."""
    mat = np.asarray(matrix_q10, dtype=np.float64).reshape(3, 3) / 1024.0
    rgb = apply_gamma96(np.asarray(base_rgb, dtype=np.float64) @ mat.T, gamma96, axis)
    rgb = apply_chroma_quantized(rgb, coef8, luma)
    if grid_405x3 is not None:
        rgb = apply_grid(rgb, grid_405x3, grid_model=grid_model)
    return rgb


def reference_coef8(recipe: dict) -> np.ndarray:
    """Return the effective 8-term chroma coef at the reference state.

    A7C recipes carry absolute coefs (`coef`); the blueprint's delta encoding
    (`coef24`, zero point [-32]*4+[128]*4) is accepted so a ZV-E10 warm start
    can still seed an A7C fit.
    """
    if "coef" in recipe:
        return np.asarray(recipe["coef"])
    correction = [-32] * 4 + [128] * 4
    return np.clip(np.asarray(recipe["coef24"][:8]) + correction, [-256] * 4 + [0] * 4, 255)


def forward_recipe(base_rgb: np.ndarray, recipe: dict,
                   axis: np.ndarray = DEFAULT_GAMMA_AXIS,
                   luma: np.ndarray = DEFAULT_LUMA,
                   grid_model: str = DEFAULT_GRID_MODEL) -> np.ndarray:
    """Evaluate a v1 recipe on pre-style linear RGB at the reference state."""
    grid = decode_grid_u32(recipe["grid_1620"]) if recipe.get("grid_enabled") else None
    return forward_four_stage(base_rgb, recipe["matrix"], reference_coef8(recipe), recipe["gamma96"],
                              grid_405x3=grid, axis=axis, luma=luma, grid_model=grid_model)
