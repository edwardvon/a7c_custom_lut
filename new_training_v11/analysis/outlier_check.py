# -*- coding: utf-8 -*-
"""定位 fuji-nc / fuji-velvia 的 de00_max 离群像素落在什么区域。"""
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
BASE = REPO / "tmp" / "grid_nz" / "final_v12_v2"
REF_T = json.loads((REPO / "tools" / "look" / "a7c_calibration.json").read_text(encoding="utf-8"))["reference_t"]
ROT = _schema()._rot_model
SHOTS = [ROOT / "vendor" / "recovered" / "shots" / n for n in ("DSC09288.ARW", "DSC09316.ARW", "DSC09374.ARW")]

for lid in ("fuji-nc", "fuji-velvia"):
    layout = next(v for _s, l, _n, v in LAYOUTS["snap-v12"] if l == lid)
    r = json.loads((DIR / f"{lid}.json").read_text(encoding="utf-8"))
    rb = json.loads((BASE / f"{lid}.json").read_text(encoding="utf-8"))
    mat = np.asarray(r["matrix"], np.int64)
    gam = np.asarray(r["gamma96"], np.int64)
    coef8 = np.asarray([int(b) + int(t) for b, t in zip(r["coef24"][:8], ROT(list(REF_T)))], np.int64)
    grid = unpack_grid(r["grid_1620"])
    gridb = unpack_grid(rb["grid_1620"])
    tgt_obj = CubeTarget(LinearBase(RAW_WHITE), layout[1], input_space="display", edit_base=True)
    for shot in SHOTS:
        lin, look, _ = ET.load(shot, "Standard", scale=8)
        lin = np.asarray(lin, np.float64)
        lin_s = lin.reshape(-1, 3)
        tgt = tgt_obj.render(lin, look=look).reshape(-1, 3)
        pre = ET.student_prefix(lin_s, mat, gam, coef8)
        for tag, gr in (("base", gridb), ("ref", grid)):
            post = G.apply_grid(pre, gr, "linear")
            lp, lt = G.srgb_to_lab(G.to8(post)), G.srgb_to_lab(G.to8(tgt))
            d = MET.delta_e00_from_lab(lp, lt)
            i = int(np.argmax(d))
            y = float(np.asarray([0.2126, 0.7152, 0.0722]) @ tgt[i])
            print("%-12s %-11s %-12s max=%6.2f  tgtRGB=(%3.0f,%3.0f,%3.0f) tgtY=%.3f  "
                  "postRGB=(%3.0f,%3.0f,%3.0f)  >10:%d >15:%d" % (
                      lid, tag, shot.name, d[i],
                      *(G.to8(tgt[i])), y, *(G.to8(post[i])),
                      int((d > 10).sum()), int((d > 15).sum())))
