#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成饱和输入靶：1920x1080 sRGB 色块图 + chart_spec.json。

两行五列大色块：Cr 行（Cb=0）与 Cb 行（Cr=0），恒名义 luma Y=128（BT.601
full-range 码域），水平方向各 5 档色度偏移 Δ=0/16/32/48/64 码。四角 30x30
白色定位标记用于透视拟合 ROI。名义 RGB 只用于生成图案，实际相机域色度由
sel 0 基线帧逐块实测。

    python -B new_training_v11/analysis/make_sat_chart.py
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image

REPO = Path(__file__).resolve().parents[2]
DEFAULT_OUT = REPO / "tmp" / "grid_model_audit" / "sat_probe" / "target"

W, H = 1920, 1080
PATCH = 280
GAP_X = 50
GAP_Y = 80
COLS, ROWS = 5, 2
MARGIN_X = (W - (COLS * PATCH + (COLS - 1) * GAP_X)) // 2
MARGIN_Y = (H - (ROWS * PATCH + (ROWS - 1) * GAP_Y)) // 2
MARKER = 30
# 标记中心位于色块区外侧的包围盒四角
MARKER_XY = [
    (100, 170), (W - 130, 170),
    (100, H - 200), (W - 130, H - 200),
]
LEVELS = [0, 16, 32, 48, 64]
Y_NOMINAL = 128


def rgb_for(axis: str, delta: int) -> tuple[int, int, int]:
    """BT.601 full-range 码域：恒定 Y，只动 Cr 或 Cb。"""
    if axis == "Cr":
        cb, cr = 0.0, float(delta)
    else:
        cb, cr = float(delta), 0.0
    r = Y_NOMINAL + 1.402 * cr
    g = Y_NOMINAL - 0.344136 * cb - 0.714136 * cr
    b = Y_NOMINAL + 1.772 * cb
    return tuple(int(round(v)) for v in (r, g, b))


def build():
    img = np.zeros((H, W, 3), np.uint8)
    patches = []
    for row, axis in enumerate(("Cr", "Cb")):
        y0 = MARGIN_Y + row * (PATCH + GAP_Y)
        for col, delta in enumerate(LEVELS):
            x0 = MARGIN_X + col * (PATCH + GAP_X)
            x1, y1 = x0 + PATCH, y0 + PATCH
            rgb = rgb_for(axis, delta)
            img[y0:y1, x0:x1] = rgb
            patches.append(dict(
                id=f"{axis.lower()}{delta}",
                axis=axis,
                delta_code=delta,
                nominal_rgb=list(rgb),
                rect=[x0, y0, x1, y1],
            ))
    for (mx, my) in MARKER_XY:
        x0, y0 = mx - MARKER // 2, my - MARKER // 2
        img[y0:y0 + MARKER, x0:x0 + MARKER] = (255, 255, 255)
    return img, patches


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--out", default=str(DEFAULT_OUT))
    args = ap.parse_args()
    out = Path(args.out).resolve()
    if REPO not in out.parents:
        raise SystemExit(f"output must stay under {REPO}: {out}")
    out.mkdir(parents=True, exist_ok=True)

    img, patches = build()
    png = out / "sat_chart.png"
    Image.fromarray(img, "RGB").save(png)
    spec = dict(
        image=png.name, size=[W, H], patch_size=PATCH,
        patch_gap=[GAP_X, GAP_Y], nominal_luma=Y_NOMINAL,
        chroma_levels=LEVELS,
        markers=[list(p) for p in MARKER_XY], marker_size=MARKER,
        roi_fraction=0.5,
        patches=patches,
        note="名义 RGB 仅生成图案；相机域色度以 sel 0 基线实测为准",
    )
    (out / "chart_spec.json").write_text(
        json.dumps(spec, ensure_ascii=False, indent=1), encoding="utf-8")
    print(f"wrote {png}  {W}x{H}")
    for p in patches:
        print(f"  {p['id']:5s} rgb={tuple(p['nominal_rgb'])} rect={p['rect']}")
    print(f"markers={MARKER_XY}")


if __name__ == "__main__":
    main()
