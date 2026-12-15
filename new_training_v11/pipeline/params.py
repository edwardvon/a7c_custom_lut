"""Style-pack loading and the frozen parameter container used by the pipeline."""
from __future__ import annotations

import hashlib
import json
from dataclasses import dataclass
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
PACK_DIR = REPO / "tmp" / "new_training" / "wb"
VENDOR_PACK_DIR = REPO / "new_training" / "vendor" / "recovered"


@dataclass(frozen=True)
class Pack:
    """The on-camera parameter set: stages 1-2 tables, WB axis, poly and shared grid."""

    style: str
    matrix_q10: np.ndarray          # (9,) int  row-major, /1024
    gamma96: np.ndarray             # (96,) int 10-bit
    y_day: np.ndarray               # (8,) WB reference point
    direction: np.ndarray           # (8,) WB axis direction
    denom: float                    # ||axis||^2
    deg: int                        # deployed polynomial degree
    poly: np.ndarray                # (deg+1, 8) float
    grid: np.ndarray                # (405, 3) int
    edit_version: str | None = None
    edit_sha: str | None = None
    source: str | None = None

    def coef8_for(self, ycc) -> tuple[float, float, np.ndarray]:
        """Project ``ycc_params`` onto the WB axis and evaluate the coef8 polynomial."""
        delta = np.asarray(ycc, np.float64) - self.y_day
        t = float(delta @ self.direction / self.denom)
        off_axis = float(np.linalg.norm(delta - t * self.direction))
        powers = np.array([t ** k for k in range(self.deg + 1)], np.float64)
        coef = np.rint(powers @ self.poly).ravel().astype(np.int64)
        return t, off_axis, coef

    def hash(self) -> str:
        payload = dict(
            style=self.style,
            matrix_q10=self.matrix_q10.tolist(),
            gamma96=self.gamma96.tolist(),
            axis=dict(y_day=self.y_day.tolist(), direction=self.direction.tolist(),
                      denom=self.denom),
            deg=self.deg, poly=self.poly.tolist(),
            grid=self.grid.tolist(),
        )
        blob = json.dumps(payload, sort_keys=True, separators=(",", ":"))
        return hashlib.sha256(blob.encode("utf-8")).hexdigest()


def default_pack_path(style: str) -> Path:
    name = f"coef8_wb_{style}.json"
    local = PACK_DIR / name
    return local if local.exists() else VENDOR_PACK_DIR / name


def load_pack(path, style: str | None = None) -> Pack:
    path = Path(path)
    data = json.loads(path.read_text(encoding="utf-8"))
    if style is not None and data.get("style") != style:
        raise SystemExit(f"pack style {data.get('style')!r} != requested {style!r}")
    table = data.get("table") or {}
    shared = data.get("shared_grid") or {}
    axis = data.get("axis") or {}
    deg = int(data["deployed_deg"])
    poly = np.asarray(data["models"][str(deg)]["poly"], np.float64)

    pack = Pack(
        style=str(data["style"]),
        matrix_q10=np.asarray(table["matrix_q10"], np.int64),
        gamma96=np.asarray(table["gamma96"], np.int64),
        y_day=np.asarray(axis["y_day"], np.float64),
        direction=np.asarray(axis["direction"], np.float64),
        denom=float(axis["denom"]),
        deg=deg,
        poly=poly,
        grid=np.asarray(shared["grid"], np.int64),
        edit_version=data.get("edit_version"),
        edit_sha=data.get("edit_arm64_sha256"),
        source=str(path),
    )
    _validate(pack)
    return pack


def _validate(pack: Pack) -> None:
    if pack.matrix_q10.shape != (9,):
        raise ValueError(f"matrix_q10 shape {pack.matrix_q10.shape} != (9,)")
    if pack.gamma96.shape != (96,):
        raise ValueError(f"gamma96 shape {pack.gamma96.shape} != (96,)")
    if pack.grid.shape != (405, 3):
        raise ValueError(f"grid shape {pack.grid.shape} != (405, 3)")
    if pack.poly.shape != (pack.deg + 1, 8) or pack.y_day.shape != (8,) \
            or pack.direction.shape != (8,):
        raise ValueError("axis/poly shapes do not match the 8-coefficient model")
