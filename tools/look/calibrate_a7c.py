"""A7C P2 calibration: turn a v1 (8-coef) bundle into a v2 (24-coef) bundle.

Convention (docs/19 P2, option A):
    neutral      N = [0,0,0,0,128,128,128,128]          (device domain)
    reference    T = measured native coef at the reference camera state
    D_ref        = T - N                                 (reference correction)
    coef24[:8]   = C_model - rot_model(D_ref)            (model-domain base)
    coef24[8:]   = measured delta1 / delta2, verbatim    (device domain)

Then `rot_dev(coef24[:8]) + D_ref == rot_dev(C_model)`, i.e. the v2 base plus
the reference correction reproduces the v1 stored coef bit-exactly, so the
reference state stays at dE76 = 0.

Usage:
    python tools/look/calibrate_a7c.py --v1 looks/a7c_looks.bin --out tmp/a7c_looks_v2.bin
    python tools/look/calibrate_a7c.py --v1 ... --mono-ids zv1m2-st,ricoh-gr-neg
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


def rot_dev(c):
    return L._rot_dev(c)


def rot_model(d):
    return L._rot_model(d)


def load_calibration(path=DEFAULT_CALIB):
    calib = json.loads(Path(path).read_text(encoding="utf-8"))
    neutral = list(calib["neutral"])
    reference_t = list(calib["reference_t"])
    delta1 = list(calib["delta1"])
    delta2 = list(calib["delta2"])
    for name, vec in (("neutral", neutral), ("reference_t", reference_t),
                      ("delta1", delta1), ("delta2", delta2)):
        if len(vec) != 8 or not all(type(v) is int for v in vec):
            raise ValueError(f"calibration {name} must be 8 integers")
    return {
        "neutral": neutral,
        "reference_t": reference_t,
        "delta1": delta1,
        "delta2": delta2,
        "d_ref": [t - n for t, n in zip(reference_t, neutral)],
    }


def build_v2_recipe(v1_recipe, calib, mono=False):
    """v1 model-domain recipe -> validated v2 recipe with a 24-coef array."""
    base_model = [c - d for c, d in zip(v1_recipe["coef"], rot_model(calib["d_ref"]))]
    if mono:
        deltas = [0] * 16
    else:
        deltas = list(calib["delta1"]) + list(calib["delta2"])
    v2 = dict(v1_recipe)
    v2.pop("coef")
    v2["schema"] = L.SCHEMA_V2
    v2["coef24"] = base_model + deltas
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
    ap.add_argument("--mono-ids", default="",
                    help="comma-separated look ids whose deltas are forced to 0")
    ap.add_argument("--report", default="", help="optional JSON table output")
    args = ap.parse_args(argv)

    calib = load_calibration(args.calibration)
    entries, v1_recipes = load_v1_bundle(args.v1)
    mono_ids = {x.strip() for x in args.mono_ids.split(",") if x.strip()}

    v2_recipes = [build_v2_recipe(r, calib, mono=r["id"] in mono_ids) for r in v1_recipes]
    bundle = L.pack_bundle(v2_recipes)

    table = []
    print(f"calibration: D_ref={calib['d_ref']}")
    print(f"delta1      : {calib['delta1']}")
    print(f"delta2      : {calib['delta2']}")
    print(f"{'#':>2} {'id':<16} {'stored_base(v2)':<40} {'check':<6} d1/d2")
    for i, (v1_rec, v2_rec, entry) in enumerate(zip(v1_recipes, v2_recipes, entries)):
        body = bundle[20 + i * L.BUNDLE_ENTRY_SIZE_V2: 20 + (i + 1) * L.BUNDLE_ENTRY_SIZE_V2]
        stored_base = list(struct.unpack_from("<8h", body, 2152))
        stored_d = list(struct.unpack_from("<16h", body, 2152 + 16))
        v1_stored = list(struct.unpack_from("<8h", entry, 132))
        effective = [b + d for b, d in zip(stored_base, calib["d_ref"])]
        ok = effective == v1_stored
        if not ok:
            raise SystemExit(f"slot {i + 1} {v1_rec['id']}: reference drift {effective} != {v1_stored}")
        if stored_d != v2_rec["coef24"][8:]:
            raise SystemExit(f"slot {i + 1}: delta round-trip mismatch")
        print(f"{i + 1:2d} {v1_rec['id']:<16} {str(stored_base):<40} {'OK':<6} "
              f"{'mono' if v1_rec['id'] in mono_ids else 'dyn'}")
        table.append({
            "slot": i + 1, "id": v1_rec["id"], "name": v1_rec["name"],
            "v1_stored": v1_stored, "v2_stored_base": stored_base,
            "delta1": stored_d[:8] if v1_rec["id"] not in mono_ids else [0] * 8,
            "delta2": stored_d[8:] if v1_rec["id"] not in mono_ids else [0] * 8,
            "model_base": v2_rec["coef24"][:8],
        })

    out = Path(args.out)
    out.write_bytes(bundle)
    print(f"\nwrote {out}  {len(bundle)} B  version=2 stride={L.BUNDLE_ENTRY_SIZE_V2} slots={len(v2_recipes)}")
    if args.report:
        Path(args.report).write_text(
            json.dumps({"schema": "a7c-coef24-table/1", "calibration": calib,
                        "slots": table}, ensure_ascii=False, indent=1) + "\n",
            encoding="utf-8")
        print(f"report: {args.report}")


if __name__ == "__main__":
    main()
