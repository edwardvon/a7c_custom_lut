#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""渲染 v17（新源全 18 槽）风格还原审阅图与「分别喂 AI」的对比包。

产物：
  1) tmp/grid_nz/final_v17_v2/sheets_v17/
       slotNN_<lid>.jpg   4 列：SOURCE(Edit Standard) | TARGET v17 | v14 | v17
       pageN.jpg          每页 2 槽（全 18 槽，主帧 DSC08444）
       metrics_frame.json
  2) tmp/grid_nz/final_v17_v2/style_ai/v14/ 与 /v17/
       每槽 2 列 [REFERENCE TARGET | RENDERED vNN]，按主帧 + 富士附加 3 帧，
       供分别喂给 AI 做风格还原程度分析。

用法（cwd = a7c_custom_lut 仓库根）：python -B new_training_v11/B_fit/render_v17_style_ai.py
"""
from __future__ import annotations

import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
REPO = Path(__file__).resolve().parents[2]
ROOT = REPO / "new_training_v11"
for p in (ROOT, REPO / "tools", REPO / "tools" / "look"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import edit_truth as ET  # noqa: E402
import grid405 as G  # noqa: E402
from pipeline.metrics import delta_e00_from_lab  # noqa: E402
from pipeline.targets import edit_display01, make_target  # noqa: E402

SRC14 = REPO / "tmp" / "grid_nz" / "final_v14_v2"
SRC17 = REPO / "tmp" / "grid_nz" / "final_v17_v2"
VIS = SRC17 / "sheets_v17"
AI_DIR = SRC17 / "style_ai"
HOLDOUT = REPO / "baseline" / "holdout_2026"
SCALE = 4
CELL_W = 520
LUMA = np.array([0.2126, 0.7152, 0.0722])

MAIN_FRAME = HOLDOUT / "DSC08444.ARW"  # supermarket-colorful-shelves
FUJI_FRAMES = [
    HOLDOUT / "DSC06715.ARW",  # flowers-pink-green
    HOLDOUT / "DSC07246.ARW",  # mountain-sunset-warm
    HOLDOUT / "DSC08515.ARW",  # night-street-mixed-light
]

SLOTS = [
    (1, "zv1m2-st", "ST"), (2, "zv1m2-pt", "PT"), (3, "zv1m2-nt", "NT"),
    (4, "zv1m2-fl", "FL"), (5, "sony-fl2", "FL2"), (6, "sony-fl3", "FL3"),
    (7, "zv1m2-in", "IN"), (8, "zv1m2-sh", "SH"),
    (9, "fuji-cc", "ClassicChrome"), (10, "fuji-nc", "ClassicNeg"),
    (11, "fuji-nn", "NostalgicNeg"), (12, "fuji-astia", "Astia"),
    (13, "fuji-velvia", "Velvia"), (14, "fuji-pnh", "ProNegHi"),
    (15, "fuji-pns", "ProNegStd"), (16, "fuji-provia", "Provia"),
    (17, "ricoh-gr-pos", "GR_Positive"), (18, "ricoh-gr-neg", "GR_Negative"),
]
FUJI_SLOTS = [s for s in SLOTS if 9 <= s[0] <= 16]


def target_from_desc(desc):
    sat = float(desc.get("saturation_scale", 1.0))
    ev = float(desc.get("exposure_ev", 0.0))
    if desc["kind"] == "dcp":
        base = desc.get("base") or {}
        try:
            return make_target(
                dcp_path=desc["path"], dcp_kelvin=desc.get("kelvin", 5200.0),
                dcp_tone=desc["tone"],
                white=desc.get("white_point", base.get("white_point")),
                dcp_base=desc.get("dcp_base", "raw"),
                dcp_color_matrix=bool(str(desc.get("color_matrix", "")).startswith("ColorMatrix")),
                sat=sat, exposure_ev=ev)
        except ValueError:
            # 旧 v14 包含 raw+color-only DCP（docs/31 E4），只读复现用
            from analyze_fuji_contrast import _legacy_target_from_desc
            return _legacy_target_from_desc(desc)
    base = desc.get("base") or {}
    return make_target(cube_path=desc["path"], cube_input=desc["input_space"],
                       cube_base=("edit" if desc.get("edit_base") else "linear"),
                       white=base.get("white_point"), sat=sat, exposure_ev=ev)


def to_u8(flat, shape):
    return np.uint8(np.clip(flat, 0.0, 1.0).reshape(shape) * 255.0 + 0.5)


def render_new(cam, ex):
    return G.apply_grid(
        ET.student_prefix(cam, ex["matrix_q10"], ex["gamma96"], ex["coef8"]),
        np.asarray(ex["grid"], np.int64), "nonlinear")


def luma_stats(rgb8):
    rgb = rgb8.reshape(-1, 3).astype(np.float64) / 255.0
    y = rgb @ LUMA
    return dict(
        p05=float(np.percentile(y, 5)), p50=float(np.percentile(y, 50)),
        p95=float(np.percentile(y, 95)),
        clip_hi=float((rgb.max(axis=1) >= 0.995).mean()),
        clip_lo=float((rgb.min(axis=1) <= 0.004).mean()))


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


def load_ex(ver_dir, lid):
    m = json.loads((ver_dir / f"targetfit_Standard_{lid}.json").read_text("utf-8"))
    return m


def render_frame(frame, slots, make_overview=False, metrics=None):
    lin, look, _ = ET.load(frame, "Standard", scale=SCALE)
    lin = np.asarray(lin, np.float64)
    shape = lin.shape
    cam = lin.reshape(-1, 3)
    source = to_u8(edit_display01(lin, look), shape)
    print("loaded", frame.name, shape, flush=True)
    rows = []
    for slot, lid, name in slots:
        m14 = load_ex(SRC14, lid)
        m17 = load_ex(SRC17, lid)
        t14_obj = target_from_desc(m14["target"])
        t17_obj = target_from_desc(m17["target"])
        t14 = t14_obj.render(lin, look=(look if t14_obj.edit_base else None))
        t17 = t17_obj.render(lin, look=(look if t17_obj.edit_base else None))
        r14 = render_new(cam, m14["export"])
        r17 = render_new(cam, m17["export"])
        t14_8, t17_8 = to_u8(t14, shape), to_u8(t17, shape)
        r14_8, r17_8 = to_u8(r14, shape), to_u8(r17, shape)
        mask17 = t17_8[..., 0] * 0.2126 + t17_8[..., 1] * 0.7152 + t17_8[..., 2] * 0.0722
        mask17 = (mask17 > 5.0) & (mask17 < 250.0)
        mask14 = t14_8[..., 0] * 0.2126 + t14_8[..., 1] * 0.7152 + t14_8[..., 2] * 0.0722
        mask14 = (mask14 > 5.0) & (mask14 < 250.0)
        if metrics is not None:
            rec = dict(
                slot=slot, lid=lid, name=name, frame=frame.name,
                src14=Path(m14["target"]["path"]).name,
                src17=Path(m17["target"]["path"]).name,
                luma=dict(source=luma_stats(source), target14=luma_stats(t14_8),
                          target17=luma_stats(t17_8),
                          v14=luma_stats(r14_8), v17=luma_stats(r17_8)),
                fit14=pair_metrics(t14_8, r14_8, mask14),
                fit17=pair_metrics(t17_8, r17_8, mask17),
            )
            metrics.setdefault(lid, rec)
        tag = f"v14→t14 {pair_metrics(t14_8, r14_8, mask14)['de00']:.2f}  " \
              f"v17→t17 {pair_metrics(t17_8, r17_8, mask17)['de00']:.2f}"
        if make_overview:
            cols = [cell(source, "SOURCE (Edit Standard)", CELL_W),
                    cell(t17_8, f"TARGET v17 ({name} / {Path(m17['target']['path']).name})", CELL_W),
                    cell(r14_8, "RENDERED v14", CELL_W),
                    cell(r17_8, "RENDERED v17", CELL_W)]
            title = f"slot {slot:02d}  {lid}  {name}  [{frame.name}]  {tag}"
            sheet(VIS / f"slot{slot:02d}_{lid}.jpg", title, cols)
            rows.append((f"slot {slot:02d}  {lid}  {name}", cols))
        # 分别喂 AI 的 2 列图：各自版本的目标为参考，与本版输出并排
        for ver, ref8, img in (("v14", t14_8, r14_8), ("v17", t17_8, r17_8)):
            d = AI_DIR / ver
            d.mkdir(parents=True, exist_ok=True)
            stem = frame.stem
            pair = [cell(ref8, f"REFERENCE TARGET ({name})", CELL_W),
                    cell(img, f"RENDERED {ver.upper()}", CELL_W)]
            sheet(d / f"slot{slot:02d}_{lid}_{stem}.jpg",
                  f"{ver.upper()}  slot {slot:02d}  {lid}  {name}  [{stem}]", pair)
        print(f"slot{slot:02d} {lid:13s} {tag}", flush=True)
    return rows


def main():
    VIS.mkdir(parents=True, exist_ok=True)
    AI_DIR.mkdir(parents=True, exist_ok=True)
    metrics = {}
    rows = render_frame(MAIN_FRAME, SLOTS, make_overview=True, metrics=metrics)
    for i in range(0, len(rows), 2):
        page(VIS / f"page{i // 2 + 1}.jpg",
             f"v17 vs v14 all 18 slots  [{MAIN_FRAME.name}]  ({i + 1}-{min(i + 2, len(rows))}/18)",
             rows[i:i + 2])
    (VIS / "metrics_frame.json").write_text(
        json.dumps(metrics, ensure_ascii=False, indent=1), encoding="utf-8")
    for fr in FUJI_FRAMES:
        render_frame(fr, FUJI_SLOTS)
    print("wrote", VIS, AI_DIR, flush=True)


if __name__ == "__main__":
    main()
