# -*- coding: utf-8 -*-
"""彩度域对比：同一真实帧上逐槽比较 源 / V3.2 / v4 / ZV-E10 上游管线 的 Y、C。

判定基准（用户机内观感）：正确彩度落在 V3.2 与 v4 之间。
并列输出四种 cube 输入域的目标 Y/C，找出能把 cube 槽压回带内的口径。

列：
  SRC    Edit Standard 渲染（同帧源，所有列的共同输入）
  V3.2   V3.2 配方前向（机内观感：发灰）
  v4     v4 当前配方前向（机内观感：过饱和）
  TGTv4  v4 当前目标（cube_pp=prophoto g1.8 / cube=display）
  ZV     ZV-E10 上游管线（base=invert_st_to_base_linear，本地重训配方 zv18）
"""
from __future__ import annotations

import json
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
LEGACY = REPO / "tmp" / "zv_vs_a7c"
sys.path.insert(0, str(HERE))

import compare as CMP  # noqa: E402
from pipeline.dcp import PROPHOTO_TO_SRGB, SRGB_TO_PROPHOTO, srgb_decode, srgb_encode  # noqa: E402
from pipeline.targets import apply_cube, edit_display01, load_cube  # noqa: E402

PA = CMP.PA
PZ = CMP.PZ
F = CMP.F
ET = CMP.ET
LUMA = np.array([0.2126, 0.7152, 0.0722])
SHOTS = Path("i:/DCIM/10261214")
FRAME = SHOTS / "DSC00063.ARW"
NEW = REPO / "tmp" / "grid_nz" / "final_v4_v2mix"
ZV18 = LEGACY / "zv18"


def app(rgb, mask):
    px = np.asarray(rgb).reshape(-1, 3)[mask]
    return float((px @ LUMA).mean()), float((px.max(1) - px.min(1)).mean())


def old_recipes():
    import struct
    from pipeline import replay as RP
    data = CMP.Path(CMP.REPO / "looks" / "a7c_retrained18_newV3.2-gr4-v2-1213-8c915a62.bin").read_bytes()
    _m, _v, count, stride = struct.unpack_from("<8sIII", data, 0)
    out = {}
    for i in range(count):
        dec = RP.decode_entry(data[20 + i * stride: 20 + (i + 1) * stride])
        out[dec["id"]] = dict(matrix=dec["matrix"], gamma96=dec["gamma96"],
                              grid_enabled=True,
                              grid_1620=[int(w) for w in RP.pack_grid(np.asarray(dec["grid"]))],
                              coef=dec["coef"])
    return out


def cube_domains(path, src):
    """四种输入域解释同一张显示域源图，返回各域的输出显示值。"""
    size, dmin, dmax, table = load_cube(path)
    disp = np.clip(src, 0.0, 1.0)
    lin = np.clip(srgb_decode(disp), 0.0, 1.0)
    pp = np.clip(lin @ SRGB_TO_PROPHOTO.T, 0.0, 1.0)
    out = {}
    out["display"] = np.clip(apply_cube(disp, size, dmin, dmax, table), 0.0, 1.0)
    out["linear"] = srgb_encode(np.clip(apply_cube(lin, size, dmin, dmax, table), 0.0, 1.0))
    coded = pp ** (1.0 / 1.8)
    back = np.clip(apply_cube(coded, size, dmin, dmax, table), 0.0, None) ** 1.8
    out["pp_g18"] = srgb_encode(np.clip(back @ PROPHOTO_TO_SRGB.T, 0.0, 1.0))
    back2 = np.clip(apply_cube(pp, size, dmin, dmax, table), 0.0, 1.0)
    out["pp_lin"] = srgb_encode(np.clip(back2 @ PROPHOTO_TO_SRGB.T, 0.0, 1.0))
    return out


def main() -> None:
    lin, look, _ = ET.load(FRAME, "Standard", scale=4)
    lin = np.asarray(lin, np.float64)
    flat = (lin / ET.FULL14).reshape(-1, 3)
    src = np.clip(edit_display01(lin, look).reshape(-1, 3), 0.0, 1.0)
    base_zv = np.clip(F.invert_st_to_base_linear(
        src, PZ.load_reference_calibration()["st_seed_matrix_q10"], PZ.DEFAULT_GAMMA_AXIS),
        0.0, None)
    mask = flat.max(axis=1) > 0.01
    sy, sc = app(src, mask)
    print(f"frame {FRAME.name}  src(Edit Std) Y {sy:.3f}  C {sc:.3f}  px {int(mask.sum())}",
          flush=True)

    old = old_recipes()
    zv_local = {}
    for lid, _n, _z, _s in CMP.LOOKS:
        p = ZV18 / f"{lid}.zvelook"
        if p.exists():
            zv_local[lid] = json.loads(p.read_text(encoding="utf-8-sig"))

    hdr = (f"{'look':<14s}{'kind':<7s}{'srcY':>6s}{'srcC':>6s}"
           f"{'v32Y':>7s}{'v32C':>6s}{'v4Y':>7s}{'v4C':>6s}"
           f"{'zvY':>7s}{'zvC':>6s}{'tgtY':>7s}{'tgtC':>6s}   band  dom-hits")
    print(hdr, flush=True)
    print("-" * len(hdr), flush=True)

    summary = {}
    for lid, name, _zv_id, (kind, path) in CMP.LOOKS:
        p4 = NEW / f"{lid}.json"
        if not p4.exists():
            continue
        rec4 = json.loads(p4.read_text(encoding="utf-8"))
        fp = NEW / f"{lid}.fit.json"
        fit = json.loads(fp.read_text(encoding="utf-8")) if fp.exists() else {}
        gm = fit.get("grid_model") or rec4.get("grid_model", "nonlinear")
        v4 = np.clip(PA.forward_recipe(flat, rec4, grid_model=gm), 0.0, 1.0)
        v32 = np.clip(PA.forward_recipe(flat, old.get(lid), grid_model=gm), 0.0, 1.0) \
            if old.get(lid) else None
        zv = None
        if lid in zv_local:
            zv = np.clip(PZ.forward_recipe(base_zv, zv_local[lid], grid_model="nonlinear"),
                         0.0, 1.0)
        tgt = np.clip(CMP.target_a7c(kind, path, fit, lin, look).reshape(-1, 3), 0.0, 1.0)

        vy, vc = app(v4, mask)
        y32, c32 = app(v32, mask) if v32 is not None else (float("nan"), float("nan"))
        zy, zc = app(zv, mask) if zv is not None else (float("nan"), float("nan"))
        ty, tc = app(tgt, mask)
        lo, hi = min(c32, vc), max(c32, vc)

        doms = {}
        if kind != "dcp":
            for dn, dv in cube_domains(path, src).items():
                dy, dc = app(dv, mask)
                doms[dn] = (dy, dc, lo <= dc <= hi)
        hits = ",".join(d for d, (_y, _c, h) in doms.items() if h) or "-"
        print(f"{lid:<14s}{kind:<7s}{sy:6.3f}{sc:6.3f}"
              f"{y32:7.3f}{c32:6.3f}{vy:7.3f}{vc:6.3f}{zy:7.3f}{zc:6.3f}"
              f"{ty:7.3f}{tc:6.3f}  [{c32:.3f},{vc:.3f}]  {hits}", flush=True)
        if doms:
            print(f"{'':<21s}" + "  ".join(
                f"{dn} Y{dy:.3f} C{dc:.3f}{'*' if h else ' '}"
                for dn, (dy, dc, h) in doms.items()), flush=True)
        summary[lid] = {"kind": kind, "src": [sy, sc], "v32": [y32, c32], "v4": [vy, vc],
                        "zv": [zy, zc], "tgt": [ty, tc],
                        "domains": {d: [y, c] for d, (y, c, _h) in doms.items()}}

    # 汇总：各域在 cube 槽上的彩度中位比（相对源）
    cubes = [v for v in summary.values() if v["kind"] != "dcp" and v["domains"]]
    if cubes:
        print(f"\ncube 槽 {len(cubes)} 个，彩度/源 中位比：", flush=True)
        for dn in ("display", "linear", "pp_g18", "pp_lin"):
            r = np.median([v["domains"][dn][1] / v["src"][1] for v in cubes])
            print(f"  {dn:<8s} x{r:.2f}", flush=True)
        for key in ("v32", "v4", "zv"):
            r = np.median([v[key][1] / v["src"][1] for v in cubes])
            print(f"  {key:<8s} x{r:.2f}", flush=True)
    (LEGACY / "out_tail" / "chroma_domain.json").write_text(
        json.dumps(summary, indent=1) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
