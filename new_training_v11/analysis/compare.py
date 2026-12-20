# -*- coding: utf-8 -*-
"""同一帧上对比 A7C 管线(v1, final_A18) 与 ZV-E10 上游管线(v0.4.1) 的 look 渲染。

列：SOURCE(A7C Edit Standard) | TARGET(原厂 LUT/DCP) | A7C 管线 | ZV-E10 管线
指标：各列相对 TARGET 的 ΔE00（mean / p95），掩掉 source 近似全黑的像素。
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
LEGACY = REPO / "tmp" / "zv_vs_a7c"
BACKUP = REPO / "backup" / "2026-12-13-training-a7c"
for p in (BACKUP, REPO / "training", REPO / "new_training_v11",
          REPO / "new_training_v11" / "B_fit", REPO / "tools", REPO / "tools" / "look"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import cube_parser as C  # noqa: E402  上游 .cube 读取
import dcp_reader as D  # noqa: E402  上游 .dcp 读取
import edit_truth as ET  # noqa: E402
import fit_look as F  # noqa: E402  上游 ST 反解（ZV 输入域）
import pipeline_model as PZ  # noqa: E402  ZV-E10 上游
import pipeline_model_a7c as PA  # noqa: E402  A7C 旧管线
from pipeline.jointfit import _delta_e00, lab01  # noqa: E402
from pipeline.targets import edit_display01, make_target  # noqa: E402

WHITE = 0.250015
CELL_W = 640
SCALE = 4
A7C_DIR = REPO / "tmp" / "grid_nz" / "final_A18"
SRC = REPO / "tools" / "looks-src-18"
# 上游 ZV-E10 交付包（v2 容器），按 look id 取配方，不本地重训
ZV_BUNDLES = [LEGACY / "upstream" / "02-sony-creative-11.bin",
              LEGACY / "upstream" / "03-fuji-digital-12.bin",
              LEGACY / "upstream" / "07-ricoh-gr3-7.bin"]
LOOKS = [
    ("zv1m2-st", "ST", "sony-st", ("cube_pp", SRC / "01-zv1m2-st.cube")),
    ("zv1m2-pt", "PT", "sony-pt", ("cube_pp", SRC / "02-zv1m2-pt.cube")),
    ("zv1m2-nt", "NT", "sony-nt", ("cube_pp", SRC / "03-zv1m2-nt.cube")),
    ("zv1m2-fl", "FL", "sony-fl", ("cube_pp", SRC / "04-zv1m2-fl.cube")),
    ("sony-fl2", "FL2", "sony-fl2", ("cube_pp", SRC / "05-sony-fl2.cube")),
    ("sony-fl3", "FL3", "sony-fl3", ("cube_pp", SRC / "06-sony-fl3.cube")),
    ("zv1m2-in", "IN", "sony-in", ("cube_pp", SRC / "07-zv1m2-in.cube")),
    ("zv1m2-sh", "SH", "sony-sh", ("cube_pp", SRC / "08-zv1m2-sh.cube")),
    ("fuji-cc", "ClassicChrome", "fuji-cc", ("cube", SRC / "09-fuji-cc.cube")),
    ("fuji-nc", "ClassicNeg", "fuji-nc", ("cube", SRC / "10-fuji-nc.cube")),
    ("fuji-nn", "NostalgicNeg", "fuji-nn", ("cube", SRC / "11-fuji-nn.cube")),
    ("fuji-astia", "Astia", "fuji-astia", ("cube", SRC / "12-fuji-astia.cube")),
    ("fuji-velvia", "Velvia", "fuji-velvia", ("cube", SRC / "13-fuji-velvia.cube")),
    ("fuji-pnh", "ProNegHi", "fuji-pnhi", ("cube", SRC / "14-fuji-pnh.cube")),
    ("fuji-pns", "ProNegStd", "fuji-pnstd", ("cube", SRC / "15-fuji-pns.cube")),
    ("fuji-provia", "Provia", "fuji-provia", ("cube", SRC / "16-fuji-provia.cube")),
    ("ricoh-gr-pos", "GR_Positive", "ricoh-gr-pos", ("dcp", SRC / "17-ricoh-gr-pos.dcp")),
    ("ricoh-gr-neg", "GR_Negative", "ricoh-gr-neg", ("dcp", SRC / "18-ricoh-gr-neg.dcp")),
]


def load_zv_bundles(paths):
    """解出上游各包的配方（模型域 coef24），按 look id 建索引。

    v2 条目：coef 头区（132）清零，coef24 原值存在 2152（上游不做设备域旋转）；
    coef24[:8] = effective - REFERENCE_T，前向时再加回 REFERENCE_T。
    """
    import struct
    import zlib
    out = {}
    for path in paths:
        data = Path(path).read_bytes()
        magic, version, count, stride = struct.unpack_from("<8sIII", data, 0)
        if magic != b"ZVLOOK01":
            raise ValueError(f"{path}: bad bundle magic {magic!r}")
        for i in range(count):
            body = data[20 + i * stride: 20 + (i + 1) * stride]
            crc = struct.unpack_from("<I", body, stride - 4)[0]
            if zlib.crc32(body[:-4]) & 0xFFFFFFFF != crc:
                raise ValueError(f"{path} entry {i}: CRC mismatch")
            look_id, name_b, revision, flags = struct.unpack_from("<32s64sII", body, 0)
            grid_on = bool(flags & 1)
            rec = {
                "schema": "zve10-look/2",
                "id": look_id.split(b"\x00")[0].decode("utf-8"),
                "name": name_b.split(b"\x00")[0].decode("utf-8"),
                "revision": revision,
                "matrix": list(struct.unpack_from("<9h", body, 112)),
                "gamma96": list(struct.unpack_from("<96I", body, 148)),
                "grid_enabled": grid_on,
                "grid_1620": list(struct.unpack_from("<405I", body, 532)) if grid_on else [],
            }
            if stride == 2204:
                rec["coef24"] = list(struct.unpack_from("<24h", body, 2152))
            else:
                rec["coef"] = list(struct.unpack_from("<8h", body, 132))
            prev = out.setdefault(rec["id"], rec)
            if prev is not rec and {k: prev[k] for k in ("matrix", "gamma96", "grid_1620")} != \
                    {k: rec[k] for k in ("matrix", "gamma96", "grid_1620")}:
                print(f"warn: {rec['id']} differs between bundles, keeping first", flush=True)
    return out


def target_a7c(kind, path, fit, lin, look):
    """统一到显示域：cube 与 dcp 都以 Edit Standard 渲染为基座（与 ZV 侧目标同口径）。"""
    tf = fit.get("target_fit", {}) if fit else {}
    base = tf.get("base", {})
    # A7C 侧的对照必须是它自己训练时用的目标：v6 起 9-16 走 DCP，而 LOOKS 表
    # 里这些槽的上游参照仍是 .cube；不按 fit 记录改写就会拿 cube 目标去评 DCP 结果
    # （dE00 恒在 15 上下，纯口径错配）。ZV 侧不受影响。
    kind = tf.get("kind", kind)
    path = tf.get("path") or path
    if kind == "dcp":
        # white_point 是训练时真正的 RAW 白点分母（1-8 是 cube 锚点，9-16 是 RAW_WHITE）；
        # 不传就退回默认 0.25，1-8 的目标会被还原成"亮 1EV 以上"的错误口径。
        tgt = make_target(dcp_path=path, dcp_tone=tf.get("tone", "color-only"),
                          dcp_base=tf.get("dcp_base", "edit"),
                          white=tf.get("white_point"))
        on_edit = tf.get("dcp_base", "edit") == "edit"
    else:
        # cube 目标按 fit 记录重建：input_space 与 white_point 都取训练时的
        # target_fit（kind 统一记作 "cube"，区分不了 prophoto/display）；
        # white_point=None 表示无曝光锚点（LinearBase 不归一化），不能兜底 0.25。
        space = tf.get("input_space") or ("prophoto" if kind == "cube_pp" else "display")
        tgt = make_target(cube_path=path, cube_input=space,
                          white=base.get("white_point"))
        # edit_base 缺省 False：只有记录了 edit_base=True 的（v4/v5 时代 Edit 基座）
        # 才把 look 传回去；linear 基座传 look 会绕开 white 锚点（edit_display01）。
        on_edit = bool(tf.get("edit_base"))
    return tgt.render(lin, look=look if on_edit else None)


def target_zv(kind, path, src_srgb):
    """ZV 上游训练约定：sRGB cube 直接吃 ST 渲染；ProPhoto cube 吃其线性 ProPhoto；
    DCP 吃该 sRGB 的线性 ProPhoto。"""
    if kind == "dcp":
        prophoto = PZ.srgb_decode(src_srgb) @ PZ.SRGB_TO_PROPHOTO.T
        return D.DcpTarget(path, kelvin=5200.0).render(prophoto)
    cube = C.parse_cube(path)
    if kind == "cube_pp":
        linear = PZ.srgb_decode(src_srgb) @ PZ.SRGB_TO_PROPHOTO.T
        coded = np.clip(linear, 0.0, 1.0) ** (1.0 / 1.8)
        out = np.clip(cube.sample(coded), 0.0, None) ** 1.8
        return np.clip(PZ.srgb_encode(np.clip(out @ PZ.PROPHOTO_TO_SRGB.T, 0.0, 1.0)), 0.0, 1.0)
    return np.clip(cube.sample(src_srgb), 0.0, 1.0)


def column(img_u8, label):
    im = Image.fromarray(img_u8).resize(
        (CELL_W, round(CELL_W * img_u8.shape[0] / img_u8.shape[1])), Image.LANCZOS)
    return label, im


def column_crop(img_u8, label, box):
    """裁切后再缩到 CELL_W；box 与整帧同纵横比，保证与整帧行等高。"""
    im = Image.fromarray(img_u8[box[1]:box[3], box[0]:box[2]]).resize(
        (CELL_W, round(CELL_W * img_u8.shape[0] / img_u8.shape[1])), Image.LANCZOS)
    return label, im


def crop_box(shape, frac=0.40, x0=0.02, y0=0.24):
    """取画面中部偏左的彩色物体区，按整帧纵横比取整（供放大评审）。"""
    h, w = shape[:2]
    cw, ch = max(8, round(frac * w)), max(8, round(frac * w * h / w))
    x = min(max(0, round(x0 * w)), w - cw)
    y = min(max(0, round(y0 * h)), h - ch)
    return x, y, x + cw, y + ch


def to_u8(flat, shape):
    return np.uint8(np.clip(flat, 0.0, 1.0).reshape(shape) * 255.0 + 0.5)


def metrics(rendered, target, mask):
    de = _delta_e00(lab01(rendered), lab01(target))
    m = mask
    return float(de[m].mean()), float(np.percentile(de[m], 95))


def appearance(rgb, mask):
    """平均亮度（Rec.709 线性）与平均彩度（max-min），用于解释观感差异。"""
    px = rgb[mask]
    return {"Y": float((px @ PZ.REC709_LUMA).mean()),
            "C": float((px.max(axis=1) - px.min(axis=1)).mean())}


def make_sheet(rows, out_path, title):
    pad, head, lab = 10, 30, 24
    cell_h = rows[0][1][0][1].height
    width = pad + len(rows[0][1]) * (CELL_W + pad)
    height = head + len(rows) * (lab + cell_h + pad)
    canvas = Image.new("RGB", (width, height), (24, 24, 24))
    draw = ImageDraw.Draw(canvas)
    draw.text((pad + 2, 8), title, fill=(240, 240, 240))
    for r, (row_label, cols) in enumerate(rows):
        y = head + r * (lab + cell_h + pad)
        for i, (label, im) in enumerate(cols):
            x = pad + i * (CELL_W + pad)
            draw.rectangle((x, y, x + CELL_W, y + lab - 4), fill=(58, 58, 58))
            draw.text((x + 4, y + 2), label, fill=(255, 255, 255))
            canvas.paste(im, (x, y + lab))
        draw.text((pad, y + lab + 4), row_label, fill=(200, 200, 200))
    canvas.save(out_path, quality=92)
    print("saved", out_path, canvas.size, flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--frame", default=str(REPO / "new_training_v11" / "vendor" / "recovered" / "shots" / "DSC09374.ARW"))
    ap.add_argument("--only", default=None)
    ap.add_argument("--per-look", action="store_true",
                    help="每款 look 单独出评审图（整帧行 + 等比例放大裁切行）到 out/review/")
    ap.add_argument("--out", default=str(LEGACY / "out"))
    ap.add_argument("--a7c-dir", default=str(A7C_DIR),
                    help="A7C 配方目录（默认 final_A18，可用重训结果目录做 A/B）")
    ap.add_argument("--zv-bundles", nargs="+", default=[str(p) for p in ZV_BUNDLES],
                    help="上游 ZV-E10 交付包（按 look id 取配方）")
    ap.add_argument("--zv-dir", default=str(LEGACY / "zv18"),
                    help="本地用 training/fit_look.py 重训的 ZV 配方目录（存在则优先于上游包）")
    args = ap.parse_args()
    only = set(args.only.split(",")) if args.only else None
    a7c_dir = Path(args.a7c_dir)
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)

    lin, look, _ = ET.load(Path(args.frame), "Standard", scale=SCALE)
    lin = np.asarray(lin, np.float64)          # 14-bit 全量程
    shape = lin.shape
    flat = (lin / ET.FULL14).reshape(-1, 3)    # 前向模型吃 0..1 的 pre-style linear
    source = to_u8(edit_display01(lin, look), shape)
    src_rgb = edit_display01(lin, look).reshape(-1, 3)
    # ZV 上游训练时 base = invert_st_to_base_linear(ST 渲染)，真实帧必须复现同一域
    base_zv = np.clip(F.invert_st_to_base_linear(
        src_rgb, PZ.load_reference_calibration()["st_seed_matrix_q10"], PZ.DEFAULT_GAMMA_AXIS),
        0.0, None)
    mask = flat.max(axis=1) > 0.01
    print("frame", Path(args.frame).name, shape, flush=True)

    zv_recipes = load_zv_bundles([Path(p) for p in args.zv_bundles])
    zv_local = {}
    zv_dir = Path(args.zv_dir)
    if zv_dir.is_dir():
        for lid, _name, _zid, _src in LOOKS:
            p = zv_dir / f"{lid}.zvelook"
            if p.exists():
                zv_local[lid] = json.loads(p.read_text(encoding="utf-8-sig"))
        print(f"zv local recipes: {len(zv_local)} from {zv_dir}", flush=True)

    rows, report = [], {}
    for slot, (lid, name, zv_id, (kind, path)) in enumerate(LOOKS, start=1):
        if only and lid not in only:
            continue
        a7c_path = a7c_dir / f"{lid}.json"
        zv = zv_local.get(lid) or zv_recipes.get(zv_id)
        if not a7c_path.exists() or zv is None:
            print(f"skip {lid}: a7c={a7c_path.exists()} zv={zv is not None}",
                  flush=True)
            continue
        a7c = json.loads(a7c_path.read_text(encoding="utf-8"))
        a7c_fit = a7c_dir / f"{lid}.fit.json"
        fit = json.loads(a7c_fit.read_text(encoding="utf-8")) if a7c_fit.exists() else {}
        a7c_gm = fit.get("grid_model") or a7c.get("grid_model", "nonlinear")

        src_rgb = edit_display01(lin, look).reshape(-1, 3)
        tgt_a7c = np.clip(target_a7c(kind, path, fit, lin, look).reshape(-1, 3), 0.0, 1.0)
        tgt_zv = target_zv(kind, path, src_rgb)
        r_a7c = np.clip(PA.forward_recipe(flat, a7c, grid_model=a7c_gm), 0.0, 1.0)
        r_zv = np.clip(PZ.forward_recipe(base_zv, zv, grid_model="nonlinear"), 0.0, 1.0)

        a_mean, a_p95 = metrics(r_a7c, tgt_a7c, mask)
        z_mean, z_p95 = metrics(r_zv, tgt_zv, mask)
        # 两条管线对同一 look 的直接风格一致性（不掺目标口径差异）
        x_mean, x_p95 = metrics(r_a7c, r_zv, mask)
        stats = {k: appearance(v, mask) for k, v in
                 (("a7c", r_a7c), ("zv", r_zv), ("tgt_a7c", tgt_a7c), ("tgt_zv", tgt_zv),
                  ("source", src_rgb))}
        report[lid] = {"a7c": [a_mean, a_p95], "zv": [z_mean, z_p95],
                       "a7c_vs_zv": [x_mean, x_p95], "appearance": stats}
        print(f"{lid:<13s} A7C dE00 {a_mean:6.3f}/{a_p95:6.3f} | "
              f"ZV dE00 {z_mean:6.3f}/{z_p95:6.3f} | "
              f"A7C~ZV {x_mean:6.3f}/{x_p95:6.3f} | "
              f"Y A7C {stats['a7c']['Y']:.3f} ZV {stats['zv']['Y']:.3f} "
              f"tgt {stats['tgt_a7c']['Y']:.3f}/{stats['tgt_zv']['Y']:.3f} | "
              f"C A7C {stats['a7c']['C']:.3f} ZV {stats['zv']['C']:.3f} "
              f"tgt {stats['tgt_a7c']['C']:.3f}/{stats['tgt_zv']['C']:.3f}", flush=True)

        white_a7c = fit.get("target_fit", {}).get("base", {}).get("white_point") or "-"
        cols = [
            column(source, "SOURCE (Edit Standard)"),
            column(to_u8(tgt_a7c, shape), f"TARGET A7C ({name}, anchor {white_a7c})"),
            column(to_u8(r_a7c, shape), f"A7C PIPELINE  dE00 {a_mean:.2f}/{a_p95:.2f}"),
            column(to_u8(tgt_zv, shape), f"TARGET ZV ({name}, ST domain)"),
            column(to_u8(r_zv, shape), f"ZVE10 PIPELINE  dE00 {z_mean:.2f}/{z_p95:.2f}"),
        ]
        if args.per_look:
            box = crop_box(shape)
            rev = out / "review"
            rev.mkdir(parents=True, exist_ok=True)
            full = [
                column(source, "SOURCE"),
                column(to_u8(tgt_a7c, shape), f"TARGET A7C (anchor {white_a7c})"),
                column(to_u8(r_a7c, shape), f"A7C PIPELINE  dE00 {a_mean:.2f}/{a_p95:.2f}"),
                column(to_u8(r_zv, shape), f"ZVE10 PIPELINE  dE00 {z_mean:.2f}/{z_p95:.2f}"),
            ]
            crop = [
                column_crop(source, "SOURCE (detail)", box),
                column_crop(to_u8(tgt_a7c, shape), "TARGET A7C", box),
                column_crop(to_u8(r_a7c, shape), f"A7C  dE00 {a_mean:.2f}/{a_p95:.2f}", box),
                column_crop(to_u8(r_zv, shape), f"ZVE10  dE00 {z_mean:.2f}/{z_p95:.2f}", box),
            ]
            make_sheet([("full frame", full),
                        (f"detail crop {box[2]-box[0]}x{box[3]-box[1]}", crop)],
                       rev / f"{lid}.jpg",
                       f"{lid} / {name} [{kind}]  {Path(args.frame).name}  "
                       f"Y {stats['a7c']['Y']:.2f}/{stats['zv']['Y']:.2f} "
                       f"C {stats['a7c']['C']:.3f}/{stats['zv']['C']:.3f}")
        else:
            rows.append((f"{lid} / {name}  [{kind}]", cols))

    if rows:
        make_sheet(rows, out / "overview.jpg",
                   f"{Path(args.frame).name}  |  A7C {a7c_dir.name} vs ZV-E10 v0.4.1")
    if report:
        (out / "metrics.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
