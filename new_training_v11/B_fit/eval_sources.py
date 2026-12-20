# -*- coding: utf-8 -*-
"""代表性滤镜 x 多滤镜源的评估性训练驱动（F1-F9 修正后管线）。

每个 (滤镜, 源) 组合单独一个输出目录，共用同一套训练参数：
  auto scene_map / holdout=baseline/holdout_2026 / grid-model=nonlinear /
  coef identity + shear192 + gain40,200 / grid-limits 63 / int-search /
  base-rounds 1 / polish-rounds 1 / schema v2 / seed 0

用法（cwd = a7c_custom_lut 仓库根）：
  python -B new_training_v11/B_fit/eval_sources.py --dry-run
  python -B new_training_v11/B_fit/eval_sources.py --only fl2 nc_snap
  python -B new_training_v11/B_fit/eval_sources.py          # 全部 8 组
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
IMPL = REPO / "new_training_v11"
sys.path.insert(0, str(IMPL / "B_fit"))
sys.path.insert(0, str(IMPL))
import run_18  # noqa: E402

RAW_WHITE = 4096.0 / 16383
COMMON = [
    "--grid-limits", "63", "--base-rounds", "1", "--polish-rounds", "1",
    "--coef-prior", "identity", "--coef-shear", "192", "--coef-gain", "40,200",
    "--schema", "v2", "--seed", "0", "--grid-model", "nonlinear",
    "--target-sat", "1.0", "--exposure-ev", "0.0", "--holdout", "auto",
]
OLD = REPO / "looks" / "a7c_retrained18_src18_v16_v2-1215-b6372016.bin"

# name: (layout, slot, extra args)
PLAN = {
    # 单槽代表滤镜：v16 口径（1-8/17-18 固定 RAW_WHITE，cube-base linear）
    "fl2": ("src18-fuji", 5, ["--cube-base", "linear", "--white-point", f"{RAW_WHITE:.6f}"]),
    "grpos": ("src18-fuji", 17, ["--cube-base", "linear", "--white-point", f"{RAW_WHITE:.6f}"]),
    # NC（槽 10）三源
    "nc_snap": ("snap-v12", 10, ["--cube-base", "auto", "--white-point", f"{RAW_WHITE:.6f}"]),
    "nc_abpy": ("src18-fuji", 10, ["--cube-base", "auto", "--white-point", "0.380000"]),
    "nc_dcp": ("dcp", 10, ["--dcp-base", "raw", "--dcp-tone", "full"]),
    # Velvia（槽 13）三源
    "velvia_snap": ("snap-v12", 13, ["--cube-base", "auto", "--white-point", f"{RAW_WHITE:.6f}"]),
    "velvia_abpy": ("src18-fuji", 13, ["--cube-base", "auto", "--white-point", "0.380000"]),
    "velvia_dcp": ("dcp", 13, ["--dcp-base", "raw", "--dcp-tone", "full"]),
}


def command(name: str, arws: list[str]) -> tuple[list[str], Path]:
    layout, slot, extra = PLAN[name]
    out = REPO / "tmp" / "grid_nz" / f"eval_{name}"
    argv = [sys.executable, "-B", str(IMPL / "B_fit" / "fit_18.py"),
            "--slots", str(slot), "--layout", layout, "--out", str(out),
            *COMMON, "--arw", *arws]
    # 不传 --old-bundle：评估训练不依赖已装包 revision（评估只看拟合/留出指标）
    argv += extra
    return argv, out


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--only", nargs="*", default=[])
    ap.add_argument("--dry-run", action="store_true")
    args = ap.parse_args()
    names = args.only or list(PLAN)
    arws = run_18.arw_list()
    env = dict(os.environ, SONY_LOOK_BRIDGE=str(run_18.BRIDGE))
    for name in names:
        if name not in PLAN:
            raise SystemExit(f"unknown experiment {name!r}; choices {list(PLAN)}")
        argv, out = command(name, arws)
        if args.dry_run:
            print(" ".join(argv), flush=True)
            continue
        logs = out / "logs"
        logs.mkdir(parents=True, exist_ok=True)
        log = logs / "run.log"
        t0 = time.time()
        print(f"=== {name} -> {out.name} ===", flush=True)
        with log.open("w", encoding="utf-8") as fh:
            proc = subprocess.run(argv, cwd=str(REPO), env=env,
                                  stdout=fh, stderr=subprocess.STDOUT)
        tail = log.read_text(encoding="utf-8", errors="replace").strip().splitlines()[-3:]
        print(f"{name}: rc={proc.returncode} {time.time() - t0:.0f}s | "
              + " | ".join(tail), flush=True)
        if proc.returncode != 0:
            return proc.returncode
    if not args.dry_run:
        report = summarize(list(PLAN))
        dst = REPO / "tmp" / "grid_nz" / "eval_sources_summary.json"
        dst.write_text(json.dumps(report, ensure_ascii=False, indent=2), encoding="utf-8")
        print(f"wrote {dst}", flush=True)
    return 0


def summarize(names):
    rows = {}
    for name in names:
        layout, slot, _ = PLAN[name]
        out = REPO / "tmp" / "grid_nz" / f"eval_{name}"
        hits = sorted(out.glob("*.fit.json"))
        if not hits:
            continue
        report = json.loads(hits[0].read_text(encoding="utf-8"))
        lid = hits[0].name[:-len(".fit.json")]
        manifest = json.loads((out / f"targetfit_Standard_{lid}.json")
                              .read_text(encoding="utf-8"))
        rec = json.loads((out / f"{lid}.json").read_text(encoding="utf-8"))
        mat = rec["matrix"]
        # grid_1620 是 4-byte 打包（4 个 int8 节点），按非零字节计数
        nz = sum(1 for x in rec["grid_1620"]
                 for b in x.to_bytes(4, "little") if b)
        rows[name] = dict(
            slot=slot, look=lid, source=report.get("source"),
            source_kind=report.get("source_kind"),
            target=report.get("target_fit"),
            metrics={k: report["metrics"][k]["post"] for k in
                     ("all", "train", "dev", "test")},
            holdout=report.get("holdout"),
            grid_nz=nz,
            matrix_rows=[sum(mat[0:3]), sum(mat[3:6]), sum(mat[6:9])],
            coef8=manifest["export"]["coef8"],
            replay=report.get("replay"),
            seconds=report.get("seconds"),
        )
    return rows


if __name__ == "__main__":
    raise SystemExit(main())
