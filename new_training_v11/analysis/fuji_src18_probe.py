# -*- coding: utf-8 -*-
"""富士 8 槽两组目标的亮度 sanity check（不写任何设备/产物）。

对比同一帧 ARW 上：
  edit    : 相机 Edit Standard 渲染亮度（参考）
  v14     : snap-v12 目标（Snapseed cube 挂 Edit 渲染 / MTriton DCP）
  src18lin: looks-src-18 富士 cube 按 linear contrast 喂法（白点 RAW_WHITE）
  v11disp : 旧 v11 误喂法（display 域，预期明显偏亮/撞顶）
"""
from __future__ import annotations

import sys
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
IMPL = REPO / "new_training_v11"
ROOT = IMPL.parent
for p in (IMPL, IMPL / "B_fit", ROOT / "tools", ROOT / "tools" / "look"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import edit_truth as ET  # noqa: E402
import look_layout as LL  # noqa: E402
from pipeline.targets import CubeTarget, LinearBase, RAW_WHITE, make_target  # noqa: E402

LUMA = np.array([0.2126, 0.7152, 0.0722])


def stats(rgb):
    y = np.asarray(rgb, np.float64).reshape(-1, 3) @ LUMA
    return dict(mean=float(y.mean()), p05=float(np.percentile(y, 5)),
                p50=float(np.percentile(y, 50)), p95=float(np.percentile(y, 95)),
                p99=float(np.percentile(y, 99)),
                clip=float((y >= 0.98).mean()), floor=float((y <= 0.01).mean()))


def main():
    arw = IMPL / "vendor" / "recovered" / "shots" / "DSC09374.ARW"
    if not arw.exists():
        arw = ROOT / "tmp" / "shots" / "DSC09374.ARW"
    lin, look, _ = ET.load(str(arw), "Standard", scale=8)
    ref = np.clip(np.asarray(look.render(lin), np.float64).reshape(-1, 3) / ET.FULL14, 0, 1)
    print(f"ARW {arw.name}  edit-standard: {stats(ref)}")

    snap9 = LL.SNAP_CUBES / "Fujifilm_CLASSIC_CHROME_Snapseed_sRGB_33.cube"
    fuji_names = ["09-fuji-cc.cube", "10-fuji-nc.cube", "11-fuji-nn.cube",
                  "12-fuji-astia.cube", "13-fuji-velvia.cube", "14-fuji-pnh.cube",
                  "15-fuji-pns.cube", "16-fuji-provia.cube"]
    v14_kinds = {
        9: ("cube", snap9), 10: ("cube", LL.SNAP_CUBES / "Fujifilm_CLASSIC_Neg_Snapseed_sRGB_33.cube"),
        11: ("dcp", LL.MT_DCP / "Sony_ILCE-7CM2_Nostalgic_Negative_MTriton.dcp"),
        12: ("cube", LL.SNAP_CUBES / "Fujifilm_ASTIA_Snapseed_sRGB_33.cube"),
        13: ("cube", LL.SNAP_CUBES / "Fujifilm_Velvia_Snapseed_sRGB_33.cube"),
        14: ("dcp", LL.MT_DCP / "Sony_ILCE-7CM2_Pro_Neg_Hi_MTriton.dcp"),
        15: ("cube", LL.SNAP_CUBES / "Fujifilm_PRO_Neg_Std_Snapseed_sRGB_33.cube"),
        16: ("cube", LL.SNAP_CUBES / "Fujifilm_PROVIA_Snapseed_sRGB_33.cube"),
    }
    src18_dir = REPO / "tools" / "looks-src-18"
    print(f"\nRAW_WHITE={RAW_WHITE:.6f}")
    for i, name in enumerate(fuji_names, start=9):
        cube18 = src18_dir / name
        # 新：linear contrast 喂法（cube_base=linear -> edit_base=False，不传 look）
        new_t = CubeTarget(LinearBase(RAW_WHITE), cube18, input_space="linear",
                           edit_base=False)
        new = new_t.render(lin)
        # 旧 v11：display 域喂法（同样 scene-linear 基座）
        old_t = CubeTarget(LinearBase(RAW_WHITE), cube18, input_space="display",
                           edit_base=False)
        old = old_t.render(lin)
        kind, path = v14_kinds[i]
        if kind == "cube":
            t = CubeTarget(LinearBase(RAW_WHITE), path, input_space="display",
                           edit_base=True)
            v14 = t.render(lin, look=look)
        else:
            t = make_target(dcp_path=path, dcp_base="raw", dcp_tone="color-only",
                            white=RAW_WHITE)
            v14 = t.render(lin, look=None)
        print(f"\n[{i:2d}] {name}")
        print(f"  new  linear : {stats(new)}")
        print(f"  v11  display: {stats(old)}")
        print(f"  v14         : {stats(v14)}")


if __name__ == "__main__":
    main()
