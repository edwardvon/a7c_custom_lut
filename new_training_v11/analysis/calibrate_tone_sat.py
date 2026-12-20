"""Per-slot tone/saturation calibration vs the camera Standard JPEG (same raw).

Beyond median EV, report the percentile spread and clip fractions so we can tell
an exposure offset (whole histogram shifted) from a contrast crush (midtones
pulled to both ends -> dead white / dead black).  Read-only.
"""
import sys
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
for p in (ROOT / "new_training_v11", ROOT, ROOT / "tools", ROOT / "tools" / "look"):
    sys.path.insert(0, str(p))

import edit_truth as ET  # noqa: E402
import look_layout  # noqa: E402
from pipeline.targets import apply_cube, load_cube, PROPHOTO_GAMMA  # noqa: E402
from pipeline.dcp import srgb_encode, srgb_decode, SRGB_TO_PROPHOTO, PROPHOTO_TO_SRGB  # noqa: E402

ANCHORS = {1: 0.40, 2: 0.40, 3: 0.40, 4: 0.55, 5: 0.55, 6: 0.60, 7: 0.65,
           8: 0.80, 9: 0.36, 10: 0.38, 11: 0.40, 12: 0.38, 13: 0.38,
           14: 0.36, 15: 0.38, 16: 0.38}
CUBES, Y = {}, np.array([0.2126, 0.7152, 0.0722])


def render(lin, kind, path, white, ev=0.0, sat=1.0):
    if path not in CUBES:
        CUBES[path] = load_cube(path)
    size, dmin, dmax, table = CUBES[path]
    disp = srgb_encode(np.clip(lin * (2.0 ** ev) / white, 0.0, 1.0))
    if kind == "cube_pp":
        coded = np.clip(srgb_decode(disp) @ SRGB_TO_PROPHOTO.T, 0, 1) ** (1.0 / PROPHOTO_GAMMA)
        out = apply_cube(coded, size, dmin, dmax, table)
        back = np.clip(out, 0, None) ** PROPHOTO_GAMMA
        rgb = srgb_encode(np.clip(back @ PROPHOTO_TO_SRGB.T, 0, 1))
    else:
        rgb = apply_cube(disp, size, dmin, dmax, table)
    if sat != 1.0:
        y = rgb @ Y
        rgb = np.clip(y[:, None] + (rgb - y[:, None]) * sat, 0, 1)
    return rgb


def stats(t, ref):
    def pc(x):
        return np.percentile(x, [10, 50, 90])
    tp, rp = pc(t), pc(ref)
    return dict(t10=tp[0], t50=tp[1], t90=tp[2], r10=rp[0], r50=rp[1], r90=rp[2],
                t_hi=float((t > 0.985).mean()), r_hi=float((ref > 0.985).mean()),
                t_lo=float((t < 0.015).mean()), r_lo=float((ref < 0.015).mean()))


frame, jpg_path = ROOT / "baseline" / "iso100.arw", ROOT / "baseline" / "iso100.jpg"
lin, look, _ = ET.load(frame, "Standard", scale=8)
lin = np.asarray(lin, np.float64)
shape = lin.shape
cam = lin.reshape(-1, 3) / ET.FULL14
ref = np.asarray(Image.open(jpg_path).convert("RGB").resize(
    (shape[1], shape[0]), Image.LANCZOS), np.float64).reshape(-1, 3) / 255.0
yr, yc = ref @ Y, cam @ Y
mid = (yr > 0.15) & (yr < 0.90)
m = mid

print(f"frame {frame.name} mid px {m.sum()}")
print("slot look         eV   sat  |  T p10/50/90      CAM p10/50/90    | hi%T  hi%C  lo%T  lo%C  contT contC")
for slot, lid, name, (kind, path) in look_layout.LAYOUT:
    if kind == "dcp":
        continue
    base = render(cam, kind, path, ANCHORS[slot])
    yt = base @ Y
    ev = float(np.log2(np.median(yr[m]) / max(np.median(yt[m]), 1e-6)))
    ct = base[m] - yt[m][:, None]
    cr = ref[m] - yr[m][:, None]
    sat = float(np.abs(cr).mean() / max(np.abs(ct).mean(), 1e-9))
    # spread ratio target vs camera (p90-p10); >1.3 = contrast crush
    sp_t = np.percentile(yt, 90) - np.percentile(yt, 10)
    sp_c = np.percentile(yr, 90) - np.percentile(yr, 10)
    s = stats(yt, yr)
    print(f"{slot:4d} {name:12s} {ev:+.2f} {sat:.2f} | "
          f"{s['t10']:.2f}/{s['t50']:.2f}/{s['t90']:.2f}   "
          f"{s['r10']:.2f}/{s['r50']:.2f}/{s['r90']:.2f} | "
          f"{s['t_hi']*100:4.1f} {s['r_hi']*100:4.1f} {s['t_lo']*100:4.1f} {s['r_lo']*100:4.1f} "
          f" {sp_t/sp_c:.2f}  ")
