# -*- coding: utf-8 -*-
"""标定 DCP raw 白点：让 DCP 目标平均亮度对齐 cube 在显示域的参考亮度。

背景（docs/29 §9）：DCP raw 路线里 ``white`` 是 RAW 白点分母。v8 把误传的 cube
曝光锚点（0.36-0.80）改回 RAW_WHITE=0.25，灰雾消失，但 0.25 只是物理常数，不是
相机曝光锚点——16 个 DCP 槽的目标 Y 仍比 "cube 挂在 Edit 显示渲染上" 的参考低
0.10-0.20。本脚本逐槽二分 white，使 ``DCP(lin/(FULL14*white))`` 的平均 Y 等于参考
Y（参考彩度不参与求解，彩度仍由 DCP 自己渲染）。

    python -B new_training_v11\analysis\calib_dcp_white.py            # 求解 + 第二帧校验
    python -B new_training_v11\analysis\calib_dcp_white.py --slots 9,10

输出 ``tmp/zv_vs_a7c/dcp_white.json``：{slot: {lid, white, tone, Y, C, refY, refC}}。
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import compare as C  # noqa: E402  复用参考渲染与观感统计
from pipeline.targets import make_target  # noqa: E402

V8_DIR = C.REPO / "tmp" / "grid_nz" / "final_v8_v2"
SHOT_DIR = C.REPO / "new_training_v11" / "vendor" / "recovered" / "shots"
SOLVE_FRAME = SHOT_DIR / "DSC09374.ARW"
CHECK_FRAME = SHOT_DIR / "DSC09316.ARW"
LUMA = np.array([0.2126, 0.7152, 0.0722])


def load_frame(path):
    lin, look, _ = C.ET.load(path, "Standard", scale=C.SCALE)
    lin = np.asarray(lin, np.float64)
    flat = (lin / C.ET.FULL14).reshape(-1, 3)
    mask = flat.max(axis=1) > 0.01
    src = C.edit_display01(lin, look).reshape(-1, 3)
    return lin, look, mask, src


def stats(rgb, mask):
    px = np.clip(np.asarray(rgb, np.float64).reshape(-1, 3), 0.0, 1.0)[mask]
    return float((px @ LUMA).mean()), float((px.max(axis=1) - px.min(axis=1)).mean())


def dcp_target(dcp, tone, white, lin, look, mask):
    tgt = make_target(dcp_path=dcp, dcp_tone=tone, dcp_base="raw", white=white)
    return stats(tgt.render(lin, look=look), mask)


def solve_white(dcp, tone, ref_y, lin, look, mask, lo=0.04, hi=0.40, tol=0.002):
    """white 越大越暗 -> Y 单调递减，按 log 空间二分。"""
    for _ in range(14):
        mid = float(np.sqrt(lo * hi))
        y, _c = dcp_target(dcp, tone, mid, lin, look, mask)
        if abs(y - ref_y) <= tol:
            return mid
        if y > ref_y:
            lo = mid
        else:
            hi = mid
    return float(np.sqrt(lo * hi))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--slots", default="1-16")
    ap.add_argument("--out", default=str(C.LEGACY / "dcp_white.json"))
    args = ap.parse_args()

    wanted = []
    for part in args.slots.split(","):
        a, _, b = part.partition("-")
        wanted.extend(range(int(a), int(b or a) + 1))
    wanted = [s for s in wanted if 1 <= s <= 16]

    lin, look, mask, src = load_frame(SOLVE_FRAME)
    lin2, look2, mask2, src2 = load_frame(CHECK_FRAME)
    print(f"solve frame {SOLVE_FRAME.name}  check frame {CHECK_FRAME.name}", flush=True)

    result = {}
    for slot in wanted:
        lid, _name, _zid, (kind, ref_path) = C.LOOKS[slot - 1]
        fit = json.loads((V8_DIR / f"{lid}.fit.json").read_text(encoding="utf-8"))
        tf = fit["target_fit"]
        dcp, tone = tf["path"], tf.get("tone", "color-only")
        ref_y, ref_c = stats(C.target_zv(kind, ref_path, src), mask)
        white = solve_white(dcp, tone, ref_y, lin, look, mask)
        y, c = dcp_target(dcp, tone, white, lin, look, mask)
        y2, c2 = dcp_target(dcp, tone, white, lin2, look2, mask2)
        ref_y2, ref_c2 = stats(C.target_zv(kind, ref_path, src2), mask2)
        # 保持 v8 已被接受的彩度：亮度抬到参考后 max-min 会自然变大，用 sat 把它拉回
        # 原水平（sat 绕 Rec.709 亮度缩放，不影响刚标好的亮度）。
        c_old = dcp_target(dcp, tone, tf.get("white_point") or C.WHITE, lin, look, mask)[1]
        sat = round(c_old / c, 3) if c > 1e-6 else 1.0
        print(f"{slot:2d} {lid:<12s} tone={tone:<10s} white {white:.4f} | "
              f"Y {y:.3f} (ref {ref_y:.3f}) C {c:.3f} (ref {ref_c:.3f}, "
              f"v8 {c_old:.3f}) sat {sat:.2f} | "
              f"check Y {y2:.3f} (ref {ref_y2:.3f}) C {c2:.3f} (ref {ref_c2:.3f})",
              flush=True)
        result[str(slot)] = dict(lid=lid, tone=tone, dcp=dcp, white=round(white, 5),
                                 Y=round(y, 4), C=round(c, 4), C_v8=round(c_old, 4),
                                 sat=sat, refY=round(ref_y, 4), refC=round(ref_c, 4),
                                 checkY=round(y2, 4), checkRefY=round(ref_y2, 4))

    Path(args.out).write_text(json.dumps(result, indent=1) + "\n", encoding="utf-8")
    print("saved", args.out, flush=True)


if __name__ == "__main__":
    main()
