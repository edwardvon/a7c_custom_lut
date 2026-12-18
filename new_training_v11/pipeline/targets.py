"""Fit targets: an external ``.cube`` or a DCP look.

Two input domains, both without a fitted teacher:

    cube    scene-linear camera RGB (``lin14 / 16383``, divided by the white
            anchor), following ``docs/archive/70-训练管线旧笔记/09`` v5.  ``--cube-input`` declares what the
            LUT expects:
            ``display`` applies the LUT to ``srgb_encode(base01)``,
            ``linear`` display-decodes first and re-encodes the output,
            ``prophoto`` converts to linear ProPhoto (D50) and applies the LUT on
            gamma-1.8 codes (DXO / Sony A7M5 looks),
            ``camera`` feeds raw camera-linear (camera-native LUT)
            Passing ``look=`` switches the cube base to the full Edit render.
    dcp     the camera's own Edit render (``look.render``, ``docs/30-色彩与训练/14``) ->
            linear sRGB -> linear ProPhoto (D50) -> portable look
            (HueSatMap/LookTable[/ProfileToneCurve]) -> display sRGB.  The DCP's
            camera ColorMatrix is ignored and ``ev=-BaselineExposure`` keeps the
            Edit render's brightness.

``LinearBase(white=...)`` divides the cube base by an exposure anchor (camera
white ~0.25); it does not affect the DCP/Edit-render base.
"""
from __future__ import annotations

import warnings
from pathlib import Path

import numpy as np

import edit_truth as ET

from .dcp import (DcpProfile, PROPHOTO_TO_SRGB, SRGB_TO_PROPHOTO,
                  XYZ_TO_PROPHOTO_D50, srgb_decode, srgb_encode)

PROPHOTO_GAMMA = 1.8
RAW_WHITE = 4096.0 / ET.FULL14         # camera code of diffuse white (14-bit domain)
_LUMA = np.array([0.2126, 0.7152, 0.0722])   # Rec.709 luma weights


def edit_display01(lin14: np.ndarray, look) -> np.ndarray:
    """The Edit colour pipeline's end-to-end render, as display sRGB 0..1.

    Targets are built on what the camera actually renders (LinearMatrix ->
    MainGamma -> YCC -> yGamma -> RGB), not on a fitted teacher and not on raw
    camera-linear.  ``look.render`` returns 14-bit display-encoded sRGB.
    """
    if look is None:
        raise ValueError("this target is built on the Edit render; pass look=... "
                         "(ET.load returns it as the second item)")
    out = np.asarray(look.render(lin14), np.float64)
    return np.clip(out.reshape(-1, 3) / ET.FULL14, 0.0, 1.0)


class LinearBase:
    """Camera-linear input with no Edit/teacher render.

    ``white`` is the camera-linear code that the target treats as white (the
    model's ``base_linear`` anchor, ~0.25).  ``None`` disables normalization.
    """

    name = "linear"

    def __init__(self, white: float | None = None, matrix=None):
        if white is not None and float(white) <= 0.0:
            raise ValueError(f"white anchor must be positive, got {white!r}")
        self.white = None if white is None else float(white)
        # Optional calibrated 3x3 base matrix (camera RGB -> linear sRGB-ish):
        # removes the "camera-linear is already linear sRGB" assumption when
        # calibrate_base.py has been run on the A7C (row-vector convention,
        # value @ matrix.T).
        if matrix is None:
            self.matrix = None
        else:
            m = np.asarray(matrix, np.float64)
            if m.shape != (3, 3) or not np.all(np.isfinite(m)):
                raise ValueError(f"base matrix must be a finite 3x3, got {m.shape}")
            self.matrix = m

    @staticmethod
    def camera01(lin14: np.ndarray) -> np.ndarray:
        """White-balanced camera RGB normalized to 0..1."""
        return np.clip(np.asarray(lin14, np.float64).reshape(-1, 3) / ET.FULL14, 0.0, 1.0)

    def apply_matrix(self, value: np.ndarray) -> np.ndarray:
        """Apply the calibrated base matrix in camera-linear space (no-op if unset)."""
        if self.matrix is None:
            return value
        return np.clip(value @ self.matrix.T, 0.0, None)

    def base01(self, lin14: np.ndarray) -> np.ndarray:
        """Camera-linear normalized so that the configured white anchor maps to 1.0."""
        value = self.apply_matrix(self.camera01(lin14))
        return value if self.white is None else value / self.white

    def render(self, lin14: np.ndarray) -> np.ndarray:
        return srgb_encode(np.clip(self.base01(lin14), 0.0, 1.0))

    def describe(self) -> dict:
        desc = dict(kind="linear",
                    white_point=self.white,
                    exposure_normalized=self.white is not None,
                    input_space="white-balanced camera-linear (assumed linear sRGB) "
                                "-> display sRGB")
        if self.matrix is not None:
            desc["base_matrix"] = self.matrix.tolist()
            desc["input_space"] = ("white-balanced camera-linear -> calibrated 3x3 base "
                                   "matrix -> linear sRGB -> display sRGB")
        return desc


class CubeTarget:
    """Apply a 3D LUT (``.cube``) on top of the linear base.

    ``input_space`` says what the LUT expects:
        display   display sRGB 0..1 (default)
        linear    linear sRGB; the LUT output is treated as linear and re-encoded
        camera    white-balanced camera-linear 0..1, no sRGB assumption
        prophoto  linear sRGB -> linear ProPhoto (D50) -> LUT on gamma-1.8 codes
                  -> linear ProPhoto -> sRGB (DXO / Sony A7M5 looks)
    """

    name = "cube"
    edit_base = False

    def __init__(self, base: LinearBase, cube_path, input_space: str = "display",
                 edit_base: bool = False):
        if input_space not in ("display", "linear", "camera", "prophoto"):
            raise ValueError(f"unsupported cube input space {input_space!r}")
        self.base = base
        self.path = Path(cube_path)
        self.input_space = input_space
        # edit_base=True feeds the LUT the camera's Edit render (the normal way a
        # creative-look LUT is used) instead of the raw scene-linear base.
        self.edit_base = bool(edit_base)
        self.size, self.domain_min, self.domain_max, self.table = load_cube(self.path)
        if input_space != "camera":
            anchor = "" if base.white is not None else " (no white-point anchor set)"
            warnings.warn(
                f"{self.path}: --cube-input={input_space} assumes white-balanced "
                f"camera-linear is linear sRGB{anchor}; saturated colours may shift. "
                "Use --dcp or --cube-input camera for camera-native LUTs.",
                stacklevel=2)
        if not (np.allclose(self.domain_min, 0.0) and np.allclose(self.domain_max, 1.0)):
            warnings.warn(
                f"{self.path}: LUT domain {self.domain_min.tolist()}..{self.domain_max.tolist()} "
                "is rescaled to 0..1, which changes the exposure the LUT sees.",
                stacklevel=2)

    def render(self, lin14: np.ndarray, look=None) -> np.ndarray:
        if self.input_space == "camera":
            return apply_cube(self.base.camera01(lin14), self.size, self.domain_min,
                              self.domain_max, self.table)
        # ``look`` (an ET.load result) switches the base to the full Edit render;
        # without it the legacy camera-linear base is kept.
        display01 = (edit_display01(lin14, look) if look is not None
                     else self.base.render(lin14))
        if self.input_space == "prophoto":
            # Edit display sRGB -> linear sRGB -> linear ProPhoto (D50) -> gamma-1.8
            # codes -> LUT -> back to display sRGB.
            linear = srgb_decode(display01) @ SRGB_TO_PROPHOTO.T
            coded = np.clip(linear, 0.0, 1.0) ** (1.0 / PROPHOTO_GAMMA)
            out = apply_cube(coded, self.size, self.domain_min, self.domain_max, self.table)
            back = np.clip(out, 0.0, None) ** PROPHOTO_GAMMA
            return srgb_encode(np.clip(back @ PROPHOTO_TO_SRGB.T, 0.0, 1.0))
        if self.input_space == "linear":
            out = apply_cube(srgb_decode(display01), self.size, self.domain_min,
                             self.domain_max, self.table)
            return srgb_encode(out)
        return apply_cube(display01, self.size, self.domain_min, self.domain_max, self.table)

    def describe(self) -> dict:
        return dict(kind="cube", path=str(self.path), size=int(self.size),
                    domain_min=self.domain_min.tolist(),
                    domain_max=self.domain_max.tolist(),
                    input_space=self.input_space,
                    edit_base=self.edit_base,
                    input_assumption=("camera-native" if self.input_space == "camera"
                                      else "camera-linear assumed linear sRGB"
                                      + (" (ProPhoto gamma 1.8)" if self.input_space == "prophoto"
                                         else "")),
                    base=self.base.describe())


class DcpTarget:
    """Apply a DCP's portable look (HueSatMap/LookTable/ToneCurve) in ProPhoto.

    Edit render -> linear sRGB -> linear ProPhoto (D50) -> DCP look -> display
    sRGB.  The DCP's camera ColorMatrix is ignored: the Edit render already is
    the camera's own rendering, so only the portable look is layered on top.
    ``ev=-baseline_exposure_offset`` cancels the DCP's baseline exposure so the
    result keeps the Edit render's brightness.
    """

    name = "dcp"
    edit_base = True

    def __init__(self, base: LinearBase, dcp_path, kelvin: float = 5200.0,
                 tone: str = "color-only"):
        if tone not in ("full", "color-only"):
            raise ValueError(f"unsupported DCP tone mode {tone!r}")
        self.base = base
        self.path = Path(dcp_path)
        self.kelvin = float(kelvin)
        self.tone = tone
        self.profile = DcpProfile(self.path, kelvin=self.kelvin)

    def render(self, lin14: np.ndarray, look=None) -> np.ndarray:
        display01 = edit_display01(lin14, look)
        prophoto = srgb_decode(display01) @ SRGB_TO_PROPHOTO.T
        return self.profile.render(
            prophoto, ev=-self.profile.baseline_exposure_offset,
            apply_tone=self.tone == "full")

    def describe(self) -> dict:
        return dict(kind="dcp", dcp_base="edit", path=str(self.path),
                    kelvin=self.kelvin, tone=self.tone,
                    input_space="Edit render -> linear sRGB -> linear ProPhoto(D50) "
                                "-> DCP look -> display sRGB",
                    color_matrix="ignored",
                    baseline_exposure_ev=self.profile.baseline_exposure_offset,
                    base=self.base.describe(),
                    profile=self.profile.describe())


class RawDcpTarget:
    """Render raw camera RGB with a DCP, bypassing the camera's Edit pipeline.

    This is the "raw + target DCP" base: ``lin14`` (white-balanced camera RGB in
    the 14-bit code domain) is divided by ``FULL14 * white`` so the raw white
    level maps to 1.0, which is how the DCP value axis is indexed.  The profile
    is applied in its own domain -- linear ProPhoto (bridge convention, no
    ColorMatrix) or camera -> ColorMatrix -> XYZ D50 -> ProPhoto (Adobe
    semantics) -- then HueSatMap / LookTable / ProfileToneCurve.

    Unlike :class:`DcpTarget` nothing is layered on the Edit render, so the
    target is an independent rendering of the raw file.
    """

    name = "dcp"
    edit_base = False

    def __init__(self, base: LinearBase, dcp_path, kelvin: float = 5200.0,
                 tone: str = "full", use_color_matrix: bool = False,
                 white: float | None = None, base_dcp=None):
        if tone not in ("full", "color-only"):
            raise ValueError(f"unsupported DCP tone mode {tone!r}")
        if tone == "color-only":
            raise ValueError(
                "raw DCP base cannot use tone='color-only': the raw base has no "
                "earlier tone mapping, so skipping ProfileToneCurve crushes the "
                "neutral axis (docs/30-色彩与训练/31 E4); use tone='full'")
        self.base = base
        self.path = Path(dcp_path)
        self.kelvin = float(kelvin)
        self.tone = tone
        self.use_color_matrix = bool(use_color_matrix)
        self.white = RAW_WHITE if white is None else float(white)
        self.profile = DcpProfile(self.path, kelvin=self.kelvin)
        # Upstream ``--base-dcp`` pairing: map our camera RGB into the common
        # linear scene space with OUR camera's ColorMatrix, then apply the target
        # DCP portable tables with relative BaselineExposure (target - base).
        self.base_dcp = None if base_dcp is None else Path(base_dcp)
        self.base_profile = (DcpProfile(self.base_dcp, kelvin=self.kelvin)
                             if self.base_dcp is not None else None)
        if self.base_profile is not None:
            if self.base_profile.color_matrix is None:
                raise ValueError(f"{self.base_dcp}: --base-dcp needs a DCP with "
                                 "ColorMatrix1/2 (camera -> XYZ D50)")
            if self.use_color_matrix:
                raise ValueError("--base-dcp already supplies the camera colour "
                                 "matrix; do not combine it with --dcp-color-matrix")

    def render(self, lin14: np.ndarray, look=None) -> np.ndarray:
        camera01 = np.clip(
            np.asarray(lin14, np.float64).reshape(-1, 3) / (ET.FULL14 * self.white),
            0.0, 1.0)
        if self.base_profile is not None:
            prophoto = (camera01 @ self.base_profile.camera_to_xyz().T) @ XYZ_TO_PROPHOTO_D50.T
            return self.profile.render(
                prophoto, ev=-self.base_profile.baseline_exposure_offset,
                apply_tone=self.tone == "full")
        return self.profile.render_camera(
            camera01, use_color_matrix=self.use_color_matrix,
            apply_tone=self.tone == "full")

    def describe(self) -> dict:
        if self.base_profile is not None:
            input_space = ("raw camera RGB / (FULL14 * white) -> base DCP ColorMatrix "
                           "-> XYZ D50 -> linear ProPhoto -> target DCP tables -> display sRGB")
            color_matrix = f"base DCP ColorMatrix normalized to D50 ({self.base_dcp.name})"
        else:
            input_space = ("raw camera RGB / (FULL14 * white) -> "
                           + ("ColorMatrix -> XYZ D50 -> " if self.use_color_matrix else "")
                           + "linear ProPhoto -> DCP tables -> display sRGB")
            color_matrix = ("ColorMatrix1/2 normalized to D50"
                            if self.use_color_matrix else "ignored (bridge convention)")
        desc = dict(kind="dcp", dcp_base="raw", path=str(self.path),
                    kelvin=self.kelvin, tone=self.tone,
                    input_space=input_space,
                    color_matrix=color_matrix,
                    white_point=self.white,
                    baseline_exposure_ev=self.profile.baseline_exposure_offset,
                    base=self.base.describe(),
                    profile=self.profile.describe())
        if self.base_profile is not None:
            desc.update(
                base_dcp=str(self.base_dcp),
                base_dcp_profile=self.base_profile.describe(),
                exposure_ev_relative=(self.profile.baseline_exposure_offset
                                      - self.base_profile.baseline_exposure_offset),
            )
        return desc


class _SatScale:
    """Scale a target's chroma about Rec.709 luma on its display-sRGB output.

    A post-look accent control: ``sat>1`` pushes colours away from the neutral
    axis while keeping luma, ``<1`` mutes them.  Wrapping the target (rather than
    post-processing coef8) lets the fit reproduce the accent faithfully across
    every target kind (cube and DCP).
    """

    def __init__(self, inner, sat: float):
        self.inner = inner
        self.sat = float(sat)
        self.edit_base = getattr(inner, "edit_base", False)
        self.name = getattr(inner, "name", "target")

    def render(self, lin14: np.ndarray, look=None) -> np.ndarray:
        rgb = np.asarray(self.inner.render(lin14, look=look), np.float64)
        if self.sat == 1.0:
            return rgb
        y = rgb @ _LUMA
        return np.clip(y[:, None] + (rgb - y[:, None]) * self.sat, 0.0, 1.0)

    def describe(self) -> dict:
        desc = dict(self.inner.describe())
        desc["saturation_scale"] = self.sat
        return desc


class _ExposureScale:
    """Apply a linear exposure (EV) to a target's display-sRGB output.

    Works for every target kind, including ``DcpTarget`` whose edit base ignores
    ``white``.  The display codes are decoded to linear, scaled by ``2**ev`` and
    re-encoded, so ``ev>0`` brightens exactly like opening up the shutter.
    """

    def __init__(self, inner, ev: float):
        self.inner = inner
        self.ev = float(ev)
        self.edit_base = getattr(inner, "edit_base", False)
        self.name = getattr(inner, "name", "target")

    def render(self, lin14: np.ndarray, look=None) -> np.ndarray:
        rgb = np.asarray(self.inner.render(lin14, look=look), np.float64)
        if self.ev == 0.0:
            return rgb
        lin = srgb_decode(np.clip(rgb, 0.0, 1.0)) * (2.0 ** self.ev)
        return srgb_encode(np.clip(lin, 0.0, 1.0))

    def describe(self) -> dict:
        desc = dict(self.inner.describe())
        desc["exposure_ev"] = self.ev
        return desc


def make_target(cube_path=None, cube_input="display", cube_base="linear", dcp_path=None,
                dcp_kelvin=5200.0, dcp_tone=None, white=None, dcp_base="edit",
                dcp_color_matrix=False, dcp_base_dcp=None, sat=1.0, exposure_ev=0.0,
                base_matrix=None):
    """Build the target; a target is now mandatory (no Edit fallback).

    ``dcp_base`` defaults to ``edit``: the DCP's colour tables are layered on the
    camera's own Edit render (route 2).  Measured against LR exports this is the
    most accurate programmable base (ΔE76 1.06 / 2.22 vs Edit 0.66 / 1.94);
    ``raw`` (route 3) renders the raw file with the DCP directly and needs the
    DCP to carry its own tone curve.  ``sat`` scales chroma about Rec.709 luma
    after the look (1.0 = off); ``exposure_ev`` applies a linear exposure to the
    output (0 = off), needed for ``DcpTarget`` where ``white`` is inert.
    """
    if cube_path is not None and dcp_path is not None:
        raise ValueError("choose either --cube or --dcp, not both")
    base = LinearBase(white, matrix=base_matrix)
    if dcp_path is not None:
        # ``color-only`` exists for the Edit base (already tone-mapped); a raw
        # base has no earlier tone mapping, so the DCP curve is applied once.
        tone = dcp_tone or ("full" if dcp_base == "raw" else "color-only")
        if dcp_base == "raw" and tone != "full":
            raise ValueError(
                "dcp_base='raw' requires dcp_tone='full'; color-only drops the "
                "ProfileToneCurve on an untonemapped raw base (docs/30-色彩与训练/31 E4)")
        if dcp_base == "raw":
            target = RawDcpTarget(base, dcp_path, kelvin=dcp_kelvin, tone=tone,
                                  use_color_matrix=dcp_color_matrix,
                                  white=RAW_WHITE if white is None else white,
                                  base_dcp=dcp_base_dcp)
        else:
            if dcp_base_dcp is not None:
                raise ValueError("--base-dcp only applies to dcp_base='raw' "
                                 "(the edit base already renders our camera's Edit chain)")
            target = DcpTarget(base, dcp_path, kelvin=dcp_kelvin, tone=tone)
    else:
        if cube_path is None:
            raise ValueError("a target is required: pass --cube or --dcp "
                             "(the Edit teacher target was removed)")
        if Path(cube_path).suffix.lower() == ".dcp":
            raise ValueError("pass DCP files with --dcp, not --cube")
        target = CubeTarget(base, cube_path, input_space=cube_input,
                            edit_base=(cube_base == "edit"))
    if float(sat) != 1.0:
        if float(sat) <= 0.0:
            raise ValueError(f"saturation scale must be positive, got {sat!r}")
        target = _SatScale(target, sat)
    if float(exposure_ev) != 0.0:
        target = _ExposureScale(target, exposure_ev)
    return target


def load_cube(path):
    size = None
    dmin = np.zeros(3)
    dmax = np.ones(3)
    rows = []
    for raw in Path(path).read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        head = line.split()[0].upper()
        if head == "LUT_3D_SIZE":
            size = int(line.split()[1])
        elif head == "LUT_1D_SIZE":
            raise ValueError(f"{path}: 1D LUTs are not supported")
        elif head == "DOMAIN_MIN":
            dmin = np.asarray([float(v) for v in line.split()[1:4]], np.float64)
        elif head == "DOMAIN_MAX":
            dmax = np.asarray([float(v) for v in line.split()[1:4]], np.float64)
        elif head in ("TITLE",):
            continue
        else:
            try:
                vals = [float(v) for v in line.split()]
            except ValueError:
                continue
            if len(vals) == 3:
                rows.append(vals)
    if size is None:
        raise ValueError(f"{path}: no LUT_3D_SIZE")
    table = np.asarray(rows, np.float64)
    if table.shape != (size ** 3, 3):
        raise ValueError(f"{path}: expected {size ** 3} rows, got {len(table)}")
    # .cube data order: red fastest, then green, then blue -> table[b, g, r]
    return size, dmin, dmax, table.reshape(size, size, size, 3)


def apply_cube(rgb01: np.ndarray, size: int, dmin: np.ndarray, dmax: np.ndarray,
               table: np.ndarray) -> np.ndarray:
    rgb = np.clip((np.asarray(rgb01, np.float64) - dmin) / (dmax - dmin), 0.0, 1.0)
    x = rgb * (size - 1)
    i0 = np.minimum(np.floor(x).astype(int), size - 1)
    i1 = np.minimum(i0 + 1, size - 1)
    f = x - i0
    r0, g0, b0 = i0[:, 0], i0[:, 1], i0[:, 2]
    r1, g1, b1 = i1[:, 0], i1[:, 1], i1[:, 2]
    fr = f[:, 0:1]
    fg = f[:, 1:2]
    fb = f[:, 2:3]

    def at(r, g, b):
        return table[b, g, r]

    out = ((1 - fr) * (1 - fg) * (1 - fb)) * at(r0, g0, b0) \
        + ((1 - fr) * (1 - fg) * fb) * at(r0, g0, b1) \
        + ((1 - fr) * fg * (1 - fb)) * at(r0, g1, b0) \
        + ((1 - fr) * fg * fb) * at(r0, g1, b1) \
        + (fr * (1 - fg) * (1 - fb)) * at(r1, g0, b0) \
        + (fr * (1 - fg) * fb) * at(r1, g0, b1) \
        + (fr * fg * (1 - fb)) * at(r1, g1, b0) \
        + (fr * fg * fb) * at(r1, g1, b1)
    return np.clip(out, 0.0, 1.0)
