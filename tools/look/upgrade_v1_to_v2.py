#!/usr/bin/env python3
"""把 v1（8 项色度）look 包升级为 v2（24 项）容器。

两种模式：
  calibrated（默认）：按 tools/look/a7c_calibration.json 写入 `base + D_ref` 与
                      Δ1/Δ2，参考态与 v1 逐字节等价（与 calibrate_a7c.py 同源）。
  reference         ：Δ 全 0，仅把容器扩成 2204 B（与 pack_bundle.py
                      --upgrade-v1-bundle 同源），适合只做格式迁移。

用法：
  python tools/look/upgrade_v1_to_v2.py --v1 looks/a7c_retrained18_new_v2.bin --out looks/a7c_looks_v2.bin
  python tools/look/upgrade_v1_to_v2.py --v1 in.bin --mode reference --out out.bin
"""
from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import look_schema as L  # noqa: E402
import calibrate_a7c as CAL  # noqa: E402
import pack_bundle as P  # noqa: E402


def upgrade_calibrated(path: Path, calib_path: Path, mono_ids: set[str],
                       report: Path | None) -> tuple[bytes, int]:
    calib = CAL.load_calibration(calib_path)
    entries, v1_recipes = CAL.load_v1_bundle(path)
    v2_recipes = [CAL.build_v2_recipe(r, calib, mono=r["id"] in mono_ids) for r in v1_recipes]
    bundle = L.pack_bundle(v2_recipes)

    table = []
    for i, (v1_recipe, v2_recipe, v1_entry) in enumerate(zip(v1_recipes, v2_recipes, entries)):
        body = bundle[20 + i * L.BUNDLE_ENTRY_SIZE_V2: 20 + (i + 1) * L.BUNDLE_ENTRY_SIZE_V2]
        stored_base = list(struct.unpack_from("<8h", body, 2152))
        stored_delta = list(struct.unpack_from("<16h", body, 2152 + 16))
        v1_stored = list(struct.unpack_from("<8h", v1_entry, 132))
        effective = [b + d for b, d in zip(stored_base, calib["d_ref"])]
        if effective != v1_stored:
            raise SystemExit(f"槽 {i + 1} {v1_recipe['id']}: 参考态漂移 {effective} != {v1_stored}")
        if stored_delta != v2_recipe["coef24"][8:]:
            raise SystemExit(f"槽 {i + 1}: Δ 往返不一致")
        table.append(dict(slot=i + 1, id=v1_recipe["id"],
                          mono=v1_recipe["id"] in mono_ids,
                          base=stored_base, delta=stored_delta))
    if report:
        report.write_text(json.dumps({"schema": "v1-to-v2-upgrade/1",
                                      "calibration": calib, "slots": table},
                                     ensure_ascii=False, indent=1) + "\n", encoding="utf-8")
    return bundle, len(v2_recipes)


def main() -> int:
    ap = argparse.ArgumentParser(description="v1 → v2（24 项）look 包升级")
    ap.add_argument("--v1", required=True, type=Path, help="输入 v1 包（2156 B 条目）")
    ap.add_argument("--out", type=Path, help="输出 v2 包（默认 <输入名>.v2.bin）")
    ap.add_argument("--mode", choices=("calibrated", "reference"), default="calibrated")
    ap.add_argument("--calibration", type=Path, default=CAL.DEFAULT_CALIB)
    ap.add_argument("--mono-ids", default="", help="逗号分隔，Δ 置 0 的 look id")
    ap.add_argument("--report", type=Path, help="可选 JSON 明细")
    args = ap.parse_args()

    out = args.out or args.v1.with_suffix(".v2.bin")
    mono_ids = {x.strip() for x in args.mono_ids.split(",") if x.strip()}

    if args.mode == "calibrated":
        bundle, count = upgrade_calibrated(args.v1, args.calibration, mono_ids, args.report)
        note = "参考态与 v1 逐字节等价"
    else:
        bundle, recipes = P.upgrade_v1_bundle(args.v1.read_bytes())
        count, note = len(recipes), "Δ 全 0，仅扩展容器"

    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(bundle)
    magic, version, slots, stride = struct.unpack_from("<8sIII", bundle, 0)
    print(f"{args.v1} → {out}")
    print(f"  {len(bundle)} B  {magic.decode()} version={version} "
          f"stride={stride} slots={slots}  md5={hashlib.md5(bundle).hexdigest()}")
    print(f"  mode={args.mode}：{note}")
    return 0 if slots == count else 1


if __name__ == "__main__":
    raise SystemExit(main())
