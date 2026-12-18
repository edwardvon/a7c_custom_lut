# -*- coding: utf-8 -*-
"""A7C 18 槽训练统一入口（薄封装，预设与逻辑都在 new_training_v11/B_fit/run_18.py）。

  python -B new_training_v11/train.py                  # v4 全 18 槽 -> 打包 -> 拷入 looks/
  python -B new_training_v11/train.py -s 9,10          # 只练 9/10 槽（不打包）
  python -B new_training_v11/train.py -v a2 --tag exp1 # 换预设 + 输出目录后缀
  python -B new_training_v11/train.py --set matrix-prior-weight=12 --dry-run
  python -B new_training_v11/train.py --list           # 看有哪些预设

其余参数（锚点、曝光标定、训练帧、打包、拷贝）全部由预设决定，不用手敲。
"""
from __future__ import annotations

import argparse
import sys
from pathlib import Path

# 一律走 new_training_v11 自己的 B_fit，不再转发到旧 new_training 目录。
HERE = Path(__file__).resolve().parent             # new_training_v11
ROOT = HERE.parent                                 # a7c_custom_lut
sys.path.insert(0, str(HERE / "B_fit"))
sys.path.insert(0, str(HERE))

import run_18  # noqa: E402


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("-v", "--variant", choices=tuple(run_18.VARIANTS), default="v4")
    ap.add_argument("-s", "--slots", default="", help="逗号分隔 1..18，默认全部")
    ap.add_argument("--tag", default="", help="输出目录后缀（区分实验）")
    ap.add_argument("--schema", choices=("v1", "v2"), default="v2")
    ap.add_argument("--seed", type=int, default=0)
    ap.add_argument("--force", action="store_true", help="忽略已有 manifest 重练")
    ap.add_argument("--set", dest="overrides", action="append", default=[],
                    metavar="KEY=VALUE", help="覆盖 fit_18 参数，如 --set grid-limits=95")
    ap.add_argument("--dry-run", action="store_true", help="只打印完整命令")
    ap.add_argument("--list", action="store_true", help="列出预设")
    args = ap.parse_args()

    if args.list:
        for key, v in run_18.VARIANTS.items():
            print(f"{key:3s} out={v['out']:14s} bundle={v['bundle']:32s} "
                  f"coef={' '.join(v['coef'])}"
                  f"{' cube-base=' + v['cube_base'] if v.get('cube_base') else ''}"
                  f"{' sat=' + str(v['sat']) if v.get('sat') else ''}"
                  f"{' ev' if v.get('ev') else ''}")
        return 0

    return run_18.run_all(variant=args.variant, slots=args.slots, schema=args.schema,
                          force=args.force, seed=args.seed, out_suffix=args.tag,
                          overrides=args.overrides, dry_run=args.dry_run)


if __name__ == "__main__":
    raise SystemExit(main())
