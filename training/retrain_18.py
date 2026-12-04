# -*- coding: utf-8 -*-
"""Retrain the 18 installed A7C looks from their source targets and pack them.

Target sources (per slot):
  * cube_pp : DXO "SonyA7M5 Look XX" .cube — ProPhoto RGB, gamma 1.8 domain.
  * cube    : sRGB-style 3D LUT (Fuji X-Trans recipes).  Input space is set by
              ``--cube-space srgb|p3|linear`` (default srgb).  Never feed a Log
              restoration LUT this way — use paired TIFF samples instead.
  * dcp     : portable DCP look tables (Ricoh GR III), rendered at 5200 K and
              fed as linear ProPhoto RGB.  ``--base-dcp`` pairs a Camera Standard
              .dcp of *this* camera (A7C) against the same linear ProPhoto scene
              so cross-model looks lose the blue-purple cast and the
              BaselineExposureOffset brightness shift.

Important (learned 2026-12-03, see docs/09-训练经验-cube域与白点.md):
  ``invert_st_to_base_linear`` returns a coordinate whose neutral white is ~0.25,
  not 1.0.  A DXO cube must be fed ``(base_linear / white)`` normalised, otherwise
  the target is rendered ~4x brighter and every look comes out looking overexposed.

Usage:
    python -B training/retrain_18.py --slots 1,2,3 --fast
    python -B training/retrain_18.py --pack
    python -B training/retrain_18.py --help
"""
from __future__ import annotations

import argparse
import json
import struct
import sys
import time
import zlib
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WORKSPACE = ROOT.parent
for _p in (ROOT / "tools", ROOT / "tools" / "look", HERE):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import cube_parser as C            # noqa: E402
import dcp_reader as D             # noqa: E402
import fit_look_a7c as F           # noqa: E402
import pipeline_model_a7c as P     # noqa: E402
from look_schema import format_zvelook, pack_bundle, validate_recipe  # noqa: E402

CUBE_ROOT = WORKSPACE / "tools" / "cubes"
SONY_CUBES = CUBE_ROOT / "sony-creative-look"
FUJI_CUBES = CUBE_ROOT / "fuji-srgb"
RICOH_DCP = WORKSPACE / "tools" / "a7c2-dcp-profiles" / "Ricoh-GRIII"
DEFAULT_OLD_BUNDLE = ROOT / "tmp" / "a7c_looks.installed.bak"

LAYOUT = [
    (1, "zv1m2-st", "ST", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-ST.cube")),
    (2, "zv1m2-pt", "PT", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-PT.cube")),
    (3, "zv1m2-nt", "NT", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-NT.cube")),
    (4, "zv1m2-fl", "FL", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-FL.cube")),
    (5, "sony-fl2", "FL2", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-FL2.cube")),
    (6, "sony-fl3", "FL3", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-FL3.cube")),
    (7, "zv1m2-in", "IN", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-IN.cube")),
    (8, "zv1m2-sh", "SH", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-SH.cube")),
    (9, "fuji-cc", "ClassicChrome", ("cube", FUJI_CUBES / "classic_chrome_sRGB.cube")),
    (10, "fuji-nc", "ClassicNeg", ("cube", FUJI_CUBES / "classic_neg_sRGB.cube")),
    (11, "fuji-nn", "NostalgicNeg", ("cube", FUJI_CUBES / "nostalgic_neg_sRGB.cube")),
    (12, "fuji-astia", "Astia", ("cube", FUJI_CUBES / "astia_sRGB.cube")),
    (13, "fuji-velvia", "Velvia", ("cube", FUJI_CUBES / "velvia_sRGB.cube")),
    (14, "fuji-pnh", "ProNegHi", ("cube", FUJI_CUBES / "pro_neg_hi_sRGB.cube")),
    (15, "fuji-pns", "ProNegStd", ("cube", FUJI_CUBES / "pro_neg_std_sRGB.cube")),
    (16, "fuji-provia", "Provia", ("cube", FUJI_CUBES / "provia_sRGB.cube")),
    (17, "ricoh-gr-pos", "GR_Positive",
     ("dcp", RICOH_DCP / "Sony_ILCE-7CM2 RICOH GR III Camera Positive Film (GR Look, a7C2 WB).dcp")),
    (18, "ricoh-gr-neg", "GR_Negative",
     ("dcp", RICOH_DCP / "Sony_ILCE-7CM2 RICOH GR III Camera Negative Film (GR Look, a7C2 WB).dcp")),
]


def old_revisions(bundle: Path) -> dict:
    """Read id/name/revision from the currently installed bundle so revisions bump by one."""
    rows = {}
    raw = bundle.read_bytes()
    count = struct.unpack_from("<I", raw, 12)[0]
    for i in range(count):
        e = raw[20 + i * 2156: 20 + (i + 1) * 2156]
        lid, name, rev = struct.unpack_from("<32s64sI", e, 0)
        rows[lid.rstrip(b"\x00").decode()] = {
            "slot": i + 1,
            "name": name.rstrip(b"\x00").decode(),
            "revision": rev,
        }
    return rows


def base_white(calib, axis) -> float:
    """base_linear value that maps to sRGB white under the ST seed matrix (~0.25002)."""
    return float(F.invert_st_to_base_linear(np.ones((1, 3)), calib["st_seed_matrix_q10"], axis)[0, 0])


def target_from(src, all_srgb, base_linear, white, *, cube_space: str = "srgb") -> np.ndarray:
    kind, path = src
    # Scene-linear input normalised to the model's white point (~0.504).
    lin = np.clip(base_linear / white, 0.0, 1.0)
    if kind == "cube":
        # Feeding all_srgb (the stock-look code) is wrong: the stock gamma already
        # contains a tone curve and renders every look ~0.6 stop dark.
        cube = C.parse_cube(str(path))
        if cube_space == "linear":
            # Linear-input cube: feed scene linear directly, re-encode its output.
            return np.clip(P.srgb_encode(np.clip(cube.sample(lin), 0.0, 1.0)), 0.0, 1.0)
        if cube_space == "display-p3":
            # P3 cube on sRGB codes, constant-luminance gamut compression included.
            return np.clip(F.apply_p3_cube(P.srgb_encode(lin), cube), 0.0, 1.0)
        return np.clip(cube.sample(P.srgb_encode(lin)), 0.0, 1.0)
    if kind == "cube_pp":
        cube = C.parse_cube(str(path))
        v = np.clip((base_linear / white) @ P.SRGB_TO_PROPHOTO.T, 0.0, 1.0) ** (1.0 / 1.8)
        out = np.clip(cube.sample(v), 0.0, None) ** 1.8
        return np.clip(P.srgb_encode(np.clip(out @ P.PROPHOTO_TO_SRGB.T, 0.0, 1.0)), 0.0, 1.0)
    dcp = D.DcpTarget(path, kelvin=5200.0)
    return dcp.render(lin @ P.SRGB_TO_PROPHOTO.T)


def pack(out_root: Path, name: str):
    recipes = [json.loads((out_root / f"{lid}.json").read_text(encoding="utf-8"))
               for _, lid, _, _ in LAYOUT]
    bundle = pack_bundle(recipes)
    dest = out_root / "looks" / name
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.write_bytes(bundle)
    print(f"{dest}: {len(bundle)} bytes, {len(recipes)} looks, "
          f"CRC32 {zlib.crc32(bundle[:-4]) & 0xFFFFFFFF:08x}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--slots", default="", help="comma separated 1..18, default all")
    ap.add_argument("--out", default=str(ROOT / "training" / "output" / "retrain18"),
                    help="output directory for per-look json/zvelook/fit.json")
    ap.add_argument("--old-bundle", default=str(DEFAULT_OLD_BUNDLE),
                    help="installed bundle used only to read current revisions/names")
    ap.add_argument("--pack", action="store_true", help="pack <out>/looks/a7c_retrained18.bin")
    ap.add_argument("--pack-name", default="a7c_retrained18.bin")
    ap.add_argument("--polish", type=int, default=0, help="alternating joint polish rounds")
    ap.add_argument("--fast", action="store_true", help="smaller sample set, fewer iterations")
    ap.add_argument("--calibration", default=None,
                    help="alternate calibration JSON (default: data/reference_calibration_a7c.json)")
    ap.add_argument("--cube-space", choices=("srgb", "p3", "display-p3", "linear"), default="srgb",
                    help="input colour space of sRGB-style .cube LUTs (default: srgb)")
    ap.add_argument("--base-dcp", default=None,
                    help="Camera Standard .dcp of this camera (A7C); pairs cross-model "
                         "--dcp targets against the same linear ProPhoto scene")
    ap.add_argument("--slot-dcp", action="append", default=[], metavar="SLOT=PATH",
                    help="override a slot's target with a portable DCP look (repeatable)")
    args = ap.parse_args()
    slot_dcp = {}
    for item in args.slot_dcp:
        slot_s, _, path_s = item.partition("=")
        slot_dcp[int(slot_s)] = Path(path_s)
    cube_space = "display-p3" if args.cube_space in ("p3", "display-p3") else args.cube_space

    out_root = Path(args.out)
    if args.pack:
        pack(out_root, args.pack_name)
        return

    out_root.mkdir(parents=True, exist_ok=True)
    revisions = old_revisions(Path(args.old_bundle)) if Path(args.old_bundle).exists() else {}

    wanted = [int(x) for x in args.slots.split(",") if x.strip()]
    calib = P.load_reference_calibration(Path(args.calibration) if args.calibration else None)
    axis = P.build_gamma_axis(calib["gamma_axis_exponents"])
    white = base_white(calib, axis)
    print(f"base_linear white point = {white:.6f}", flush=True)
    all_srgb, train, tune, valid = F.build_synthetic_samples(fast=args.fast)
    base_linear = F.invert_st_to_base_linear(all_srgb, calib["st_seed_matrix_q10"], axis)
    base_dcp = D.DcpTarget(Path(args.base_dcp), kelvin=5200.0) if args.base_dcp else None

    for slot, lid, name, src in LAYOUT:
        if wanted and slot not in wanted:
            continue
        if slot in slot_dcp:
            src = ("dcp", slot_dcp[slot])
        t0 = time.time()
        slot_base, slot_srgb = base_linear, all_srgb
        if src[0] == "dcp" and base_dcp is not None:
            # Render the same scene-linear ProPhoto through this camera's Standard
            # DCP: that becomes the ST reference, so the fit learns the look's
            # relative transform instead of the other sensor's absolute colour.
            prophoto = np.clip(base_linear / white, 0.0, 1.0) @ P.SRGB_TO_PROPHOTO.T
            slot_srgb = np.clip(base_dcp.render(prophoto), 0.0, 1.0)
            slot_base = F.invert_st_to_base_linear(slot_srgb, calib["st_seed_matrix_q10"], axis)
        target = target_from(src, slot_srgb, slot_base, white, cube_space=cube_space)
        recipe, report = F.fit_look(
            slot_base, slot_srgb, target, train, tune, valid,
            look_id=lid, name=name, calib=calib,
            max_nfev=90 if args.fast else 180,
            refine_maxiter=25 if args.fast else 50,
            joint_polish_rounds=args.polish,
        )
        prev = revisions.get(lid, {}).get("revision", 0)
        recipe["revision"] = prev + 1
        recipe = validate_recipe(recipe)
        (out_root / f"{lid}.json").write_text(json.dumps(recipe, ensure_ascii=False, indent=1),
                                              encoding="utf-8")
        (out_root / f"{lid}.zvelook").write_text(format_zvelook(recipe), encoding="utf-8")
        report.update({"slot": slot, "source": str(src[1]), "source_kind": src[0],
                       "cube_space": cube_space if src[0] == "cube" else None,
                       "base_dcp": str(args.base_dcp) if src[0] == "dcp" and args.base_dcp else None,
                       "revision": recipe["revision"], "seconds": round(time.time() - t0, 1),
                       "polish": args.polish, "base_white": white})
        (out_root / f"{lid}.fit.json").write_text(json.dumps(report, ensure_ascii=False, indent=2),
                                                  encoding="utf-8")
        b = report["baseline_st_vs_target_valid"]
        s3 = report["stages123_only_valid"]
        f4 = report["final_4stage_valid"]
        print(f"[{slot:2d}] {name:14s} dE00 {b['de00_mean']:6.2f} -> {s3['de00_mean']:5.2f}"
              f" -> {f4['de00_mean']:5.2f} (p95 {f4['de00_p95']:5.2f})"
              f" grid={report['grid_nonzero_nodes']:3d} {report['seconds']}s", flush=True)


if __name__ == "__main__":
    main()
