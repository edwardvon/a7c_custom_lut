# -*- coding: utf-8 -*-
"""analyze_sat_probe.py — 饱和输入靶网格探针分析（docs/14 §6.13）。

输入：tmp/grid_model_audit/sat_probe/shots/*.jpg（sel0/p0..p7 各 _a/_b）
输出：tmp/grid_model_audit/sat_probe/result.json、table.txt

流程：
  1. 亮度假连通域定位 10 个色块（2 行 5 列：上 Cr 行、下 Cb 行，左起中性 + 4 档）；
  2. ROI = 连通域内缩 3 px 后再取 bbox 中心 50% 区域；
  3. PIL 解码后按 BT.601 full-range 算居中 Y/Cb/Cr（Cb/Cr 为相对 128 的码值）；
  4. 重复帧 _a/_b 通道均值差、截断检查；sel0 vs P0 差异注记（非阻断）；
  5. 以 P0（sel 1，零网格）为差分基线，逐探针逐块算 ΔY/ΔCb/ΔCr 与 g=ΔC_自身轴/Δd；
     自身轴坐标取该块基线色度 c（码），c/255 即 grid405 归一化坐标；
     用 grid405 的 compress/expand 做精确有限差分预测：
       ΔC_pred = [expand(compress(c/255) + d/256) - c/255] * 255
       g_pred  = ΔC_pred / d
  6. clip_frac>0.02 的行标记无效并从拟合/判定中排除；
  7. 逐轴用 least_squares 拟合 A,K（及带零点偏移 b 的对照），并与现有常量比较；
  8. 中性块 g_neutral、最饱和有效块 g_high、比值、Spearman(g,|c|)、固定缩放对照与判定。
"""
import json
import os
import sys

import numpy as np
from PIL import Image
from scipy import ndimage
from scipy.optimize import least_squares

ROOT = r"e:\coding\sony\a7c_custom_lut"
PROBE_DIR = os.path.join(ROOT, "tmp", "grid_model_audit", "sat_probe")
SHOTS = os.path.join(PROBE_DIR, "shots")
sys.path.insert(0, os.path.join(ROOT, "new_training_v11"))
import grid405  # noqa: E402

# grid405.py 的压扩常量（顺序对应 [Cb, Cr]）
A_COMP = np.asarray(grid405.CHROMA_COMPAND_A, dtype=np.float64)
K_COMP = np.asarray(grid405.CHROMA_COMPAND_K, dtype=np.float64)
AXIS_IDX = {"Cb": 0, "Cr": 1}

CLIP_LIMIT = 0.02  # 单块截断像素比例超过此值即剔除该行

# sel -> (标签, 网格偏移 (dY, dCb, dCr))
CHROMA_PROBES = {
    3: ("p2_CR-24", (0, 0, -24)),
    4: ("p3_CB-24", (0, -24, 0)),
    5: ("p4_CR-48", (0, 0, -48)),
    6: ("p5_CB-48", (0, -48, 0)),
    7: ("p6_CR+24", (0, 0, 24)),
    8: ("p7_CB+24", (0, 24, 0)),
}
Y_PROBE = (2, "p1_Y+24", (24, 0, 0))

SEL_LABELS = {0: "sel0", 1: "p0"}
for _sel, (_tag, _off) in CHROMA_PROBES.items():
    SEL_LABELS[_sel] = _tag.split("_")[0]
SEL_LABELS[2] = "p1"

BLOCK_NAMES = [
    "Cr0(gray)", "Cr16", "Cr32", "Cr48", "Cr64",
    "Cb0(gray)", "Cb16", "Cb32", "Cb48", "Cb64",
]
NEUTRAL_IDS = [0, 5]


def rgb2ycc(rgb):
    """BT.601 full-range；Cb/Cr 输出相对 128 的居中值（码）。"""
    r, g, b = rgb[..., 0], rgb[..., 1], rgb[..., 2]
    y = 0.299 * r + 0.587 * g + 0.114 * b
    cb = -0.168736 * r - 0.331264 * g + 0.5 * b
    cr = 0.5 * r - 0.418688 * g - 0.081312 * b
    return y, cb, cr


def detect_blocks(a):
    """返回按（上行 Cr、下行 Cb，左到右）排序的 10 个连通域 (sl, mask)。"""
    lum = a.mean(axis=2)
    for thr in (12, 10, 16, 20, 8, 40, 50, 60, 70, 80):
        mask = ndimage.binary_closing(lum > thr, iterations=2)
        lab, n = ndimage.label(mask)
        if n == 0:
            continue
        objs = ndimage.find_objects(lab)
        found = []
        for i, sl in enumerate(objs, 1):
            ys, xs = sl
            hh, ww = ys.stop - ys.start, xs.stop - xs.start
            area = int((lab[sl] == i).sum())
            if area > 5000 and 0.6 < ww / hh < 1.5:
                found.append((ys.start, ys.stop, xs.start, xs.stop, i, lab[sl] == i))
        if len(found) == 10:
            found.sort(key=lambda b: (b[0] + b[1]) * 0.5)
            centers = np.array([(b[0] + b[1]) * 0.5 for b in found])
            gaps = np.diff(centers)
            split = int(np.argmax(gaps)) + 1
            top = sorted(found[:split], key=lambda b: (b[2] + b[3]) * 0.5)
            bot = sorted(found[split:], key=lambda b: (b[2] + b[3]) * 0.5)
            if len(top) == 5 and len(bot) == 5:
                return top + bot
    raise RuntimeError("未能稳定检测到 2×5=10 个色块")


def load_frame(path):
    """解码一帧，返回 10 个色块的均值/极值/截断比例。"""
    with Image.open(path) as im:
        im.draft("RGB", (1200, 800))
        a = np.asarray(im.convert("RGB")).astype(np.float64)
    blocks = detect_blocks(a)
    out = []
    for (y0, y1, x0, x1, i, m) in blocks:
        er = ndimage.binary_erosion(m, iterations=3)
        cy, cx = (y0 + y1) * 0.5, (x0 + x1) * 0.5
        hy, hx = (y1 - y0) * 0.25, (x1 - x0) * 0.25
        yy, xx = np.mgrid[y0:y1, x0:x1]
        roi = er & (np.abs(yy - cy) <= hy) & (np.abs(xx - cx) <= hx)
        if int(roi.sum()) < 500:
            raise RuntimeError(f"{path}: 色块 ROI 太小 ({int(roi.sum())})")
        sub = a[y0:y1, x0:x1][roi]
        y, cb, cr = rgb2ycc(sub)
        ch = [sub[:, 0], sub[:, 1], sub[:, 2]]
        out.append({
            "n": int(roi.sum()),
            "rgb": [float(c.mean()) for c in ch],
            "rgb_min": [float(c.min()) for c in ch],
            "rgb_max": [float(c.max()) for c in ch],
            "clip_frac": float(((sub < 10) | (sub > 245)).mean()),
            "Y": float(y.mean()), "Cb": float(cb.mean()), "Cr": float(cr.mean()),
            "Y_std": float(y.std()),
            "bbox": [int(y0), int(y1), int(x0), int(x1)],
        })
    return out


def find_frame(tag, suffix):
    for ext in (".jpg", ".JPG"):
        p = os.path.join(SHOTS, f"{tag}_{suffix}{ext}")
        if os.path.exists(p):
            return p
    raise FileNotFoundError(f"缺少帧 {tag}_{suffix}")


def mean_patches(frames):
    """两个重复帧逐块取均值。"""
    out = []
    for k in range(10):
        d = {}
        for key in ("rgb", "Y", "Cb", "Cr"):
            if key == "rgb":
                d[key] = [float(np.mean([f[k][key][c] for f in frames])) for c in range(3)]
            else:
                d[key] = float(np.mean([f[k][key] for f in frames]))
        d["Y_std"] = float(np.mean([f[k]["Y_std"] for f in frames]))
        d["clip_frac"] = float(max(f[k]["clip_frac"] for f in frames))
        d["rgb_min"] = [float(min(f[k]["rgb_min"][c] for f in frames)) for c in range(3)]
        d["rgb_max"] = [float(max(f[k]["rgb_max"][c] for f in frames)) for c in range(3)]
        out.append(d)
    return out


def spearman(x, y):
    rx = np.argsort(np.argsort(x)).astype(float)
    ry = np.argsort(np.argsort(y)).astype(float)
    if rx.std() == 0 or ry.std() == 0:
        return 0.0
    return float(np.corrcoef(rx, ry)[0, 1])


def _compress(c, A, K):
    return np.sign(c) * np.log1p(K / A * np.abs(c)) / K


def _expand(z, A, K):
    return np.sign(z) * A / K * np.expm1(K * np.abs(z))


def g_model(c_codes, d_codes, A, K, b=0.0):
    """精确有限差分局部增益 g=ΔC_out/d（c、d、b 均为码）。

    c_codes：该块基线自身轴色度（居中码）；b：内部零点相对测量值的偏移（码）；
    d_codes：网格常量偏移（码）。归一化坐标 = 码/255，网格增量 = d/256。
    """
    c = (np.asarray(c_codes, dtype=np.float64) - b) / 255.0
    z = _compress(c, A, K) + np.asarray(d_codes, dtype=np.float64) / 256.0
    out = _expand(z, A, K)
    return (out - c) * 255.0 / np.asarray(d_codes, dtype=np.float64)


def main():
    # 1) 读全部帧（各 sel 的 _a/_b）
    per_sel = {}
    repeat = {}
    for sel, tag in SEL_LABELS.items():
        fa = load_frame(find_frame(tag, "a"))
        fb = load_frame(find_frame(tag, "b"))
        diffs = []
        for k in range(10):
            diffs.extend(abs(fa[k]["rgb"][c] - fb[k]["rgb"][c]) for c in range(3))
        repeat[sel] = {
            "max_channel_diff": float(max(diffs)),
            "max_Cb_diff": float(max(abs(fa[k]["Cb"] - fb[k]["Cb"]) for k in range(10))),
            "max_Cr_diff": float(max(abs(fa[k]["Cr"] - fb[k]["Cr"]) for k in range(10))),
            "Y_std_max": float(max(fa[k]["Y_std"] for k in range(10))),
            "clip_frac_max": float(max(fa[k]["clip_frac"] for k in range(10))),
        }
        per_sel[sel] = mean_patches([fa, fb])

    # 2) sel0 vs P0 校验（通道均值 MAE，仅作注记，不阻断）
    base = per_sel[1]
    mae0 = []
    sel0_p0_blocks = {}
    for k in range(10):
        diffs = [per_sel[0][k]["rgb"][c] - base[k]["rgb"][c] for c in range(3)]
        mae0.extend(abs(v) for v in diffs)
        sel0_p0_blocks[BLOCK_NAMES[k]] = [float(v) for v in diffs]
    sel0_p0_mae = float(np.mean(mae0))

    # 3) 基线色度（两中性块均值仅作参考）
    gray_cb = float(np.mean([base[k]["Cb"] for k in NEUTRAL_IDS]))
    gray_cr = float(np.mean([base[k]["Cr"] for k in NEUTRAL_IDS]))

    # 4) 逐探针逐块差分表（自身轴 c 与精确有限差分预测）
    def probe_rows(sel):
        tag, off = CHROMA_PROBES[sel]
        dY, dCb, dCr = off
        axis = "Cr" if dCr else "Cb"
        d = dCr if axis == "Cr" else dCb
        idx = AXIS_IDX[axis]
        A0, K0 = float(A_COMP[idx]), float(K_COMP[idx])
        other = "Cb" if axis == "Cr" else "Cr"
        rows = []
        for k in range(10):
            p = per_sel[sel][k]
            c = base[k][axis]
            c_other = base[k][other]
            d_c = p[axis] - base[k][axis]
            d_other = p[other] - base[k][other]
            g = d_c / d
            cross = d_other / d
            pred = float(g_model(c, d, A0, K0))
            valid = bool(p["clip_frac"] <= CLIP_LIMIT)
            rows.append({
                "block": BLOCK_NAMES[k], "block_id": k,
                "c_axis": float(c), "c_other": float(c_other),
                "dY": float(p["Y"] - base[k]["Y"]),
                "dCb": float(p["Cb"] - base[k]["Cb"]),
                "dCr": float(p["Cr"] - base[k]["Cr"]),
                "g": float(g), "cross": float(cross),
                "pred_current": pred,
                "clip_frac": float(p["clip_frac"]),
                "valid": valid,
            })
        return tag, axis, off, d, idx, rows

    analysis = {}
    axis_rows = {"Cb": [], "Cr": []}  # 供逐轴拟合 (c, d, g)
    for sel in sorted(CHROMA_PROBES):
        tag, axis, off, d, idx, rows = probe_rows(sel)
        for r in rows:
            if r["valid"]:
                axis_rows[axis].append((tag, r))

        valid_rows = [r for r in rows if r["valid"]]
        excluded = [r["block"] for r in rows if not r["valid"]]

        g_neu = float(np.mean([r["g"] for r in valid_rows
                               if r["block_id"] in NEUTRAL_IDS])) if valid_rows else float("nan")
        high = [r for r in valid_rows if abs(r["c_axis"]) >= 30.0]
        high_fallback = False
        if not high and valid_rows:
            cmax = max(abs(r["c_axis"]) for r in valid_rows)
            high = [r for r in valid_rows if abs(r["c_axis"]) == cmax]
            high_fallback = True
        if high:
            # 取 high 中自身轴 |c| 最大的那一块（同 |c| 取均值）
            hmax = max(abs(r["c_axis"]) for r in high)
            high_rows = [r for r in high if abs(r["c_axis"]) == hmax]
            g_high = float(np.mean([r["g"] for r in high_rows]))
            high_c = float(hmax)
        else:
            high_rows, g_high, high_c = [], float("nan"), float("nan")
        ratio = float(g_high / g_neu) if g_neu else float("nan")

        # 模型对同一批块的 neutral/high/ratio 预测（检验有限差分非线性本身）
        neu_rows = [r for r in valid_rows if r["block_id"] in NEUTRAL_IDS]
        if neu_rows and high_rows:
            p_neu = float(np.mean([r["pred_current"] for r in neu_rows]))
            p_high = float(np.mean([r["pred_current"] for r in high_rows]))
            p_ratio = p_high / p_neu if p_neu else float("nan")
        else:
            p_neu = p_high = p_ratio = float("nan")

        g_arr = np.array([r["g"] for r in valid_rows])
        c_arr = np.array([abs(r["c_axis"]) for r in valid_rows])
        pred_arr = np.array([r["pred_current"] for r in valid_rows])
        mae_cur = float(np.mean(np.abs(g_arr - pred_arr))) if valid_rows else float("nan")

        # 固定缩放对照（常数 g=有效行均值）
        gbar = float(g_arr.mean()) if valid_rows else float("nan")
        mae_const = float(np.mean(np.abs(g_arr - gbar))) if valid_rows else float("nan")
        ss_res = float(np.sum((g_arr - pred_arr) ** 2))
        ss_tot = float(np.sum((g_arr - g_arr.mean()) ** 2)) if valid_rows else 0.0
        r2_cur = float(1.0 - ss_res / ss_tot) if ss_tot > 0 else float("nan")

        analysis[tag] = {
            "sel": sel, "axis": axis, "offset": list(off), "d": d,
            "rows": rows, "excluded_blocks": excluded,
            "n_valid": len(valid_rows),
            "g_neutral": g_neu, "g_high": g_high, "high_abs_c": high_c,
            "high_fallback": high_fallback, "ratio_high_neutral": ratio,
            "pred_g_neutral": p_neu, "pred_g_high": p_high,
            "pred_ratio_high_neutral": p_ratio,
            "ratio_meas_over_pred": (float(ratio / p_ratio)
                                     if (p_ratio and not np.isnan(p_ratio)) else float("nan")),
            "spearman_g_abs_c": spearman(c_arr, g_arr) if len(valid_rows) > 1 else 0.0,
            "max_abs_cross": float(np.max(np.abs([r["cross"] for r in valid_rows])))
            if valid_rows else float("nan"),
            "mae_vs_current": mae_cur,
            "mae_vs_constant": mae_const,
            "r2_vs_current": r2_cur,
            "g_mean_valid": gbar,
        }

    # 5) P1 亮度控制（全部块参与；截断块单独标注）
    sel_y, tag_y, off_y = Y_PROBE
    rows_y = []
    for k in range(10):
        p = per_sel[sel_y][k]
        rows_y.append({
            "block": BLOCK_NAMES[k], "block_id": k,
            "C0": float(np.hypot(base[k]["Cb"] - gray_cb, base[k]["Cr"] - gray_cr)),
            "dY": float(p["Y"] - base[k]["Y"]),
            "dCb": float(p["Cb"] - base[k]["Cb"]),
            "dCr": float(p["Cr"] - base[k]["Cr"]),
            "clip_frac": float(p["clip_frac"]),
            "valid": bool(p["clip_frac"] <= CLIP_LIMIT),
        })
    y_valid = [r for r in rows_y if r["valid"]]
    dY = np.array([r["dY"] for r in y_valid])
    y_info = {
        "sel": sel_y, "rows": rows_y,
        "dY_mean": float(dY.mean()), "dY_std": float(dY.std()),
        "gY": float(dY.mean() / off_y[0]),
        "spearman_dY_C0": spearman(
            np.array([r["C0"] for r in y_valid]), dY),
        "excluded_blocks": [r["block"] for r in rows_y if not r["valid"]],
    }

    # 6) 逐轴拟合 A,K（b 固定 0）与 A,K,b（零点偏移对照）
    def fit_axis(axis):
        data = axis_rows[axis]
        if len(data) < 3:
            return None
        c = np.array([r["c_axis"] for _, r in data])
        # 用每个探针的 d 常数构造数组（与 c 等长）
        d_arr = []
        for tag, _ in data:
            d_arr.append(analysis[tag]["d"])
        d_arr = np.array(d_arr, dtype=np.float64)
        g = np.array([r["g"] for _, r in data])
        idx = AXIS_IDX[axis]
        A0, K0 = float(A_COMP[idx]), float(K_COMP[idx])

        def res_ak(x):
            return g - g_model(c, d_arr, x[0], x[1], 0.0)

        def res_akb(x):
            return g - g_model(c, d_arr, x[0], x[1], x[2])

        r_ak = least_squares(res_ak, x0=[A0, K0], bounds=([0.05, 0.1], [0.6, 8.0]))
        r_akb = least_squares(res_akb, x0=[A0, K0, 0.0],
                              bounds=([0.05, 0.1, -30.0], [0.6, 8.0, 30.0]))
        A1, K1 = r_ak.x
        A2, K2, b2 = r_akb.x
        pred_fit = g_model(c, d_arr, A1, K1, 0.0)
        pred_akb = g_model(c, d_arr, A2, K2, b2)
        pred_cur = g_model(c, d_arr, A0, K0, 0.0)
        out = {
            "n": int(len(data)),
            "current": {"A": A0, "K": K0,
                        "mae": float(np.mean(np.abs(g - pred_cur)))},
            "fit_AK": {"A": float(A1), "K": float(K1),
                       "mae": float(np.mean(np.abs(g - pred_fit))),
                       "rmse": float(np.sqrt(np.mean((g - pred_fit) ** 2)))},
            "fit_AKb": {"A": float(A2), "K": float(K2), "b": float(b2),
                        "mae": float(np.mean(np.abs(g - pred_akb))),
                        "rmse": float(np.sqrt(np.mean((g - pred_akb) ** 2)))},
            "mean_ratio_meas_over_current": float(np.mean(g / pred_cur)),
        }
        return out

    fits = {ax: fit_axis(ax) for ax in ("Cb", "Cr")}

    # 7) 判定（基于有效行）
    chroma_tags = list(analysis)
    ratios = np.array([analysis[t]["ratio_high_neutral"] for t in chroma_tags], float)
    rhos = np.array([analysis[t]["spearman_g_abs_c"] for t in chroma_tags], float)
    maes_cur = np.array([analysis[t]["mae_vs_current"] for t in chroma_tags], float)
    maes_const = np.array([analysis[t]["mae_vs_constant"] for t in chroma_tags], float)

    # 判据（docs/14 §6.13；按有效行，有限差分口径）：
    # nonlinear：全部探针 g 随 |c| 上升（rho>=0.4 且 high/neutral>1.2），
    #            精确 nonlinear 有限差分预测 MAE<=0.05、R²>=0.8，且误差显著小于固定缩放；
    #            模型预测的 high/neutral 比与实测一致（比值 0.85..1.15）。
    # 说明：原计划写"高/中性≥2"为小信号理想化判据；对 -48 探针，有限差分曲率本身
    #       使中性增益抬高（模型预测 p4≈1.51、p5≈1.76），故以"与 nonlinear 预测比值一致"替代。
    ratio_err = np.array([analysis[t]["ratio_meas_over_pred"] for t in chroma_tags], float)
    r2s_cur = np.array([analysis[t]["r2_vs_current"] for t in chroma_tags], float)
    nonlinear_ok = bool(
        np.all(ratios > 1.2) and np.all(rhos >= 0.4)
        and np.all(maes_cur <= 0.05) and np.all(r2s_cur >= 0.8)
        and np.all(maes_cur <= 0.5 * maes_const)
        and np.all((ratio_err >= 0.85) & (ratio_err <= 1.15))
    )
    fixed_ok = bool(
        np.all(np.abs(ratios - 1.0) <= 0.3)
        and np.all(np.abs(rhos) < 0.5)
        and np.all(maes_const <= 0.05)
    )
    if nonlinear_ok:
        verdict = "nonlinear"
    elif fixed_ok:
        verdict = "fixed_scale"
    else:
        verdict = "intermediate"

    repeat_ok = max(repeat[s]["max_channel_diff"] for s in repeat) <= 2.0
    y_ok = bool(y_info["dY_std"] <= 1.0 and abs(y_info["gY"] - 1.0) <= 0.03)
    sel0_deviation = sel0_p0_mae > 3.0
    qa = {
        "repeat_ok": bool(repeat_ok),
        "repeat_max_channel_diff": repeat,
        "y_control_ok": y_ok,
        "sel0_vs_p0_mae": sel0_p0_mae,
        "sel0_vs_p0_block_rgb_diff": sel0_p0_blocks,
        "sel0_vs_p0_blocking": False,
        "sel0_vs_p0_note": (
            "P0 探针链（单位矩阵+中性 coef+stock 96 点 gamma）与当前相机直通渲染在"
            "高饱和色上本身有差（差异随饱和度增大，中性块 ~1-2）；全部 8 条探针共用 P0 链，"
            "探针间差分不受影响。仅作注记，不阻断判定。"),
        "clip_limit": CLIP_LIMIT,
        "excluded_rows": {t: analysis[t]["excluded_blocks"]
                          for t in chroma_tags if analysis[t]["excluded_blocks"]},
    }

    result = {
        "qa": qa,
        "baseline": {
            "gray_Cb": gray_cb, "gray_Cr": gray_cr,
            "blocks": {BLOCK_NAMES[k]: {
                "Y": base[k]["Y"], "Cb": base[k]["Cb"], "Cr": base[k]["Cr"],
                "clip_frac": base[k]["clip_frac"]} for k in range(10)},
        },
        "probes": analysis,
        "y_probe": y_info,
        "fits": fits,
        "summary": {
            "ratios_high_neutral": {t: analysis[t]["ratio_high_neutral"] for t in chroma_tags},
            "spearman_g_abs_c": {t: analysis[t]["spearman_g_abs_c"] for t in chroma_tags},
            "mae_vs_current": {t: analysis[t]["mae_vs_current"] for t in chroma_tags},
            "mae_vs_constant": {t: analysis[t]["mae_vs_constant"] for t in chroma_tags},
        },
        "verdict": verdict,
    }
    with open(os.path.join(PROBE_DIR, "result.json"), "w", encoding="utf-8") as f:
        json.dump(result, f, ensure_ascii=False, indent=2)

    # 8) 可读表格
    lines = []
    lines.append("==== QA ====")
    lines.append(f"重复帧 a/b max|Δrgb| ≤ 2 阈值："
                 f"{max(repeat[s]['max_channel_diff'] for s in repeat):.2f} "
                 f"({'OK' if repeat_ok else 'FAIL'})")
    for sel in sorted(repeat):
        r = repeat[sel]
        lines.append(f"  {SEL_LABELS[sel]:<5} a/b max|Δrgb|={r['max_channel_diff']:.2f} "
                     f"max|ΔCb|={r['max_Cb_diff']:.2f} max|ΔCr|={r['max_Cr_diff']:.2f} "
                     f"Y_std_max={r['Y_std_max']:.1f} clip={r['clip_frac_max']:.4f}")
    lines.append(f"sel0 vs P0 通道均值 MAE = {sel0_p0_mae:.3f}（阈值 ≤3；"
                 f"{'超阈值，作非阻断注记' if sel0_deviation else 'OK'}）")
    if sel0_deviation:
        worst = sorted(sel0_p0_blocks.items(), key=lambda kv: -max(abs(v) for v in kv[1]))[:4]
        lines.append("  差异最大的块（sel0-P0 RGB 差）：" +
                     ", ".join(f"{k}[{v[0]:+.1f},{v[1]:+.1f},{v[2]:+.1f}]" for k, v in worst))
    lines.append("")
    lines.append("==== 基线（P0 = sel1 零网格，BT.601 居中码；gray=两中性块均值）====")
    lines.append(f"gray Cb={gray_cb:+.2f} Cr={gray_cr:+.2f}")
    lines.append(f"{'block':<10} {'Y':>7} {'Cb':>7} {'Cr':>7} {'clip':>7}")
    for k in range(10):
        b = base[k]
        lines.append(f"{BLOCK_NAMES[k]:<10} {b['Y']:7.1f} {b['Cb']:7.2f} {b['Cr']:7.2f} "
                     f"{b['clip_frac']:7.4f}")
    lines.append("")
    lines.append("==== 亮度控制 P1 (Y+24) ====")
    lines.append(f"ΔY mean={y_info['dY_mean']:.2f} std={y_info['dY_std']:.2f} gY={y_info['gY']:.3f} "
                 f"spearman(ΔY,C0)={y_info['spearman_dY_C0']:+.2f} "
                 f"剔除={y_info['excluded_blocks'] or '无'}")
    for r in rows_y:
        flag = "" if r["valid"] else f"  !clip={r['clip_frac']:.3f}"
        lines.append(f"  {r['block']:<10} ΔY={r['dY']:+6.2f} "
                     f"ΔCb={r['dCb']:+5.2f} ΔCr={r['dCr']:+5.2f}{flag}")
    lines.append("")
    lines.append("==== 色度探针逐块 g = ΔC_自身轴 / d（c 为自身轴基线色度码）====")
    for tag in chroma_tags:
        a = analysis[tag]
        fb = "（高饱和块截断，回退到有效最饱和块）" if a["high_fallback"] else ""
        lines.append(f"-- {tag} axis={a['axis']} d={a['d']:+d} "
                     f"g_neutral={a['g_neutral']:.3f}(pred {a['pred_g_neutral']:.3f}) "
                     f"g_high={a['g_high']:.3f}(pred {a['pred_g_high']:.3f})"
                     f"(|c|={a['high_abs_c']:.1f}) ratio={a['ratio_high_neutral']:.2f}"
                     f"(pred {a['pred_ratio_high_neutral']:.2f}) "
                     f"rho={a['spearman_g_abs_c']:+.2f} cross_max={a['max_abs_cross']:.3f} "
                     f"MAE_cur={a['mae_vs_current']:.3f} MAE_const={a['mae_vs_constant']:.3f} "
                     f"R²={a['r2_vs_current']:.3f}{fb}")
        if a["excluded_blocks"]:
            lines.append(f"   剔除(截断): {', '.join(a['excluded_blocks'])}")
        lines.append(f"   {'block':<10} {'c_axis':>7} {'ΔCb':>7} {'ΔCr':>7} {'g':>7} "
                     f"{'cross':>7} {'pred':>6} {'clip':>6}")
        for r in a["rows"]:
            flag = "" if r["valid"] else "  <-剔除"
            lines.append(f"   {r['block']:<10} {r['c_axis']:7.2f} {r['dCb']:7.2f} {r['dCr']:7.2f} "
                         f"{r['g']:7.3f} {r['cross']:7.3f} {r['pred_current']:6.3f} "
                         f"{r['clip_frac']:6.4f}{flag}")
    lines.append("")
    lines.append("==== 逐轴拟合（有效行；A/K 顺序与 grid405 一致）====")
    lines.append(f"grid405 现常量：Cb A={A_COMP[0]:.4f} K={K_COMP[0]:.4f}；"
                 f"Cr A={A_COMP[1]:.4f} K={K_COMP[1]:.4f}")
    for ax in ("Cb", "Cr"):
        f = fits.get(ax)
        if not f:
            continue
        lines.append(f"-- {ax} n={f['n']}")
        lines.append(f"   现常量     A={f['current']['A']:.4f} K={f['current']['K']:.4f} "
                     f"MAE={f['current']['mae']:.4f} 实测/预测均值={f['mean_ratio_meas_over_current']:.3f}")
        lines.append(f"   拟合(A,K)  A={f['fit_AK']['A']:.4f} K={f['fit_AK']['K']:.4f} "
                     f"MAE={f['fit_AK']['mae']:.4f} RMSE={f['fit_AK']['rmse']:.4f}")
        lines.append(f"   拟合(A,K,b) A={f['fit_AKb']['A']:.4f} K={f['fit_AKb']['K']:.4f} "
                     f"b={f['fit_AKb']['b']:+.2f}码 MAE={f['fit_AKb']['mae']:.4f} "
                     f"RMSE={f['fit_AKb']['rmse']:.4f}")
    lines.append("")
    lines.append("==== 汇总 ====")
    lines.append("high/neutral 比：" +
                 ", ".join(f"{t}={analysis[t]['ratio_high_neutral']:.2f}" for t in chroma_tags))
    lines.append("Spearman(g,|c|)：" +
                 ", ".join(f"{t}={analysis[t]['spearman_g_abs_c']:+.2f}" for t in chroma_tags))
    lines.append("MAE vs 现 nonlinear：" +
                 ", ".join(f"{t}={analysis[t]['mae_vs_current']:.3f}" for t in chroma_tags))
    lines.append("MAE vs 固定缩放：" +
                 ", ".join(f"{t}={analysis[t]['mae_vs_constant']:.3f}" for t in chroma_tags))
    lines.append(f"QA={'OK' if (repeat_ok and y_ok) else 'CHECK'}（sel0-vs-P0 差异为非阻断注记）"
                 f"  判定={verdict}")
    text = "\n".join(lines)
    with open(os.path.join(PROBE_DIR, "table.txt"), "w", encoding="utf-8") as f:
        f.write(text + "\n")
    print(text)


if __name__ == "__main__":
    main()
