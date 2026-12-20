# -*- coding: utf-8 -*-
"""交叉验证：同一份管线输出，分别对自己约定的目标与对方约定的目标算 ΔE00。

动机：A7C 的 cube 目标走 ``cube(camera-linear / white)``（CubeTarget 未传 look），
ZV 的目标走 ``cube(Edit Standard 显示渲染)``。若 A7C 配方在“显示域目标”上也同样贴近，
说明两列的观感差异只是目标约定不同；若明显变差，说明 A7C 配方复现的不是 LUT 的真实观感。
"""
from __future__ import annotations

import json
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import compare as CMP  # noqa: E402
import edit_truth as ET  # noqa: E402
import pipeline_model as PZ  # noqa: E402
import pipeline_model_a7c as PA  # noqa: E402
from pipeline.targets import make_target  # noqa: E402


def main():
    frame = Path(sys.argv[1]) if len(sys.argv) > 1 else \
        CMP.REPO / "new_training_v11" / "vendor" / "recovered" / "shots" / "DSC09374.ARW"
    lin, look, _ = ET.load(frame, "Standard", scale=CMP.SCALE)
    lin = np.asarray(lin, np.float64)
    shape = lin.shape
    flat = (lin / ET.FULL14).reshape(-1, 3)
    src = CMP.edit_display01(lin, look).reshape(-1, 3)
    mask = flat.max(axis=1) > 0.01
    base_zv = np.clip(CMP.F.invert_st_to_base_linear(
        src, PZ.load_reference_calibration()["st_seed_matrix_q10"], PZ.DEFAULT_GAMMA_AXIS),
        0.0, None)

    print(f"{'look':<13s} {'A7C vs OWN':>16s} {'A7C vs DISPLAY':>18s} "
          f"{'ZV vs DISPLAY':>16s} {'ZV vs A7C-own':>16s}")
    for lid, name, (kind, path) in CMP.LOOKS:
        a7c = json.loads((CMP.A7C_DIR / f"{lid}.json").read_text(encoding="utf-8"))
        zv = json.loads((CMP.LEGACY / "zv" / f"{lid}.zvelook").read_text(encoding="utf-8-sig"))
        fit_p = CMP.A7C_DIR / f"{lid}.fit.json"
        fit = json.loads(fit_p.read_text(encoding="utf-8")) if fit_p.exists() else {}
        gm = fit.get("grid_model") or a7c.get("grid_model", "nonlinear")

        own = np.clip(CMP.target_a7c(kind, path, fit, lin, look).reshape(-1, 3), 0, 1)
        # 显示域目标：cube 吃 Edit Standard 渲染；DCP 吃该渲染的线性 ProPhoto
        if kind == "cube":
            disp = np.clip(CMP.C.parse_cube(path).sample(src), 0, 1)
        else:
            tgt = make_target(dcp_path=path, dcp_tone="color-only", dcp_base="edit")
            disp = np.clip(tgt.render(lin, look=look).reshape(-1, 3), 0, 1)

        r_a7c = np.clip(PA.forward_recipe(flat, a7c, grid_model=gm), 0, 1)
        r_zv = np.clip(PZ.forward_recipe(base_zv, zv, grid_model="nonlinear"), 0, 1)

        def de(a, b):
            m, p = CMP.metrics(a, b, mask)
            return f"{m:6.3f}/{p:6.3f}"

        print(f"{lid:<13s} {de(r_a7c, own):>16s} {de(r_a7c, disp):>18s} "
              f"{de(r_zv, disp):>16s} {de(r_zv, own):>16s}", flush=True)


if __name__ == "__main__":
    main()
