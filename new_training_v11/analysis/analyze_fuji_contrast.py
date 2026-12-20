# -*- coding: utf-8 -*-
"""量化 v14 富士系 8 槽（9-16）在 17 帧自然场景 holdout 上的反差结构。

针对实拍风格评判"反差过大、高光和阴影都拉得太大"：
  逐槽比较 输出 / target / 相机 Standard(Edit) 三者：
  - 亮度分段（按 Standard L：shadow<30 / mid 30-70 / high>70）的平均 ΔL；
  - 端点削波比例（>=0.995 / <=0.005）；
  - L 分布跨度 P95-P5、暗部 P5、高光 P95；
  - 灰阶斜坡响应（相机线性 0.01..1.0）L* 曲线，区分"target 本身就反差大"
    还是"拟合过程额外加反差"。

用法（cwd = a7c_custom_lut 仓库根）：python -B new_training_v11/analysis/analyze_fuji_contrast.py
输出：tmp/grid_nz/fuji_contrast_v14.json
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
HOLDOUT = A.HOLDOUT
OUT = GRID / "fuji_contrast_v14.json"

SLOTS = [
    (9, "fuji-cc", "ClassicChrome"),
    (10, "fuji-nc", "ClassicNeg"),
    (11, "fuji-nn", "NostalgicNeg"),
    (12, "fuji-astia", "Astia"),
    (13, "fuji-velvia", "Velvia"),
    (14, "fuji-pnh", "ProNegHi"),
    (15, "fuji-pns", "ProNegStd"),
    (16, "fuji-provia", "Provia"),
]
LEVELS = np.array([0.01, 0.02, 0.05, 0.10, 0.18, 0.25, 0.35, 0.50, 0.70, 0.90])


def _legacy_target_from_desc(desc):
    """旧 v14 manifest 含 raw+color-only DCP（docs/31 E4），当前 make_target 拒绝；
    分析时按旧行为复现（只用于读旧包，不参与任何重训）。"""
    try:
        return A.target_from_desc(desc)
    except ValueError:
        if desc.get("kind") != "dcp" or desc.get("tone") != "color-only":
            raise
        from pipeline.targets import LinearBase, RawDcpTarget
        base = LinearBase(white=desc.get("white_point"))
        obj = RawDcpTarget(base, desc["path"], kelvin=desc.get("kelvin", 5200.0),
                           tone="full", white=desc.get("white_point"))
        obj.tone = "color-only"
        return obj


def _load_variant(entry):
    key, dirname, lid, family, label = entry
    out = GRID / dirname
    mp = out / f"targetfit_Standard_{lid}.json"
    if not mp.exists():
        return None
    manifest = json.loads(mp.read_text(encoding="utf-8"))
    fp = out / f"{lid}.fit.json"
    fitrep = json.loads(fp.read_text(encoding="utf-8")) if fp.exists() else {}
    tgt = _legacy_target_from_desc(manifest["target"])
    ex = manifest["export"]
    return dict(
        key=key, family=family, label=label, dir=dirname, lid=lid,
        manifest=manifest, fitrep=fitrep, target_obj=tgt,
        matrix=np.asarray(ex["matrix_q10"], np.float64),
        gamma=np.asarray(ex["gamma96"], np.float64) / 1023.0,
        coef=np.asarray(ex["coef8"], np.int64),
        grid=np.asarray(ex["grid"], np.int64),
        grid_model=manifest["fit"]["grid_model"],
        scale=int(manifest["recipe"]["scale"]),
        protect={},
    )


def main():
    variants = []
    for slot, lid, name in SLOTS:
        v = _load_variant((f"v14_{lid}", "final_v14_v2", lid, "fuji", f"v14 {name}"))
        if v is None:
            print("skip missing", lid, flush=True)
            continue
        v["slot"] = slot
        v["cname"] = name
        variants.append(v)
    print("slots", [(v["slot"], v["lid"]) for v in variants], flush=True)

    frames = sorted(HOLDOUT.glob("*.ARW"))
    labels = A.fit_18.holdout_labels()
    scale = variants[0]["scale"]
    keys = [v["key"] for v in variants]

    # 逐槽累计：n, 三段 dL(o/t), clip(o/t), L 分位数（o/t/s）
    acc = {k: dict(n=0, sh_o=0.0, sh_t=0.0, mid_o=0.0, mid_t=0.0,
                   hi_o=0.0, hi_t=0.0, hi_s=0.0, dark_s=0.0,
                   clipH_o=0.0, clipH_t=0.0, clipD_o=0.0, clipD_t=0.0,
                   Lp=[], **{f"p{p}_{w}": 0.0 for p in ("05", "50", "95") for w in "ots"},
                   span_o=0.0, span_t=0.0, span_s=0.0) for k in keys}
    per_frame = {k: [] for k in keys}
    t0 = time.time()
    for fi, arw in enumerate(frames, 1):
        lin, look, _ = A.ET.load(arw, "Standard", scale=scale)
        lin3 = np.asarray(lin, np.float64)
        lin_flat = lin3.reshape(-1, 3)
        std01 = A.edit_display01(lin3, look).reshape(-1, 3)
        S = A.lab_of(std01)
        mask = A.M.luma_mask(std01)
        S_m = S[mask]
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
            a = acc[k]
            n = len(S_m)
            a["n"] += n
            for nm, cond in (("sh", S_m[:, 0] < 30.0),
                             ("mid", (S_m[:, 0] >= 30.0) & (S_m[:, 0] <= 70.0)),
                             ("hi", S_m[:, 0] > 70.0)):
                if cond.any():
                    a[f"{nm}_o"] += float((O_m[cond, 0] - S_m[cond, 0]).sum())
                    a[f"{nm}_t"] += float((T_m[cond, 0] - S_m[cond, 0]).sum())
            a["hi_s"] += float(S_m[:, 0].sum())
            a["clipH_o"] += int((out01[mask].max(axis=1) >= 0.995).sum())
            a["clipH_t"] += int((tgt01[mask].max(axis=1) >= 0.995).sum())
            a["clipD_o"] += int((out01[mask].max(axis=1) <= 0.005).sum())
            a["clipD_t"] += int((tgt01[mask].max(axis=1) <= 0.005).sum())
            for w, arr in (("o", O_m[:, 0]), ("t", T_m[:, 0]), ("s", S_m[:, 0])):
                p5, p50, p95 = np.percentile(arr, [5, 50, 95])
                a[f"p05_{w}"] += float(p5) * n
                a[f"p50_{w}"] += float(p50) * n
                a[f"p95_{w}"] += float(p95) * n
                a[f"span_{w}"] += float(p95 - p5) * n
            per_frame[k].append(dict(
                file=arw.name, label=labels.get(arw.name),
                span_o=float(np.percentile(O_m[:, 0], 95) - np.percentile(O_m[:, 0], 5)),
                span_t=float(np.percentile(T_m[:, 0], 95) - np.percentile(T_m[:, 0], 5)),
                span_s=float(np.percentile(S_m[:, 0], 95) - np.percentile(S_m[:, 0], 5)),
                hi_o=float((O_m[S_m[:, 0] > 70, 0] - S_m[S_m[:, 0] > 70, 0]).mean())
                if (S_m[:, 0] > 70).any() else None,
                sh_o=float((O_m[S_m[:, 0] < 30, 0] - S_m[S_m[:, 0] < 30, 0]).mean())
                if (S_m[:, 0] < 30).any() else None,
            ))
        print(f"[{fi}/{len(frames)}] {arw.name} {time.time() - t0:.1f}s", flush=True)

    # 灰阶斜坡
    lin0, look0, _ = A.ET.load(frames[0], "Standard", scale=scale)
    lin14 = (LEVELS[:, None] * np.ones((1, 3)) * A.ET.FULL14).reshape(-1, 1, 3)

    def lstar(rgb):
        return A.lab_of(np.clip(np.asarray(rgb, np.float64).reshape(-1, 3), 0, 1))[:, 0]

    std_ramp = lstar(A.edit_display01(lin14, look0))

    report = dict(holdout="baseline/holdout_2026", scale=scale,
                  levels=LEVELS.tolist(), std_ramp=std_ramp.tolist(),
                  slots={}, frames={})
    for v in variants:
        k = v["key"]
        a = acc[k]
        n = a["n"]
        tgt_ramp = lstar(v["target_obj"].render(
            lin14, look=(look0 if v["target_obj"].edit_base else None)))
        out_ramp = lstar(A.BF.forward(lin14.reshape(-1, 3), v["matrix"], v["gamma"],
                                      v["coef"], v["grid"], v["grid_model"]))
        tgt_desc = v["manifest"]["target"]
        report["slots"][str(v["slot"])] = dict(
            slot=v["slot"], look=v["lid"], name=v["cname"],
            target_kind=tgt_desc["kind"],
            target_path=tgt_desc.get("path"),
            edit_base=bool(tgt_desc.get("edit_base")),
            white=(tgt_desc.get("base") or {}).get("white_point"),
            n=n,
            band_dL=dict(
                shadow_o=a["sh_o"] / n, shadow_t=a["sh_t"] / n,
                mid_o=a["mid_o"] / n, mid_t=a["mid_t"] / n,
                high_o=a["hi_o"] / n, high_t=a["hi_t"] / n),
            clip=dict(high_o=a["clipH_o"] / n, high_t=a["clipH_t"] / n,
                      dark_o=a["clipD_o"] / n, dark_t=a["clipD_t"] / n),
            luma=dict(
                p05=dict(o=a["p05_o"] / n, t=a["p05_t"] / n, s=a["p05_s"] / n),
                p50=dict(o=a["p50_o"] / n, t=a["p50_t"] / n, s=a["p50_s"] / n),
                p95=dict(o=a["p95_o"] / n, t=a["p95_t"] / n, s=a["p95_s"] / n),
                span=dict(o=a["span_o"] / n, t=a["span_t"] / n, s=a["span_s"] / n)),
            ramp=dict(target=tgt_ramp.tolist(), output=out_ramp.tolist()),
        )
        report["frames"][str(v["slot"])] = per_frame[k]

    def clean(x):
        if isinstance(x, dict):
            return {kk: clean(vv) for kk, vv in x.items()}
        if isinstance(x, list):
            return [clean(vv) for vv in x]
        if isinstance(x, float) and not np.isfinite(x):
            return None
        return x

    OUT.write_text(json.dumps(clean(report), ensure_ascii=False, indent=2), encoding="utf-8")
    print("wrote", OUT, flush=True)

    print("\n=== v14 富士系 8 槽 holdout（17 帧，Std 掩码）===")
    print("slot name          edit  span(o/t/s)        p05(o/t/s)     p95(o/t/s)     "
          "dLsh(o/t) dLmid(o/t) dLhi(o/t) clipH(o/t) clipD(o/t)")
    for s, r in report["slots"].items():
        lu = r["luma"]
        b = r["band_dL"]
        c = r["clip"]
        print(f"{r['slot']:>4} {r['name']:13s} {str(r['edit_base']):5s} "
              f"{lu['span']['o']:5.1f}/{lu['span']['t']:5.1f}/{lu['span']['s']:5.1f}   "
              f"{lu['p05']['o']:5.1f}/{lu['p05']['t']:5.1f}/{lu['p05']['s']:5.1f}   "
              f"{lu['p95']['o']:5.1f}/{lu['p95']['t']:5.1f}/{lu['p95']['s']:5.1f}   "
              f"{b['shadow_o']:+6.1f}/{b['shadow_t']:+6.1f} {b['mid_o']:+6.1f}/{b['mid_t']:+6.1f} "
              f"{b['high_o']:+6.1f}/{b['high_t']:+6.1f} "
              f"{c['high_o']:.4f}/{c['high_t']:.4f} {c['dark_o']:.4f}/{c['dark_t']:.4f}")
    print("\n=== 灰阶斜坡 L*（lin 0.01..0.90）===")
    print("       " + " ".join(f"{v:5.2f}" for v in LEVELS))
    print("Std    " + " ".join(f"{v:5.1f}" for v in std_ramp))
    for s, r in report["slots"].items():
        print(f"{r['slot']:>2} tgt " + " ".join(f"{v:5.1f}" for v in r["ramp"]["target"]))
        print(f"{'':>2} out " + " ".join(f"{v:5.1f}" for v in r["ramp"]["output"]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
