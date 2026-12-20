# -*- coding: utf-8 -*-
"""v17 全 18 槽选源快筛补充：Snap 其余槽基线、MTriton 11/14、licht sat 档位。

口径与 analyze_dcp_sources.py 相同（17 帧 holdout、Std 掩码、反差点差 + 彩度）。
输出：tmp/grid_nz/final_choices_screen.json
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
OUT = GRID / "final_choices_screen.json"
SNAP = Path(r"e:\coding\sony\tools\luts\Fujifilm_Snapseed_sRGB_LUTs")
MT = Path(r"e:\coding\sony\tools\luts\a7c2-dcp-profiles\Fuji-MTriton")
LICHT = Path(r"e:\coding\sony\tools\luts\lichtzeichner_Fuji_DCP")


def build():
    items = []
    # Snap 其余槽基线（edit 基座）
    for label, fn in (("ref snap-cc", "Fujifilm_CLASSIC_CHROME_Snapseed_sRGB_33.cube"),
                      ("ref snap-astia", "Fujifilm_ASTIA_Snapseed_sRGB_33.cube"),
                      ("ref snap-pns", "Fujifilm_PRO_Neg_Std_Snapseed_sRGB_33.cube"),
                      ("ref snap-provia", "Fujifilm_PROVIA_Snapseed_sRGB_33.cube")):
        items.append((f"{label:20s}", A.make_target(cube_path=str(SNAP / fn),
                                                    cube_input="display", cube_base="edit"), "snap"))
    # MTriton 11/14：edit+color-only 与 raw+full+cm
    for label, fn in (("mtriton-nn", "Sony_ILCE-7CM2_Nostalgic_Negative_MTriton.dcp"),
                      ("mtriton-pnh", "Sony_ILCE-7CM2_Pro_Neg_Hi_MTriton.dcp")):
        p = MT / fn
        items.append((f"{label} edit-co".ljust(20),
                      A.make_target(dcp_path=str(p), dcp_base="edit", dcp_tone="color-only",
                                    dcp_kelvin=5200.0), "mt_edit"))
        items.append((f"{label} raw+cm".ljust(20),
                      A.make_target(dcp_path=str(p), dcp_base="raw", dcp_tone="full",
                                    dcp_color_matrix=True, dcp_kelvin=5200.0), "mt_raw"))
    # licht edit-co + target-sat 档位
    for label, fn, sat in (
            ("licht-cc s0.80", "Sony ILCE-7C Adobe Standard classic_chrome.dcp", 0.80),
            ("licht-astia s0.65", "Sony ILCE-7C Adobe Standard astia.dcp", 0.65),
            ("licht-velvia s0.65", "Sony ILCE-7C Adobe Standard velvia.dcp", 0.65),
            ("licht-provia s0.65", "Sony ILCE-7C Adobe Standard provia.dcp", 0.65)):
        p = LICHT / fn
        items.append((f"{label:20s}",
                      A.make_target(dcp_path=str(p), dcp_base="edit", dcp_tone="color-only",
                                    dcp_kelvin=5200.0, sat=sat), "licht_sat"))
    # 15 槽备选：Stuart PNS 加曝光 -0.25EV 试试压高光
    st = Path(r"e:\coding\sony\tools\luts\Stuart_Sowerby_Fuji_XTransIII_cubes")
    pns = st / "fuji_xtrans3_pro_neg_std_srgb_17.cube"
    if pns.exists():
        items.append(("stuart-pns e-0.25".ljust(20),
                      A.make_target(cube_path=str(pns), cube_input="display",
                                    cube_base="edit", exposure_ev=-0.25), "stuart_ev"))
    return items


def main():
    items = build()
    print("targets:", len(items), flush=True)
    frames = sorted(A.HOLDOUT.glob("*.ARW"))
    keys = [it[0] for it in items]
    acc = {k: dict(p05=0., p50=0., p95=0., span=0., clipH=0, clipD=0,
                   sh=0., mid=0., hi=0., csum=0.,
                   cs={s: 0. for s in ("warm", "green", "blue")}) for k in keys}
    std_acc = dict(p05=0., p50=0., p95=0., span=0., clipH=0, clipD=0,
                   sh=0., mid=0., hi=0., csum=0.,
                   cs={s: 0. for s in ("warm", "green", "blue")})
    n_all = 0
    t0 = time.time()
    for fi, arw in enumerate(frames, 1):
        lin, look, _ = A.ET.load(arw, "Standard", scale=8)
        lin3 = np.asarray(lin, np.float64)
        std01 = A.edit_display01(lin3, look).reshape(-1, 3)
        mask = A.M.luma_mask(std01)
        S = A.lab_of(std01)[mask]
        n = len(S)
        n_all += n
        hue = np.degrees(np.arctan2(S[:, 2], S[:, 1])) % 360.0
        sec = {
            "warm": (hue >= 45) & (hue < 105),
            "green": (hue >= 105) & (hue < 195),
            "blue": (hue >= 195) & (hue < 285),
        }

        def collect(d, rgb01):
            rgb01 = np.clip(np.asarray(rgb01, np.float64).reshape(-1, 3), 0, 1)
            L = A.lab_of(rgb01)[mask]
            C = np.sqrt(L[:, 1] ** 2 + L[:, 2] ** 2)
            p5, p50, p95 = np.percentile(L[:, 0], [5, 50, 95])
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
        for nm, tgt, kind in items:
            rgb = tgt.render(lin3, look=(look if getattr(tgt, "edit_base", False) else None))
            collect(acc[nm], rgb)
        print(f"[{fi}/{len(frames)}] {arw.name} {time.time()-t0:.0f}s", flush=True)

    n = n_all
    std = dict(p05=std_acc["p05"] / n, p50=std_acc["p50"] / n, p95=std_acc["p95"] / n,
               span=std_acc["span"] / n,
               clipH=std_acc["clipH"] / n, clipD=std_acc["clipD"] / n,
               csum=std_acc["csum"] / n,
               cs={s: v / n for s, v in std_acc["cs"].items()})

    rows = []
    for nm, tgt, kind in items:
        d = acc[nm]
        rows.append(dict(
            name=nm, kind=kind, n=n,
            p05=d["p05"] / n, p50=d["p50"] / n, p95=d["p95"] / n,
            span=d["span"] / n, clipH=d["clipH"] / n, clipD=d["clipD"] / n,
            dL_sh=d["sh"] / n, dL_mid=d["mid"] / n, dL_hi=d["hi"] / n,
            C_ratio=(d["csum"] / n) / std["csum"],
            C_warm=(d["cs"]["warm"] / n) / std["cs"]["warm"],
            C_green=(d["cs"]["green"] / n) / std["cs"]["green"],
            C_blue=(d["cs"]["blue"] / n) / std["cs"]["blue"]))
    report = dict(holdout="baseline/holdout_2026", n_pix=n, standard=std,
                  targets=[dict(name=nm, kind=k, desc=t.describe()) for nm, t, k in items],
                  rows=rows)
    OUT.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print("wrote", OUT, flush=True)

    print(f"\n{'name':22s} {'p05':>5s} {'p50':>5s} {'p95':>5s} {'span':>5s} "
          f"{'clipD%':>6s} {'clipH%':>6s} {'sh':>5s} {'mid':>5s} {'hi':>5s} "
          f"{'C_all':>5s} {'C_w':>5s} {'C_g':>5s} {'C_b':>5s}")
    print(f"{'Standard (Edit)':22s} {std['p05']:5.1f} {std['p50']:5.1f} {std['p95']:5.1f} "
          f"{std['span']:5.1f} {std['clipD']*100:6.2f} {std['clipH']*100:6.2f} "
          f"{0:5.1f} {0:5.1f} {0:5.1f} {1.0:5.2f} {1.0:5.2f} {1.0:5.2f} {1.0:5.2f}")
    for r in rows:
        print(f"{r['name']:22s} {r['p05']:5.1f} {r['p50']:5.1f} {r['p95']:5.1f} {r['span']:5.1f} "
              f"{r['clipD']*100:6.2f} {r['clipH']*100:6.2f} "
              f"{r['dL_sh']:+5.1f} {r['dL_mid']:+5.1f} {r['dL_hi']:+5.1f} "
              f"{r['C_ratio']:5.2f} {r['C_warm']:5.2f} {r['C_green']:5.2f} {r['C_blue']:5.2f}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
