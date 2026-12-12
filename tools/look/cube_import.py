#!/usr/bin/env python3
"""把任意直出用 sRGB 3D .cube 导入成 A7C 的 ZVLOOK01 滤镜包（仅用 405 网格叠加）。

思路：前三级取 A7C 原厂 Standard 参数（矩阵 + stock gamma + 中性色度，等于放行），
把 .cube 与“原样输出”的差全部交给第 4 级 5x9x9 YCbCr 残差网格。这样不依赖任何
分步反推，也不改相机前三级的行为。

注意：`pack` 打印的 ΔE76 是“网格对 cube 的自洽误差”，不是机内实测值；机内验收
仍需上机 A/B（仓库纪律：不以无报错/掉线作为成功证据）。
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(REPO / "new_training"))

from look_schema import format_zvelook, pack_bundle, validate_recipe  # noqa: E402
from pipeline.grid_perm import PERMUTATION as GRID_PERMUTATION  # noqa: E402

# A7C (ILCE-7C 2.02) 原厂 Standard：LinearMatrix 0x7800 与 MainGamma 96 点采样。
# 来源 baseline/DSC09762.ARW，经 new_training/edit_truth.sample_gamma96 读出。
A7C_STOCK_MATRIX = [1177, -211, 91, -54, 1267, -159, 72, -232, 1216]
A7C_STOCK_GAMMA96 = [
    15, 30, 47, 63, 80, 97, 113, 129, 144, 159, 174, 188, 201, 214, 226, 238,
    250, 262, 273, 284, 295, 307, 318, 329, 340, 350, 361, 372, 382, 393, 403, 412,
    430, 448, 463, 478, 492, 505, 518, 530, 542, 553, 565, 576, 587, 598, 609, 619,
    639, 657, 674, 690, 705, 720, 733, 745, 757, 768, 778, 788, 796, 805, 813, 821,
    835, 849, 863, 876, 887, 897, 905, 913, 920, 928, 934, 941, 946, 952, 956, 960,
    971, 981, 989, 996, 1002, 1008, 1015, 1022, 1022, 1022, 1022, 1022, 1022, 1022,
    1022, 1022,
]  # fmt: skip
NEUTRAL_COEF = [0, 0, 0, 0, 128, 128, 128, 128]

M_RGB2YCC = np.array([[0.299, 0.587, 0.114],
                      [-0.168736, -0.331264, 0.5],
                      [0.5, -0.418688, -0.081312]])
M_YCC2RGB = np.linalg.inv(M_RGB2YCC)
GRID_LIMIT = 63
GRID_MASK = 0x007F7F7F


# ---------------------------------------------------------------- .cube
class Cube:
    def __init__(self, path: Path):
        self.size, self.dmin, self.dmax, self.entries = _parse_cube(path.read_text(
            encoding="utf-8", errors="replace"))

    def __call__(self, rgb) -> np.ndarray:
        x = np.asarray(rgb, np.float64).reshape(-1, 3)
        f = np.clip((x - self.dmin) / np.maximum(self.dmax - self.dmin, 1e-9),
                    0.0, 1.0) * (self.size - 1)
        i0 = np.minimum(f.astype(int), self.size - 2)
        d = f - i0
        out = np.zeros((len(x), 3))
        for corner in range(8):
            dr, dg, db = corner & 1, (corner >> 1) & 1, (corner >> 2) & 1
            w = (d[:, 0] if dr else 1 - d[:, 0]) * \
                (d[:, 1] if dg else 1 - d[:, 1]) * \
                (d[:, 2] if db else 1 - d[:, 2])
            out += w[:, None] * self.entries[i0[:, 2] + db, i0[:, 1] + dg, i0[:, 0] + dr]
        return np.clip(out, 0.0, 1.0)


def _parse_cube(text: str):
    size, dmin, dmax = 0, [0.0, 0.0, 0.0], [1.0, 1.0, 1.0]
    entries = []
    for raw in text.splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        tok = line.split()
        head = tok[0].upper()
        if head == "LUT_1D_SIZE":
            raise ValueError("1D .cube 不支持，请导出 3D .cube")
        if head == "LUT_3D_SIZE":
            size = int(tok[1])
        elif head == "DOMAIN_MIN":
            dmin = [float(v) for v in tok[1:4]]
        elif head == "DOMAIN_MAX":
            dmax = [float(v) for v in tok[1:4]]
        elif len(tok) == 3:
            entries.append([float(v) for v in tok])
    if size < 2 or len(entries) != size ** 3:
        raise ValueError(f"cube 条目数 {len(entries)} != size^3")
    arr = np.asarray(entries, np.float64).reshape(size, size, size, 3)  # [b, g, r, 3]
    return size, np.asarray(dmin), np.asarray(dmax), arr


# ---------------------------------------------------------------- grid
def lattice_nodes() -> np.ndarray:
    """405 个网格节点在显示 RGB 上的落点（Y 5 档，Cb/Cr 9 档）。"""
    ycc = np.array([[yi / 4.0, -0.5 + 0.125 * j, -0.5 + 0.125 * k]
                    for yi in range(5) for j in range(9) for k in range(9)])
    return np.clip(ycc @ M_YCC2RGB.T, 0.0, 1.0)


def fit_grid(cube: Cube) -> np.ndarray:
    nodes = lattice_nodes()
    tgt = cube(nodes)
    d = (tgt @ M_RGB2YCC.T) - (nodes @ M_RGB2YCC.T)
    return np.clip(np.round(d * 256.0), -GRID_LIMIT, GRID_LIMIT).astype(int)


def apply_grid(rgb, grid) -> np.ndarray:
    x = np.asarray(rgb, np.float64).reshape(-1, 3)
    z = x @ M_RGB2YCC.T
    u = np.clip(z[:, 0], 0, 1) * 4
    v = np.clip(z[:, 1] + 0.5, 0, 1) * 8
    w = np.clip(z[:, 2] + 0.5, 0, 1) * 8
    i0 = np.minimum(u.astype(int), 3)
    j0 = np.minimum(v.astype(int), 7)
    k0 = np.minimum(w.astype(int), 7)
    du, dv, dw = u - i0, v - j0, w - k0
    g = np.asarray(grid, np.float64).reshape(5, 9, 9, 3)
    delta = np.zeros((len(x), 3))
    for c in range(8):
        di, dj, dk = c & 1, (c >> 1) & 1, (c >> 2) & 1
        wt = (du if di else 1 - du) * (dv if dj else 1 - dv) * (dw if dk else 1 - dw)
        delta += wt[:, None] * g[i0 + di, j0 + dj, k0 + dk]
    return np.clip((z + delta / 256.0) @ M_YCC2RGB.T, 0.0, 1.0)


def pack_grid(grid) -> list[int]:
    words = np.zeros(405, np.int64)
    tri = ((np.asarray(grid, np.int64)[:, 0] & 0x7F) << 16) \
        | ((np.asarray(grid, np.int64)[:, 1] & 0x7F) << 8) \
        | (np.asarray(grid, np.int64)[:, 2] & 0x7F)
    words[np.asarray(GRID_PERMUTATION)] = tri
    return [int(w) for w in words]


# ---------------------------------------------------------------- recipe
def build_recipe(cube: Cube, look_id: str, name: str) -> dict:
    grid = fit_grid(cube)
    return validate_recipe({
        "schema": "zve10-look/1",
        "id": look_id,
        "name": name,
        "revision": 1,
        "matrix": list(A7C_STOCK_MATRIX),
        "coef": list(NEUTRAL_COEF),
        "gamma96": list(A7C_STOCK_GAMMA96),
        "grid_enabled": True,
        "grid_1620": pack_grid(grid),
        "defaults": {"contrast": 0, "highlights": 0, "shadows": 0,
                     "fade": 0, "saturation": 0, "strength10": 10},
    })


def report(cube: Cube, grid, n: int = 9) -> dict:
    ax = np.linspace(0, 1, n)
    rgb = np.stack(np.meshgrid(ax, ax, ax, indexing="ij"), -1).reshape(-1, 3)
    pred, tgt = apply_grid(rgb, grid), cube(rgb)

    def lab(c):
        c = np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)
        m = np.array([[0.4124564, 0.3575761, 0.1804375],
                      [0.2126729, 0.7151522, 0.0721750],
                      [0.0193339, 0.1191920, 0.9503041]])
        xyz = c @ m.T / np.array([0.95047, 1.0, 1.08883])
        f = np.where(xyz > (6 / 29) ** 3, np.cbrt(xyz), xyz / (3 * (6 / 29) ** 2) + 4 / 29)
        return np.stack((116 * f[:, 1] - 16,
                         500 * (f[:, 0] - f[:, 1]),
                         200 * (f[:, 1] - f[:, 2])), 1)

    lp, lt = lab(pred), lab(tgt)
    d76 = np.linalg.norm(lp - lt, axis=1)
    cp, ct = np.hypot(lp[:, 1], lp[:, 2]), np.hypot(lt[:, 1], lt[:, 2])
    keep = ct > 10
    return dict(de76_mean=float(d76.mean()), de76_p95=float(np.percentile(d76, 95)),
                sat=float(cp[keep].mean() / ct[keep].mean()) if keep.any() else 1.0)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="把 sRGB 3D .cube 导入为 A7C 网格型滤镜")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p_pack = sub.add_parser("pack", help="多个 .cube -> 一个 ZVLOOK01 .bin")
    p_pack.add_argument("--output", "-o", type=Path, required=True)
    p_pack.add_argument("--quiet", action="store_true")
    p_pack.add_argument("inputs", nargs="+", help="path.cube[:显示名]")
    p_conv = sub.add_parser("convert", help="单个 .cube -> .zvelook")
    p_conv.add_argument("--input", "-i", type=Path, required=True)
    p_conv.add_argument("--output", "-o", type=Path, required=True)
    p_conv.add_argument("--id", default=None)
    p_conv.add_argument("--name", default=None)
    args = ap.parse_args(argv)

    if args.cmd == "convert":
        cube = Cube(args.input)
        rec = build_recipe(cube, args.id or args.input.stem[:31], args.name or args.input.stem[:31])
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(format_zvelook(rec), encoding="utf-8")
        st = report(cube, np.array(_unpack_grid(rec["grid_1620"])))
        print(f"{args.output}: dE76 mean={st['de76_mean']:.2f} p95={st['de76_p95']:.2f} "
              f"sat={st['sat']:.3f}")
        return 0

    recipes = []
    for spec in args.inputs:
        path_str, _, name = spec.rpartition(":")
        path = Path(path_str or spec)
        label = name.strip() or path.stem
        cube = Cube(path)
        rec = build_recipe(cube, path.stem[:31], label[:63])
        recipes.append(rec)
        if not args.quiet:
            st = report(cube, np.array(_unpack_grid(rec["grid_1620"])))
            print(f"{label:<24} dE76 mean={st['de76_mean']:5.2f} p95={st['de76_p95']:5.2f} "
                  f"sat={st['sat']:.3f}")
    blob = pack_bundle(recipes)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(blob)
    print(f"wrote {args.output} ({len(blob)} bytes, {len(recipes)} slots)")
    return 0


def _unpack_grid(words) -> np.ndarray:
    w = np.asarray(words, np.int64)[np.asarray(GRID_PERMUTATION)]
    vals = np.stack(((w >> 16) & 0x7F, (w >> 8) & 0x7F, w & 0x7F), 1)
    return np.where(vals & 0x40, vals - 0x80, vals)


if __name__ == "__main__":
    raise SystemExit(main())
