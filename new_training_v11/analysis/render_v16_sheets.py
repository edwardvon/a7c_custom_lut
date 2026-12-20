#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""v16 富士 8 槽 SOURCE | TARGET(src18) | RENDERED v14 | RENDERED v16 审阅图。

每槽目标取自 v16 的 targetfit 元数据（tools/looks-src-18 的 abpy cube，
linear contrast 输入，scene-linear 基座 + 固定白点），渲染用 v14/v15 各自
的 export（matrix_q10 + gamma96 + coef8 + grid，nonlinear 网格模型）。
额外输出亮度/高光/阴影定量统计，用于判断 v16 是否改善 v14 的高光与阴影。

输出：
  tmp/grid_nz/final_v16_v2/sheets_v16/slotNN_<name>.jpg
  tmp/grid_nz/final_v16_v2/sheets_v16/pageN.jpg
  tmp/grid_nz/final_v16_v2/sheets_v16/metrics_frame.json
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

SRC14 = REPO / "tmp" / "grid_nz" / "final_v14_v2"
SRC16 = REPO / "tmp" / "grid_nz" / "final_v16_v2"
VIS = SRC16 / "sheets_v16"
FRAME = ROOT / "vendor" / "recovered" / "shots" / "DSC09374.ARW"
SCALE = 4
CELL_W = 520
LUMA = np.array([0.2126, 0.7152, 0.0722])
TAG = "abpy src18 cube(display input + ANCHORS)"
LOOKS = [
    ("fuji-cc", "ClassicChrome"), ("fuji-nc", "ClassicNeg"),
    ("fuji-nn", "NostalgicNeg"), ("fuji-astia", "Astia"),
    ("fuji-velvia", "Velvia"), ("fuji-pnh", "ProNegHi"),
    ("fuji-pns", "ProNegStd"), ("fuji-provia", "Provia"),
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


def luma_stats(rgb8):
    rgb = rgb8.reshape(-1, 3).astype(np.float64) / 255.0
    y = rgb @ LUMA
    return dict(
        mean=float(y.mean()), p05=float(np.percentile(y, 5)),
        p50=float(np.percentile(y, 50)), p95=float(np.percentile(y, 95)),
        p99=float(np.percentile(y, 99)),
        dark=float((y <= 0.02).mean()), bright=float((y >= 0.90).mean()),
        clip_hi=float((rgb.max(axis=1) >= 0.995).mean()),
        clip_lo=float((rgb.min(axis=1) <= 0.004).mean()),
    )


def pair_metrics(a8, b8, mask):
    aa = G.srgb_to_lab(a8.reshape(-1, 3))
    bb = G.srgb_to_lab(b8.reshape(-1, 3))
    m = mask.reshape(-1)
    aa, bb = aa[m], bb[m]
    de = delta_e00_from_lab(aa, bb)
    L = aa[:, 0]
    out = dict(de00=float(de.mean()), de00_p95=float(np.percentile(de, 95)),
               dL_mean=float((bb[:, 0] - L).mean()))
    for name, sel in (("shadow", L < 30.0), ("mid", (L >= 30.0) & (L < 65.0)),
                      ("high", L >= 65.0)):
        out[f"de00_{name}"] = float(de[sel].mean()) if sel.any() else 0.0
        out[f"dL_{name}"] = float((bb[sel, 0] - L[sel]).mean()) if sel.any() else 0.0
    return out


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
    pad, head, rlab, lab = 10, 28, 22, 20
    cw = rows[0][1][0][1].width
    ch = rows[0][1][0][1].height
    w = pad + 4 * (cw + pad)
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


def main():
    VIS.mkdir(parents=True, exist_ok=True)
    lin, look, _ = ET.load(FRAME, "Standard", scale=SCALE)
    lin = np.asarray(lin, np.float64)
    shape = lin.shape
    cam = lin.reshape(-1, 3)
    source = to_u8(edit_display01(lin, look), shape)
    print("loaded", FRAME.name, shape, flush=True)

    metrics = {"source": luma_stats(source)}
    rows = []
    for slot, (lid, name) in enumerate(LOOKS, 9):
        m14 = json.loads((SRC14 / f"targetfit_Standard_{lid}.json").read_text("utf-8"))
        m16 = json.loads((SRC16 / f"targetfit_Standard_{lid}.json").read_text("utf-8"))
        tgt14_obj = build_target(m14["target"])
        tgt14 = tgt14_obj.render(lin, look=(look if tgt14_obj.edit_base else None))
        tgt16_obj = build_target(m16["target"])
        tgt16 = tgt16_obj.render(lin, look=(look if tgt16_obj.edit_base else None))
        rend14 = render_new(cam, m14["export"])
        rend16 = render_new(cam, m16["export"])
        t14_8, t16_8 = to_u8(tgt14, shape), to_u8(tgt16, shape)
        r14_8, r16_8 = to_u8(rend14, shape), to_u8(rend16, shape)
        mask = t16_8[..., 0] * 0.2126 + t16_8[..., 1] * 0.7152 + t16_8[..., 2] * 0.0722
        mask = (mask > 5.0) & (mask < 250.0)

        rec = dict(
            slot=slot, name=name,
            v14_src=Path(m14["target"]["path"]).name,
            v16_src=Path(m16["target"]["path"]).name,
            luma=dict(source=luma_stats(source), target16=luma_stats(t16_8),
                      render14=luma_stats(r14_8), render16=luma_stats(r16_8)),
            fit14=pair_metrics(t14_8, r14_8, mask),
            fit16=pair_metrics(t16_8, r16_8, mask),
            cross_r14_to_t16=pair_metrics(t16_8, r14_8, mask),
            cross_r16_to_t14=pair_metrics(t14_8, r16_8, mask),
        )
        metrics[lid] = rec
        tag = f"dE00 {rec['fit16']['de00']:.2f}  hi {rec['fit16']['de00_high']:.2f}  " \
              f"sh {rec['fit16']['de00_shadow']:.2f}"
        cols = [cell(source, "SOURCE (Edit Standard)", CELL_W),
                cell(t16_8, f"TARGET v16 ({name} / {rec['v16_src']})", CELL_W),
                cell(r14_8, "RENDERED v14 (Snapseed/DCP)", CELL_W),
                cell(r16_8, "RENDERED v16 (src18 display)", CELL_W)]
        sheet(VIS / f"slot{slot:02d}_{name}.jpg",
              f"slot {slot:02d}  {lid}  {name}  [{TAG}]  {tag}", cols)
        row = (f"slot {slot:02d}  {lid}  {name}", cols)
        rows.append(row)
        print(f"slot{slot:02d} {lid:13s} fit14 {rec['fit14']['de00']:.3f} "
              f"(hi {rec['fit14']['de00_high']:.2f}/sh {rec['fit14']['de00_shadow']:.2f}) "
              f"fit16 {rec['fit16']['de00']:.3f} "
              f"(hi {rec['fit16']['de00_high']:.2f}/sh {rec['fit16']['de00_shadow']:.2f}) "
              f"x14->t15 {rec['cross_r14_to_t16']['de00']:.2f} "
              f"x15->t14 {rec['cross_r16_to_t14']['de00']:.2f}", flush=True)

    for i in range(0, len(rows), 2):
        page(VIS / f"page{i // 2 + 1}.jpg",
             f"v16 src18 Fuji frame comparison  ({i + 1}-{min(i + 2, len(rows))}/8)",
             rows[i:i + 2])
    (VIS / "metrics_frame.json").write_text(
        json.dumps(metrics, ensure_ascii=False, indent=1), encoding="utf-8")
    print("wrote", VIS / "metrics_frame.json", flush=True)


if __name__ == "__main__":
    main()
