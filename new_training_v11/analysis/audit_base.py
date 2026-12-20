# -*- coding: utf-8 -*-
"""只读审计：离线链路基座 vs 训练目标 vs 曝光鲁棒性。

针对 v12 交付配方（tmp/grid_nz/final_v12_v2），在单帧 DSC09374 上回答三件事：
  1) 模型 POST 与目标 TGT 的亮度/裁切/彩度是否一致（离线自洽性）；
  2) 405 网格承担了多少 tone（逐 Y 节点 dY / 中性轴单调性 / 撞限节点数）；
  3) 曝光扫描：把输入线性乘 gain 后，POST 与 TGT 的偏差如何发散（"上机一过头就爆"）。

用法：
  python -B new_training_v11\\analysis\\audit_base.py [--slots 9,10,13,15] [--scale 8]
不写任何交付物，只在 stdout 打印。
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
ROOT = REPO / "new_training_v11"
for _p in (ROOT, ROOT / "B_fit", REPO / "tools", REPO / "tools" / "look"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import edit_truth as ET  # noqa: E402
import grid405 as G  # noqa: E402
from pipeline.replay import unpack_grid, _schema  # noqa: E402
from pipeline import metrics as MET  # noqa: E402
from pipeline.targets import CubeTarget, DcpTarget, LinearBase, RAW_WHITE, edit_display01  # noqa: E402
from look_layout import LAYOUTS  # noqa: E402

DIR = REPO / "tmp" / "grid_nz" / "final_v12_v2"
FRAME = ROOT / "vendor" / "recovered" / "shots" / "DSC09374.ARW"
CALIB = REPO / "tools" / "look" / "a7c_calibration.json"
LUMA = np.array([0.2126, 0.7152, 0.0722])
REF_T = json.loads(CALIB.read_text(encoding="utf-8"))["reference_t"]
_ROT = _schema()._rot_model


def recipe(lid):
    return json.loads((DIR / f"{lid}.json").read_text(encoding="utf-8"))


def layout_map():
    return {lid: (kind, path) for _slot, lid, _name, (kind, path) in LAYOUTS["snap-v12"]}


def build_target(kind, path, edit_base):
    base = LinearBase(RAW_WHITE)
    if kind == "cube":
        return CubeTarget(base, path, input_space="display", edit_base=edit_base)
    return DcpTarget(base, path, tone="color-only")


def lab_chroma(rgb01):
    a8 = G.to8(np.asarray(rgb01, np.float64))
    lab = G.srgb_to_lab(a8)
    return float(np.mean(np.hypot(lab[:, 1], lab[:, 2])))


def de00(a, b):
    la, lb = G.srgb_to_lab(G.to8(a)), G.srgb_to_lab(G.to8(b))
    return float(np.mean(MET.delta_e00_from_lab(la, lb)))


def stats(rgb):
    rgb = np.asarray(rgb, np.float64)
    lum = rgb @ LUMA
    return dict(
        Y=float(lum.mean()),
        p99=float(np.percentile(lum, 99)),
        clip=float((rgb.max(1) >= 0.995).mean() * 100),
        wht=float((rgb.min(1) >= 0.95).mean() * 100),
        C=lab_chroma(rgb),
    )


def grid_tone(grid):
    """逐 Y 层的 dY（网格单位，/256 后加到压缩 YCC 上）与中性轴、撞限统计。"""
    gy = grid[:, 0]
    per_y = [float(gy[y * 81:(y + 1) * 81].mean()) for y in range(5)]
    neutral = [int(grid[y * 81 + 40, 0]) for y in range(5)]
    neutral_c = [int(grid[y * 81 + 40, 1:].mean()) for y in range(5)]
    at_limit = int((np.abs(grid) >= 62).sum())
    at40 = int((np.abs(grid) >= 40).sum())
    return per_y, neutral, neutral_c, at_limit, at40


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--slots", default="9,10,13,15")
    ap.add_argument("--scale", type=int, default=8)
    ap.add_argument("--stride", type=int, default=7)
    ap.add_argument("--gains", default="0.70,0.85,1.00,1.15,1.30,1.60")
    args = ap.parse_args()

    argv = json.loads((DIR / "argv.json").read_text(encoding="utf-8"))
    print("=== 训练参数（argv.json，去掉 --arw 路径） ===")
    keep, skip = [], False
    for tok in argv[sorted(argv)[0]]:
        if tok == "--arw":
            skip = True
            continue
        if skip:
            skip = False
            continue
        keep.append(tok)
    print(" ".join(keep[2:]))

    lin_raw, look, _looks = ET.load(FRAME, "Standard", scale=args.scale)
    lin_raw = np.asarray(lin_raw, np.float64)
    s = max(1, int(args.stride) // 2)
    lin_raw = lin_raw[::s, ::s]
    lin_s = lin_raw.reshape(-1, 3)
    edit_s = edit_display01(lin_raw, look)
    print(f"\n帧 {FRAME.name} scale={args.scale}/{s} 像素={lin_s.shape[0]}")
    print("EDIT   " + " ".join(f"{k}={v:.4f}" for k, v in stats(edit_s).items()))

    lmap = layout_map()
    gains = [float(g) for g in args.gains.split(",")]

    print("\n=== 逐槽：基座 / 网格 tone / 曝光扫描 ===")
    for slot in args.slots.split(","):
        slot = int(slot)
        lid = next(l for s, l, _n, _v in LAYOUTS["snap-v12"] if s == slot)
        kind, path = lmap[lid]
        r = recipe(lid)
        mat = np.asarray(r["matrix"], np.int64)
        gam = np.asarray(r["gamma96"], np.int64)
        # recipe 的 coef24 存的是 base = coef8 - rot_model(reference_t)，参考态复原
        coef8 = np.asarray([int(b) + int(t) for b, t in
                            zip(r["coef24"][:8], _ROT(list(REF_T)))], np.int64)
        grid = unpack_grid(r["grid_1620"])

        fit = json.loads((DIR / f"{lid}.fit.json").read_text(encoding="utf-8"))
        ref_de00 = fit["metrics"]["all"]["post"]["de00_mean"]
        same = " (coef24 复原)"

        per_y, neutral, neutral_c, at_limit, at40 = grid_tone(grid)
        print(f"\n[{slot:02d}] {lid} ({kind})  coef8{same}: {coef8.tolist()}")
        print(f"  fit.json all.post de00_mean={ref_de00:.3f} 网格 dY 逐 Y 层(0/.25/.5/.75/1): "
              f"{[round(v, 1) for v in per_y]}")
        print(f"  中性轴 dY: {neutral}  中性轴 dC: {[round(v, 1) for v in neutral_c]}")
        print(f"  撞限 |v|>=62: {at_limit}  |v|>=40: {at40} / 1215")

        pre = ET.student_prefix(lin_s, mat, gam, coef8)
        post = G.apply_grid(pre, grid, "linear")
        tgt_obj = build_target(kind, path, edit_base=True)
        tgt = tgt_obj.render(lin_raw, look=look).reshape(-1, 3)
        d_mean = de00(post, tgt)
        print(f"  复算 post-vs-TGT de00_mean={d_mean:.3f}（与 fit.json 对齐=复现正确）")
        for name, arr in (("PRE(stage3)", pre), ("POST", post), ("TGT", tgt)):
            print(f"  {name:11s} " + " ".join(f"{k}={v:.4f}" for k, v in stats(arr).items()))

        print("  gain |  POST Y/clip/C      |  TGT Y/clip/C       |  dY   dclip  de00")
        for g in gains:
            lin_g = np.clip(lin_raw * g, 0.0, ET.FULL14)
            pre_g = ET.student_prefix(lin_g.reshape(-1, 3), mat, gam, coef8)
            post_g = G.apply_grid(pre_g, grid, "linear")
            tgt_g = tgt_obj.render(lin_g, look=look).reshape(-1, 3)
            sp, st = stats(post_g), stats(tgt_g)
            d00 = de00(post_g, tgt_g)
            print(f"  {g:4.2f} | {sp['Y']:.4f}/{sp['clip']:5.2f}/{sp['C']:.4f}"
                  f" | {st['Y']:.4f}/{st['clip']:5.2f}/{st['C']:.4f}"
                  f" | {sp['Y'] - st['Y']:+.4f} {sp['clip'] - st['clip']:+.2f} {d00:5.2f}")


if __name__ == "__main__":
    main()

