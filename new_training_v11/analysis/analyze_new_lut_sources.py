# -*- coding: utf-8 -*-
"""新下载 LUT 源的快筛：反差口径 + 彩度口径（只评估 target，不拟合）。

背景：实拍风格反馈 v14 富士系「反差过大」（Snap cube，彩度满意），
而 abpy 源「反差/端点满意但彩度远远不够」。这里把新到货的 cube 源
（Stuart Sowerby X-Trans III、Seim Effects Classic Neg）与 Snap / abpy 参照
在 17 帧 holdout 上做同一口径对比，看有没有「Snap 彩度 + abpy 反差」的候选。

指标（Std 掩码）：
  - L*: p05 / p50 / p95 / span(p95-p05)
  - clipD: out 三通道 max ≤0.005 的像素比例；clipH: max ≥0.995
  - dL_sh/mid/hi: 按 Standard 的 L 分段（<30 / 30-70 / >70）的平均 ΔL
  - C*_ratio: Lab 彩度均值 out/Std（全体 / 暖色 hue 45-105 / 绿 105-195 / 蓝 195-285）
"""
from __future__ import annotations

import json
import sys
import time
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import analyze_eval_sources as A  # noqa: E402

GRID = A.GRID
ROOT = A.REPO
LUTS = Path(r"e:\coding\sony\tools\luts")
OUT = GRID / "new_lut_sources_screen.json"

STUART = LUTS / "Stuart_Sowerby_Fuji_XTransIII_cubes"
SEIM = LUTS / "Seim_Fuji_ClassicNeg_free"


def load_desc(d, lid):
    man = json.loads((GRID / d / f"targetfit_Standard_{lid}.json").read_text(encoding="utf-8"))
    return man["target"]


def walk_targets():
    items = []  # (name, target, group, kind)

    # 参照：v14 用的 Snap 与旧评估 abpy
    items.append(("ref snap-nc   edit", A.target_from_desc(load_desc("eval_nc_snap", "fuji-nc")), "ref", "snap"))
    items.append(("ref snap-velv edit", A.target_from_desc(load_desc("eval_velvia_snap", "fuji-velvia")), "ref", "snap"))
    items.append(("ref abpy-nc   lin38", A.target_from_desc(load_desc("eval_nc_abpy", "fuji-nc")), "ref", "abpy"))
    items.append(("ref abpy-velv lin38", A.target_from_desc(load_desc("eval_velvia_abpy", "fuji-velvia")), "ref", "abpy"))

    def add_cube(label, path, group):
        if not Path(path).exists():
            print("missing", path, flush=True)
            return
        # Edit 基座（与 v14 Snap 槽同口径）
        items.append((f"{label} edit", A.make_target(
            cube_path=str(path), cube_input="display", cube_base="edit"), group, "edit"))
        # linear 基座 + 相机白点 0.25（与 abpy/fl2 同口径）
        items.append((f"{label} lin25", A.make_target(
            cube_path=str(path), cube_input="display", cube_base="linear",
            white=0.250015), group, "lin"))

    st = {
        "stuart-velvia": "fuji_xtrans3_velvia_srgb_17.cube",
        "stuart-cc": "fuji_xtrans3_classic_chrome_srgb_17.cube",
        "stuart-astia": "fuji_xtrans3_astia_srgb_17.cube",
        "stuart-pnh": "fuji_xtrans3_pro_neg_hi_srgb_17.cube",
        "stuart-pns": "fuji_xtrans3_pro_neg_std_srgb_17.cube",
        "stuart-provia": "fuji_xtrans3_provia_srgb_17.cube",
    }
    for label, fn in st.items():
        add_cube(label, STUART / fn, "stuart")
    add_cube("seim-nc", SEIM / "Fuji Classic Neg by Seim 1.1.cube", "seim")
    return items


def main():
    items = walk_targets()
    print("targets:", len(items), flush=True)

    frames = sorted(A.HOLDOUT.glob("*.ARW"))
    keys = [it[0] for it in items]
    acc = {k: dict(n=0, p05=0., p50=0., p95=0., span=0., clipH=0, clipD=0,
                   sh=0., mid=0., hi=0., csum=0.,
                   cs={s: 0. for s in ("warm", "green", "blue")},
                   ss={s: 0. for s in ("warm", "green", "blue")}) for k in keys}
    std_acc = dict(p05=0., p50=0., p95=0., span=0., clipH=0, clipD=0,
                   sh=0., mid=0., hi=0.,
                   csum=0., cs={s: 0. for s in ("warm", "green", "blue")})
    n_all = 0
    t0 = time.time()
    for fi, arw in enumerate(frames, 1):
        lin, look, _ = A.ET.load(arw, "Standard", scale=8)
        lin3 = np.asarray(lin, np.float64)
        std01 = A.edit_display01(lin3, look).reshape(-1, 3)
        SLab = A.lab_of(std01)
        mask = A.M.luma_mask(std01)
        S = SLab[mask]
        n = len(S)
        n_all += n
        Sc = S[:, 1] ** 2 + S[:, 2] ** 2
        Sc = np.sqrt(Sc)
        hue = np.degrees(np.arctan2(S[:, 2], S[:, 1])) % 360.0
        sec = {
            "warm": (hue >= 45) & (hue < 105),
            "green": (hue >= 105) & (hue < 195),
            "blue": (hue >= 195) & (hue < 285),
        }
        # 零均值化掩码下的彩度比需要同一批像素，直接累积 raw sum 再相除没问题
        def collect(d, rgb01):
            rgb01 = np.clip(np.asarray(rgb01, np.float64).reshape(-1, 3), 0, 1)
            L = A.lab_of(rgb01)[mask]
            C = np.sqrt(L[:, 1] ** 2 + L[:, 2] ** 2)
            p5, p50, p95 = np.percentile(L[:, 0], [5, 50, 95])
            d = d
            d["p05"] += p5 * n; d["p50"] += p50 * n; d["p95"] += p95 * n
            d["span"] += (p95 - p5) * n
            m = rgb01[mask]
            d["clipH"] += int((m.max(axis=1) >= 0.995).sum())
            d["clipD"] += int((m.max(axis=1) <= 0.005).sum())
            for nm, cond in (("sh", S[:, 0] < 30.0),
                             ("mid", (S[:, 0] >= 30.0) & (S[:, 0] <= 70.0)),
                             ("hi", S[:, 0] > 70.0)):
                if cond.any():
                    d[nm] += float((L[cond, 0] - S[cond, 0]).sum())
            d["csum"] += float(C.sum())
            for s, cond in sec.items():
                d["cs"][s] += float(C[cond].sum())
        collect(std_acc, std01)
        for nm, tgt, group, kind in items:
            rgb = tgt.render(lin3, look=(look if getattr(tgt, "edit_base", False) else None))
            collect(acc[nm], rgb)
        print(f"[{fi}/{len(frames)}] {arw.name} {time.time()-t0:.0f}s", flush=True)

    rows = []
    n = n_all
    std = dict(p05=std_acc["p05"] / n, p50=std_acc["p50"] / n, p95=std_acc["p95"] / n,
               span=std_acc["span"] / n,
               clipH=std_acc["clipH"] / n, clipD=std_acc["clipD"] / n,
               csum=std_acc["csum"] / n,
               cs={s: v / n for s, v in std_acc["cs"].items()})

    def fmt(name, d, group, kind):
        c = {s: ((d["cs"][s] / n) / std["cs"][s]) for s in ("warm", "green", "blue")}
        return dict(name=name, group=group, kind=kind, n=n,
                    p05=d["p05"] / n, p50=d["p50"] / n, p95=d["p95"] / n,
                    span=d["span"] / n, clipH=d["clipH"] / n, clipD=d["clipD"] / n,
                    dL_sh=d["sh"] / n, dL_mid=d["mid"] / n, dL_hi=d["hi"] / n,
                    C_ratio=(d["csum"] / n) / std["csum"], C_warm=c["warm"],
                    C_green=c["green"], C_blue=c["blue"])

    report = dict(holdout="baseline/holdout_2026", n_pix=n, standard=std,
                  rows=[fmt(k, acc[k], dict((it[0], (it[2], it[3])) for it in items)[k][0],
                            dict((it[0], (it[2], it[3])) for it in items)[k][1]) for k in keys])
    OUT.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print("wrote", OUT, flush=True)

    print("\n=== 新 LUT 源快筛（17 帧 holdout，Std 掩码）===")
    print(f"{'name':24s} {'p05':>5s} {'p50':>5s} {'p95':>5s} {'span':>5s} "
          f"{'clipD%':>6s} {'clipH%':>6s} {'sh':>5s} {'mid':>5s} {'hi':>5s} "
          f"{'C_all':>5s} {'C_w':>5s} {'C_g':>5s} {'C_b':>5s}")
    print(f"{'Standard (Edit)':24s} {std['p05']:5.1f} {std['p50']:5.1f} {std['p95']:5.1f} "
          f"{std['span']:5.1f} {std['clipD']*100:6.2f} {std['clipH']*100:6.2f} "
          f"{0:5.1f} {0:5.1f} {0:5.1f} {1.0:5.2f} {1.0:5.2f} {1.0:5.2f} {1.0:5.2f}")
    for r in report["rows"]:
        print(f"{r['name']:24s} {r['p05']:5.1f} {r['p50']:5.1f} {r['p95']:5.1f} {r['span']:5.1f} "
              f"{r['clipD']*100:6.2f} {r['clipH']*100:6.2f} "
              f"{r['dL_sh']:+5.1f} {r['dL_mid']:+5.1f} {r['dL_hi']:+5.1f} "
              f"{r['C_ratio']:5.2f} {r['C_warm']:5.2f} {r['C_green']:5.2f} {r['C_blue']:5.2f}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
