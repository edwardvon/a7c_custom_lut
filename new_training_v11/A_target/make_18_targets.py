# -*- coding: utf-8 -*-
"""为默认 18 槽逐槽渲染 A 线 target（路线 2：Edit 基底 + DCP color-only）。

槽位表来自 ``look_layout.LAYOUT``：
  cube_pp（1-8，Sony A7M5 Look）  相机线性 -> ProPhoto gamma1.8 码值上应用 LUT
  cube   （9-16，Fuji 配方）      display sRGB 码值上应用 LUT
  dcp    （17-18，Ricoh GR）      Edit render -> 线性 ProPhoto -> DCP look -> sRGB
                                  （dcp_base=edit、tone=color-only，路线 2 默认）

输出 ``<out>/<ARW 文件名>/slotNN_<name>.png`` 与 ``targets.json``（含各槽 describe()）。
只读 ARW/DCP/cube，不写设备。

    python new_training/A_target/make_18_targets.py
    python new_training/A_target/make_18_targets.py --slots 17,18 --scale 1
"""
import argparse
import json
import sys
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
REPO = ROOT.parent
for _p in (HERE, ROOT, REPO / "tools", REPO / "tools" / "look"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import edit_truth as ET  # noqa: E402
import look_layout  # noqa: E402
from pipeline.targets import make_target  # noqa: E402

WHITE = 0.250015


def build_target(kind, path, dcp_tone):
    if kind == "dcp":
        return make_target(dcp_path=path, dcp_tone=dcp_tone, white=WHITE)
    if kind == "cube_pp":
        return make_target(cube_path=path, cube_input="prophoto", white=WHITE)
    if kind == "cube":
        return make_target(cube_path=path, cube_input="display", white=WHITE)
    raise ValueError(kind)


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--arw", nargs="+", default=[str(REPO / "tmp" / "shots" / "DSC09375.ARW")])
    ap.add_argument("--out", default=str(REPO / "tmp" / "target18"))
    ap.add_argument("--slots", default="", help="逗号分隔 1..18，默认全部")
    ap.add_argument("--style", default="Standard")
    ap.add_argument("--scale", type=int, default=2, help="前级降采样倍数（1 = 全分辨率）")
    ap.add_argument("--dcp-tone", choices=("full", "color-only"), default="color-only")
    args = ap.parse_args()

    out = Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    wanted = {int(x) for x in args.slots.split(",") if x.strip()}

    for arw in map(Path, args.arw):
        lin, look, _ = ET.load(arw, args.style, scale=args.scale)
        lin = np.asarray(lin, np.float64)
        shape = lin.shape
        sub = out / arw.stem
        sub.mkdir(parents=True, exist_ok=True)
        print(f"{arw.name}  {shape[1]}x{shape[0]}  scale={args.scale}", flush=True)
        rows = []
        for slot, lid, name, (kind, path) in look_layout.LAYOUT:
            if wanted and slot not in wanted:
                continue
            tgt = build_target(kind, path, args.dcp_tone)
            img = tgt.render(lin, look=(look if tgt.edit_base else None))
            u8 = np.uint8(np.clip(img, 0.0, 1.0).reshape(shape) * 255.0 + 0.5)
            dst = sub / f"slot{slot:02d}_{name}.png"
            Image.fromarray(u8).save(dst)
            rows.append(dict(slot=slot, id=lid, name=name, kind=kind,
                             file=str(dst.relative_to(out)), target=tgt.describe()))
            print(f"  {slot:02d} {name:<14} {kind:<7} -> {dst.name}", flush=True)
        manifest = dict(arw=str(arw.resolve()), style=args.style, scale=args.scale,
                        white=WHITE, slots=rows)
        (sub / "targets.json").write_text(
            json.dumps(manifest, ensure_ascii=False, indent=2), encoding="utf-8")
        print(f"  wrote {sub / 'targets.json'}  ({len(rows)} slots)", flush=True)


if __name__ == "__main__":
    main()
