"""Calibrate per-slot exposure & saturation against the camera's own Standard JPEG.

Reports the scale needed so the look target matches the camera JPEG's midtone
brightness (EV) and chroma (ratio).  Read-only.
"""
import sys
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "new_training_v11"))
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tools" / "look"))

import edit_truth as ET
import look_layout
from pipeline.targets import apply_cube, load_cube, PROPHOTO_GAMMA
from pipeline.dcp import srgb_encode, srgb_decode, SRGB_TO_PROPHOTO, PROPHOTO_TO_SRGB

ANCHORS = {1: 0.40, 2: 0.40, 3: 0.40, 4: 0.55, 5: 0.55, 6: 0.60, 7: 0.65,
           8: 0.80, 9: 0.36, 10: 0.38, 11: 0.40, 12: 0.38, 13: 0.38,
           14: 0.36, 15: 0.38, 16: 0.38}
CUBES = {}
Y = np.array([0.2126, 0.7152, 0.0722])


def render(lin, kind, path, white):
    if path not in CUBES:
        CUBES[path] = load_cube(path)
    size, dmin, dmax, table = CUBES[path]
    display = srgb_encode(np.clip(lin / white, 0.0, 1.0))
    if kind == "cube_pp":
        coded = np.clip(srgb_decode(display) @ SRGB_TO_PROPHOTO.T, 0, 1) ** (1.0 / PROPHOTO_GAMMA)
        out = apply_cube(coded, size, dmin, dmax, table)
        back = np.clip(out, 0, None) ** PROPHOTO_GAMMA
        return srgb_encode(np.clip(back @ PROPHOTO_TO_SRGB.T, 0, 1))
    return apply_cube(display, size, dmin, dmax, table)


frame = ROOT / "baseline" / "iso100.arw"
jpg_path = ROOT / "baseline" / "iso100.jpg"
lin, look, _ = ET.load(frame, "Standard", scale=8)
lin = np.asarray(lin, np.float64)
shape = lin.shape
cam = lin.reshape(-1, 3) / ET.FULL14

im = Image.open(jpg_path).convert("RGB").resize((shape[1], shape[0]), Image.LANCZOS)
ref = np.asarray(im, np.float64).reshape(-1, 3) / 255.0

yl = ref @ Y
mid = (yl > 0.15) & (yl < 0.90)

print(f"frame {frame.name} shape {shape}  mid pixels {mid.sum()}")
print("slot look         target_luma ref_luma  ev_needed  chroma_t chroma_ref sat_needed")
for slot, lid, name, (kind, path) in look_layout.LAYOUT:
    if kind == "dcp":
        continue
    tgt = render(cam, kind, path, ANCHORS[slot])
    yt = tgt @ Y
    ev = np.log2(np.median(yl[mid]) / max(np.median(yt[mid]), 1e-6))
    ct = tgt[mid] - yt[mid][:, None]
    cr = ref[mid] - yl[mid][:, None]
    ratio = np.abs(cr).mean() / max(np.abs(ct).mean(), 1e-9)
    print(f"{slot:4d} {name:12s} {np.median(yt[mid]):.3f}    {np.median(yl[mid]):.3f}   "
          f"{ev:+.2f}      {np.abs(ct).mean():.4f}   {np.abs(cr).mean():.4f}   {ratio:.2f}")
