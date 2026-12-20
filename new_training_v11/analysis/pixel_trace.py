# -*- coding: utf-8 -*-
"""打印 fuji-nc 离群像素的逐级取值（lin / stage2 / pre / post / tgt）。"""
import json
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
ROOT = REPO / "new_training_v11"
for _p in (ROOT, ROOT / "B_fit", REPO / "tools", REPO / "tools" / "look"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import edit_truth as ET  # noqa: E402
import grid405 as G  # noqa: E402
from pipeline import metrics as MET  # noqa: E402
from pipeline.replay import unpack_grid, _schema  # noqa: E402
from pipeline.targets import CubeTarget, LinearBase, RAW_WHITE  # noqa: E402
from look_layout import LAYOUTS  # noqa: E402

DIR = REPO / "tmp" / "grid_nz" / "refine_fail3"
REF_T = json.loads((REPO / "tools" / "look" / "a7c_calibration.json").read_text(encoding="utf-8"))["reference_t"]
ROT = _schema()._rot_model
SHOT = ROOT / "vendor" / "recovered" / "shots" / "DSC09374.ARW"

lid = "fuji-nc"
layout = next(v for _s, l, _n, v in LAYOUTS["snap-v12"] if l == lid)
r = json.loads((DIR / f"{lid}.json").read_text(encoding="utf-8"))
mat = np.asarray(r["matrix"], np.int64)
gam = np.asarray(r["gamma96"], np.int64)
coef8 = np.asarray([int(b) + int(t) for b, t in zip(r["coef24"][:8], ROT(list(REF_T)))], np.int64)
grid = unpack_grid(r["grid_1620"])
tgt_obj = CubeTarget(LinearBase(RAW_WHITE), layout[1], input_space="display", edit_base=True)

lin, look, _ = ET.load(SHOT, "Standard", scale=8)
lin = np.asarray(lin, np.float64)
flat = lin.reshape(-1, 3)
tgt = tgt_obj.render(lin, look=look).reshape(-1, 3)
pre = ET.student_prefix(flat, mat, gam, coef8)
post = G.apply_grid(pre, grid, "linear")
d = MET.delta_e00_from_lab(G.srgb_to_lab(G.to8(post)), G.srgb_to_lab(G.to8(tgt)))
s2 = ET.apply_gamma96(ET.apply_matrix(flat / ET.FULL14, mat), gam)

print("mat", mat.tolist())
print("coef8", coef8.tolist())
print("grid neutral dY", grid[[40, 121, 202, 283, 364], 0].tolist())
order = np.argsort(-d)[:6]
for i in order:
    px = flat[i] / ET.FULL14
    print(f"\npix {i} dE00={d[i]:.2f}")
    print("  lin01 ", np.round(px, 4).tolist())
    print("  stage2", np.round(s2[i], 4).tolist())
    print("  pre   ", np.round(pre[i], 4).tolist())
    print("  post  ", np.round(post[i], 4).tolist(), "8bit", np.round(G.to8(post[i])).tolist())
    print("  tgt   ", np.round(tgt[i], 4).tolist(), "8bit", np.round(G.to8(tgt[i])).tolist())
