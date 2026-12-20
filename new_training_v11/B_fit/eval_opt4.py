# -*- coding: utf-8 -*-
"""基于新优化管线（target 自检 / endpoints / quality_gate / base-matrix 接口）
重训 FL2、NC(Snap)、Velvia(Snap)、理光正片(GR4) 四个代表滤镜，供与 v14 对照。

除新增基线矩阵显式传入（calibration/a7c_base_matrix.json，门控选择 identity）
与新增诊断字段外，训练口径与 eval_sources.py 完全一致，便于与 v14 同目标比较。

用法（cwd = a7c_custom_lut 仓库根）：
  python -B new_training_v11/B_fit/eval_opt4.py
  python -B new_training_v11/B_fit/eval_opt4.py --only nc_snap velvia_snap
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
IMPL = HERE.parent
sys.path.insert(0, str(IMPL / "B_fit"))
sys.path.insert(0, str(IMPL))
import run_18  # noqa: E402

RAW_WHITE = 4096.0 / 16383
BASE_MATRIX = "new_training_v11/calibration/a7c_base_matrix.json"
COMMON = [
    "--grid-limits", "63", "--base-rounds", "1", "--polish-rounds", "1",
    "--coef-prior", "identity", "--coef-shear", "192", "--coef-gain", "40,200",
    "--schema", "v2", "--seed", "0", "--grid-model", "nonlinear",
    "--target-sat", "1.0", "--exposure-ev", "0.0", "--holdout", "auto",
    "--base-matrix", BASE_MATRIX,
]

PLAN = {
    # name: (layout, slot, extra args, 源说明)
    "fl2": ("src18-fuji", 5,
            ["--cube-base", "linear", "--white-point", f"{RAW_WHITE:.6f}"],
            "FL2 / Sony A7M5 Look cube（ProPhoto γ1.8）"),
    "grpos": ("src18-fuji", 17,
              ["--cube-base", "linear", "--white-point", f"{RAW_WHITE:.6f}"],
              "理光正片 / GR4_PositiveFilm.cube"),
    "nc_snap": ("snap-v12", 10,
                ["--cube-base", "auto", "--white-point", f"{RAW_WHITE:.6f}"],
                "NC / Fujifilm Snapseed sRGB cube"),
    "velvia_snap": ("snap-v12", 13,
                    ["--cube-base", "auto", "--white-point", f"{RAW_WHITE:.6f}"],
                    "Velvia / Fujifilm Snapseed sRGB cube"),
}


def out_dir(name):
    return REPO / "tmp" / "grid_nz" / f"opt4_{name}"


def command(name, arws):
    layout, slot, extra, _ = PLAN[name]
    out = out_dir(name)
    argv = [sys.executable, "-B", str(IMPL / "B_fit" / "fit_18.py"),
            "--slots", str(slot), "--layout", layout, "--out", str(out),
            *COMMON, "--arw", *arws, *extra]
    return argv, out


def summarize(names):
    rows = {}
    for name in names:
        out = out_dir(name)
        hits = sorted(out.glob("*.fit.json"))
        if not hits:
            continue
        report = json.loads(hits[0].read_text(encoding="utf-8"))
        lid = hits[0].name[:-len(".fit.json")]
        manifest = json.loads((out / f"targetfit_Standard_{lid}.json")
                              .read_text(encoding="utf-8"))
        rows[name] = dict(
            slot=PLAN[name][1], look=lid, source=report.get("source"),
            source_kind=report.get("source_kind"),
            target=report.get("target_audit"),
            base_matrix=manifest.get("recipe", {}).get("base_matrix"),
            target_audit=manifest.get("target", {}).get("audit"),
            endpoints={k: report["metrics"][k]["post"].get("endpoints")
                       for k in ("all", "train", "dev", "test")},
            metrics={k: report["metrics"][k]["post"] for k in
                     ("all", "train", "dev", "test")},
            holdout=report.get("holdout"),
            quality_gate=report.get("quality_gate"),
            replay=report.get("replay"),
            grid_nz=sum(1 for x in json.loads(
                (out / f"{lid}.json").read_text(encoding="utf-8"))["grid_1620"]
                for b in x.to_bytes(4, "little") if b),
        )
    return rows


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", nargs="*", default=[])
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()
    names = args.only or list(PLAN)
    arws = run_18.arw_list()
    env = dict(os.environ, SONY_LOOK_BRIDGE=str(run_18.BRIDGE))
    for name in names:
        if name not in PLAN:
            raise SystemExit(f"unknown {name!r}; choices {list(PLAN)}")
        argv, out = command(name, arws)
        if args.dry_run:
            print(" ".join(argv), flush=True)
            continue
        logs = out / "logs"
        logs.mkdir(parents=True, exist_ok=True)
        log = logs / "run.log"
        t0 = time.time()
        print(f"=== opt4 {name} -> {out.name} ===", flush=True)
        with log.open("w", encoding="utf-8") as fh:
            proc = subprocess.run(argv, cwd=str(REPO), env=env,
                                  stdout=fh, stderr=subprocess.STDOUT)
        tail = log.read_text(encoding="utf-8", errors="replace").strip().splitlines()[-3:]
        print(f"{name}: rc={proc.returncode} {time.time() - t0:.0f}s | "
              + " | ".join(tail), flush=True)
        if proc.returncode != 0:
            return proc.returncode
    if not args.dry_run:
        rows = summarize(names)
        dst = REPO / "tmp" / "grid_nz" / "opt4_summary.json"
        dst.write_text(json.dumps(rows, ensure_ascii=False, indent=2), encoding="utf-8")
        print(f"wrote {dst}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
