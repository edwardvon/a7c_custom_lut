"""Self-contained standard DCP (DNG Camera Profile) reader and portable look renderer.

Supports HueSatMap (single or dual illuminant), LookTable, and ProfileToneCurve.
Only portable look/color tables are applied; camera-specific calibration matrices are ignored.

Ported from the ZV-E10 blueprint (training/dcp_reader.py); the only change is the
import target (pipeline_model_a7c). Rendering math is unchanged.
"""
from __future__ import annotations

from hashlib import sha256
from pathlib import Path
import struct

import numpy as np
from scipy.interpolate import CubicSpline

from pipeline_model_a7c import PROPHOTO_TO_SRGB, hsv_to_rgb, rgb_to_hsv, srgb_decode, srgb_encode

ILLUMINANT_KELVIN = {
    1: 5500, 2: 4230, 3: 2850, 4: 5500, 9: 5500, 10: 6500, 11: 7500,
    12: 6430, 13: 5000, 14: 4150, 15: 3450, 16: 2940, 17: 2856, 18: 4874,
    19: 6774, 20: 5503, 21: 6504, 22: 7504, 23: 5003, 24: 3200,
}

_TIFF_TYPE_SIZES = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 6: 1, 7: 1, 8: 2, 9: 4, 10: 8, 11: 4, 12: 8}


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
    if magic not in (42, 0x4352):  # classic TIFF (42) or DNG/DCP ('CR')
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
        unit = _TIFF_TYPE_SIZES.get(kind, 0)
        size = num * unit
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
        if not np.isfinite(data).all() or np.any(data[1::3] < 0) or np.any(data[2::3] < 0):
            raise ValueError("invalid DCP hue/saturation samples")
        self.dims = (nh, ns, nv)
        self.data = data.reshape(nv, nh, ns, 3)
        self.encoding = int(encoding)

    def apply(self, rgb: np.ndarray) -> np.ndarray:
        nh, ns, nv = self.dims
        clipped = np.clip(rgb, 0.0, 1.0)
        work = srgb_encode(clipped) if self.encoding else clipped
        h, s, v = rgb_to_hsv(work).T
        coords = np.array([h * nh / 360.0, s * (ns - 1), v * (nv - 1)])
        lower = np.minimum(np.floor(coords).astype(int), [[nh - 1], [ns - 2], [max(0, nv - 2)]])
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


class DcpTarget:
    def __init__(self, path: Path | str, kelvin: float = 5200.0, *, profile_bytes: bytes | None = None):
        path = Path(path)
        raw = path.read_bytes() if profile_bytes is None else profile_bytes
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

        self.name = text(50936) or path.stem
        self.copyright = text(50942)
        self.baseline_exposure_offset = 0.0
        if 51109 in tags:
            kind, _, data = tags[51109]
            if kind == 10 and len(data) >= 8:  # SRATIONAL
                num, den = struct.unpack(endian + "ii", data[:8])
                if den != 0:
                    self.baseline_exposure_offset = float(num) / float(den)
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
                light_a = ILLUMINANT_KELVIN.get(int(value(50778, "u2")[0]))
                light_b = ILLUMINANT_KELVIN.get(int(value(50779, "u2")[0]))
                if light_a is None or light_b is None or light_a == light_b:
                    raise ValueError("unsupported DCP dual-illuminant pair")
                self.map_weight = float(np.clip(
                    (1.0 / kelvin - 1.0 / light_a) / (1.0 / light_b - 1.0 / light_a), 0.0, 1.0
                ))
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
            "baseline_exposure_offset": self.baseline_exposure_offset,
            "look_table_dims": self.look.dims if self.look else None,
            "hue_sat_map_dims": self.hue_sat.dims if self.hue_sat else None,
            "tone_curve_points": len(self.curve) if self.curve is not None else 0,
        }

    def render(self, linear_prophoto: np.ndarray, ev: float = 0.0) -> np.ndarray:
        """Render linear ProPhoto RGB -> sRGB [0..1]."""
        rgb = np.asarray(linear_prophoto, dtype=np.float64)
        if self.hue_sat is not None:
            rgb = self.hue_sat.apply(rgb)
        rgb = np.clip(rgb * (2.0 ** (ev + self.baseline_exposure_offset)), 0.0, 1.0)
        if self.look is not None:
            rgb = self.look.apply(rgb)
        if self.curve is not None:
            lo, hi = rgb.min(1), rgb.max(1)
            mix = np.divide(rgb - lo[:, None], (hi - lo)[:, None],
                            out=np.zeros_like(rgb), where=(hi - lo)[:, None] > 1e-12)
            lo = np.clip(self.spline(lo), 0.0, 1.0)
            hi = np.clip(self.spline(hi), 0.0, 1.0)
            rgb = lo[:, None] + mix * (hi - lo)[:, None]
        return np.clip(srgb_encode(rgb @ PROPHOTO_TO_SRGB.T), 0.0, 1.0)
