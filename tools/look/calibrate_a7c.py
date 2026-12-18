"""A7C v2 coef24：沿用上游 ZV-E10 的形态与参考点。

约定与上游 ``zve10_look_schema.static_coef24`` 完全一致（设备域）：

    REFERENCE_T = [-32, -32, -32, -32, 128, 128, 128, 128]   （R_{+1} 不变）
    coef24[:8]  = effective - REFERENCE_T
    coef24[8:]  = Δ1 / Δ2 = 0

设备侧（``src/fl4_kmod/module_fl4.c`` ``stage_look``）重建：

    effective = coef24[:8] + REFERENCE_T

于是 ``rot_dev(C - rot_model(REFERENCE_T)) + REFERENCE_T == rot_dev(C)``，
参考态与 v1 条目逐字节等价（dE76 = 0）。

`reference_t`、`delta1`、`delta2` 来自 ``tools/look/a7c_calibration.json``；
T 旋转不变使模型域写法 ``base_model = C - rot_model(T)`` 与设备域写法相同。

Usage:
    python tools/look/calibrate_a7c.py --v1 looks/a7c_looks.bin --out tmp/a7c_looks_v2.bin
"""
import argparse
import json
import struct
import sys
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import look_schema as L

DEFAULT_CALIB = HERE / "a7c_calibration.json"


def rot_model(d):
    return L._rot_model(d)


def load_calibration(path=DEFAULT_CALIB):
    calib = json.loads(Path(path).read_text(encoding="utf-8"))
    reference_t = list(calib["reference_t"])
    delta1 = list(calib["delta1"])
    delta2 = list(calib["delta2"])
    for name, vec in (("reference_t", reference_t), ("delta1", delta1),
                      ("delta2", delta2)):
        if len(vec) != 8 or not all(type(v) is int for v in vec):
            raise ValueError(f"calibration {name} must be 8 integers")
    if rot_model(reference_t) != reference_t:
        raise ValueError("reference_t must be invariant under R_{+1}")
    return {"reference_t": reference_t, "delta1": delta1, "delta2": delta2}


def build_v2_recipe(v1_recipe, calib):
    """v1 model-domain recipe -> validated v2 recipe with a 24-coef array."""
    base_model = [c - t for c, t in zip(v1_recipe["coef"], rot_model(calib["reference_t"]))]
    v2 = dict(v1_recipe)
    v2.pop("coef")
    v2["schema"] = L.SCHEMA_V2
    v2["coef24"] = base_model + list(calib["delta1"]) + list(calib["delta2"])
    return L.validate_recipe(v2)


def load_v1_bundle(path):
    data = Path(path).read_bytes()
    magic, version, count, stride = struct.unpack_from("<8sIII", data, 0)
    if magic != L.BUNDLE_MAGIC or version != 1 or stride != L.BUNDLE_ENTRY_SIZE:
        raise ValueError(f"not a v1 bundle: {(magic, version, count, stride)}")
    if len(data) != 20 + count * stride + 4:
        raise ValueError("v1 bundle length mismatch")
    if zlib.crc32(data[:-4]) & 0xFFFFFFFF != struct.unpack_from("<I", data, len(data) - 4)[0]:
        raise ValueError("v1 bundle CRC mismatch")
    entries = [data[20 + i * stride: 20 + (i + 1) * stride] for i in range(count)]
    return entries, [L.unpack_recipe_entry(e) for e in entries]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--v1", required=True, help="input v1 bundle (2156 B entries)")
    ap.add_argument("--calibration", default=str(DEFAULT_CALIB))
    ap.add_argument("--out", required=True, help="output v2 bundle path")
    ap.add_argument("--report", default="", help="optional JSON table output")
    args = ap.parse_args(argv)

    calib = load_calibration(args.calibration)
    entries, v1_recipes = load_v1_bundle(args.v1)

    v2_recipes = [build_v2_recipe(r, calib) for r in v1_recipes]
    bundle = L.pack_bundle(v2_recipes)

    table = []
    print(f"reference_t : {calib['reference_t']}")
    print(f"delta1/2    : {calib['delta1']} / {calib['delta2']}")
    print(f"{'#':>2} {'id':<16} {'stored_base(v2)':<40} check")
    for i, (v1_rec, v2_rec, entry) in enumerate(zip(v1_recipes, v2_recipes, entries)):
        body = bundle[20 + i * L.BUNDLE_ENTRY_SIZE_V2: 20 + (i + 1) * L.BUNDLE_ENTRY_SIZE_V2]
        stored_base = list(struct.unpack_from("<8h", body, 2152))
        stored_d = list(struct.unpack_from("<16h", body, 2152 + 16))
        v1_stored = list(struct.unpack_from("<8h", entry, 132))
        effective = [b + t for b, t in zip(stored_base, calib["reference_t"])]
        ok = effective == v1_stored
        if not ok:
            raise SystemExit(f"slot {i + 1} {v1_rec['id']}: reference drift {effective} != {v1_stored}")
        if stored_d != v2_rec["coef24"][8:]:
            raise SystemExit(f"slot {i + 1}: delta round-trip mismatch")
        print(f"{i + 1:2d} {v1_rec['id']:<16} {str(stored_base):<40} OK")
        table.append({
            "slot": i + 1, "id": v1_rec["id"], "name": v1_rec["name"],
            "v1_stored": v1_stored, "v2_stored_base": stored_base,
            "delta1": stored_d[:8], "delta2": stored_d[8:],
            "model_base": v2_rec["coef24"][:8],
        })

    out = Path(args.out)
    out.write_bytes(bundle)
    print(f"\nwrote {out}  {len(bundle)} B  version=2 stride={L.BUNDLE_ENTRY_SIZE_V2} slots={len(v2_recipes)}")
    if args.report:
        Path(args.report).write_text(
            json.dumps({"schema": "a7c-coef24-table/2", "calibration": calib,
                        "slots": table}, ensure_ascii=False, indent=1) + "\n",
            encoding="utf-8")
        print(f"report: {args.report}")


if __name__ == "__main__":
    main()
