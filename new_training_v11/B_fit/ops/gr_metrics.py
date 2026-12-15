# -*- coding: utf-8 -*-
"""GR 两槽：new_v2 原条目 vs 拼接候选，对同一新管线 TARGET 的 dE / luma。"""
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
REPO = ROOT.parent
for p in (ROOT, ROOT / "B_fit", REPO / "tools", REPO / "tools" / "look"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import edit_truth as ET  # noqa: E402
import grid405 as G  # noqa: E402
import look_layout  # noqa: E402
import render_18_sheets as R  # noqa: E402
from pipeline import metrics as M  # noqa: E402
from pipeline.replay import decode_entry  # noqa: E402
from pipeline.targets import edit_display01  # noqa: E402

BUNDLES = {
    "new_v2": REPO / "looks" / "a7c_retrained18_new_v2.bin",
    "grfix": REPO / "tmp" / "p2_check" / "newv2_grfix_looks" / "a7c_retrained18_new_v2_grfix.bin",
}
SLOTS = {s: (lid, name, src) for s, lid, name, src in look_layout.LAYOUT if s in (17, 18)}


def entries(path):
    raw = Path(path).read_bytes()
    out = {}
    for i in range(18):
        d = decode_entry(raw[20 + i * 2156: 20 + (i + 1) * 2156])
        out[d["id"]] = d
    return out


def main():
    frame = REPO / "tmp" / "shots" / "DSC09375.ARW"
    lin, look, _ = ET.load(frame, "Standard", scale=R.SCALE)
    lin = np.asarray(lin, np.float64)
    shape = lin.shape
    cam = lin.reshape(-1, 3)
    src = R.to_u8(edit_display01(lin, look), shape)
    bundles = {k: entries(v) for k, v in BUNDLES.items()}

    for slot, (lid, name, (kind, path)) in sorted(SLOTS.items()):
        tgt = R.build_target(kind, path)
        target = R.to_u8(tgt.render(lin, look=(look if tgt.edit_base else None)), shape)
        t01 = target.reshape(-1, 3) / 255.0
        mask = M.luma_mask(t01)
        tl = float(np.mean(G.srgb_to_lab(target.reshape(-1, 3))[:, 0]))
        print(f"\nslot {slot} {name}: target L* {tl:.4f}")
        for tag, ents in bundles.items():
            d = ents[lid]
            pre = ET.student_prefix(cam, d["matrix"], d["gamma96"], d["coef"])
            out = R.to_u8(G.apply_grid(pre, np.asarray(d["grid"], np.int64), "nonlinear"), shape)
            ev = M.evaluate(out.reshape(-1, 3) / 255.0, t01, mask)
            L = float(np.mean(G.srgb_to_lab(out.reshape(-1, 3))[:, 0]))
            print(f"  {tag:8s} dE76 {ev['de76_mean']:6.3f}  dE00 {ev['de00_mean']:6.3f}  "
                  f"L* {L:.4f}  matrix0 {d['matrix'][0]:5d}  rev {d['revision']}")


if __name__ == "__main__":
    main()
