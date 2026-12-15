# -*- coding: utf-8 -*-
"""扫描 v8 输入域系数：多帧下 dE76 最小点是否稳定在 0.513957/0.250015。

每帧随机取 20 万像素（目标 cube 是逐像素函数，可先下采样再渲染）。
"""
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
from pipeline.replay import unpack_grid  # noqa: E402
from pipeline.targets import make_target  # noqa: E402
from render_18_sheets import SCALE, WHITE  # noqa: E402

V8 = REPO / "looks" / "a7c_retrained18_v8_daylow.bin"
FRAMES = ["baseline/DSC09762.ARW", "tmp/shots/DSC09317.ARW",
          "tmp/shots/DSC09375.ARW", "baseline/iso100.arw"]
SCALES = [1.90, 1.95, 2.00, 2.05, 2.0557, 2.10, 2.15, 2.20]
N = 200000


def entry(path, look_id):
    data = path.read_bytes()
    cnt = struct.unpack_from("<I", data, 12)[0]
    for i in range(cnt):
        b = 20 + i * 2156
        if data[b:b + 32].split(b"\x00")[0].decode() == look_id:
            return dict(matrix_q10=list(struct.unpack_from("<9h", data, b + 112)),
                        coef8=list(struct.unpack_from("<8h", data, b + 132)),
                        gamma96=list(struct.unpack_from("<96I", data, b + 148)),
                        grid=unpack_grid(struct.unpack_from("<405I", data, b + 532)))
    raise KeyError(look_id)


def main():
    ex = entry(V8, "sony-fl2")
    cube = look_layout.SONY_CUBES / "sony-A7M5-Look-FL2.cube"
    print("scale    " + "  ".join(f"{Path(f).stem:>10s}" for f in FRAMES), flush=True)
    rows = {}
    for rel in FRAMES:
        path = REPO / rel
        if not path.exists():
            print("skip", rel)
            continue
        lin, _, _ = ET.load(path, "Standard", scale=SCALE)
        lin = np.asarray(lin, np.float64).reshape(-1, 3)
        rng = np.random.default_rng(1234)
        idx = rng.choice(len(lin), size=min(N, len(lin)), replace=False)
        cam = lin[idx]
        tgt = make_target(cube_path=cube, cube_input="prophoto",
                          white=WHITE).render(cam)
        l_t = G.srgb_to_lab(np.clip(tgt, 0.0, 1.0) * 255.0)
        for s in SCALES:
            pre = ET.student_prefix(cam * s, ex["matrix_q10"], ex["gamma96"],
                                    ex["coef8"])
            img = G.apply_grid(pre, np.asarray(ex["grid"], np.int64), "nonlinear")
            l = G.srgb_to_lab(np.clip(img, 0.0, 1.0) * 255.0)
            rows.setdefault(s, []).append(np.linalg.norm(l - l_t, axis=1).mean())
    for s in SCALES:
        vals = rows.get(s, [])
        print(f"{s:6.4f}  " + "  ".join(f"{v:10.3f}" for v in vals), flush=True)


if __name__ == "__main__":
    main()
