# -*- coding: utf-8 -*-
"""把 v12 曲线的折点归因到 gamma96 还是 405 网格（只读）。"""
from __future__ import annotations

import json
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
BACKUP = REPO / "backup" / "2026-12-13-training-a7c"
IMPL = REPO / "new_training_v11"
for p in (IMPL, IMPL / "B_fit", REPO / "training", REPO / "tools",
          REPO / "tools" / "look", BACKUP):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import edit_truth as ET  # noqa: E402
import pipeline_model_a7c as PA  # noqa: E402

V = {"V8": REPO / "tmp" / "grid_nz" / "final_v8_v2",
     "V11": REPO / "tmp" / "grid_nz" / "final_v11_v2",
     "V12": REPO / "tmp" / "grid_nz" / "final_v12_v2"}
LOOKS = ["fuji-cc", "fuji-nc", "fuji-velvia"]


def d2max(res):
    y = res.mean(axis=1)
    d2 = np.diff(y, 2)
    m = (y[1:-1] > 0.05) & (y[1:-1] < 0.92)
    return float(np.abs(d2[m]).max()) if m.any() else 0.0


def main():
    n = 600
    ramp = np.linspace(0, 6400, n)[:, None].repeat(3, axis=1) / ET.FULL14
    for lid in LOOKS:
        print(f"\n=== {lid} ===")
        for tag, d in V.items():
            p = d / f"{lid}.json"
            if not p.exists():
                continue
            r = json.load(open(p, encoding="utf-8"))
            g = PA.decode_grid_u32(r["grid_1620"])
            full = PA.forward_recipe(ramp, r)
            ng = dict(r, grid_enabled=False)
            pre = PA.forward_recipe(ramp, ng)
            lim = 40
            nz = int(np.count_nonzero(g))
            near = int(np.sum(np.abs(g) >= lim))
            gy = g.reshape(5, 9, 9, 3)
            rough = float(np.abs(np.diff(gy, axis=0)).mean())
            print("  %-4s d2max pre-grid %.5f  post-grid %.5f  nz %4d  "
                  "|v|>=40 %3d  Y轴相邻节点均差 %.1f"
                  % (tag, d2max(pre), d2max(full), nz, near, rough))


if __name__ == "__main__":
    main()
