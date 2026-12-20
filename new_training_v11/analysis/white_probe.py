# -*- coding: utf-8 -*-
"""看 Edit 渲染在该像素是什么值，以及 cube 在白点附近映射成什么。"""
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
from pipeline.targets import CubeTarget, LinearBase, RAW_WHITE, edit_display01  # noqa: E402

DIR = REPO / "tmp" / "grid_nz" / "refine_fail3"
SHOT = ROOT / "vendor" / "recovered" / "shots" / "DSC09374.ARW"
lid = "fuji-nc"
cube = REPO.parent / "tools" / "luts" / "Fujifilm_Snapseed_sRGB_LUTs" / "Fujifilm_CLASSIC_Neg_Snapseed_sRGB_33.cube"
tgt_obj = CubeTarget(LinearBase(RAW_WHITE), cube, input_space="display", edit_base=True)

lin, look, _ = ET.load(SHOT, "Standard", scale=8)
lin = np.asarray(lin, np.float64)
flat = lin.reshape(-1, 3)
ed = edit_display01(lin, look)
for i in (229267, 243550, 243549):
    print("pix", i, "lin01", np.round(flat[i] / ET.FULL14, 4).tolist(),
          "edit01", np.round(ed[i], 4).tolist(), "edit8", np.round(ed[i] * 255).tolist())

tab = np.asarray(tgt_obj.table)
print("cube size", tgt_obj.size, "shape", tab.shape)
# corners: index (r,g,b) flat order = ((r*N + g)*N + b)
N = int(tgt_obj.size)
for c in ((1.0, 1.0, 1.0), (0.99, 0.99, 0.99), (0.9, 0.9, 0.9), (0.42, 0.87, 0.98)):
    idx = [int(round(v * (N - 1))) for v in c]
    val = tab[(idx[0] * N + idx[1]) * N + idx[2]]
    print("cube at", c, "->", np.round(val, 4).tolist(), np.round(val * 255).tolist())
