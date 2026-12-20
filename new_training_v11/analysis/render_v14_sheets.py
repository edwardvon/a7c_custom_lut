#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""按 v14 实际 targetfit 元数据渲染 18 槽 SOURCE | TARGET | RENDERED 对比图。

与 B_fit/render_18_sheets.py 的区别：target 完全取自每个
targetfit_Standard_<lid>.json 的 target 字段（Snapseed cube 走 edit 基座、
MTriton DCP 走 raw + color-only），避免旧 look_layout 默认表造成的错误对照。

输出：
  tmp/grid_nz/final_v14_v2/sheets_v14/slotNN_<name>.jpg  逐槽三列图
  tmp/grid_nz/final_v14_v2/sheets_v14/pageN.jpg          每页 3 槽的审阅拼图
  tmp/grid_nz/final_v14_v2/sheets_v14/metrics_frame.json  本帧 target→rendered 统计
"""
from __future__ import annotations

import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
REPO = Path(r"e:\coding\sony\a7c_custom_lut")
ROOT = REPO / "new_training_v11"
for p in (ROOT, REPO / "tools", REPO / "tools" / "look"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import edit_truth as ET  # noqa: E402
import grid405 as G  # noqa: E402
from pipeline.metrics import delta_e00_from_lab  # noqa: E402
from pipeline.targets import edit_display01, make_target  # noqa: E402

SRC = REPO / "tmp" / "grid_nz" / "final_v14_v2"
VIS = SRC / "sheets_v14"
FRAME = ROOT / "vendor" / "recovered" / "shots" / "DSC09374.ARW"
SCALE = 4
CELL_W = 700
PAGE_W = 520
LOOK_ORDER = [
    ("zv1m2-st", "ST"), ("zv1m2-pt", "PT"), ("zv1m2-nt", "NT"),
    ("zv1m2-fl", "FL"), ("sony-fl2", "FL2"), ("sony-fl3", "FL3"),
    ("zv1m2-in", "IN"), ("zv1m2-sh", "SH"), ("fuji-cc", "ClassicChrome"),
    ("fuji-nc", "ClassicNeg"), ("fuji-nn", "NostalgicNeg"), ("fuji-astia", "Astia"),
    ("fuji-velvia", "Velvia"), ("fuji-pnh", "ProNegHi"), ("fuji-pns", "ProNegStd"),
    ("fuji-provia", "Provia"), ("ricoh-gr-pos", "GR_Positive"),
    ("ricoh-gr-neg", "GR_Negative"),
]


def to_u8(flat, shape):
    return np.uint8(np.clip(flat, 0.0, 1.0).reshape(shape) * 255.0 + 0.5)


def build_target(meta: dict):
    kind = meta["kind"]
    if kind == "dcp":
        return make_target(dcp_path=meta["path"], dcp_tone=meta["tone"],
                           dcp_base=meta["dcp_base"], white=meta["white_point"])
    if kind == "cube":
        return make_target(cube_path=meta["path"], cube_input=meta["input_space"],
                           cube_base="edit" if meta.get("edit_base") else "linear",
                           white=meta["base"]["white_point"])
    raise ValueError(kind)


def render_new(lin14, ex, grid_model="nonlinear"):
    return G.apply_grid(
        ET.student_prefix(lin14, ex["matrix_q10"], ex["gamma96"], ex["coef8"]),
        np.asarray(ex["grid"], np.int64), grid_model)


def cell(u8, label, width):
    im = Image.fromarray(u8).resize(
        (width, round(width * u8.shape[0] / u8.shape[1])), Image.LANCZOS)
    return label, im


def sheet(path, title, cols):
    pad, head, lab = 10, 28, 20
    h = cols[0][1].height
    w = pad + len(cols) * (cols[0][1].width + pad)
    canvas = Image.new("RGB", (w, head + lab + h + 2 * pad), (28, 28, 28))
    d = ImageDraw.Draw(canvas)
    d.text((pad + 2, 7), title, fill=(240, 240, 240))
    for i, (label, im) in enumerate(cols):
        x = pad + i * (im.width + pad)
        d.rectangle((x, head - 4, x + im.width, head + lab - 8), fill=(58, 58, 58))
        d.text((x + 4, head - 2), label, fill=(255, 255, 255))
        canvas.paste(im, (x, head + lab))
    canvas.save(path, quality=92)
    return canvas


def page(path, title, rows):
    # rows: list of (row_label, [columns])
    pad, head, rlab, lab = 10, 28, 22, 20
    cw = rows[0][1][0][1].width
    ch = rows[0][1][0][1].height
    w = pad + 3 * (cw + pad)
    rows_h = len(rows) * (rlab + lab + ch + pad)
    canvas = Image.new("RGB", (w, head + rows_h + pad), (24, 24, 24))
    d = ImageDraw.Draw(canvas)
    d.text((pad + 2, 7), title, fill=(240, 240, 240))
    y = head
    for rlabel, cols in rows:
        d.text((pad + 2, y + 3), rlabel, fill=(255, 220, 140))
        y += rlab
        for i, (label, im) in enumerate(cols):
            x = pad + i * (cw + pad)
            d.rectangle((x, y - 2, x + cw, y + lab - 6), fill=(58, 58, 58))
            d.text((x + 4, y), label, fill=(255, 255, 255))
            canvas.paste(im, (x, y + lab))
        y += lab + ch + pad
    canvas.save(path, quality=90)
    print("page", path.name, canvas.size, flush=True)


def frame_metrics(target8, rendered8, mask):
    ta = G.srgb_to_lab(target8.reshape(-1, 3))
    ra = G.srgb_to_lab(rendered8.reshape(-1, 3))
    m = mask.reshape(-1)
    ta, ra = ta[m], ra[m]
    de00 = delta_e00_from_lab(ta, ra)
    de76 = G.delta_e76(target8.reshape(-1, 3)[m], rendered8.reshape(-1, 3)[m])
    L = ta[:, 0]
    dL = ra[:, 0] - L
    C_t = np.hypot(ta[:, 1], ta[:, 2])
    C_r = np.hypot(ra[:, 1], ra[:, 2])
    h_t = np.degrees(np.arctan2(ta[:, 2], ta[:, 1]))
    h_r = np.degrees(np.arctan2(ra[:, 2], ra[:, 1]))
    dh = np.abs((h_r - h_t + 180.0) % 360.0 - 180.0)
    sat = C_t > 15.0
    out = dict(
        de00_mean=float(de00.mean()), de00_p95=float(np.percentile(de00, 95)),
        de00_max=float(de00.max()), de76_mean=float(de76.mean()),
        dL_mean=float(dL.mean()), dL_abs=float(np.abs(dL).mean()),
        dC_mean=float((C_r - C_t).mean()),
        chroma_ratio=float(C_r.mean() / max(C_t.mean(), 1e-6)),
        dhue_sat_mean=float(dh[sat].mean()) if sat.any() else 0.0,
        L_corr=float(np.corrcoef(L, ra[:, 0])[0, 1]),
        target_L_p5=float(np.percentile(L, 5)), target_L_p95=float(np.percentile(L, 95)),
        render_L_p5=float(np.percentile(ra[:, 0], 5)),
        render_L_p95=float(np.percentile(ra[:, 0], 95)),
    )
    for name, sel in (("shadow", L < 30.0), ("mid", (L >= 30.0) & (L < 65.0)),
                      ("high", L >= 65.0)):
        out[f"de00_{name}"] = float(de00[sel].mean()) if sel.any() else 0.0
    return out


def main():
    VIS.mkdir(parents=True, exist_ok=True)
    lin, look, _ = ET.load(FRAME, "Standard", scale=SCALE)
    lin = np.asarray(lin, np.float64)
    shape = lin.shape
    cam = lin.reshape(-1, 3)
    source = to_u8(edit_display01(lin, look), shape)
    print("loaded", FRAME.name, shape, flush=True)

    metrics = {}
    pages = []
    for slot, (lid, name) in enumerate(LOOK_ORDER, 1):
        mf = SRC / f"targetfit_Standard_{lid}.json"
        data = json.loads(mf.read_text(encoding="utf-8"))
        ex, meta = data["export"], data["target"]
        tgt = build_target(meta)
        target = tgt.render(lin, look=(look if tgt.edit_base else None))
        rendered = render_new(cam, ex)
        target8, rendered8 = to_u8(target, shape), to_u8(rendered, shape)
        mask = (target8[..., 0] * 0.2126 + target8[..., 1] * 0.7152
                + target8[..., 2] * 0.0722)
        mask = (mask > 5.0) & (mask < 250.0)
        m = frame_metrics(target8, rendered8, mask)
        kind = meta["kind"]
        srcname = Path(meta["path"]).name
        metrics[lid] = dict(slot=slot, name=name, target_kind=kind,
                            target_source=srcname, **m)
        tag = "Snapseed cube(edit base)" if kind == "cube" else "MTriton DCP(raw, color-only)"
        cols = [cell(source, "SOURCE (Edit Standard)", CELL_W),
                cell(target8, f"TARGET ({name} / {srcname})", CELL_W),
                cell(rendered8, "RENDERED (v14 nonlinear)", CELL_W)]
        sheet(VIS / f"slot{slot:02d}_{name}.jpg",
              f"slot {slot:02d}  {lid}  {name}  [{tag}]  dE00={m['de00_mean']:.2f}",
              cols)
        cols_p = [cell(source, "SOURCE", PAGE_W),
                  cell(target8, f"TARGET {name}", PAGE_W),
                  cell(rendered8, "RENDERED v14", PAGE_W)]
        pages.append((f"slot {slot:02d}  {lid}  {name}  [{kind}]  "
                      f"dE00={m['de00_mean']:.2f}  p95={m['de00_p95']:.2f}", cols_p))
        print(f"slot{slot:02d} {lid:13s} {kind:4s} {srcname:45s} "
              f"dE00 {m['de00_mean']:.3f} p95 {m['de00_p95']:.2f} "
              f"dL {m['dL_mean']:+.2f} dC {m['dC_mean']:+.2f} "
              f"ratio {m['chroma_ratio']:.3f} dhue {m['dhue_sat_mean']:.2f}", flush=True)

    for i in range(0, len(pages), 3):
        page(VIS / f"page{i // 3 + 1}.jpg",
             f"v14 nonlinear frame comparison  ({i + 1}-{min(i + 3, len(pages))}/18)",
             pages[i:i + 3])
    (VIS / "metrics_frame.json").write_text(
        json.dumps(metrics, ensure_ascii=False, indent=1), encoding="utf-8")
    print("wrote", VIS / "metrics_frame.json", flush=True)


if __name__ == "__main__":
    main()
