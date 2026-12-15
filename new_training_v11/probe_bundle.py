#!/usr/bin/env python3
"""Build the neutral probe bundle that calibrates the camera's grid domain.

Every probe recipe keeps the rest of the chain neutral (unit Q10 matrix, the
camera's neutral 8-coef chroma, the native 96-point gamma from stub_fl4.c) and
puts a *known* correction grid in one slot only, so any visible change comes
from the camera's 405-grid stage alone.  The gamma ordinates live in the
camera's companded 13-bit code domain, not in scene-linear light: an identity
ramp there darkens mid-grey to ~1/6 (measured 2026-12-06, probe-0 p99 218->42).  Shooting the same scene with the camera's "no look" baseline and
with these probes answers, without guessing:

    probe-0  identity grid        grid stage is transparent -> baseline sanity
    probe-1  +24 on Y everywhere   YUV: uniform +9% luma | RGB: +9% red
    probe-2  +24 on Cb/Cr         YUV: magenta | RGB: cyan | companded: saturated
                                  pixels shift far more than neutrals
    probe-3  +24 on Cb only       YUV: blue | RGB: green | swapped axes: red
    probe-4  +24 on Cr only       YUV: red  | RGB: blue  | swapped axes: green
    probe-5  Cr: +40 at Y=0, -40 at Y=1   shadows red / highlights cyan;
                                  reversed pattern = Y axis flipped
    probe-6  +48 Cr at (Y=.25, Cb=Cr=0)   red band on a grey ramp near 64;
                                  a band near ~71 means limited601 coordinates
    probe-7  +48 Cr at (Y=.75, Cb=Cr=0)   band near 191 (full) vs ~180 (limited)

The bundle stays in ``tmp/``; importing it into the running module is L3
(``/tmp`` + runtime memory, cleared by reboot) and needs explicit approval.

    python new_training/probe_bundle.py --out tmp/probe_forward/out
"""
from __future__ import annotations

import argparse
import hashlib
import json
import re
import sys
import zlib
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
for _p in (HERE, REPO / "tools", REPO / "tools" / "look"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import edit_truth as ET  # noqa: E402
import look_schema  # noqa: E402
from pipeline import replay  # noqa: E402

UNIT_MATRIX = [1024, 0, 0, 0, 1024, 0, 0, 0, 1024]
# module_fl4.c build_color(): i<4 neutral 0, i>=4 neutral 128.
NEUTRAL_COEF = [0, 0, 0, 0, 128, 128, 128, 128]
STUB = REPO / "src" / "fl4_kmod" / "stub_fl4.c"


def stock_gamma10():
    """The 96 native ordinates the kernel blends every look curve against."""
    body = STUB.read_text(encoding="utf-8").split("stock_gamma10[96] = {", 1)[1]
    values = [int(v.rstrip("u")) for v in re.findall(r"\d+u?", body.split("};", 1)[0])]
    if len(values) != 96:
        raise SystemExit(f"expected 96 stock ordinates in {STUB}, got {len(values)}")
    return values


def constant(delta):
    return np.tile(np.asarray(delta, np.int64), (405, 1))


def row_delta(row, delta):
    grid = np.zeros((405, 3), np.int64)
    grid[row * 81:(row + 1) * 81] = delta
    return grid


def node_delta(y, u, v, delta):
    grid = np.zeros((405, 3), np.int64)
    grid[y * 81 + u * 9 + v] = delta
    return grid


PROBES = [
    ("probe-0", "PROBE0 ZERO", np.zeros((405, 3), np.int64),
     "identity grid; must match the no-look baseline"),
    ("probe-1", "PROBE1 LUMA", constant((24, 0, 0)),
     "YUV: uniform +9% luma | RGB: uniform +9% red"),
    ("probe-2", "PROBE2 CHROMA", constant((0, 24, 24)),
     "YUV: magenta cast | RGB: cyan cast | companded: saturated pixels shift more"),
    ("probe-3", "PROBE3 CB", constant((0, 24, 0)),
     "YUV Cb: blue cast | RGB: green cast | swapped axes: red cast"),
    ("probe-4", "PROBE4 CR", constant((0, 0, 24)),
     "YUV Cr: red cast | RGB: blue cast | swapped axes: green cast"),
    ("probe-5", "PROBE5 YAXIS", row_delta(0, (0, 0, 40)) + row_delta(4, (0, 0, -40)),
     "shadows red / highlights cyan; reversed = Y axis flipped"),
    ("probe-6", "PROBE6 Y25", node_delta(1, 4, 4, (0, 0, 48)),
     "red band on a grey ramp near code 64; ~71 means limited601 coords"),
    ("probe-7", "PROBE7 Y75", node_delta(3, 4, 4, (0, 0, 48)),
     "red band on a grey ramp near code 191; ~180 means limited601 coords"),
]


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=str(REPO / "tmp" / "probe_forward" / "out"))
    ap.add_argument("--bundle-name", default="a7c_grid_probes.bin")
    args = ap.parse_args()

    out = Path(args.out).resolve()
    if REPO not in out.parents:
        raise SystemExit(f"output must stay under {REPO}: {out}")
    out.mkdir(parents=True, exist_ok=True)

    gamma = stock_gamma10()
    recipes, meta = [], []
    for look_id, name, grid, note in PROBES:
        recipe = replay.build_recipe(
            matrix_q10=UNIT_MATRIX, coef8=NEUTRAL_COEF, gamma96=gamma,
            grid=grid, look_id=look_id, name=name, revision=1)
        canonical = look_schema.validate_recipe(recipe)
        (out / f"{look_id}.json").write_text(
            look_schema.format_zvelook(canonical), encoding="utf-8")
        recipes.append(canonical)
        meta.append(dict(id=look_id, name=name,
                         grid_range=[int(grid.min()), int(grid.max())],
                         note=note))

    bundle = look_schema.pack_bundle(recipes)
    bundle_path = out / args.bundle_name
    bundle_path.write_bytes(bundle)
    manifest = dict(
        bundle=str(bundle_path.name), bytes=len(bundle),
        crc32=zlib.crc32(bundle) & 0xFFFFFFFF,
        sha256=hashlib.sha256(bundle).hexdigest(),
        chain=dict(matrix="unit Q10", coef="in-camera neutral",
                   gamma="stock 96-pt (stub_fl4.c)"),
        entries=meta,
        usage=("shoot the same scene with no look and with each probe; compare "
               "against PROBE0, then import only after explicit L3 approval"),
    )
    (out / "probes_manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=1), encoding="utf-8")

    print(f"wrote {bundle_path}  {len(bundle)} B  crc32 {manifest['crc32']:08x}")
    for e in meta:
        print(f"  {e['id']:9s} {e['name']:13s} {e['note']}")


if __name__ == "__main__":
    main()
