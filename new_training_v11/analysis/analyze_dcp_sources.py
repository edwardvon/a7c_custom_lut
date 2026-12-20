# -*- coding: utf-8 -*-
"""lichtzeichner Fuji DCP（A7C 基座）快筛：与 cube 源同口径的反差 + 彩度指标。

路径（docs/31 E4/E5）：
  - raw+full+ColorMatrix：raw 相机线性 → DCP ColorMatrix → XYZ D50 → ProPhoto → DCP 表（Lightroom 语义）
  - raw+full 桥接（无 ColorMatrix）：raw 相机线性当 ProPhoto（旧桥接约定）
  - edit+color-only：Edit 渲染 → ProPhoto → DCP look（历史 v12-14 DCP 槽口径）
指标与 analyze_new_lut_sources.py 相同，可直接与 Snap / abpy / Stuart / Seim 比较。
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
DCP_DIR = Path(r"e:\coding\sony\tools\luts\lichtzeichner_Fuji_DCP")
OUT = GRID / "lichtzeichner_dcp_screen.json"

LOOKS = {
    "licht-astia": "Sony ILCE-7C Adobe Standard astia.dcp",
    "licht-cc": "Sony ILCE-7C Adobe Standard classic_chrome.dcp",
    "licht-provia": "Sony ILCE-7C Adobe Standard provia.dcp",
    "licht-velvia": "Sony ILCE-7C Adobe Standard velvia.dcp",
}


def build():
    items = []
    for label, fn in LOOKS.items():
        p = DCP_DIR / fn
        if not p.exists():
            print("missing", p, flush=True)
            continue
        # 1) raw + full tone + ColorMatrix（DCP 自带 A7C Adobe Standard 矩阵）
        t_cm = A.make_target(dcp_path=str(p), dcp_base="raw", dcp_tone="full",
                             dcp_color_matrix=True, dcp_kelvin=5200.0)
        items.append((f"{label} raw+cm  ", t_cm, "raw_cm"))
        # 2) raw + full tone 桥接（无 ColorMatrix）
        t_br = A.make_target(dcp_path=str(p), dcp_base="raw", dcp_tone="full",
                             dcp_color_matrix=False, dcp_kelvin=5200.0)
        items.append((f"{label} raw-brid", t_br, "raw_bridge"))
        # 3) Edit 基座 + color-only（旧 DCP 槽口径）
        t_ed = A.make_target(dcp_path=str(p), dcp_base="edit", dcp_tone="color-only",
                             dcp_kelvin=5200.0)
        items.append((f"{label} edit-co ", t_ed, "edit_co"))
    return items


def main():
    items = build()
    print("targets:", len(items), flush=True)
    for nm, t, kind in items[:3]:
        d = t.describe()
        pf = d.get("profile", {})
        print(nm, "ev=", d.get("baseline_exposure_ev"),
              "profile keys:", list(pf.keys())[:12], flush=True)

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

    print("\n=== lichtzeichner DCP 快筛（17 帧 holdout，Std 掩码）===")
    print(f"{'name':26s} {'p05':>5s} {'p50':>5s} {'p95':>5s} {'span':>5s} "
          f"{'clipD%':>6s} {'clipH%':>6s} {'sh':>5s} {'mid':>5s} {'hi':>5s} "
          f"{'C_all':>5s} {'C_w':>5s} {'C_g':>5s} {'C_b':>5s}")
    print(f"{'Standard (Edit)':26s} {std['p05']:5.1f} {std['p50']:5.1f} {std['p95']:5.1f} "
          f"{std['span']:5.1f} {std['clipD']*100:6.2f} {std['clipH']*100:6.2f} "
          f"{0:5.1f} {0:5.1f} {0:5.1f} {1.0:5.2f} {1.0:5.2f} {1.0:5.2f} {1.0:5.2f}")
    for r in rows:
        print(f"{r['name']:26s} {r['p05']:5.1f} {r['p50']:5.1f} {r['p95']:5.1f} {r['span']:5.1f} "
              f"{r['clipD']*100:6.2f} {r['clipH']*100:6.2f} "
              f"{r['dL_sh']:+5.1f} {r['dL_mid']:+5.1f} {r['dL_hi']:+5.1f} "
              f"{r['C_ratio']:5.2f} {r['C_warm']:5.2f} {r['C_green']:5.2f} {r['C_blue']:5.2f}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
