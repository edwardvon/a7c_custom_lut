# -*- coding: utf-8 -*-
"""v17 全 18 槽训练驱动：参数持久化在 ``new_training_v11/variants/v17.json``。

按配置逐槽调用 ``fit_18.py``（layout ``newsrc-v17``，富士 9-16 换新筛选源），
全部完成后 ``--resume`` 汇总打包到 ``tmp/grid_nz/final_v17_v2/looks/``。

用法（cwd = a7c_custom_lut 仓库根）：
  python -B new_training_v11/B_fit/run_v17.py            # 全 18 槽 + 打包
  python -B new_training_v11/B_fit/run_v17.py --only 9 10
  python -B new_training_v11/B_fit/run_v17.py --pack-only
  python -B new_training_v11/B_fit/run_v17.py --dry-run  # 只打印每槽命令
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
IMPL = HERE.parent
REPO = IMPL.parent
SPEC_PATH = IMPL / "variants" / "v17.json"
FIT18 = HERE / "fit_18.py"
LOG_DIR_REL = "logs"

sys.path.insert(0, str(HERE))
import run_18  # noqa: E402


def load_spec() -> dict:
    return json.loads(SPEC_PATH.read_text(encoding="utf-8"))


def common_argv(spec: dict) -> list[str]:
    c = spec["common"]
    return [
        "--layout", spec["layout"],
        "--grid-limits", str(c["grid_limits"]),
        "--base-rounds", str(c["base_rounds"]),
        "--polish-rounds", str(c["polish_rounds"]),
        "--coef-prior", c["coef_prior"],
        "--coef-shear", str(c["coef_shear"]),
        "--coef-gain", str(c["coef_gain"]),
        "--schema", c["schema"],
        "--seed", str(c["seed"]),
        "--grid-model", c["grid_model"],
        "--holdout", c["holdout"],
        "--base-matrix", c["base_matrix"],
    ]


def slot_argv(spec: dict, slot: int, arws: list[str], out: Path) -> list[str]:
    cfg = spec["slots"][str(slot)]
    d = spec["defaults"]
    argv = [
        sys.executable, "-B", str(FIT18),
        "--slots", str(slot), "--out", str(out), *common_argv(spec),
        "--target-sat", f"{cfg.get('target_sat', d['target_sat']):.3f}",
        "--exposure-ev", f"{cfg.get('exposure_ev', d['exposure_ev']):.3f}",
        "--arw", *arws,
    ]
    if cfg["kind"] == "dcp":
        argv += ["--dcp-base", cfg.get("dcp_base", d["dcp_base"]),
                 "--dcp-tone", cfg.get("dcp_tone", d["dcp_tone"]),
                 "--dcp-kelvin", str(cfg.get("dcp_kelvin", d["dcp_kelvin"]))]
    else:
        argv += ["--cube-base", cfg["cube_base"]]
        white = cfg.get("white_point", d["white_point"])
        if white is not None:
            argv += ["--white-point", f"{white:.6f}"]
    return argv


def pack_argv(spec: dict, arws: list[str], out: Path) -> list[str]:
    return [
        sys.executable, "-B", str(FIT18),
        "--out", str(out), "--resume", "--bundle-name", spec["bundle_name"],
        "--target-sat", "1.0", "--exposure-ev", "0.0",
        *common_argv(spec), "--arw", *arws,
    ]


def run(argv: list[str], log: Path, tag: str) -> bool:
    t0 = time.time()
    env = dict(os.environ, SONY_LOOK_BRIDGE=str(run_18.BRIDGE))
    print(f"=== {tag} ===", flush=True)
    with log.open("w", encoding="utf-8") as fh:
        proc = subprocess.run(argv, cwd=str(REPO), env=env,
                              stdout=fh, stderr=subprocess.STDOUT)
    tail = log.read_text(encoding="utf-8", errors="replace").strip().splitlines()[-2:]
    print(f"{tag}: rc={proc.returncode} {time.time() - t0:.0f}s | "
          + " | ".join(tail), flush=True)
    return proc.returncode == 0


def main() -> int:
    ap = argparse.ArgumentParser(description="v17 training driver (params: variants/v17.json)")
    ap.add_argument("--only", nargs="*", type=int, default=[])
    ap.add_argument("--pack-only", action="store_true")
    ap.add_argument("--dry-run", action="store_true",
                    help="只打印每槽与打包命令，不执行")
    args = ap.parse_args()

    spec = load_spec()
    out = REPO / spec["out"]
    logs = out / LOG_DIR_REL
    slots = args.only or [int(s) for s in sorted(spec["slots"], key=int)]

    if args.dry_run:
        # dry-run 只依赖配置，不要求训练帧/bridge 就位
        arws = ["<arw>"]
        for slot in slots:
            print(f"slot{slot:02d}: " + " ".join(slot_argv(spec, slot, arws, out)))
        print("pack: " + " ".join(pack_argv(spec, arws, out)))
        return 0

    arws = run_18.arw_list()
    logs.mkdir(parents=True, exist_ok=True)
    if not args.pack_only:
        for slot in slots:
            log = logs / f"slot{slot:02d}.log"
            print(f"=== v17 slot {slot}: {spec['slots'][str(slot)]['note']} ===", flush=True)
            if not run(slot_argv(spec, slot, arws, out), log, f"slot {slot}"):
                return 1
    return 0 if run(pack_argv(spec, arws, out), logs / "pack.log", "v17 pack") else 1


if __name__ == "__main__":
    raise SystemExit(main())
