# -*- coding: utf-8 -*-
"""从 style_ai 两列图（REFERENCE TARGET | RENDERED）裁出右列渲染图，
供盲评：只给 AI 看渲染结果，不显示 target，判断该图像不像对应滤镜的风格。

输出：tmp/grid_nz/final_v17_v2/style_blind/v14|v17/<原文件名>
用法（cwd = a7c_custom_lut 仓库根）：python -B new_training_v11/B_fit/ops/crop_style_blind.py
"""
from pathlib import Path

from PIL import Image

REPO = Path(__file__).resolve().parents[3]
BASE = REPO / "tmp" / "grid_nz" / "final_v17_v2"
AI_DIR = BASE / "style_ai"
OUT = BASE / "style_blind"
PAD, HEAD, LAB = 10, 28, 20
CELL_W = 520


def main():
    n = 0
    for ver in ("v14", "v17"):
        src = AI_DIR / ver
        dst = OUT / ver
        dst.mkdir(parents=True, exist_ok=True)
        for p in sorted(src.glob("*.jpg")):
            im = Image.open(p)
            w, h = im.size
            panel_h = h - HEAD - LAB - 2 * PAD
            x0 = PAD + (CELL_W + PAD)  # 第二列起点
            box = (x0, HEAD + LAB, x0 + CELL_W, HEAD + LAB + panel_h)
            im.crop(box).save(dst / p.name, quality=92)
            n += 1
    print("cropped", n, "->", OUT)


if __name__ == "__main__":
    main()
