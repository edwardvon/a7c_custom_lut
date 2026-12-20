# -*- coding: utf-8 -*-
"""评估性训练结果的多源风格还原度分析（17 帧独立自然场景 holdout）。

对每组训练出的模型在 holdout 上同时比较：
  A. 拟合/留出精度（相对各自 target 的 ΔE00 mean/p95/max）；
  B. 风格描述子相对相机 Standard(Edit) 的偏差：
     整体亮度/彩度、按亮度分段的 ΔL（暗部/中间调/高光）、通道削波比例、
     按 Lab 色相分区的彩度比、中性灰偏色、色相偏移；
     以及模型输出相对其 target 的"描述子还原误差"；
  C. 同滤镜多源（NC / Velvia）的源间目标差异 vs 训练结果差异 ΔE00。
同时纳入 v14/v16 既有包（槽 5/10/13/17）作参照（旧 scene 切分、F5 修正前）。

用法：python -B new_training_v11/analysis/analyze_eval_sources.py
输出：tmp/grid_nz/eval_sources_style.json
"""
from __future__ import annotations

import json
import sys
import time
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
V11 = REPO / "new_training_v11"
for p in (V11, V11 / "B_fit", V11 / "pipeline", REPO / "tools", REPO / "tools" / "look"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import edit_truth as ET  # noqa: E402
import grid405 as G  # noqa: E402
import fit_18  # noqa: E402
from pipeline import basefit as BF  # noqa: E402
from pipeline import metrics as M  # noqa: E402
from pipeline.targets import edit_display01, make_target  # noqa: E402

GRID = REPO / "tmp" / "grid_nz"
HOLDOUT = REPO / "baseline" / "holdout_2026"
OUT = GRID / "eval_sources_style.json"

# (key, dir, look_id, family, label)
EVAL = [
    ("fl2", "eval_fl2", "sony-fl2", "fl2", "FL2·Sony cube"),
    ("grpos", "eval_grpos", "ricoh-gr-pos", "grpos", "理光正片·GR4 cube"),
    ("nc_snap", "eval_nc_snap", "fuji-nc", "nc", "NC·Snapseed cube"),
    ("nc_abpy", "eval_nc_abpy", "fuji-nc", "nc", "NC·abpy/src18 cube"),
    ("nc_dcp", "eval_nc_dcp", "fuji-nc", "nc", "NC·MTriton DCP"),
    ("velvia_snap", "eval_velvia_snap", "fuji-velvia", "velvia", "Velvia·Snapseed cube"),
    ("velvia_abpy", "eval_velvia_abpy", "fuji-velvia", "velvia", "Velvia·abpy/src18 cube"),
    ("velvia_dcp", "eval_velvia_dcp", "fuji-velvia", "velvia", "Velvia·MTriton DCP"),
]
REF = [
    ("v14_fl2", "final_v14_v2", "sony-fl2", "fl2", "v14 FL2"),
    ("v14_nc", "final_v14_v2", "fuji-nc", "nc", "v14 NC"),
    ("v14_velvia", "final_v14_v2", "fuji-velvia", "velvia", "v14 Velvia"),
    ("v14_grpos", "final_v14_v2", "ricoh-gr-pos", "grpos", "v14 理光正片"),
    ("v16_fl2", "final_v16_v2", "sony-fl2", "fl2", "v16 FL2"),
    ("v16_nc", "final_v16_v2", "fuji-nc", "nc", "v16 NC"),
    ("v16_velvia", "final_v16_v2", "fuji-velvia", "velvia", "v16 Velvia"),
    ("v16_grpos", "final_v16_v2", "ricoh-gr-pos", "grpos", "v16 理光正片"),
]

SECTORS = [(0, 60, "red-orange"), (60, 120, "yellow"), (120, 180, "green"),
           (180, 240, "cyan"), (240, 300, "blue"), (300, 360, "magenta")]


def target_from_desc(desc):
    base = desc.get("base") or {}
    if desc["kind"] == "dcp":
        return make_target(dcp_path=desc["path"], dcp_kelvin=desc.get("kelvin", 5200.0),
                           dcp_tone=desc["tone"],
                           white=desc.get("white_point", base.get("white_point")),
                           dcp_base=desc.get("dcp_base", "raw"),
                           dcp_color_matrix=bool(desc.get("color_matrix", "").startswith("ColorMatrix")))
    return make_target(cube_path=desc["path"], cube_input=desc["input_space"],
                       cube_base=("edit" if desc.get("edit_base") else "linear"),
                       white=base.get("white_point"))


def load_variant(entry):
    key, dirname, lid, family, label = entry
    out = GRID / dirname
    mp = out / f"targetfit_Standard_{lid}.json"
    if not mp.exists():
        return None
    manifest = json.loads(mp.read_text(encoding="utf-8"))
    fp = out / f"{lid}.fit.json"
    fitrep = json.loads(fp.read_text(encoding="utf-8")) if fp.exists() else {}
    tgt = target_from_desc(manifest["target"])
    ex = manifest["export"]
    return dict(
        key=key, family=family, label=label, dir=dirname, lid=lid,
        manifest=manifest, fitrep=fitrep, target_obj=tgt,
        matrix=np.asarray(ex["matrix_q10"], np.float64),
        # manifest 里的 gamma96 是 0..1023 的 10-bit 整数；basefit.forward 要归一化曲线 [0,1]
        gamma=np.asarray(ex["gamma96"], np.float64) / 1023.0,
        coef=np.asarray(ex["coef8"], np.int64),
        grid=np.asarray(ex["grid"], np.int64),
        grid_model=manifest["fit"]["grid_model"],
        scale=int(manifest["recipe"]["scale"]),
        protect={Path(p["arw"]).name: p for p in manifest["metrics"].get("protect", [])},
    )


def lab_of(rgb01):
    return G.srgb_to_lab(G.to8(np.clip(rgb01, 0.0, 1.0)))


def acc_stats(O, S, T, acc):
    """在 Std 掩码内累计像素级风格统计（O=输出, S=Standard, T=target, Lab D65）。"""
    n = len(O)
    acc["n"] += n
    acc["L_s"] += S[:, 0].sum()
    acc["L_o"] += O[:, 0].sum()
    acc["L_t"] += T[:, 0].sum()
    C_s = np.hypot(S[:, 1], S[:, 2])
    C_o = np.hypot(O[:, 1], O[:, 2])
    C_t = np.hypot(T[:, 1], T[:, 2])
    acc["C_s"] += C_s.sum()
    acc["C_o"] += C_o.sum()
    acc["C_t"] += C_t.sum()
    acc["dC_s"] += (C_o - C_s).sum()
    acc["dC_t"] += (C_t - C_s).sum()
    # 亮度分段（按 Standard 的 L）
    for name, m in (("shadow", S[:, 0] < 30.0),
                    ("mid", (S[:, 0] >= 30.0) & (S[:, 0] <= 70.0)),
                    ("high", S[:, 0] > 70.0)):
        if m.any():
            acc[f"band_{name}_n"] += int(m.sum())
            acc[f"band_{name}_dL_o"] += float((O[m, 0] - S[m, 0]).sum())
            acc[f"band_{name}_dL_t"] += float((T[m, 0] - S[m, 0]).sum())
            cs = C_s[m]
            good = cs > 3.0
            acc[f"band_{name}_cs"] += float(cs[good].sum())
            acc[f"band_{name}_co"] += float(C_o[m][good].sum())
            acc[f"band_{name}_ct"] += float(C_t[m][good].sum())
    # 色相分区（Standard 色相，排除低彩度）
    h_s = np.degrees(np.arctan2(S[:, 1], S[:, 2])) % 360.0
    for i, (lo, hi, _) in enumerate(SECTORS):
        m = (h_s >= lo) & (h_s < hi) & (C_s >= 8.0)
        acc[f"sec{i}_n"] += int(m.sum())
        acc[f"sec{i}_cs"] += float(C_s[m].sum())
        acc[f"sec{i}_co"] += float(C_o[m].sum())
        acc[f"sec{i}_ct"] += float(C_t[m].sum())
        # 色相偏移（加权角差）
        ho = np.degrees(np.arctan2(O[m, 1], O[m, 2]))
        ht = np.degrees(np.arctan2(T[m, 1], T[m, 2]))
        hs = np.degrees(np.arctan2(S[m, 1], S[m, 2]))
        dho = np.abs((ho - hs + 180.0) % 360.0 - 180.0)
        dht = np.abs((ht - hs + 180.0) % 360.0 - 180.0)
        acc[f"sec{i}_dho"] += float((dho * C_s[m]).sum())
        acc[f"sec{i}_dht"] += float((dht * C_s[m]).sum())
        acc[f"sec{i}_w"] += float(C_s[m].sum())
    # 中性灰（Standard C<=5）
    m = C_s <= 5.0
    if m.any():
        acc["neu_n"] += int(m.sum())
        acc["neu_dL_o"] += float((O[m, 0] - S[m, 0]).sum())
        acc["neu_da_o"] += float((O[m, 1] - S[m, 1]).sum())
        acc["neu_db_o"] += float((O[m, 2] - S[m, 2]).sum())
        acc["neu_dL_t"] += float((T[m, 0] - S[m, 0]).sum())
        acc["neu_da_t"] += float((T[m, 1] - S[m, 1]).sum())
        acc["neu_db_t"] += float((T[m, 2] - S[m, 2]).sum())


def new_acc():
    keys = ["n", "L_s", "L_o", "L_t", "C_s", "C_o", "C_t", "dC_s", "dC_t",
            "neu_n", "neu_dL_o", "neu_da_o", "neu_db_o",
            "neu_dL_t", "neu_da_t", "neu_db_t"]
    for name in ("shadow", "mid", "high"):
        keys += [f"band_{name}_n", f"band_{name}_dL_o", f"band_{name}_dL_t",
                 f"band_{name}_cs", f"band_{name}_co", f"band_{name}_ct"]
    for i in range(6):
        keys += [f"sec{i}_n", f"sec{i}_cs", f"sec{i}_co", f"sec{i}_ct",
                 f"sec{i}_dho", f"sec{i}_dht", f"sec{i}_w"]
    return {k: 0.0 for k in keys}


def div(a, b):
    return float(a / b) if b else 0.0


def finalize(acc, clip):
    n = acc["n"] or 1.0
    out = dict(
        n=int(acc["n"]),
        L_s=div(acc["L_s"], n), L_o=div(acc["L_o"], n), L_t=div(acc["L_t"], n),
        dL_o=div(acc["L_o"] - acc["L_s"], n), dL_t=div(acc["L_t"] - acc["L_s"], n),
        C_s=div(acc["C_s"], n), C_o=div(acc["C_o"], n), C_t=div(acc["C_t"], n),
        chroma_ratio_o=div(acc["C_o"], acc["C_s"]),
        chroma_ratio_t=div(acc["C_t"], acc["C_s"]),
        dC_o=div(acc["dC_s"], n), dC_t=div(acc["dC_t"], n),
        clip_high_o=div(clip["hi_o"], n), clip_high_s=div(clip["hi_s"], n),
        clip_high_t=div(clip["hi_t"], n),
        clip_dark_o=div(clip["lo_o"], n), clip_dark_s=div(clip["lo_s"], n),
        clip_dark_t=div(clip["lo_t"], n),
        neutral=dict(
            n=int(acc["neu_n"]),
            dL_o=div(acc["neu_dL_o"], acc["neu_n"]),
            da_o=div(acc["neu_da_o"], acc["neu_n"]),
            db_o=div(acc["neu_db_o"], acc["neu_n"]),
            dL_t=div(acc["neu_dL_t"], acc["neu_n"]),
            da_t=div(acc["neu_da_t"], acc["neu_n"]),
            db_t=div(acc["neu_db_t"], acc["neu_n"]),
        ),
        bands={},
        sectors={},
    )
    for name in ("shadow", "mid", "high"):
        bn = acc[f"band_{name}_n"] or 1.0
        out["bands"][name] = dict(
            n=int(acc[f"band_{name}_n"]),
            dL_o=div(acc[f"band_{name}_dL_o"], bn),
            dL_t=div(acc[f"band_{name}_dL_t"], bn),
            chroma_ratio_o=div(acc[f"band_{name}_co"], acc[f"band_{name}_cs"]),
            chroma_ratio_t=div(acc[f"band_{name}_ct"], acc[f"band_{name}_cs"]),
        )
    for i, (_, _, sname) in enumerate(SECTORS):
        out["sectors"][sname] = dict(
            n=int(acc[f"sec{i}_n"]),
            chroma_ratio_o=div(acc[f"sec{i}_co"], acc[f"sec{i}_cs"]),
            chroma_ratio_t=div(acc[f"sec{i}_ct"], acc[f"sec{i}_cs"]),
            hue_shift_o=div(acc[f"sec{i}_dho"], acc[f"sec{i}_w"]),
            hue_shift_t=div(acc[f"sec{i}_dht"], acc[f"sec{i}_w"]),
        )
    return out


def main():
    variants = []
    for entry in EVAL + REF:
        v = load_variant(entry)
        if v is None:
            print("skip missing", entry[0])
            continue
        variants.append(v)
    print("variants", [v["key"] for v in variants], flush=True)
    frames = sorted(HOLDOUT.glob("*.ARW"))
    labels = fit_18.holdout_labels()
    scale = variants[0]["scale"]
    print(f"holdout frames={len(frames)} scale={scale}", flush=True)

    acc = {v["key"]: new_acc() for v in variants}
    clip = {v["key"]: dict(hi_o=0, hi_s=0, hi_t=0, lo_o=0, lo_s=0, lo_t=0)
            for v in variants}
    frames_de = {v["key"]: [] for v in variants}
    # pair 关键字按 family 分组
    fam = {}
    for v in variants:
        fam.setdefault(v["family"], []).append(v["key"])
    pair_out = {(a, b): [] for keys in fam.values() for i, a in enumerate(keys)
                for b in keys[i + 1:]}
    pair_tgt = {(a, b): [] for keys in fam.values() for i, a in enumerate(keys)
                for b in keys[i + 1:]}

    t0 = time.time()
    for fi, arw in enumerate(frames, 1):
        lin, look, _ = ET.load(arw, "Standard", scale=scale)
        lin3 = np.asarray(lin, np.float64)
        lin_flat = lin3.reshape(-1, 3)
        std01 = edit_display01(lin3, look).reshape(-1, 3)
        S = lab_of(std01)
        mask = M.luma_mask(std01)
        S_lab = S[mask]
        # Standard 削波标志
        hi_s = int((std01[mask].max(axis=1) >= 0.995).sum())
        lo_s = int((std01[mask].max(axis=1) <= 0.005).sum())
        labs_o, labs_t = {}, {}
        for v in variants:
            tgt_raw = v["target_obj"].render(lin3, look=(look if v["target_obj"].edit_base else None))
            tgt01 = np.clip(np.asarray(tgt_raw, np.float64).reshape(-1, 3), 0.0, 1.0)
            out01 = BF.forward(lin_flat, v["matrix"], v["gamma"], v["coef"],
                               v["grid"], v["grid_model"])
            T = lab_of(tgt01)
            O = lab_of(out01)
            T_m, O_m = T[mask], O[mask]
            labs_o[v["key"]] = O_m
            labs_t[v["key"]] = T_m
            acc_stats(O_m, S_lab, T_m, acc[v["key"]])
            clip[v["key"]]["hi_o"] += int((out01[mask].max(axis=1) >= 0.995).sum())
            clip[v["key"]]["hi_t"] += int((tgt01[mask].max(axis=1) >= 0.995).sum())
            clip[v["key"]]["lo_o"] += int((out01[mask].max(axis=1) <= 0.005).sum())
            clip[v["key"]]["lo_t"] += int((tgt01[mask].max(axis=1) <= 0.005).sum())
            clip[v["key"]]["hi_s"] += hi_s
            clip[v["key"]]["lo_s"] += lo_s
            de = M.delta_e00_from_lab(O_m, T_m)
            mask_t = M.luma_mask(tgt01)
            de_t = M.delta_e00_from_lab(O[mask_t], T[mask_t])
            frames_de[v["key"]].append(dict(
                file=arw.name, label=labels.get(arw.name),
                de00=float(de.mean()), p95=float(np.percentile(de, 95)),
                de00_tmask=float(de_t.mean()), pixels=int(len(de))))
        for (a, b) in pair_out:
            if a not in labs_o or b not in labs_o:
                continue
            d = M.delta_e00_from_lab(labs_o[a], labs_o[b])
            pair_out[(a, b)].append((float(d.mean()), float(np.percentile(d, 95)), len(d)))
            d = M.delta_e00_from_lab(labs_t[a], labs_t[b])
            pair_tgt[(a, b)].append((float(d.mean()), float(np.percentile(d, 95)), len(d)))
        print(f"[{fi}/{len(frames)}] {arw.name} {time.time() - t0:.1f}s", flush=True)

    report = dict(holdout="baseline/holdout_2026", scale=scale, variants={}, pairs={})
    for v in variants:
        k = v["key"]
        de = [f["de00"] for f in frames_de[k]]
        px = np.asarray([f["pixels"] for f in frames_de[k]], np.float64)
        dem = np.asarray(de, np.float64)
        st = finalize(acc[k], clip[k])
        prot = v["protect"]
        check = None
        if prot:
            diffs = [abs(f["de00_tmask"] - float(prot[f["file"]]["grid_de00"]))
                     for f in frames_de[k] if f["file"] in prot]
            check = dict(protect_max_abs_diff=max(diffs) if diffs else None)
        report["variants"][k] = dict(
            label=v["label"], family=v["family"], dir=v["dir"], lid=v["lid"],
            target_kind=v["manifest"]["target"]["kind"],
            target_path=v["manifest"]["target"].get("path"),
            edit_base=bool(v["manifest"]["target"].get("edit_base")),
            white=(v["manifest"]["target"].get("base") or {}).get("white_point"),
            fit=dict(
                holdout_de00_px=float((dem * px).sum() / px.sum()),
                holdout_de00_frame_mean=float(dem.mean()),
                holdout_de00_frame_max=float(dem.max()),
                frame_p95_mean=float(np.mean([f["p95"] for f in frames_de[k]])),
                all=float(v["manifest"]["metrics"]["all"]["post"]["de00_mean"]),
                dev=float(v["manifest"]["metrics"]["dev"]["post"]["de00_mean"]),
                test=float(v["manifest"]["metrics"]["test"]["post"]["de00_mean"]),
                manifest_holdout=(v["fitrep"].get("holdout") or {}).get("aggregate"),
                check=check,
            ),
            style=st,
            frames=frames_de[k],
        )
    for (a, b), vals in pair_out.items():
        tv = pair_tgt.get((a, b), [])
        if not vals:
            continue
        px = np.asarray([x[2] for x in vals], np.float64)
        m = np.asarray([x[0] for x in vals], np.float64)
        p95 = np.asarray([x[1] for x in vals], np.float64)
        rec = dict(
            out_de00_px=float((m * px).sum() / px.sum()),
            out_de00_p95_mean=float(p95.mean()),
            out_de00_frame_max=float(m.max()),
        )
        if tv:
            px_t = np.asarray([x[2] for x in tv], np.float64)
            mt = np.asarray([x[0] for x in tv], np.float64)
            p95t = np.asarray([x[1] for x in tv], np.float64)
            rec.update(
                target_de00_px=float((mt * px_t).sum() / px_t.sum()),
                target_de00_p95_mean=float(p95t.mean()),
            )
        report["pairs"][f"{a}|{b}"] = rec

    # 清理 nan/inf 并写盘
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
    # 控制台摘要
    print("\nkey             hold_px  frame  max   all   dev  test | L_o  C_rat(o/t) "
          "shad/o/t mid/o/t high/o/t | clipH(o/s) clipD(o/s)")
    for k, r in report["variants"].items():
        f, s = r["fit"], r["style"]
        b = s["bands"]
        print(f"{k:15s} {f['holdout_de00_px']:6.3f} {f['holdout_de00_frame_mean']:6.3f} "
              f"{f['holdout_de00_frame_max']:5.2f} {f['all']:5.2f} {f['dev']:5.2f} "
              f"{f['test']:5.2f} | {s['dL_o']:+5.2f} "
              f"{s['chroma_ratio_o']:.2f}/{s['chroma_ratio_t']:.2f} "
              f"{b['shadow']['dL_o']:+.1f}/{b['shadow']['dL_t']:+.1f} "
              f"{b['mid']['dL_o']:+.1f}/{b['mid']['dL_t']:+.1f} "
              f"{b['high']['dL_o']:+.1f}/{b['high']['dL_t']:+.1f} | "
              f"{s['clip_high_o']:.3f}/{s['clip_high_s']:.3f} "
              f"{s['clip_dark_o']:.3f}/{s['clip_dark_s']:.3f}")
    print("\npairs (out vs target ΔE00 px):")
    for name, r in report["pairs"].items():
        print(f"{name:28s} out {r['out_de00_px']:6.3f} (p95 {r['out_de00_p95_mean']:5.2f}) "
              f"| target {r.get('target_de00_px', float('nan')):6.3f} "
              f"(p95 {r.get('target_de00_p95_mean', float('nan')):5.2f})")


if __name__ == "__main__":
    main()
