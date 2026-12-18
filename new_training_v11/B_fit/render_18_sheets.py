# -*- coding: utf-8 -*-
"""Render one 3-column sheet per look: SOURCE | TARGET | RENDERED.

SOURCE   the camera's own Edit render (Standard), i.e. the un-looked image
TARGET   the look applied on its target base (DCP -> Edit render, cube -> scene-linear)
RENDERED the retrained model's output for the same look

Outputs tmp/retrain18_editdcp/compare/slot<NN>_<name>.jpg and an extra FL2
old-vs-new sheet.  Read-only with respect to the camera.

Notes (docs/30-色彩与训练/14 §6.9-6.10):
* export JSON's coef8 is model-domain; offline rendering must use it as-is.
  --coef-rot exists only to reproduce the device-domain diagnostic and tints green.
* retrain18_linear bundles were fitted with the "linear" grid model, so pass
  --grid-model linear when comparing against them.
"""
import argparse
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
REPO = ROOT.parent
for p in (ROOT, REPO / "tools", REPO / "tools" / "look"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import edit_truth as ET  # noqa: E402
import grid405 as G  # noqa: E402
import look_layout  # noqa: E402
from pipeline.targets import edit_display01, make_target  # noqa: E402

WHITE = 0.250015
CELL_W = 900
SCALE = 4


def load_export(path):
    return json.loads(path.read_text(encoding="utf-8"))["export"]


def render_new(lin14, ex, grid_model):
    return G.apply_grid(
        ET.student_prefix(lin14, ex["matrix_q10"], ex["gamma96"], ex["coef8"]),
        np.asarray(ex["grid"], np.int64), grid_model)


def render_cs8(lin14, ex, look, grid_model):
    """Stage 1-2 + the Edit ChromaSuppress (real 8 params) instead of coef8, then the grid."""
    enc = ET.apply_gamma96(
        ET.apply_matrix(np.asarray(lin14, np.float64) / ET.FULL14, ex["matrix_q10"]),
        ex["gamma96"])
    e16 = np.clip(np.rint(enc * ET.FULL14), 0, ET.FULL14).astype(np.int64)
    y, cr, cb = ET.SY.rgb2ycc(e16[..., 0], e16[..., 1], e16[..., 2],
                              look.ycc_params, look.luma, clamp=True)
    if look.area_comp is not None:
        cr, cb = ET.SS.area_comp_apply(cr, cb, look.area_comp)
    y, cr, cb = ET.SS.chroma_suppress_apply(y, cr, cb, look.cs)
    r, g, b = ET.SY.ycc2rgb(y, cr, cb)
    post = np.stack((r, g, b), -1).astype(np.float64) / ET.FULL14
    return G.apply_grid(post.reshape(-1, 3), np.asarray(ex["grid"], np.int64), grid_model)


def to_u8(flat, shape):
    return np.uint8(np.clip(flat, 0.0, 1.0).reshape(shape) * 255.0 + 0.5)


def load_camera_jpg(path, shape):
    im = Image.open(path).convert("RGB")
    return np.asarray(im.resize((shape[1], shape[0]), Image.LANCZOS), np.uint8)


def column(img_u8, label):
    im = Image.fromarray(img_u8).resize(
        (CELL_W, round(CELL_W * img_u8.shape[0] / img_u8.shape[1])), Image.LANCZOS)
    return label, im


def sheet(path, title, columns):
    pad, head, lab = 10, 30, 22
    h_cell = columns[0][1].height
    width = pad + len(columns) * (CELL_W + pad)
    canvas = Image.new("RGB", (width, head + lab + h_cell + 2 * pad), (28, 28, 28))
    draw = ImageDraw.Draw(canvas)
    draw.text((pad + 2, 8), title, fill=(240, 240, 240))
    for i, (label, im) in enumerate(columns):
        x = pad + i * (CELL_W + pad)
        draw.rectangle((x, head - 4, x + CELL_W, head + lab - 8), fill=(58, 58, 58))
        draw.text((x + 4, head - 2), label, fill=(255, 255, 255))
        canvas.paste(im, (x, head + lab))
    canvas.save(path, quality=92)
    print("saved", path, canvas.size, flush=True)


def build_target(kind, path, white=WHITE, dcp_base="raw", sat=1.0, exposure_ev=0.0):
    if kind == "dcp":
        # These sheets were produced on the raw base; pin it so the new
        # ``make_target`` default (edit) does not silently change them.
        return make_target(dcp_path=path, dcp_tone="color-only", white=white,
                           dcp_base=dcp_base, sat=sat, exposure_ev=exposure_ev)
    if kind == "cube_pp":
        return make_target(cube_path=path, cube_input="prophoto", white=white, sat=sat,
                           exposure_ev=exposure_ev)
    if kind == "cube":
        return make_target(cube_path=path, cube_input="display", white=white, sat=sat,
                           exposure_ev=exposure_ev)
    raise ValueError(kind)


def load_anchors(path):
    """Read a per-look exposure anchor table: {look_id: anchor}."""
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    cubes = data.get("cubes", data)
    return {k: float(v["anchor"]) for k, v in cubes.items()
            if isinstance(v, dict) and v.get("anchor") is not None}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=str(REPO / "tmp" / "retrain18_editdcp" / "out"))
    ap.add_argument("--src", default=None,
                    help="targetfit JSON dir (default: same as --out)")
    ap.add_argument("--coef-rot", action="store_true",
                    help="diagnostic only: apply R+1 to coef8 (device-domain). "
                         "WRONG for offline render - the model already consumes "
                         "model-domain coef8, so this produces a green cast")
    ap.add_argument("--only", default=None, help="comma-separated look ids to render")
    ap.add_argument("--cs8", action="store_true",
                    help="add a column using the real 8-param ChromaSuppress instead of coef8")
    ap.add_argument("--vis", default=None, help="default: <out parent>/compare")
    ap.add_argument("--baseline", default=None,
                    help="old targetfit dir for the FL2 old-vs-new sheet")
    ap.add_argument("--baseline-model", default="nonlinear",
                    choices=("linear", "nonlinear"), help="grid model of the baseline")
    ap.add_argument("--grid-model", default="nonlinear", choices=("linear", "nonlinear"))
    ap.add_argument("--frame", default=str(REPO / "tmp" / "shots" / "DSC09375.ARW"))
    ap.add_argument("--anchors", default=None,
                    help="per-look exposure anchor table (anchor_calib_fine.json)")
    ap.add_argument("--target-sat", type=float, default=1.0,
                    help="target chroma scale (must match the fit's --target-sat)")
    ap.add_argument("--dcp-base", default="raw", choices=("edit", "raw"),
                    help="DCP target base; use edit to match the B_fit training target")
    ap.add_argument("--exposure-json", default=None,
                    help="per-look target exposure {look_id: ev} (matches run_18 DISPLAY_EV)")
    ap.add_argument("--jpg", default=None,
                    help="camera JPEG reference column (default: same stem as --frame)")
    args = ap.parse_args()

    train = Path(args.out).resolve()
    src = Path(args.src).resolve() if args.src else train
    only = {x.strip() for x in args.only.split(",")} if args.only else None
    vis = Path(args.vis).resolve() if args.vis else train.parent / "compare"
    baseline = Path(args.baseline).resolve() if args.baseline else None
    anchors = load_anchors(args.anchors) if args.anchors else {}
    exposure = {}
    if args.exposure_json:
        exposure = {k: float(v) for k, v in
                    json.loads(Path(args.exposure_json).read_text(encoding="utf-8")).items()}
    frame = Path(args.frame).resolve()
    vis.mkdir(parents=True, exist_ok=True)

    lin, look, _ = ET.load(frame, "Standard", scale=SCALE)
    lin = np.asarray(lin, np.float64)
    shape = lin.shape
    cam = lin.reshape(-1, 3)
    print("loaded", frame.name, shape, flush=True)
    source = to_u8(edit_display01(lin, look), shape)

    jpg = Path(args.jpg).resolve() if args.jpg else frame.with_suffix(".JPG")
    camera = load_camera_jpg(jpg, shape) if jpg.exists() else None
    if camera is not None:
        print("loaded", jpg.name, flush=True)
    else:
        print("no camera jpg:", jpg, flush=True)

    for slot, lid, name, (kind, path) in look_layout.LAYOUT:
        if only and lid not in only:
            continue
        manifest = src / f"targetfit_Standard_{lid}.json"
        if not manifest.exists():
            print(f"skip slot {slot} {lid}: {manifest.name} missing", flush=True)
            continue
        ex = load_export(manifest)
        if args.coef_rot:
            c = ex["coef8"]
            ex["coef8"] = [c[1], c[2], c[3], c[0], c[5], c[6], c[7], c[4]]
        tgt = build_target(kind, path, anchors.get(lid, WHITE), args.dcp_base,
                           args.target_sat, exposure.get(lid, 0.0))
        target = tgt.render(lin, look=(look if tgt.edit_base else None))
        rendered = render_new(cam, ex, args.grid_model)
        cols = []
        if camera is not None:
            cols.append(column(camera, f"CAMERA JPG (ref {jpg.name})"))
        cols += [column(source, "SOURCE (Edit Standard)"),
                 column(to_u8(target, shape), f"TARGET ({name})"),
                 column(to_u8(rendered, shape), f"RENDERED ({name})")]
        if args.cs8:
            cs8 = render_cs8(cam, ex, look, args.grid_model)
            cols.append(column(to_u8(cs8, shape), f"RENDERED+CS8 ({name})"))
        tag = f"{args.grid_model} grid" + (" coef-rot" if args.coef_rot else "")
        sheet(vis / f"slot{slot:02d}_{name}.jpg",
              f"slot {slot:02d}  {name}  [{kind}]  {tag}", cols)

    old = baseline / "targetfit_Standard_sony-fl2.json" if baseline else None
    new = train / "targetfit_Standard_sony-fl2.json"
    if old and old.exists() and new.exists():
        t_fl2 = make_target(cube_path=look_layout.SONY_CUBES / "sony-A7M5-Look-FL2.cube",
                            cube_input="prophoto", white=WHITE)
        target = t_fl2.render(lin)
        cols = [column(source, "SOURCE (Edit Standard)"),
                column(to_u8(target, shape), "TARGET (FL2)"),
                column(to_u8(render_new(cam, load_export(old), args.baseline_model), shape),
                       f"FL2 {args.baseline_model} (old)"),
                column(to_u8(render_new(cam, load_export(new), args.grid_model), shape),
                       f"FL2 {args.grid_model} (new)")]
        sheet(vis / "fl2_old_vs_new.jpg", "FL2 old vs new grid model", cols)


if __name__ == "__main__":
    main()
