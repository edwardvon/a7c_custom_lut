# -*- coding: utf-8 -*-
"""对比 abpy 富士 8 槽：正确显示域喂法在不同白点锚点下的目标亮度。"""
from __future__ import annotations

import sys
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
IMPL = REPO / "new_training_v11"
ROOT = REPO
for p in (IMPL, IMPL / "B_fit", ROOT / "tools", ROOT / "tools" / "look"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import edit_truth as ET  # noqa: E402
import look_layout as LL  # noqa: E402
from pipeline.targets import CubeTarget, LinearBase, RAW_WHITE  # noqa: E402

LUMA = np.array([0.2126, 0.7152, 0.0722])
ANCHORS = {9: 0.36, 10: 0.38, 11: 0.40, 12: 0.38,
           13: 0.38, 14: 0.36, 15: 0.38, 16: 0.38}


def stats(rgb):
    y = np.asarray(rgb, np.float64).reshape(-1, 3) @ LUMA
    return (round(float(y.mean()), 3), round(float(np.percentile(y, 5)), 3),
            round(float(np.percentile(y, 50)), 3),
            round(float(np.percentile(y, 95)), 3))


def describe_abpy(line):
    name, ty, path = line[1], line[3][0], line[3][1]
    return name, path


def main():
    layout = {slot: (lid, src) for slot, lid, _, src in LL.LAYOUT_SRC18}
    # 只测 3 张训练帧 + 1 张 baseline
    names = ["DSC09374.ARW", "DSC09316.ARW", "DSC09288.ARW"]
    frames = []
    for n in names:
        hit = next((d / n for d in (IMPL / "vendor" / "recovered" / "shots",
                                   ROOT / "tmp" / "shots") if (d / n).exists()), None)
        if hit is not None:
            frames.append((n, hit))
    base = ROOT / "baseline" / "iso100.arw"
    if base.exists():
        frames.append(("iso100.arw", base))

    for label, white_mode in (("RAW_WHITE 0.25", "raw"), ("ANCHORS", "anchor")):
        print(f"\n=== 喂法: display sRGB -> cube（输出直接显示域）, white={label} ===")
        print("frame look          mean   p05    p50    p95")
        for n, path in frames:
            lin, look, _ = ET.load(str(path), "Standard", scale=4)
            ref = np.clip(np.asarray(look.render(lin), np.float64).reshape(-1, 3) / ET.FULL14, 0, 1)
            print(f"  {n:14s} Edit     {stats(ref)}")
            for slot in range(9, 17):
                lid, (kind, cpath) = layout[slot]
                white = RAW_WHITE if white_mode == "raw" else ANCHORS[slot]
                obj = CubeTarget(LinearBase(white), cpath, input_space="display",
                                 edit_base=False)
                out = obj.render(lin)
                print(f"  {n:14s} {lid:14s} {stats(out)}")


if __name__ == "__main__":
    main()
