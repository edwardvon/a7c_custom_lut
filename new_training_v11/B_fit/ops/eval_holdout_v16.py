#!/usr/bin/env python3
"""用现有 v16 manifest 参数在 F1 独立自然场景留出集上离线评分（不重训）。

每个槽直接取 manifest['export'] 的 matrix_q10/gamma96/coef8/grid，
按 manifest['target'] 重建目标（LinearBase(white)+CubeTarget），
走部署链 render_wb.score_frame（与 fit_target --protect 同一口径）。
"""
import glob
import json
import os
import sys
import time
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[3]
V11 = REPO / "new_training_v11"
for p in (V11, V11 / "B_fit", V11 / "pipeline", REPO / "tools", REPO / "tools" / "look"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import edit_truth as ET  # noqa: E402
import render_wb  # noqa: E402
from pipeline.targets import CubeTarget, LinearBase  # noqa: E402
import fit_18  # noqa: E402

MANI = REPO / "tmp" / "grid_nz" / "final_v16_v2"
HOLDOUT = REPO / "baseline" / "holdout_2026"
OUT = REPO / "tmp" / "holdout_v16_report.json"


def main():
    manifests = sorted(MANI.glob("targetfit_Standard_*.json"))
    assert len(manifests) == 18, len(manifests)
    labels = fit_18.holdout_labels()
    imports = [json.loads(p.read_text(encoding="utf-8")) for p in manifests]
    scale = int(imports[0]["recipe"]["scale"])
    grid_model = imports[0]["fit"]["grid_model"]
    frames = sorted(HOLDOUT.glob("*.ARW"))
    print(f"holdout frames={len(frames)} scale={scale} grid_model={grid_model}", flush=True)

    targets = []
    for m in imports:
        desc = m["target"]
        assert desc["kind"] == "cube", desc["kind"]
        base = LinearBase(desc["base"]["white_point"])
        tgt = CubeTarget(base, desc["path"], desc["input_space"], edit_base=False)
        targets.append(tgt)
        names = [Path(x).name for x in m.get("source", [])] if isinstance(m.get("source"), list) else []
    # slot -> look id from manifest provenance/source path
    per_slot = {}
    for m, p in zip(imports, manifests):
        lid = m["provenance"].get("slot_look_id") or p.stem.replace("targetfit_Standard_", "")
        per_slot[lid] = dict(
            manifest=p.name,
            export=m["export"],
            grid_model=m["fit"]["grid_model"],
            frames=[])

    t0 = time.time()
    for fi, arw in enumerate(frames, 1):
        lin, look, looks = ET.load(arw, "Standard", scale=scale)
        lin_flat = np.asarray(lin, np.float64).reshape(-1, 3)
        for lid, rec in per_slot.items():
            slot_idx = list(per_slot).index(lid)
            tgt01 = targets[slot_idx].render(lin_flat)
            ex = rec["export"]
            s = render_wb.score_frame(
                lin_flat,
                np.asarray(ex["matrix_q10"], np.int32),
                np.asarray(ex["gamma96"], np.int32),
                np.asarray(ex["coef8"], np.int64),
                np.asarray(ex["grid"], np.int64),
                tgt01, rec["grid_model"])
            rec["frames"].append(dict(file=arw.name, label=labels.get(arw.name), **s))
        print(f"[{fi}/{len(frames)}] {arw.name} {time.time() - t0:.1f}s", flush=True)

    report = dict(
        source="tmp/grid_nz/final_v16_v2",
        holdout="baseline/holdout_2026",
        scale=scale,
        slots={})
    for lid, rec in per_slot.items():
        prot = [dict(arw=str(HOLDOUT / f["file"]), t=0.0, off_rel=0.0,
                     pixels=f["pixels"], pre_de00=f["pre_de00"],
                     grid_de00=f["grid_de00"], grid_de00_p95=f["grid_de00_p95"])
                for f in rec["frames"]]
        agg = fit_18.summarise_holdout(prot, labels)
        report["slots"][lid] = dict(
            aggregate=agg["aggregate"],
            frames=rec["frames"])
        a = agg["aggregate"]
        print(f"{lid:14s} holdout dE00 mean {a['grid_de00_mean']:5.2f} "
              f"frame_mean {a['grid_de00_frame_mean']:5.2f} "
              f"max {a['grid_de00_frame_max']:5.2f} "
              f"p95mean {a['grid_de00_p95_mean']:5.2f}", flush=True)
    OUT.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
    print("wrote", OUT)


if __name__ == "__main__":
    main()
