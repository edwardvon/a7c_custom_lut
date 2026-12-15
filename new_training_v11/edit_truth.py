#!/usr/bin/env python3
"""Edit-truth values for the A7C four-stage model (read-only).

The A7C has no Creative Look tag (0x780f), so Imaging Edge Edit runs the legacy chain:

    legacy 0x7800 LinearMatrix -> MainGamma -> RGB2YCC -> AreaComp -> ChromaSuppress
    -> YGamma -> YCC2RGB

This module reads that chain through tmp/sony-look-bridge and turns it into the four-stage
model's inputs:

    matrix_q10   <- legacy 0x7800 (A = identity for output_mode 0 / param8 0)
    gamma96      <- MainGamma LUT sampled on the model's 96-point axis
    coef8        <- fitted so the 8-term chroma stage matches RGB2YCC+AreaComp+ChromaSuppress
    white        <- derived from matrix_q10 (do not reuse the 0.504414 solve)

Requires the Edit tables.  The repo vendors the Edit 4.1.00.03062 arm64 slice at
new_training/vendor/edit-4.1/slice_arm64.bin and uses it when SONY_EDIT_BINARY is unset;
SONY_EDIT_BINARY (an installed Edit binary) and SONY_EDIT_TABLES still take precedence.
Nothing is written to the camera or to the ARW.

Input domain: d = front_end_sony(arw) / 16383, i.e. white-balanced camera RGB normalized to
the 14-bit full scale.  The model's stage 1 consumes d directly.

CLI:
    python new_training/edit_truth.py ARW [--style Standard] [--scale 8] [--out DIR]
"""
import argparse
import json
import os
import sys
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[1]
# Vendored Edit 4.1 arm64 slice: no manual SONY_EDIT_BINARY needed; an explicit value still wins.
VENDOR_EDIT = REPO / "new_training" / "vendor" / "edit-4.1" / "slice_arm64.bin"
if VENDOR_EDIT.exists():
    os.environ.setdefault("SONY_EDIT_BINARY", str(VENDOR_EDIT))
VENDOR_BRIDGE = REPO / "new_training" / "vendor" / "recovered" / "sonylook_a7c"


def _bridge_ok(path: Path) -> bool:
    """A bridge dir is usable with either source files or recovered sourceless .pyc."""
    return (path / "sony_render.py").exists() or (path / "sony_render.pyc").exists()


_env = os.environ.get("SONY_LOOK_BRIDGE")
_candidates = ([Path(_env)] if _env else []) + [
    REPO / "tmp" / "sony-look-bridge-a7c" / "sonylook",   # A7C legacy build (pyc)
    VENDOR_BRIDGE,                                        # durable copy of the same build
    REPO / "tmp" / "sony-look-bridge" / "sonylook",       # upstream clone (no legacy path)
]
BRIDGE = next((p for p in _candidates if _bridge_ok(p)), _candidates[-1])
if not _bridge_ok(BRIDGE):
    raise SystemExit(f"bridge not found: {BRIDGE} (set SONY_LOOK_BRIDGE)")
sys.path.insert(0, str(BRIDGE))

import edit_binary  # noqa: E402
import sony_look as SL  # noqa: E402
import sony_render as R  # noqa: E402
import sony_ycc as SY  # noqa: E402
import sony_ycc_stages as SS  # noqa: E402

FULL14 = 16383.0

# Same axis as training/pipeline_model_a7c.py: 9 segment exponents -> 96 points normalized
# to the 14-bit full scale (axis = linear14 / 16383).
AXIS_STARTS = (0, 32, 64, 128, 256, 512, 1024, 2048, 4096)
AXIS_WIDTHS = (32, 32, 64, 128, 256, 512, 1024, 2048, 4096)
AXIS_EXPONENTS = (2, 2, 3, 4, 4, 4, 4, 3, 3)

# training/pipeline_model_a7c.py DEFAULT_LUMA = [19.25, 37.5, 7.25] (av-cam static, /64).
MODEL_LUMA = np.array([19.25, 37.5, 7.25], dtype=np.float64) / 64.0

IDENTITY_COEF = np.array([-42, -86, -42, -86, 64, 64, 64, 64], dtype=np.int64)


def gamma_axis():
    codes = [
        min(8191, start + (width >> exp) * k) * 256
        for start, width, exp in zip(AXIS_STARTS, AXIS_WIDTHS, AXIS_EXPONENTS)
        for k in range(1, (1 << exp) + 1)
    ]
    return np.asarray(codes, dtype=np.float64) / (128.0 * 16383.0)


def edit_build():
    sha = edit_binary.edit_sha()
    version = edit_binary._BUILD_MAPS.get(sha, ("unknown", {}))[0]
    return version, sha


def matrix_q10(style_tags):
    """The 9 int16 the legacy LinearMatrix process reads (result = A @ src, A = identity here)."""
    if "0x7800" not in style_tags:
        raise KeyError("style has no 0x7800 matrix (Creative Look body?)")
    src = [int(v) for v in str(style_tags["0x7800"]).split()]
    return SL.legacy_linear_matrix(src, 0, 0).astype(np.int32)


def white_for_matrix(mat_q10):
    """Model white point for the given stage-1 matrix (not a free constant)."""
    m = np.asarray(mat_q10, np.float64).reshape(3, 3) / 1024.0
    return 0.250015 * (np.linalg.inv(m) @ np.ones(3))


def sample_gamma96(gamma_lut, axis=None):
    """Sample MainGamma at the model's 96 axis points, 14-bit encoded -> 10-bit model values."""
    axis = gamma_axis() if axis is None else np.asarray(axis, np.float64)
    v = np.clip(axis * FULL14, 0.0, FULL14).astype(np.float32)
    enc = SL.apply_main_gamma(v, np.asarray(gamma_lut, np.int32)).astype(np.int32)
    g = np.round(enc * 1023.0 / FULL14).astype(np.int32)
    return np.maximum.accumulate(np.clip(g, 0, 1023))


def load(arw, style="Standard", scale=8, lens=False, neutral=False):
    """(lin 14-bit normalized float planes, Look, all look dicts) for one ARW."""
    looks = R.load_looks(arw, neutral=neutral)
    if style not in looks:
        raise KeyError(f"{style!r} not in {sorted(k for k in looks if not k.startswith('_'))}")
    lin = R.front_end_sony(arw, scale=scale, lens=lens, dro=False)
    return lin, R.Look(style, looks), looks


def teacher_stages(look, lin):
    """Intermediate Edit values on the same pixels the model sees."""
    planes = [np.ascontiguousarray(lin[..., c], np.float32) for c in range(3)]
    lm14 = SL.apply_legacy_lm(planes, look.legacy_lm, look.legacy_quad, look.legacy_wide_clamp)
    enc14 = [SL.apply_main_gamma(p, look.gamma) for p in lm14]
    y, cr, cb = SY.rgb2ycc(*enc14, look.ycc_params, look.luma, clamp=True)
    cr, cb = SS.area_comp_apply(cr, cb, look.area_comp)
    y, cr, cb = SS.chroma_suppress_apply(y, cr, cb, look.cs)
    rgb14 = SY.ycc2rgb(y, cr, cb)
    return dict(lm14=[np.asarray(p, np.int32) for p in lm14],
                enc14=[np.asarray(p, np.int32) for p in enc14],
                rgb14=[np.asarray(p, np.int32) for p in rgb14])


def apply_matrix(lin01, mat_q10):
    m = np.asarray(mat_q10, np.float64).reshape(3, 3) / 1024.0
    return np.asarray(lin01, np.float64) @ m.T


def apply_gamma96(x, gamma96, axis=None):
    axis = gamma_axis() if axis is None else np.asarray(axis, np.float64)
    xs = np.r_[0.0, axis]
    ys = np.r_[0.0, np.asarray(gamma96, np.float64) / 1023.0]
    return np.sign(x) * np.interp(np.abs(x), xs, ys)


def _chroma(rgb, params, clip):
    p = np.asarray(params, np.float64)
    shear, gains = p[:4], p[4:]
    lum = rgb @ MODEL_LUMA
    rg = rgb[:, 0] - rgb[:, 1]
    bg = rgb[:, 2] - rgb[:, 1]
    cr = rg + np.where(bg < 0.0, shear[2], shear[0]) * bg
    cb = bg + np.where(rg < 0.0, shear[3], shear[1]) * rg
    cr = cr * np.where(cr < 0.0, gains[3], gains[1])
    cb = cb * np.where(cb < 0.0, gains[2], gains[0])
    if clip:
        cr = np.clip(cr, -0.5, 0.5)
        cb = np.clip(cb, -0.5, 0.5)
    out = lum[:, None] + np.column_stack((1.402 * cr, -0.7141 * cr - 0.3441 * cb, 1.772 * cb))
    return np.clip(out, 0.0, 1.0) if clip else out


def chroma_quantized(rgb, coef8):
    c = np.asarray(coef8, np.float64)
    params = np.r_[c[:4] / 256.0, c[4:] / 128.0]
    return _chroma(rgb, params, clip=True)


def student_prefix(lin, mat_q10, gamma96, coef8, axis=None):
    """Stages 1-3 (no 405 grid), same math as training/pipeline_model_a7c.py."""
    return chroma_quantized(apply_gamma96(apply_matrix(np.asarray(lin) / FULL14, mat_q10),
                                          gamma96, axis), coef8)


def fit_coef8(rgb_in, target, sample=20000, seed=0):
    """Least-squares fit of the 8 integer chroma coefficients to the Edit stage-3 output."""
    from scipy.optimize import least_squares
    rgb_in = np.asarray(rgb_in, np.float64).reshape(-1, 3)
    target = np.asarray(target, np.float64).reshape(-1, 3)
    lum = rgb_in @ MODEL_LUMA
    keep = np.flatnonzero((lum > 0.03) & (lum < 0.97))
    if keep.size < 1000:
        keep = np.arange(len(rgb_in))
    rng = np.random.default_rng(seed)
    idx = rng.choice(keep, size=min(sample, keep.size), replace=False)
    x, t = rgb_in[idx], target[idx]

    def resid(p):
        return (_chroma(x, p, clip=False) - t).ravel()

    p0 = np.r_[-42 / 256, -86 / 256, -42 / 256, -86 / 256, 0.5, 0.5, 0.5, 0.5]
    lo = np.r_[[-1.5] * 4, [0.1] * 4]
    hi = np.r_[[1.5] * 4, [3.0] * 4]
    res = least_squares(resid, p0, bounds=(lo, hi), method="trf", max_nfev=300)
    shear = np.round(res.x[:4] * 256).astype(np.int64)
    gains = np.round(res.x[4:] * 128).astype(np.int64)
    return np.r_[shear, gains], float(np.sqrt(np.mean(res.fun ** 2)))


# ------------------------------------------------------------------ 8-bit metrics

def to8(norm):
    return np.clip(np.asarray(norm, np.float64) * (FULL14 / 64.0), 0.0, 255.0)


def srgb_to_lab(rgb8):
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


def delta_e76(a8, b8):
    return np.linalg.norm(srgb_to_lab(a8) - srgb_to_lab(b8), axis=-1)


def summarize(name, a8, b8):
    d = delta_e76(a8, b8)
    mae = np.abs(np.asarray(a8) - np.asarray(b8)).mean()
    return dict(stage=name, mae8=float(mae), de76_mean=float(d.mean()),
                de76_p95=float(np.percentile(d, 95)), de76_p99=float(np.percentile(d, 99)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("arw")
    ap.add_argument("--style", default="Standard")
    ap.add_argument("--scale", type=int, default=8)
    ap.add_argument("--out", help="output directory under the repository root (JSON)")
    args = ap.parse_args()
    if args.out:
        out = Path(args.out).resolve()
        if REPO not in out.parents and out != REPO:
            raise SystemExit(f"--out must stay under {REPO}")

    version, sha = edit_build()
    lin, look, looks = load(args.arw, args.style, scale=args.scale)
    mq10 = matrix_q10(looks[args.style])
    g96 = sample_gamma96(look.gamma)
    white = white_for_matrix(mq10)

    data = dict(style=args.style, edit_version=version, edit_arm64_sha256=sha,
                matrix_q10=[int(v) for v in mq10],
                white=[round(float(v), 6) for v in white],
                gamma96=[int(v) for v in g96])
    print(f"Edit {version}  sha256 {sha[:12]}...  style {args.style}")
    print("matrix_q10:", data["matrix_q10"], "(row-major, /1024)")
    print("white:", data["white"], "(derived from matrix_q10, not 0.504414)")
    print("gamma96 head:", data["gamma96"][:12], "... tail:", data["gamma96"][-4:])

    if args.out:
        out.mkdir(parents=True, exist_ok=True)
        path = out / f"truth_{Path(args.arw).stem}_{args.style}.json"
        path.write_text(json.dumps(data, indent=2), encoding="utf-8")
        print("wrote", path)


if __name__ == "__main__":
    main()
