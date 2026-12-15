"""Self-contained standard DCP (DNG Camera Profile) look renderer.

Ported from ``training/dcp_reader.py`` so ``new_training`` stays independent of the
old package (which imports the missing ``a7c_grid_forward``).  Only portable look
tables are used (HueSatMap / LookTable / ProfileToneCurve); camera calibration
matrices are intentionally ignored.

Input is linear ProPhoto RGB (D50); output is display sRGB 0..1.
"""
from __future__ import annotations

from hashlib import sha256
from pathlib import Path
import struct

import numpy as np
from scipy.interpolate import CubicSpline

# Standard ProPhoto RGB (D50) <-> linear sRGB (D65) with Bradford adaptation.
PROPHOTO_TO_SRGB = np.array([
    [2.03419304, -0.72742007, -0.30676621],
    [-0.22882779, 1.23175049, -0.00292270],
    [-0.00856542, -0.15327260, 1.16183802],
], dtype=np.float64)
SRGB_TO_PROPHOTO = np.linalg.inv(PROPHOTO_TO_SRGB)

ILLUMINANT_KELVIN = {
    1: 5500, 2: 4230, 3: 2850, 4: 5500, 9: 5500, 10: 6500, 11: 7500,
    12: 6430, 13: 5000, 14: 4150, 15: 3450, 16: 2940, 17: 2856, 18: 4874,
    19: 6774, 20: 5503, 21: 6504, 22: 7504, 23: 5003, 24: 3200,
}

# CIE D50 white and the ProPhoto RGB (D50) primaries, as used by DNG profiles.
D50_WHITE = np.array([0.96422, 1.0, 0.82521], dtype=np.float64)
PROPHOTO_TO_XYZ_D50 = np.array([
    [0.7976749, 0.1351917, 0.0313534],
    [0.2880402, 0.7118741, 0.0000857],
    [0.0, 0.0, 0.8252100],
], dtype=np.float64)
XYZ_TO_PROPHOTO_D50 = np.linalg.inv(PROPHOTO_TO_XYZ_D50)

_TIFF_TYPE_SIZES = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 6: 1, 7: 1, 8: 2, 9: 4, 10: 8, 11: 4, 12: 8}


def srgb_decode(rgb: np.ndarray) -> np.ndarray:
    x = np.clip(np.asarray(rgb, np.float64), 0.0, 1.0)
    return np.where(x <= 0.04045, x / 12.92, ((x + 0.055) / 1.055) ** 2.4)


def srgb_encode(linear: np.ndarray) -> np.ndarray:
    x = np.clip(np.asarray(linear, np.float64), 0.0, 1.0)
    return np.where(x <= 0.0031308, x * 12.92,
                    1.055 * np.power(np.maximum(x, 0.0), 1.0 / 2.4) - 0.055)


def rgb_to_hsv(rgb: np.ndarray) -> np.ndarray:
    rgb = np.atleast_2d(np.asarray(rgb, np.float64))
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
    hsv = np.atleast_2d(np.asarray(hsv, np.float64))
    h = np.mod(hsv[:, 0], 360.0) / 60.0
    s = np.clip(hsv[:, 1], 0.0, 1.0)
    v = np.clip(hsv[:, 2], 0.0, 1.0)
    c = v * s
    x = c * (1.0 - np.abs(np.mod(h, 2.0) - 1.0))
    m = v - c
    sector = np.floor(h).astype(int) % 6
    r = np.select([sector == 0, sector == 1, sector == 2, sector == 3, sector == 4, sector == 5],
                  [c, x, 0.0, 0.0, x, c]) + m
    g = np.select([sector == 0, sector == 1, sector == 2, sector == 3, sector == 4, sector == 5],
                  [x, c, c, x, 0.0, 0.0]) + m
    b = np.select([sector == 0, sector == 1, sector == 2, sector == 3, sector == 4, sector == 5],
                  [0.0, 0.0, x, c, c, x]) + m
    return np.column_stack((r, g, b))


def parse_dcp_tags(raw: bytes) -> tuple[str, dict[int, tuple[int, int, bytes]]]:
    """Parse top-level TIFF/DCP IFD0 tags into {tag_id: (type, count, raw_bytes)}."""
    if len(raw) < 8:
        raise ValueError("file too short to be a DCP/TIFF")
    if raw[:2] == b"II":
        endian = "<"
    elif raw[:2] == b"MM":
        endian = ">"
    else:
        raise ValueError("invalid DCP/TIFF byte order mark")
    magic, ifd_offset = struct.unpack_from(endian + "HI", raw, 2)
    if magic not in (42, 0x4352):
        raise ValueError(f"unsupported DCP/TIFF magic: {magic:#x}")
    if ifd_offset + 2 > len(raw):
        raise ValueError("IFD0 offset out of bounds")
    count, = struct.unpack_from(endian + "H", raw, ifd_offset)
    tags: dict[int, tuple[int, int, bytes]] = {}
    pos = ifd_offset + 2
    for _ in range(count):
        if pos + 12 > len(raw):
            raise ValueError("truncated IFD entry")
        tag, kind, num, val_or_off = struct.unpack_from(endian + "HHII", raw, pos)
        size = num * _TIFF_TYPE_SIZES.get(kind, 0)
        if size <= 4:
            payload = raw[pos + 8:pos + 8 + size]
        else:
            if val_or_off + size > len(raw):
                raise ValueError(f"tag {tag} payload out of bounds")
            payload = raw[val_or_off:val_or_off + size]
        tags[tag] = (kind, num, payload)
        pos += 12
    return endian, tags


class HueSatTable:
    def __init__(self, dims, data: np.ndarray, encoding: int):
        nh, ns, nv = map(int, dims)
        if (not 1 <= nh <= 360 or not 2 <= ns <= 256 or not 1 <= nv <= 256
                or data.size != nh * ns * nv * 3 or encoding not in (0, 1)):
            raise ValueError("unsupported DCP hue/saturation table shape or encoding")
        # Some profiles store the saturation / value scale at value 0 as +inf
        # (a division by a zero neutral).  Treat those as identity instead of
        # rejecting the whole profile; a non-finite hue shift becomes 0.
        data = np.array(data, np.float64, copy=True)
        bad = ~np.isfinite(data)
        if bad.any():
            data[bad] = np.where(np.arange(data.size)[bad] % 3 == 0, 0.0, 1.0)
        if np.any(data[1::3] < 0) or np.any(data[2::3] < 0):
            raise ValueError("invalid DCP hue/saturation samples")
        self.dims = (nh, ns, nv)
        self.data = data.reshape(nv, nh, ns, 3)
        self.encoding = int(encoding)

    def apply(self, rgb: np.ndarray) -> np.ndarray:
        nh, ns, nv = self.dims
        work = srgb_encode(np.clip(rgb, 0.0, 1.0)) if self.encoding else np.clip(rgb, 0.0, 1.0)
        h, s, v = rgb_to_hsv(work).T
        coords = np.array([h * nh / 360.0, s * (ns - 1), v * (nv - 1)])
        lower = np.minimum(np.floor(coords).astype(int),
                           [[nh - 1], [ns - 2], [max(0, nv - 2)]])
        hi, si, vi = lower
        hf, sf, vf = coords - lower
        delta = np.zeros_like(work)
        for dh, wh in ((0, 1.0 - hf), (1, hf)):
            for ds, ws in ((0, 1.0 - sf), (1, sf)):
                for dv, wv in (((0, 1.0 - vf), (1, vf)) if nv > 1 else ((0, 1.0),)):
                    delta += self.data[vi + dv, (hi + dh) % nh, si + ds] * (wh * ws * wv)[:, None]
        out = hsv_to_rgb(np.column_stack((
            (h + delta[:, 0]) % 360.0,
            np.clip(s * delta[:, 1], 0.0, 1.0),
            np.clip(v * delta[:, 2], 0.0, 1.0),
        )))
        return srgb_decode(out) if self.encoding else out


class DcpProfile:
    def __init__(self, path, kelvin: float = 5200.0):
        path = Path(path)
        raw = path.read_bytes()
        endian, tags = parse_dcp_tags(raw)
        self.sha256 = sha256(raw).hexdigest()

        def value(tag: int, dtype: str) -> np.ndarray:
            kind, _, data = tags[tag]
            if kind != {"u2": 3, "u4": 4, "f4": 11}[dtype]:
                raise ValueError(f"unexpected DCP data type for tag {tag}")
            return np.frombuffer(data, dtype=endian + dtype).astype(np.float64)

        def text(tag: int) -> str:
            return tags.get(tag, (0, 0, b""))[2].rstrip(b"\0").decode("utf-8", errors="replace")

        def encoding(tag: int) -> int:
            return int(value(tag, "u4")[0]) if tag in tags else 0

        def srational(tag: int) -> np.ndarray:
            kind, num, data = tags[tag]
            if kind != 10:
                raise ValueError(f"unexpected DCP data type for tag {tag}")
            pairs = np.frombuffer(data, dtype=endian + "i4").astype(np.float64).reshape(-1, 2)
            if np.any(pairs[:, 1] == 0):
                raise ValueError(f"zero denominator in DCP tag {tag}")
            return pairs[:, 0] / pairs[:, 1]

        self.name = text(50936) or path.stem
        self.copyright = text(50942)
        self.make = text(271).strip()
        self.model = text(272).strip()
        self.unique_camera_model = text(50708).strip()
        self.baseline_exposure_offset = 0.0
        if 51109 in tags:
            kind, _, data = tags[51109]
            if kind == 10 and len(data) >= 8:
                num, den = struct.unpack(endian + "ii", data[:8])
                if den != 0:
                    self.baseline_exposure_offset = float(num) / float(den)
        self.light_weight = None
        if 50778 in tags and 50779 in tags:
            light_a = ILLUMINANT_KELVIN.get(int(value(50778, "u2")[0]))
            light_b = ILLUMINANT_KELVIN.get(int(value(50779, "u2")[0]))
            if light_a is not None and light_b is not None and light_a != light_b:
                self.light_weight = float(np.clip(
                    (1.0 / kelvin - 1.0 / light_a) / (1.0 / light_b - 1.0 / light_a), 0.0, 1.0))

        self.color_matrix = None
        self.color_matrix_source = None
        if 50721 in tags:
            m1 = srational(50721).reshape(3, 3)
            if 50722 in tags:
                m2 = srational(50722).reshape(3, 3)
                w = self.light_weight if self.light_weight is not None else 0.0
                matrix = m1 * (1.0 - w) + m2 * w
                source = f"ColorMatrix1/2 @ {kelvin:.0f}K (w={w:.3f})"
            else:
                matrix = m1
                source = "ColorMatrix1"
            white = matrix @ np.ones(3)
            if np.all(white > 1e-6):
                # DNG camera space is white balanced, so camera neutral must map to D50.
                self.color_matrix = np.diag(D50_WHITE / white) @ matrix
                self.color_matrix_source = source + " normalized to D50"

        self.look = None
        self.hue_sat = None
        self.map_weight = None
        if 50981 in tags or 50982 in tags:
            self.look = HueSatTable(value(50981, "u4"), value(50982, "f4"), encoding(51108))
        if 52537 in tags:
            raise ValueError("third illuminant hue/saturation maps are not supported")
        if 50937 in tags or 50938 in tags or 50939 in tags:
            dims = value(50937, "u4")
            samples = value(50938, "f4")
            if 50939 in tags:
                second = value(50939, "f4")
                if samples.shape != second.shape:
                    raise ValueError("DCP illuminant tables have different shapes")
                if self.light_weight is None:
                    raise ValueError("unsupported DCP dual-illuminant pair")
                self.map_weight = self.light_weight
                samples = samples * (1.0 - self.map_weight) + second * self.map_weight
            self.hue_sat = HueSatTable(dims, samples, encoding(51107))

        self.curve = value(50940, "f4").reshape(-1, 2) if 50940 in tags else None
        if self.curve is not None:
            x, y = self.curve.T
            if (len(x) < 2 or not np.isfinite(self.curve).all() or np.any(np.diff(x) <= 0)
                    or not np.allclose(self.curve[[0, -1]], [[0, 0], [1, 1]], atol=1e-6)
                    or np.any((y < 0) | (y > 1))):
                raise ValueError("invalid DCP tone curve")
            self.spline = CubicSpline(x, y, bc_type="natural")
        if self.look is None and self.hue_sat is None and self.curve is None:
            raise ValueError("no portable DCP rendering stages found")

    def describe(self) -> dict:
        return {
            "profile_name": self.name,
            "sha256": self.sha256,
            "make": self.make,
            "model": self.model,
            "unique_camera_model": self.unique_camera_model,
            "baseline_exposure_offset": self.baseline_exposure_offset,
            "look_table_dims": self.look.dims if self.look else None,
            "hue_sat_map_dims": self.hue_sat.dims if self.hue_sat else None,
            "tone_curve_points": len(self.curve) if self.curve is not None else 0,
            "color_matrix_source": self.color_matrix_source,
            "color_matrix": None if self.color_matrix is None else self.color_matrix.tolist(),
            "light_weight": self.light_weight,
        }

    def camera_to_xyz(self) -> np.ndarray:
        """White-balanced linear camera RGB -> XYZ (D50)."""
        if self.color_matrix is None:
            raise ValueError(f"{self.name}: DCP has no ColorMatrix1/2; "
                             "camera RGB cannot be mapped to XYZ")
        return self.color_matrix

    def render(self, linear_prophoto: np.ndarray, ev: float = 0.0,
               apply_tone: bool = True) -> np.ndarray:
        """Render linear ProPhoto RGB -> display sRGB 0..1.

        ``apply_tone=False`` skips ProfileToneCurve.  With the camera-linear base
        there is no earlier tone mapping, so ``full`` applies the curve exactly once.
        """
        rgb = np.asarray(linear_prophoto, np.float64)
        if self.hue_sat is not None:
            rgb = self.hue_sat.apply(rgb)
        rgb = np.clip(rgb * (2.0 ** (ev + self.baseline_exposure_offset)), 0.0, 1.0)
        if self.look is not None:
            rgb = self.look.apply(rgb)
        if self.curve is not None and apply_tone:
            # DNG applies ProfileToneCurve per channel (Adobe Camera Raw / DNG SDK),
            # not as a luminance/chroma mix.
            rgb = np.clip(self.spline(np.clip(rgb, 0.0, 1.0)), 0.0, 1.0)
        return np.clip(srgb_encode(rgb @ PROPHOTO_TO_SRGB.T), 0.0, 1.0)

    def render_camera(self, camera01: np.ndarray, use_color_matrix: bool = False,
                      apply_tone: bool = True) -> np.ndarray:
        """White-balanced linear camera RGB (0..1) -> display sRGB 0..1.

        ``use_color_matrix=False`` follows the Sony Look Bridge convention used by
        this profile family: the DCP's ForwardMatrix makes linear ProPhoto equal to
        the white-balanced camera RGB, so the camera RGB feeds the portable tables
        unchanged.  ``True`` runs the Adobe camera -> ColorMatrix -> XYZ (D50) ->
        linear ProPhoto step first.
        """
        cam = np.clip(np.asarray(camera01, np.float64), 0.0, 1.0)
        if use_color_matrix:
            prophoto = (cam @ self.camera_to_xyz().T) @ XYZ_TO_PROPHOTO_D50.T
        else:
            prophoto = cam
        return self.render(prophoto, ev=0.0, apply_tone=apply_tone)
