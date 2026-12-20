# -*- coding: utf-8 -*-
"""平滑渐变上的"色块/噪点"定量探针（只读）。

对同一条合成平滑渐变，分别渲染：
  EDIT   源：A7C Edit Standard 显示渲染（无 LUT）
  TGT    v12 目标：Snapseed 富士 cube 套在 EDIT 上
  V12    v12 配方（fuji-cc 8 槽之一）走四段模型
  V8     v8 配方（同一 look 的 DCP 目标版本）走四段模型
输出：一阶斜率、二阶差分尖峰（分段折线的折点）、重复码平台长度、
      模型对目标的残差高频分量。
"""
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
from pipeline.targets import CubeTarget, LinearBase  # noqa: E402

SNAP = REPO.parent / "tools" / "luts" / "Fujifilm_Snapseed_sRGB_LUTs"
WHITE = 0.250015
ARW = IMPL / "vendor" / "recovered" / "shots" / "DSC09374.ARW"
V12 = REPO / "tmp" / "grid_nz" / "final_v12_v2"
V11 = REPO / "tmp" / "grid_nz" / "final_v11_v2"
V8 = REPO / "tmp" / "grid_nz" / "final_v8_v2"

LOOKS = [("fuji-cc", "Fujifilm_CLASSIC_CHROME_Snapseed_sRGB_33.cube"),
         ("fuji-nc", "Fujifilm_CLASSIC_Neg_Snapseed_sRGB_33.cube"),
         ("fuji-velvia", "Fujifilm_Velvia_Snapseed_sRGB_33.cube")]


def surf(res, name):
    """一阶/二阶差分与平台统计。res: (N,3) display sRGB 0..1"""
    y = res.mean(axis=1)
    d1 = np.diff(y)
    d2 = np.diff(d1)
    # 只统计中间调有效区（避免端点截断）
    m1 = (y[:-1] > 0.02) & (y[:-1] < 0.95)
    m2 = (y[1:-1] > 0.02) & (y[1:-1] < 0.95)
    d2m = np.abs(d2[m2])
    idx = np.argsort(np.abs(np.where(m2, d2, 0.0)))[-4:][::-1]
    peaks = ", ".join("%.2f" % y[i + 1] for i in idx)
    # 局部斜率（5 点窗口）最大/最小，只在中间调
    w = 5
    yc = np.convolve(y, np.ones(w) / w, mode="valid")
    slope = np.gradient(yc)
    sm = (yc > 0.10) & (yc < 0.85)
    code = np.round(np.clip(res, 0, 1) * 255).astype(np.int32)
    run, best = 1, 1
    for i in range(1, len(code)):
        if np.array_equal(code[i], code[i - 1]):
            run += 1
            best = max(best, run)
        else:
            run = 1
    return dict(name=name, d1_max=float(np.max(np.abs(d1[m1]))),
                d2_p95=float(np.percentile(d2m, 95)) if d2m.size else 0.0,
                d2_max=float(d2m.max()) if d2m.size else 0.0,
                peaks=peaks,
                slope_min=float(slope[sm].min()) if sm.any() else 0.0,
                slope_max=float(slope[sm].max()) if sm.any() else 0.0,
                plateau=int(best), uniq=int(len(np.unique(code[:, 0]))))


def hf(res, ref):
    """模型对目标的残差及其高频分量（相邻样本残差差的 RMS）。"""
    r = res - ref
    return dict(res_abs=float(np.mean(np.abs(r))),
                res_max=float(np.max(np.abs(r))),
                hf=float(np.sqrt(np.mean(np.diff(r, axis=0) ** 2))))


def grad_gain(res, levels=(0.15, 0.30, 0.45, 0.60, 0.75)):
    """输出域各亮度的局部斜率 d(display)/d(base)，即噪声放大倍数。"""
    y = res.mean(axis=1)
    db = 6400.0 / 16383.0 / (len(y) - 1)
    d = np.gradient(y) / db
    out = []
    for L in levels:
        i = int(np.argmin(np.abs(y - L)))
        out.append(float(d[max(1, i - 1):i + 2].mean()))
    return out


def mid_plateau(res):
    """中间调 8-bit 平台：最长同码连续长度 / 跳码次数。"""
    y = res.mean(axis=1)
    code = np.round(np.clip(res, 0, 1) * 255).astype(np.int32)[:, 1]
    m = np.where((y > 0.10) & (y < 0.85))[0]
    c = code[m]
    run, best, jumps = 1, 1, 0
    for i in range(1, len(c)):
        if c[i] == c[i - 1]:
            run += 1
            best = max(best, run)
        else:
            if abs(c[i] - c[i - 1]) > 1:
                jumps += 1
            run = 1
    return best, jumps


def main():
    lin, look, _ = ET.load(ARW, "Standard", scale=16)
    h, w = lin.shape[:2]
    ramp = np.linspace(0.0, 6400.0, w)
    lin_ramp = np.zeros_like(lin)
    lin_ramp[:, :, 0] = ramp[None, :]
    lin_ramp[:, :, 1] = ramp[None, :]
    lin_ramp[:, :, 2] = ramp[None, :]

    edit = np.clip(look.render(lin_ramp).reshape(-1, 3) / ET.FULL14, 0, 1)
    edit = edit.reshape(h, w, 3)[0]

    base = LinearBase(white=WHITE)
    for lid, cube in LOOKS:
        cpath = SNAP / cube
        tgt = CubeTarget(base, cpath, input_space="display", edit_base=True)
        t = tgt.render(lin_ramp, look=look).reshape(h, w, 3)[0]

        flat = lin_ramp.reshape(-1, 3) / ET.FULL14
        r12 = json.load(open(V12 / f"{lid}.json", encoding="utf-8"))
        r8 = json.load(open(V8 / f"{lid}.json", encoding="utf-8"))
        o12 = PA.forward_recipe(flat, r12).reshape(h, w, 3)[0]
        o8 = PA.forward_recipe(flat, r8).reshape(h, w, 3)[0]
        o11 = None
        p11 = V11 / f"{lid}.json"
        if p11.exists():
            o11 = PA.forward_recipe(flat, json.load(open(p11, encoding="utf-8"))).reshape(h, w, 3)[0]

        print(f"\n=== {lid} ===")
        rows = [(edit, "EDIT"), (t, "TGT"), (o12, "V12"), (o8, "V8")]
        if o11 is not None:
            rows.insert(3, (o11, "V11"))
        for res, nm in rows:
            s = surf(res, nm)
            print("  %-4s d1max %.4f  d2p95 %.5f d2max %.5f  slope[%.2f,%.2f]"
                  "  uniq %3d  kinks@%s"
                  % (s["name"], s["d1_max"], s["d2_p95"], s["d2_max"],
                     s["slope_min"], s["slope_max"], s["uniq"], s["peaks"]))
        print("  V12 vs TGT:", {k: round(v, 5) for k, v in hf(o12, t).items()})
        print("  V8  vs TGT:", {k: round(v, 5) for k, v in hf(o8, t).items()})
        g_edit = grad_gain(edit)
        p_edit, j_edit = mid_plateau(edit)
        p_tgt, j_tgt = mid_plateau(t)
        p_12, j_12 = mid_plateau(o12)
        g_12 = grad_gain(o12)
        print("  grad(EDIT) %s  TGT/EDIT %s  V12/EDIT %s"
              % (["%.2f" % v for v in g_edit],
                 ["%.2f" % (a / b) for a, b in zip(grad_gain(t), g_edit)],
                 ["%.2f" % (a / b) for a, b in zip(g_12, g_edit)]))
        print("  mid-plateau(最长同码/跳码): EDIT %d/%d  TGT %d/%d  V12 %d/%d"
              % (p_edit, j_edit, p_tgt, j_tgt, p_12, j_12))
        # 目标自身的对比（LUT 相对源）：亮度映射与彩度增益
        ys, yt = edit.mean(axis=1), t.mean(axis=1)
        k = np.polyfit(ys[20:-20], yt[20:-20], 1)
        c_s = np.abs(edit - edit.mean(axis=1, keepdims=True)).mean()
        c_t = np.abs(t - t.mean(axis=1, keepdims=True)).mean()
        print("  tone slope LUT-vs-EDIT %.3f  chroma EDIT %.4f -> LUT %.4f"
              % (k[0], c_s, c_t))


if __name__ == "__main__":
    main()
