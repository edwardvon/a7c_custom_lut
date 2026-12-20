# -*- coding: utf-8 -*-
"""DCP 路线体检：直接渲染 11 个候选 DCP 目标，看 Y/C 是否天然落在带内。"""
from __future__ import annotations

import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(REPO / "new_training_v11"))

import compare as CMP  # noqa: E402
from chroma_domain import app, old_recipes  # noqa: E402
from look_layout import LAYOUT_DCP  # noqa: E402
from pipeline.targets import edit_display01, make_target  # noqa: E402

ET = CMP.ET
PA = CMP.PA
FRAME = REPO / "new_training_v11" / "vendor" / "recovered" / "shots" / "DSC09374.ARW"
NEW = REPO / "tmp" / "grid_nz" / "final_v4_v2mix"


def main() -> None:
    base = sys.argv[1] if len(sys.argv) > 1 else "edit"
    tone = sys.argv[2] if len(sys.argv) > 2 else "color-only"
    lin, look, _ = ET.load(FRAME, "Standard", scale=4)
    lin = np.asarray(lin, np.float64)
    flat = (lin / ET.FULL14).reshape(-1, 3)
    src = np.clip(edit_display01(lin, look).reshape(-1, 3), 0.0, 1.0)
    mask = flat.max(axis=1) > 0.01
    sy, sc = app(src, mask)
    old = old_recipes()
    print(f"frame {FRAME.name}  SRC Y {sy:.3f} C {sc:.3f}  dcp_base={base} tone={tone}",
          flush=True)
    print(f"{'slot':<5s}{'look':<12s}{'kind':<6s}{'tgtY':>7s}{'tgtC':>7s}"
          f"{'v4Y':>7s}{'v4C':>6s}{'V3.2C':>7s}", flush=True)
    for slot, lid, name, (kind, path) in LAYOUT_DCP:
        if kind != "dcp":
            continue
        tgt = np.clip(make_target(dcp_path=path, dcp_tone=tone,
                                  dcp_base=base).render(lin, look=look).reshape(-1, 3),
                      0.0, 1.0)
        ty, tc = app(tgt, mask)
        rec = __import__("json").loads((NEW / f"{lid}.json").read_text(encoding="utf-8"))
        fp = NEW / f"{lid}.fit.json"
        fit = __import__("json").loads(fp.read_text(encoding="utf-8")) if fp.exists() else {}
        gm = fit.get("grid_model") or rec.get("grid_model", "nonlinear")
        v4 = np.clip(PA.forward_recipe(flat, rec, grid_model=gm), 0.0, 1.0)
        vy, vc = app(v4, mask)
        v32 = np.clip(PA.forward_recipe(flat, old[lid], grid_model=gm), 0.0, 1.0)
        _y32, c32 = app(v32, mask)
        print(f"{slot:<5d}{lid:<12s}{kind:<6s}{ty:7.3f}{tc:7.3f}"
              f"{vy:7.3f}{vc:6.3f}{c32:7.3f}", flush=True)


if __name__ == "__main__":
    main()
