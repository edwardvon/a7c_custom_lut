# -*- coding: utf-8 -*-
"""新优化管线重训的 4 个代表滤镜（opt4_*）与 v14 同槽包在 17 帧自然场景
holdout 上的对比分析。

复用 analyze_eval_sources.py 的加载器与风格统计：
  - 拟合/留出误差：all/dev/test（manifest）+ holdout 像素加权/逐帧均值/最差帧/p95；
  - 端点与中性灰：高光削波比例、暗部压死比例、中性灰 ΔL/Δa/Δb（输出 vs target）；
  - 风格描述子：整体/亮度三段/色相分区彩度比与色相偏移；
  - 新输出 vs v14 输出、新 target vs v14 target 的 ΔE00（Std 掩码内）；
  - 新管线诊断字段：target.audit、base_matrix、metrics.endpoints、quality_gate。

用法（cwd=e:\\coding\\sony）：
  python -B new_training_v11/analysis/compare_opt4_v14.py
输出：tmp/grid_nz/opt4_vs_v14.json
"""
from __future__ import annotations

import json
import sys
import time
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import analyze_eval_sources as A  # noqa: E402  复用 load_variant/acc_stats/finalize 等

GRID = A.GRID
HOLDOUT = A.HOLDOUT
OUT = GRID / "opt4_vs_v14.json"

OPT = [
    ("opt4_fl2", "opt4_fl2", "sony-fl2", "fl2", "新管线 FL2·Sony cube"),
    ("opt4_grpos", "opt4_grpos", "ricoh-gr-pos", "grpos", "新管线 理光正片·GR4 cube"),
    ("opt4_nc_snap", "opt4_nc_snap", "fuji-nc", "nc", "新管线 NC·Snap cube"),
    ("opt4_velvia_snap", "opt4_velvia_snap", "fuji-velvia", "velvia", "新管线 Velvia·Snap cube"),
]
V14 = [
    ("v14_fl2", "final_v14_v2", "sony-fl2", "fl2", "v14 FL2"),
    ("v14_grpos", "final_v14_v2", "ricoh-gr-pos", "grpos", "v14 理光正片"),
    ("v14_nc", "final_v14_v2", "fuji-nc", "nc", "v14 NC"),
    ("v14_velvia", "final_v14_v2", "fuji-velvia", "velvia", "v14 Velvia"),
]
PAIRS = [
    ("opt4_fl2", "v14_fl2", "fl2"),
    ("opt4_grpos", "v14_grpos", "grpos"),
    ("opt4_nc_snap", "v14_nc", "nc"),
    ("opt4_velvia_snap", "v14_velvia", "velvia"),
]


def _agg(vals):
    """[(mean, p95, n)] -> 像素加权均值/p95 均值/最差帧。"""
    if not vals:
        return None
    n = np.asarray([x[2] for x in vals], np.float64)
    mean = np.asarray([x[0] for x in vals], np.float64)
    p95 = np.asarray([x[1] for x in vals], np.float64)
    return dict(px_mean=float((mean * n).sum() / n.sum()),
                frame_mean=float(mean.mean()),
                frame_max=float(mean.max()),
                p95_mean=float(p95.mean()),
                p95_max=float(p95.max()))


def main():
    variants = []
    for entry in OPT + V14:
        v = A.load_variant(entry)
        if v is None:
            print("skip missing", entry[0], flush=True)
            continue
        variants.append(v)
    keys = [v["key"] for v in variants]
    print("variants", keys, flush=True)
    if not all(a in keys and b in keys for a, b, _ in PAIRS):
        missing = [p for p in PAIRS if p[0] not in keys or p[1] not in keys]
        print("ERROR missing pair variants:", missing, flush=True)
        return 1
    frames = sorted(HOLDOUT.glob("*.ARW"))
    labels = A.fit_18.holdout_labels()
    scale = variants[0]["scale"]
    print(f"holdout frames={len(frames)} scale={scale}", flush=True)

    acc = {k: A.new_acc() for k in keys}
    clip = {k: dict(hi_o=0, hi_s=0, hi_t=0, lo_o=0, lo_s=0, lo_t=0) for k in keys}
    frames_de = {k: [] for k in keys}
    pair_out = {f"{a}|{b}": [] for a, b, _ in PAIRS}
    pair_tgt = {f"{a}|{b}": [] for a, b, _ in PAIRS}
    pair_spec = []
    for a, b, fam in PAIRS:
        pair_spec.append((a, b, f"{a}|{b}"))

    t0 = time.time()
    for fi, arw in enumerate(frames, 1):
        lin, look, _ = A.ET.load(arw, "Standard", scale=scale)
        lin3 = np.asarray(lin, np.float64)
        lin_flat = lin3.reshape(-1, 3)
        std01 = A.edit_display01(lin3, look).reshape(-1, 3)
        S = A.lab_of(std01)
        mask = A.M.luma_mask(std01)
        S_lab = S[mask]
        hi_s = int((std01[mask].max(axis=1) >= 0.995).sum())
        lo_s = int((std01[mask].max(axis=1) <= 0.005).sum())
        labs_o, labs_t = {}, {}
        for v in variants:
            k = v["key"]
            tgt_raw = v["target_obj"].render(
                lin3, look=(look if v["target_obj"].edit_base else None))
            tgt01 = np.clip(np.asarray(tgt_raw, np.float64).reshape(-1, 3), 0.0, 1.0)
            out01 = A.BF.forward(lin_flat, v["matrix"], v["gamma"], v["coef"],
                                 v["grid"], v["grid_model"])
            T = A.lab_of(tgt01)
            O = A.lab_of(out01)
            T_m, O_m = T[mask], O[mask]
            labs_o[k] = (O, out01, mask)
            labs_t[k] = T_m
            A.acc_stats(O_m, S_lab, T_m, acc[k])
            clip[k]["hi_o"] += int((out01[mask].max(axis=1) >= 0.995).sum())
            clip[k]["hi_t"] += int((tgt01[mask].max(axis=1) >= 0.995).sum())
            clip[k]["lo_o"] += int((out01[mask].max(axis=1) <= 0.005).sum())
            clip[k]["lo_t"] += int((tgt01[mask].max(axis=1) <= 0.005).sum())
            clip[k]["hi_s"] += hi_s
            clip[k]["lo_s"] += lo_s
            de = A.M.delta_e00_from_lab(O_m, T_m)
            mask_t = A.M.luma_mask(tgt01)
            de_t = A.M.delta_e00_from_lab(O[mask_t], T[mask_t])
            frames_de[k].append(dict(
                file=arw.name, label=labels.get(arw.name),
                de00=float(de.mean()), p95=float(np.percentile(de, 95)),
                de00_tmask=float(de_t.mean()), pixels=int(len(de))))
        for a, b, pkey in pair_spec:
            d = A.M.delta_e00_from_lab(labs_o[a][0][labs_o[a][2]],
                                       labs_o[b][0][labs_o[b][2]])
            pair_out[pkey].append((float(d.mean()), float(np.percentile(d, 95)), len(d)))
            d = A.M.delta_e00_from_lab(labs_t[a], labs_t[b])
            pair_tgt[pkey].append((float(d.mean()), float(np.percentile(d, 95)), len(d)))
        print(f"[{fi}/{len(frames)}] {arw.name} {time.time() - t0:.1f}s", flush=True)

    report = dict(holdout="baseline/holdout_2026", scale=scale,
                  variants={}, pairs={})
    for v in variants:
        k = v["key"]
        de = [f["de00"] for f in frames_de[k]]
        px = np.asarray([f["pixels"] for f in frames_de[k]], np.float64)
        dem = np.asarray(de, np.float64)
        st = A.finalize(acc[k], clip[k])
        man = v["manifest"]
        fitrep = v["fitrep"]
        rmetrics = fitrep.get("metrics", {})
        post = {sp: (rmetrics.get(sp, {}).get("post") or {}) for sp in ("all", "dev", "test")}
        endpoints = {sp: (post[sp].get("endpoints") if post[sp] else None)
                     for sp in ("all", "dev", "test")}
        if fitrep.get("endpoints"):
            endpoints.setdefault("all_pts", fitrep["endpoints"])
        prot = v["protect"]
        check = None
        if prot:
            diffs = [abs(f["de00_tmask"] - float(prot[f["file"]]["grid_de00"]))
                     for f in frames_de[k] if f["file"] in prot]
            check = dict(protect_max_abs_diff=max(diffs) if diffs else None)
        report["variants"][k] = dict(
            label=v["label"], family=v["family"], dir=v["dir"], lid=v["lid"],
            target_kind=man["target"]["kind"],
            target_path=man["target"].get("path"),
            edit_base=bool(man["target"].get("edit_base")),
            white=(man["target"].get("base") or {}).get("white_point"),
            base_matrix=(man["target"].get("base") or {}).get("base_matrix"),
            grid_nz=int(np.count_nonzero(v["grid"])),
            fit=dict(
                holdout_de00_px=float((dem * px).sum() / px.sum()),
                holdout_de00_frame_mean=float(dem.mean()),
                holdout_de00_frame_max=float(dem.max()),
                frame_p95_mean=float(np.mean([f["p95"] for f in frames_de[k]])),
                all=float(post["all"].get("de00_mean", float("nan"))),
                dev=float(post["dev"].get("de00_mean", float("nan"))),
                test=float(post["test"].get("de00_mean", float("nan"))),
                manifest_holdout=(fitrep.get("holdout") or {}).get("aggregate"),
                replay=(man.get("replay") or fitrep.get("replay") or None),
                check=check,
            ),
            style=st,
            frames=frames_de[k],
            diagnostics=dict(
                target_audit=(man.get("target") or {}).get("audit"),
                endpoints=endpoints,
                quality_gate=fitrep.get("quality_gate") or man.get("quality_gate"),
            ),
        )
    for a, b, fam in PAIRS:
        pkey = f"{a}|{b}"
        ro = _agg(pair_out[pkey])
        rt = _agg(pair_tgt[pkey])
        report["pairs"][pkey] = dict(family=fam, out=ro, target=rt)

    def clean(x):
        if isinstance(x, dict):
            return {k: clean(v) for k, v in x.items()}
        if isinstance(x, list):
            return [clean(v) for v in x]
        if isinstance(x, float) and not np.isfinite(x):
            return None
        return x

    OUT.write_text(json.dumps(clean(report), ensure_ascii=False, indent=2), encoding="utf-8")
    print("wrote", OUT, flush=True)

    # ---- 控制台摘要 ----
    print("\n=== holdout 拟合/留出（ΔE00，Std 掩码，17 帧） ===")
    print("key                hold_px frame  fmax  p95m |  all   dev  test | grid_nz replay")
    for k, r in report["variants"].items():
        f = r["fit"]
        rp = f.get("replay")
        rp_s = "n/a"
        if isinstance(rp, dict):
            rp_s = "PASS" if rp.get("passed") else "FAIL"
        elif isinstance(rp, bool):
            rp_s = "PASS" if rp else "FAIL"
        print(f"{k:18s} {f['holdout_de00_px']:7.3f} {f['holdout_de00_frame_mean']:5.3f} "
              f"{f['holdout_de00_frame_max']:5.2f} {f['frame_p95_mean']:5.2f} | "
              f"{f['all']:5.2f} {f['dev']:5.2f} {f['test']:5.2f} | "
              f"{r['grid_nz']:3d}    {rp_s}")
    print("\n=== 风格描述子（Std 掩码，17 帧） ===")
    print("key                L_s/L_o/L_t          C_ratio(o/t)  dC_o/dC_t "
          "| band dL(o/t) shadow  mid  high | clipH(o/s/t) clipD(o/s/t)")
    for k, r in report["variants"].items():
        s = r["style"]
        b = s["bands"]
        print(f"{k:18s} {s['L_s']:5.2f}/{s['L_o']:5.2f}/{s['L_t']:5.2f} "
              f"{s['chroma_ratio_o']:.3f}/{s['chroma_ratio_t']:.3f} "
              f"{s['dC_o']:+.3f}/{s['dC_t']:+.3f} | "
              f"{b['shadow']['dL_o']:+.1f}/{b['shadow']['dL_t']:+.1f} "
              f"{b['mid']['dL_o']:+.1f}/{b['mid']['dL_t']:+.1f} "
              f"{b['high']['dL_o']:+.1f}/{b['high']['dL_t']:+.1f} | "
              f"{s['clip_high_o']:.4f}/{s['clip_high_s']:.4f}/{s['clip_high_t']:.4f} "
              f"{s['clip_dark_o']:.4f}/{s['clip_dark_s']:.4f}/{s['clip_dark_t']:.4f}")
    print("\n=== 中性灰（Std C<=5） ===")
    print("key                dL_o/dA_o/dB_o      dL_t/dA_t/dB_t")
    for k, r in report["variants"].items():
        n = r["style"]["neutral"]
        print(f"{k:18s} {n['dL_o']:+.2f}/{n['da_o']:+.2f}/{n['db_o']:+.2f}   "
              f"{n['dL_t']:+.2f}/{n['da_t']:+.2f}/{n['db_t']:+.2f}")
    print("\n=== 色相分区彩度比（o/t）与色相偏移(o/t) ===")
    secs = ["red-orange", "yellow", "green", "cyan", "blue", "magenta"]
    print("key                " + "  ".join(f"{s:>17s}" for s in secs))
    for k, r in report["variants"].items():
        sec = r["style"]["sectors"]
        cells = [f"{sec[s]['chroma_ratio_o']:.2f}/{sec[s]['chroma_ratio_t']:.2f}"
                 f"({sec[s]['hue_shift_o']:.1f}/{sec[s]['hue_shift_t']:.1f})"
                 for s in secs]
        print(f"{k:18s} " + "  ".join(f"{c:>17s}" for c in cells))
    print("\n=== 同槽成对差异（新 vs v14，holdout ΔE00） ===")
    for pkey, r in report["pairs"].items():
        o, t = r["out"], r["target"]
        print(f"{pkey:26s} out px {o['px_mean']:6.3f} fmax {o['frame_max']:5.2f} p95 "
              f"{o['p95_mean']:5.2f} | target px {t['px_mean']:6.3f}")
    print("\n=== 新管线诊断 ===")
    for k, r in report["variants"].items():
        d = r["diagnostics"]
        print(f"[{k}] target.audit={json.dumps(d['target_audit'], ensure_ascii=False)}")
        for sp in ("all", "dev", "test"):
            ep = d["endpoints"].get(sp)
            if ep:
                print(f"    endpoints[{sp}]={json.dumps(ep, ensure_ascii=False)}")
        qg = d["quality_gate"]
        if qg:
            print(f"    quality_gate={json.dumps(qg, ensure_ascii=False)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
