# -*- coding: utf-8 -*-
"""核对 abpy cube 的输入/输出色彩空间口径（只读诊断，不写任何设备/产物）。

思路：同一仓库里 abpy 同时给出 Provia DCP XML 与 Provia cube，并声称两者渲染一致。
用 XML 的 ToneCurve（线性光 -> 线性光 S 曲线）推出 cube 的输入/输出编码假设：

  H_dcp   : DCP 显示值 = srgb_encode(curve(L))            （curve 输出再做 sRGB 编码）
  H_disp  : cube 显示值 = cube(srgb_encode(L))            （输入是显示编码，输出直接是显示值）
  H_lin   : cube 显示值 = srgb_encode(cube(L))            （v15 当前：输入线性，输出线性再编码）

若 H_disp 与 H_dcp 在灰轴上几乎重合，则 abpy cube 期望的是“线性对比（无 S 曲线）的
显示编码图”，即 README 的 linear contrast 指色调曲线线性，而不是 gamma=1 线性光。
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]
IMPL = REPO / "new_training_v11"
ROOT = IMPL.parent
for p in (IMPL, IMPL / "B_fit", ROOT / "tools", ROOT / "tools" / "look"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import edit_truth as ET  # noqa: E402
from pipeline.dcp import srgb_decode, srgb_encode  # noqa: E402
from pipeline.targets import (CubeTarget, LinearBase, RAW_WHITE,  # noqa: E402
                              apply_cube, load_cube)

LUMA = np.array([0.2126, 0.7152, 0.0722])


def parse_curve(xml_path: Path):
    t = xml_path.read_text(encoding="utf-8", errors="replace")
    i = t.find("<ToneCurve")
    j = t.find("</ToneCurve>")
    sec = t[i:j]
    xs, ys = [], []
    for m in re.finditer(r'h="([^"]+)"\s+v="([^"]+)"', sec):
        xs.append(float(m.group(1)))
        ys.append(float(m.group(2)))
    return np.asarray(xs), np.asarray(ys)


def cube_gray(path: Path, xs: np.ndarray) -> np.ndarray:
    size, dmin, dmax, table = load_cube(path)
    pts = np.repeat(xs[:, None], 3, axis=1)
    out = apply_cube(pts, size, dmin, dmax, table)
    return out.mean(axis=1)


def stats(rgb: np.ndarray) -> dict:
    y = np.asarray(rgb, np.float64).reshape(-1, 3) @ LUMA
    return dict(mean=round(float(y.mean()), 3), p05=round(float(np.percentile(y, 5)), 3),
                p50=round(float(np.percentile(y, 50)), 3),
                p95=round(float(np.percentile(y, 95)), 3),
                p99=round(float(np.percentile(y, 99)), 3),
                clip=round(float((y >= 0.98).mean()), 3),
                floor=round(float((y <= 0.01).mean()), 3))


def main():
    xml = REPO / "tmp" / "abpy_ref" / "provia.xml"
    cube = REPO / "tools" / "looks-src-18" / "16-fuji-provia.cube"
    cx, cy = parse_curve(xml)
    # 在线性域上密集取样，比较两种口径
    L = np.linspace(0.0, 1.0, 401)
    curve_L = np.interp(np.clip(L, cx[0], cx[-1]), cx, cy)
    dcp = srgb_encode(curve_L)

    h_disp = cube_gray(cube, srgb_encode(L))
    h_lin = srgb_encode(cube_gray(cube, L))
    h_disp_direct = cube_gray(cube, srgb_encode(L))

    # 也有一种可能：cube 输入线性、输出显示（不再编码）
    h_lin_direct = cube_gray(cube, L)

    def diff(a, b):
        return float(np.max(np.abs(a - b))), float(np.sqrt(np.mean((a - b) ** 2)))

    print(f"grid points: {len(L)}  xml curve pts: {len(cx)}")
    print("max|rms| diff vs DCP curve display srgb_encode(curve(L)):")
    print("  H_disp  cube(srgb_encode(L))      :", diff(h_disp, dcp))
    print("  H_lin   srgb_encode(cube(L))      :", diff(h_lin, dcp))
    print("  H_lin_d cube(L)                   :", diff(h_lin_direct, dcp))
    print("\nselected points: L | dcp | H_disp | H_lin")
    for lv in (0.01, 0.02, 0.05, 0.10, 0.18, 0.25, 0.40, 0.50, 0.70, 0.90):
        k = int(round(lv * 400))
        print(f"  L={lv:.2f}  dcp={dcp[k]:.3f}  disp={h_disp[k]:.3f}  lin={h_lin[k]:.3f}")

    # 真实帧对比各喂法
    arw = IMPL / "vendor" / "recovered" / "shots" / "DSC09374.ARW"
    if not arw.exists():
        arw = ROOT / "tmp" / "shots" / "DSC09374.ARW"
    lin, look, _ = ET.load(str(arw), "Standard", scale=4)
    ref = np.clip(np.asarray(look.render(lin), np.float64).reshape(-1, 3) / ET.FULL14, 0, 1)
    print(f"\nARW {arw.name}")
    print("  Edit Standard          :", stats(ref))
    for name, path in [("provia", cube),
                       ("cc", REPO / "tools" / "looks-src-18" / "09-fuji-cc.cube"),
                       ("velvia", REPO / "tools" / "looks-src-18" / "13-fuji-velvia.cube")]:
        t_cur = CubeTarget(LinearBase(RAW_WHITE), path, input_space="linear",
                           edit_base=False)
        t_disp = CubeTarget(LinearBase(RAW_WHITE), path, input_space="display",
                            edit_base=False)
        t_v11 = CubeTarget(LinearBase(RAW_WHITE), path, input_space="display",
                           edit_base=True)
        print(f"  [{name}] v15 linear->cube->encode :", stats(t_cur.render(lin)))
        print(f"  [{name}] disp  encode->cube       :", stats(t_disp.render(lin)))
        print(f"  [{name}] v11   Edit->cube         :", stats(t_v11.render(lin, look=look)))


if __name__ == "__main__":
    main()
