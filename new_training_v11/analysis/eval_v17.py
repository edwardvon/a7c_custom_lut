# -*- coding: utf-8 -*-
"""v17（新源全 18 槽）vs v14（Snap/MTriton）在 17 帧自然场景 holdout 上的对比。

逐槽同时评估 target 与输出：
  - 反差：L* P5/P50/P95/跨度、暗部/高光削波、按 Standard L 分段 ΔL；
  - 彩度：整体/暖/绿/蓝扇区相对 Standard 的彩度比；
  - 拟合：holdout 输出 vs target 的 ΔE00（掩码内）+ manifest protect 聚合。
输出：tmp/grid_nz/v17_vs_v14_eval.json

用法（cwd = a7c_custom_lut 仓库根）：python -B new_training_v11/analysis/eval_v17.py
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
from analyze_fuji_contrast import _legacy_target_from_desc  # noqa: E402

GRID = A.GRID
HOLDOUT = A.HOLDOUT
OUT = GRID / "v17_vs_v14_eval.json"

SLOTS = [
    (1, "zv1m2-st", "ST"), (2, "zv1m2-pt", "PT"), (3, "zv1m2-nt", "NT"),
    (4, "zv1m2-fl", "FL"), (5, "sony-fl2", "FL2"), (6, "sony-fl3", "FL3"),
    (7, "zv1m2-in", "IN"), (8, "zv1m2-sh", "SH"),
    (9, "fuji-cc", "ClassicChrome"), (10, "fuji-nc", "ClassicNeg"),
    (11, "fuji-nn", "NostalgicNeg"), (12, "fuji-astia", "Astia"),
    (13, "fuji-velvia", "Velvia"), (14, "fuji-pnh", "ProNegHi"),
    (15, "fuji-pns", "ProNegStd"), (16, "fuji-provia", "Provia"),
    (17, "ricoh-gr-pos", "GR_Positive"), (18, "ricoh-gr-neg", "GR_Negative"),
]


def target_from_desc(desc):
    sat = float(desc.get("saturation_scale", 1.0))
    ev = float(desc.get("exposure_ev", 0.0))
    if desc["kind"] == "dcp":
        try:
            return A.make_target(dcp_path=desc["path"],
                                 dcp_kelvin=desc.get("kelvin", 5200.0),
                                 dcp_tone=desc["tone"],
                                 white=desc.get("white_point", (desc.get("base") or {}).get("white_point")),
                                 dcp_base=desc.get("dcp_base", "raw"),
                                 dcp_color_matrix=bool(str(desc.get("color_matrix", "")).startswith("ColorMatrix")),
                                 sat=sat, exposure_ev=ev)
        except ValueError:
            return _legacy_target_from_desc(desc)
    base = desc.get("base") or {}
    return A.make_target(cube_path=desc["path"], cube_input=desc["input_space"],
                         cube_base=("edit" if desc.get("edit_base") else "linear"),
                         white=base.get("white_point"), sat=sat, exposure_ev=ev)


def load_variant(dirname, slot, lid):
    out = GRID / dirname
    mp = out / f"targetfit_Standard_{lid}.json"
    if not mp.exists():
        return None
    manifest = json.loads(mp.read_text(encoding="utf-8"))
    tgt = target_from_desc(manifest["target"])
    ex = manifest["export"]
    return dict(
        slot=slot, lid=lid, dir=dirname, manifest=manifest, target_obj=tgt,
        matrix=np.asarray(ex["matrix_q10"], np.float64),
        gamma=np.asarray(ex["gamma96"], np.float64) / 1023.0,
        coef=np.asarray(ex["coef8"], np.int64),
        grid=np.asarray(ex["grid"], np.int64),
        grid_model=manifest["fit"]["grid_model"],
        scale=int(manifest["recipe"]["scale"]),
    )


def new_acc():
    return dict(
        n=0,
        p05_t=0.0, p50_t=0.0, p95_t=0.0, span_t=0.0,
        p05_o=0.0, p50_o=0.0, p95_o=0.0, span_o=0.0,
        clipH_t=0.0, clipH_o=0.0, clipD_t=0.0, clipD_o=0.0,
        sh_t=0.0, mid_t=0.0, hi_t=0.0, sh_o=0.0, mid_o=0.0, hi_o=0.0,
        csum_t=0.0, csum_o=0.0,
        cs_t=[0.0, 0.0, 0.0], cs_o=[0.0, 0.0, 0.0],
        de00_sum=0.0, de00_max=0.0, de00_n=0,
    )


def collect(a, mask, rgb01, S_m, secs, w_std):
    rgb01 = np.clip(np.asarray(rgb01, np.float64).reshape(-1, 3), 0.0, 1.0)
    L = A.lab_of(rgb01)[mask]
    C = np.sqrt(L[:, 1] ** 2 + L[:, 2] ** 2)
    n = len(S_m)
    a["n"] += n
    return L, C, rgb01[mask], n


def main():
    variants = []
    for ver, dirname in (("v14", "final_v14_v2"), ("v17", "final_v17_v2")):
        for slot, lid, name in SLOTS:
            v = load_variant(dirname, slot, lid)
            if v is None:
                print("missing", ver, slot, lid, flush=True)
                continue
            v["ver"] = ver
            v["name"] = name
            variants.append(v)
    print("variants", len(variants), flush=True)
    if not variants:
        return 1
    frames = sorted(HOLDOUT.glob("*.ARW"))
    keys = [f"{v['ver']}:{v['slot']}" for v in variants]
    acc = {k: new_acc() for k in keys}
    std_stats = dict(n=0, csum=0.0, cs=[0.0, 0.0, 0.0],
                     p05=0.0, p50=0.0, p95=0.0, span=0.0,
                     clipH=0.0, clipD=0.0)
    t0 = time.time()
    for fi, arw in enumerate(frames, 1):
        lin, look, _ = A.ET.load(arw, "Standard", scale=8)
        lin3 = np.asarray(lin, np.float64)
        lin_flat = lin3.reshape(-1, 3)
        std01 = A.edit_display01(lin3, look).reshape(-1, 3)
        S = A.lab_of(std01)
        mask = A.M.luma_mask(std01)
        S_m = S[mask]
        Cs = np.sqrt(S_m[:, 1] ** 2 + S_m[:, 2] ** 2)
        n = len(S_m)
        hsl = np.degrees(np.arctan2(S_m[:, 1], S_m[:, 2])) % 360.0
        secs = [(hsl >= 45) & (hsl < 105), (hsl >= 105) & (hsl < 195),
                (hsl >= 195) & (hsl < 285)]
        std_stats["n"] += n
        std_stats["csum"] += float(Cs.sum())
        for i, m in enumerate(secs):
            std_stats["cs"][i] += float(Cs[m].sum())
        sp5, sp50, sp95 = np.percentile(S_m[:, 0], [5, 50, 95])
        std_stats["p05"] += sp5 * n
        std_stats["p50"] += sp50 * n
        std_stats["p95"] += sp95 * n
        std_stats["span"] += (sp95 - sp5) * n
        sm = std01[mask]
        std_stats["clipH"] += int((sm.max(axis=1) >= 0.995).sum())
        std_stats["clipD"] += int((sm.max(axis=1) <= 0.005).sum())
        conds = (S_m[:, 0] < 30.0, (S_m[:, 0] >= 30.0) & (S_m[:, 0] <= 70.0),
                 S_m[:, 0] > 70.0)

        for v in variants:
            k = f"{v['ver']}:{v['slot']}"
            a = acc[k]
            a["n"] += n
            tgt_raw = v["target_obj"].render(
                lin3, look=(look if v["target_obj"].edit_base else None))
            tgt01 = np.clip(np.asarray(tgt_raw, np.float64).reshape(-1, 3), 0.0, 1.0)
            out01 = A.BF.forward(lin_flat, v["matrix"], v["gamma"], v["coef"],
                                 v["grid"], v["grid_model"])
            labs = {}
            for tag, rgb in (("t", tgt01), ("o", out01)):
                L = A.lab_of(rgb)[mask]
                labs[tag] = L
                C = np.sqrt(L[:, 1] ** 2 + L[:, 2] ** 2)
                p5, p50, p95 = np.percentile(L[:, 0], [5, 50, 95])
                a[f"p05_{tag}"] += p5 * n
                a[f"p50_{tag}"] += p50 * n
                a[f"p95_{tag}"] += p95 * n
                a[f"span_{tag}"] += (p95 - p5) * n
                rm = rgb[mask]
                a[f"clipH_{tag}"] += int((rm.max(axis=1) >= 0.995).sum())
                a[f"clipD_{tag}"] += int((rm.max(axis=1) <= 0.005).sum())
                for nm, cond in zip(("sh", "mid", "hi"), conds):
                    if cond.any():
                        a[f"{nm}_{tag}"] += float((L[cond, 0] - S_m[cond, 0]).sum())
                a[f"csum_{tag}"] += float(C.sum())
                for i, m in enumerate(secs):
                    a[f"cs_{tag}"][i] += float(C[m].sum())
            # 掩码内输出 vs 目标 ΔE00
            de = A.M.delta_e00_from_lab(labs["o"], labs["t"])
            a["de00_sum"] += float(de.sum())
            a["de00_n"] += int(de.size)
            a["de00_max"] = max(a["de00_max"], float(de.max()))
        print(f"[{fi}/{len(frames)}] {arw.name} {time.time()-t0:.0f}s", flush=True)

    sn = std_stats["n"]
    std = dict(p05=std_stats["p05"] / sn, p50=std_stats["p50"] / sn,
               p95=std_stats["p95"] / sn, span=std_stats["span"] / sn,
               clipH=std_stats["clipH"] / sn, clipD=std_stats["clipD"] / sn,
               csum=std_stats["csum"] / sn,
               cs=[x / sn for x in std_stats["cs"]])

    report = dict(holdout="baseline/holdout_2026", n_pix=sn, standard=std,
                  slots={})
    for v in variants:
        k = f"{v['ver']}:{v['slot']}"
        a = acc[k]
        n = a["n"] or 1
        m = v["manifest"]
        prot = m["metrics"].get("protect") or []
        px = np.asarray([p["pixels"] for p in prot], np.float64) if prot else np.zeros(1)
        gd = np.asarray([p["grid_de00"] for p in prot], np.float64) if prot else np.zeros(1)
        holdout_de = float((px * gd).sum() / (px.sum() or 1.0)) if prot else None
        rec = dict(
            slot=v["slot"], lid=v["lid"], name=v["name"], ver=v["ver"],
            target_desc=v["manifest"]["target"],
            p05_t=a["p05_t"] / n, p50_t=a["p50_t"] / n, p95_t=a["p95_t"] / n,
            span_t=a["span_t"] / n, clipH_t=a["clipH_t"] / n, clipD_t=a["clipD_t"] / n,
            p05_o=a["p05_o"] / n, p50_o=a["p50_o"] / n, p95_o=a["p95_o"] / n,
            span_o=a["span_o"] / n, clipH_o=a["clipH_o"] / n, clipD_o=a["clipD_o"] / n,
            dL_t=dict(sh=a["sh_t"] / n, mid=a["mid_t"] / n, hi=a["hi_t"] / n),
            dL_o=dict(sh=a["sh_o"] / n, mid=a["mid_o"] / n, hi=a["hi_o"] / n),
            C_t=a["csum_t"] / n / std["csum"],
            C_o=a["csum_o"] / n / std["csum"],
            C_sec_t=[a["cs_t"][i] / n / std["cs"][i] for i in range(3)],
            C_sec_o=[a["cs_o"][i] / n / std["cs"][i] for i in range(3)],
            de00_out_target=a["de00_sum"] / (a["de00_n"] or 1),
            de00_max=a["de00_max"],
            holdout_de00_manifest=holdout_de,
            target_audit=(v["manifest"]["target"].get("audit") or {}),
            quality=(v["manifest"].get("metrics", {}).get("all", {}).get("qualify")),
        )
        report["slots"].setdefault(str(v["slot"]), {})[v["ver"]] = rec

    OUT.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print("wrote", OUT, flush=True)

    print(f"\nStd: p05 {std['p05']:.1f} p50 {std['p50']:.1f} p95 {std['p95']:.1f} "
          f"span {std['span']:.1f} clipD {std['clipD']*100:.2f}% clipH {std['clipH']*100:.2f}%")
    print(f"\n{'slot':>4} {'name':14s} {'ver':3s} "
          f"{'p05t':>5s} {'p95t':>5s} {'spant':>5s} {'cDt%':>5s} {'cHt%':>5s} "
          f"{'C_t':>5s} {'Cw':>4s} {'Cg':>4s} {'Cb':>4s} "
          f"{'spano':>5s} {'cDo%':>5s} {'C_o':>5s} {'de00':>5s} {'ho_de':>5s}")
    for s in [str(x[0]) for x in SLOTS]:
        blk = report["slots"].get(s, {})
        for ver in ("v14", "v17"):
            if ver not in blk:
                continue
            r = blk[ver]
            print(f"{r['slot']:>4} {r['name']:14s} {ver:3s} "
                  f"{r['p05_t']:5.1f} {r['p95_t']:5.1f} {r['span_t']:5.1f} "
                  f"{r['clipD_t']*100:5.1f} {r['clipH_t']*100:5.1f} "
                  f"{r['C_t']:5.2f} {r['C_sec_t'][0]:4.2f} {r['C_sec_t'][1]:4.2f} "
                  f"{r['C_sec_t'][2]:4.2f} "
                  f"{r['span_o']:5.1f} {r['clipD_o']*100:5.1f} {r['C_o']:5.2f} "
                  f"{r['de00_out_target']:5.2f} "
                  f"{r['holdout_de00_manifest'] if r['holdout_de00_manifest'] is not None else float('nan'):5.2f}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
