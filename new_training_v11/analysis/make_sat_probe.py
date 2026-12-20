#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成饱和输入靶探针包：8 条全 405 节点常量网格偏移（docs/14 §6.13）。

复用 new_training_v11/probe_bundle.py 的中性链（Q10 单位矩阵 + 相机中性 coef8 +
stock 96 点 gamma），只改网格；不修改 probe_bundle.py。

    python -B new_training_v11/analysis/make_sat_probe.py
"""
from __future__ import annotations

import argparse
import hashlib
import json
import sys
import zlib
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
IMPL = REPO / "new_training_v11"
for _p in (IMPL, REPO / "tools", REPO / "tools" / "look"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import hot_import  # noqa: E402
import look_schema  # noqa: E402
import probe_bundle as PB  # noqa: E402
from pipeline import replay  # noqa: E402

DEFAULT_OUT = REPO / "tmp" / "grid_model_audit" / "sat_probe" / "out"
# 注：8 条包的尾部 zlib.crc32(body) 为结构常量 0x510d85fe（每个条目自带 CRC 的
# 残差性质，与内容无关）；内容身份看每条的 CRC 与 look_schema.bundle_digest。

# (look_id, name, (dY, dCb, dCr), 用途)；sel = 该列表序号 + 1（1-based）
def _probe_table():
    return [
        ("probe-0", "SAT P0 ZERO", (0, 0, 0), "零网格参照，须接近 sel 0"),
        ("probe-1", "SAT Y+24", (24, 0, 0), "亮度控制：各色块 ΔY≈24 码"),
        ("probe-2", "SAT CR-24", (0, 0, -24), "Cr 主轴，向中性移动避免截断"),
        ("probe-3", "SAT CB-24", (0, -24, 0), "Cb 主轴"),
        ("probe-4", "SAT CR-48", (0, 0, -48), "Cr 第二幅度（线性/增益检查）"),
        ("probe-5", "SAT CB-48", (0, -48, 0), "Cb 第二幅度"),
        ("probe-6", "SAT CR+24", (0, 0, 24), "符号一致性/余量检查"),
        ("probe-7", "SAT CB+24", (0, 24, 0), "符号一致性/余量检查"),
    ]


def constant_grid(delta):
    return np.tile(np.asarray(delta, np.int64), (405, 1))


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--out", default=str(DEFAULT_OUT))
    ap.add_argument("--bundle-name", default="a7c_sat_probes.bin")
    args = ap.parse_args()
    out = Path(args.out).resolve()
    if REPO not in out.parents:
        raise SystemExit(f"output must stay under {REPO}: {out}")
    out.mkdir(parents=True, exist_ok=True)

    gamma = PB.stock_gamma10()
    recipes, meta = [], []
    for i, (look_id, name, delta, note) in enumerate(_probe_table(), start=1):
        grid = constant_grid(delta)
        recipe = replay.build_recipe(
            matrix_q10=PB.UNIT_MATRIX, coef8=PB.NEUTRAL_COEF, gamma96=gamma,
            grid=grid, look_id=look_id, name=name, revision=1)
        canonical = look_schema.validate_recipe(recipe)
        (out / f"{look_id}.json").write_text(
            look_schema.format_zvelook(canonical), encoding="utf-8")
        recipes.append(canonical)
        meta.append(dict(sel=i, id=look_id, name=name, grid_delta=list(delta),
                         note=note))

    bundle = look_schema.pack_bundle(recipes)
    count, digest = hot_import.check_bundle(bundle)
    if count != len(recipes):
        raise SystemExit(f"check_bundle count {count} != {len(recipes)}")
    bundle_path = out / args.bundle_name
    bundle_path.write_bytes(bundle)
    manifest = dict(
        bundle=bundle_path.name, bytes=len(bundle), looks=count,
        crc32=digest, crc32_whole=zlib.crc32(bundle) & 0xFFFFFFFF,
        bundle_digest=f"{look_schema.bundle_digest(bundle):08x}",
        sha256=hashlib.sha256(bundle).hexdigest(),
        chain=dict(matrix="unit Q10", coef="in-camera neutral",
                   gamma="stock 96-pt (stub_fl4.c)"),
        entries=meta,
        usage=("docs/14 §6.13: sel 0 基线 -> runtime.py import -> sel 1..8 "
               "各拍 2 帧 -> sel 0 复位；L2/L3 不写 flash"),
    )
    (out / "probes_manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=1), encoding="utf-8")

    print(f"wrote {bundle_path}  {len(bundle)} B  {count} looks  crc32 {digest:08x}")
    for e in meta:
        print(f"  sel {e['sel']}  {e['id']:8s} {e['name']:12s} "
              f"delta={tuple(e['grid_delta'])}  {e['note']}")


if __name__ == "__main__":
    main()
