# -*- coding: utf-8 -*-
"""逐槽版本对照：ΔE00、ΔL*、饱和度比、最大色相偏。

对齐外部评价表的四项头指标：
  ΔE00        平均色差（CIEDE2000）
  dL          全局明度偏移（Lab L*，带符号）
  饱和        彩色区色度比 pred/target（1.0 = 一致，0.54x = 偏淡）
  色相        Lab 色相偏移的最大值（度）

参考默认是“目标渲染”（cube / DCP 在本机基座上的输出）；给 --jpg-dir 时优先用
实拍 JPG（按 <look_id>.JPG、<slot>.JPG 或 <name>.JPG 匹配），即“对比真机”口径。

只读：不解码相机包、不写设备。
"""
import argparse
import json
import struct
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
REPO = ROOT.parent
for p in (ROOT, ROOT / "B_fit", REPO / "tools", REPO / "tools" / "look"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import edit_truth as ET  # noqa: E402
import grid405 as G  # noqa: E402
import look_layout  # noqa: E402
import render_18_sheets as R  # noqa: E402
from pipeline import metrics as M  # noqa: E402
from pipeline.replay import decode_entry  # noqa: E402

ENTRY = 2156


def entries(path):
    raw = Path(path).read_bytes()
    count = struct.unpack_from("<I", raw, 12)[0]
    out = {}
    for i in range(count):
        d = decode_entry(raw[20 + i * ENTRY: 20 + (i + 1) * ENTRY])
        out[d["id"]] = d
    return out


def find_jpg(jpg_dir, slot, lid, name):
    if jpg_dir is None:
        return None
    for stem in (lid, f"{slot:02d}", str(slot), name):
        for ext in (".JPG", ".jpg", ".jpeg", ".JPEG"):
            p = jpg_dir / f"{stem}{ext}"
            if p.exists():
                return p
    return None


def fmt(cell):
    if cell is None:
        return "-"
    return (f"ΔE00 {cell['de00']:.2f} · dL {cell['dl']:+.2f} · "
            f"饱 {cell['sat']:.2f}× · 色相 {cell['hue']:.1f}°")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bundle", nargs="+", required=True,
                    help="one or more 18-entry (or single-entry) .bin files")
    ap.add_argument("--label", nargs="*", default=None)
    ap.add_argument("--frame", default=str(REPO / "tmp" / "shots" / "DSC09375.ARW"))
    ap.add_argument("--slots", default="", help="comma separated 1..18, default all")
    ap.add_argument("--jpg-dir", default=None,
                    help="real-camera JPG reference dir (<look_id>.JPG / <slot>.JPG / <name>.JPG)")
    ap.add_argument("--grid-model", default="nonlinear", choices=("linear", "nonlinear"))
    ap.add_argument("--out", default=str(REPO / "tmp" / "slot_report"))
    args = ap.parse_args()

    paths = [Path(p).resolve() for p in args.bundle]
    labels = args.label or [p.stem for p in paths]
    if len(labels) != len(paths):
        raise SystemExit("--label count must match --bundle")
    wanted = {int(x) for x in args.slots.split(",") if x.strip()}
    jpg_dir = Path(args.jpg_dir).resolve() if args.jpg_dir else None

    frame = Path(args.frame).resolve()
    lin, look, _ = ET.load(frame, "Standard", scale=R.SCALE)
    lin = np.asarray(lin, np.float64)
    shape = lin.shape
    cam = lin.reshape(-1, 3)
    print("frame", frame.name, shape, flush=True)

    bundles = [(lab, entries(p)) for lab, p in zip(labels, paths)]
    rows = []
    for slot, lid, name, (kind, path) in look_layout.LAYOUT:
        if wanted and slot not in wanted:
            continue
        tgt = R.build_target(kind, path)
        target = np.clip(tgt.render(lin, look=(look if tgt.edit_base else None)), 0.0, 1.0)
        ref = target.reshape(-1, 3)
        ref_tag = "target"
        jpg = find_jpg(jpg_dir, slot, lid, name)
        if jpg is not None:
            ref = R.load_camera_jpg(jpg, shape).reshape(-1, 3).astype(np.float64) / 255.0
            ref_tag = jpg.name
        mask = M.luma_mask(ref)
        row = dict(slot=slot, look=lid, name=name, reference=ref_tag, cells={})
        for lab, ents in bundles:
            d = ents.get(lid)
            if d is None:
                row["cells"][lab] = None
                continue
            pre = ET.student_prefix(cam, d["matrix"], d["gamma96"], d["coef"])
            img = np.clip(G.apply_grid(pre, np.asarray(d["grid"], np.int64),
                                       args.grid_model), 0.0, 1.0)
            ev = M.evaluate(img, ref, mask)
            row["cells"][lab] = dict(
                de00=ev["de00_mean"], dl=ev["lab_shift"]["dL"],
                sat=(ev["sat_ratio"]["ratio"] if ev["sat_ratio"]["ratio"] is not None
                     else float("nan")),
                hue=ev["hue_track"]["max_abs_deg"] if ev["hue_track"]["pixels"] else
                float("nan"))
        rows.append(row)
        print(f"{slot:02d} {name:14s} ref={ref_tag}", flush=True)

    head = "| 槽位/风格 | 参考 | " + " | ".join(labels) + " |"
    sep = "|---|---|" + "---|" * len(labels)
    lines = [head, sep]
    for r in rows:
        cells = [fmt(r["cells"].get(lab)) for lab in labels]
        lines.append(f"| {r['slot']:02d} {r['name']} | {r['reference']} | "
                     + " | ".join(cells) + " |")
    md = "\n".join(lines) + "\n"

    out = Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    (out / "slot_report.md").write_text(md, encoding="utf-8")
    (out / "slot_report.json").write_text(
        json.dumps(dict(frame=str(frame), grid_model=args.grid_model, rows=rows),
                   ensure_ascii=False, indent=2), encoding="utf-8")
    print()
    print(md)
    print("wrote", out / "slot_report.md", "and slot_report.json")


if __name__ == "__main__":
    main()
