# -*- coding: utf-8 -*-
"""只读：从机内直出 JPG + 离线配方，倒推残差基座 B（P -> J）。

思路（见会话笔记）：
  - ARW 经与训练相同的 ET.load 得到 lin14；
  - 用配方（matrix/gamma96/coef8/grid）算出离线输出 P（display sRGB 0..1）；
    配方 json 里 coef24[:8] 存的是 base = coef8 - rot_model(reference_t)，
    这里按 tools/look/a7c_calibration.json 的 reference_t 复原；
  - LUT 关闭那张（shot #0）则用 Edit Standard 渲染（edit_display01）当作 P0；
  - 掩膜（raw 近饱和 / P、J 截断 / 高梯度边缘）后，拟合低自由度 B：
        Y'      = t(Y)           单调分段线性 tone（13 节点，PAVA 保序）
        Cb',Cr' = A(Y) @ [Cb, Cr, 1]   线性 + Y 交互（每通道 5 参数）
    在 display sRGB 的 Rec.709 YCbCr 域做，直观对应相机 YGamma/YCC 下游；
  - 报告 B 偏离恒等的形态（tone Δ、饱和度增益、色相旋转、中性偏色）与拟合前后 ΔE00，
    并用上下半图交叉验证 + 四象限残差检查空间漂移；
  - 另外把每张 JPG 在 12 个候选配方里做匹配自检，确认槽位映射与配方版本对得上。

用法：
  python -B new_training_v11\\analysis\\fit_base_from_jpeg.py            # v5 + v6 全部
  python -B new_training_v11\\analysis\\fit_base_from_jpeg.py --set v6
  python -B new_training_v11\\analysis\\fit_base_from_jpeg.py --shots 3 6 --no-map-check
不写相机/不改管线，只读 shots 与 recipe，结果打印并落到同目录 json。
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
from pipeline.targets import edit_display01  # noqa: E402
from PIL import Image  # noqa: E402

LUMA = np.array([0.2126, 0.7152, 0.0722])
CALIB = REPO / "tools" / "look" / "a7c_calibration.json"
REF_T = json.loads(CALIB.read_text(encoding="utf-8"))["reference_t"]
ROT = _schema()._rot_model
REF_ROT = np.asarray(ROT(list(REF_T)), np.int64)

# 文件夹内顺序（用户确认）：LUT off, FL2, FL3, 富士 9..16, 理光正/负
SHOT_ORDER = [
    "off",
    "sony-fl2",
    "sony-fl3",
    "fuji-cc",
    "fuji-nc",
    "fuji-nn",
    "fuji-astia",
    "fuji-velvia",
    "fuji-pnh",
    "fuji-pns",
    "fuji-provia",
    "ricoh-gr-pos",
    "ricoh-gr-neg",
]
LOOKS = SHOT_ORDER[1:]
SETS = {
    "v5": ("final_v5_v2", REPO / "tmp" / "shots" / "v5"),
    "v6": ("final_v6_v2", REPO / "tmp" / "shots" / "v6"),
}

# tone 节点（display 0..1）
KNOTS = np.array([0.0, 0.03, 0.07, 0.12, 0.20, 0.30, 0.42, 0.55, 0.68, 0.80, 0.90, 0.97, 1.0])


# --------------------------------------------------------------------------- 基础工具
def srgb_lab(rgb01: np.ndarray) -> np.ndarray:
    return G.srgb_to_lab(np.clip(np.asarray(rgb01, np.float64), 0.0, 1.0) * 255.0)


def de00(a: np.ndarray, b: np.ndarray) -> np.ndarray:
    return MET.delta_e00_from_lab(srgb_lab(a), srgb_lab(b))


def ycc(rgb: np.ndarray):
    rgb = np.asarray(rgb, np.float64)
    Y = rgb @ LUMA
    Cb = (rgb[:, 2] - Y) / 1.8556
    Cr = (rgb[:, 0] - Y) / 1.5748
    return Y, Cb, Cr


def from_ycc(Y: np.ndarray, Cb: np.ndarray, Cr: np.ndarray) -> np.ndarray:
    R = Y + 1.5748 * Cr
    B = Y + 1.8556 * Cb
    Gm = (Y - LUMA[0] * R - LUMA[2] * B) / LUMA[1]
    return np.clip(np.stack([R, Gm, B], 1), 0.0, 1.0)


def load_recipe(rdir: Path, lid: str):
    r = json.loads((rdir / f"{lid}.json").read_text(encoding="utf-8"))
    mat = np.asarray(r["matrix"], np.int64)
    gam = np.asarray(r["gamma96"], np.int64)
    coef8 = np.asarray(r["coef24"][:8], np.int64) + REF_ROT
    grid = unpack_grid(r["grid_1620"])
    return mat, gam, coef8, grid


def render_look(lin_s: np.ndarray, mat, gam, coef8, grid) -> np.ndarray:
    pre = ET.student_prefix(np.asarray(lin_s, np.float64), mat, gam, coef8)
    return G.apply_grid(pre, grid, "linear")


def list_pairs(folder: Path):
    stems = sorted(p.stem for p in folder.glob("*.ARW"))
    missing = [s for s in stems if not (folder / f"{s}.JPG").exists()]
    if missing:
        raise FileNotFoundError(f"{folder}: JPG missing for {missing}")
    return stems


def load_jpg(path: Path, size_wh) -> np.ndarray:
    im = Image.open(path).convert("RGB").resize(size_wh, Image.BOX)
    return np.asarray(im, np.float64) / 255.0


def exif_brief(path: Path) -> str:
    try:
        ex = Image.open(path).getexif()
        tags = {k: ex.get(k) for k in (271, 272, 33434, 33437, 34855, 40961, 41987)}
        ifd = ex.get_ifd(0x8769) if hasattr(ex, "get_ifd") else {}
        cs = tags.get(40961)
        return (f"Model={tags.get(272)} exp={tags.get(33434)} f={tags.get(33437)} "
                f"iso={tags.get(34855)} wb={ifd.get(41987, tags.get(41987))} "
                f"cs={cs}{'(sRGB)' if cs == 1 else ''}")
    except Exception as exc:  # noqa: BLE001
        return f"exif n/a: {type(exc).__name__}: {exc}"


# --------------------------------------------------------------------------- 掩膜与拟合
def build_mask(P: np.ndarray, J: np.ndarray, lin_s: np.ndarray, shape) -> np.ndarray:
    """有效像素：raw 未近饱和 / 阴影、P 与 J 未截断、非高梯度边缘。"""
    H, W = shape
    p_ok = (P.min(1) > 0.02) & (P.max(1) < 0.96)
    j_ok = (J.min(1) > 0.03) & (J.max(1) < 0.96)
    raw_ok = (lin_s.max(1) < 0.96 * ET.FULL14) & (lin_s.max(1) > 30.0)
    gray = (J @ LUMA).reshape(H, W)
    gy, gx = np.gradient(gray)
    grad = np.hypot(gx, gy).ravel()
    base = p_ok & j_ok & raw_ok
    if base.sum() < 100:
        return base
    thr = np.percentile(grad[base], 75)
    return base & (grad <= thr)


def weighted_pava(values: np.ndarray, weights: np.ndarray) -> np.ndarray:
    """带权保序回归（非降），返回与输入等长的拟合值。"""
    blocks = [[float(v), float(w), 1] for v, w in zip(values, weights)]
    i = 0
    while i < len(blocks) - 1:
        if blocks[i][0] <= blocks[i + 1][0]:
            i += 1
            continue
        v2, w2, c2 = blocks.pop(i + 1)
        v1, w1, c1 = blocks.pop(i)
        blocks.insert(i, [(v1 * w1 + v2 * w2) / (w1 + w2), w1 + w2, c1 + c2])
        i = max(0, i - 1)
    out = np.empty(len(values), dtype=np.float64)
    pos = 0
    for v, _w, cnt in blocks:
        out[pos:pos + cnt] = v
        pos += cnt
    return out


def fit_tone(Yp: np.ndarray, Yj: np.ndarray):
    """按 Yp 分箱取中位数 + 带权 PAVA，得到单调 tone 节点表。"""
    idx = np.clip(np.searchsorted(KNOTS, Yp, side="right") - 1, 0, len(KNOTS) - 2)
    centers, vals, wts = [], [], []
    for i in range(len(KNOTS) - 1):
        sel = idx == i
        n = int(sel.sum())
        if n < 40:
            continue
        centers.append(float(np.median(Yp[sel])))
        vals.append(float(np.median(Yj[sel])))
        wts.append(n)
    centers = np.asarray(centers)
    vals = weighted_pava(np.asarray(vals), np.asarray(wts, dtype=np.float64))
    return centers, vals


def tone_fn(Y: np.ndarray, centers: np.ndarray, vals: np.ndarray) -> np.ndarray:
    return np.interp(Y, centers, vals)


def fit_chroma(Yp, Cbp, Crp, Cbj, Crj):
    """特征 [Cb, Cr, 1, (Y-0.5)*Cb, (Y-0.5)*Cr] 线性回归 + 稳健剔除。"""
    dY = Yp - 0.5
    X = np.stack([Cbp, Crp, np.ones_like(Cbp), dY * Cbp, dY * Crp], 1)
    Y_t = np.stack([Cbj, Crj], 1)
    keep = np.ones(len(X), bool)
    coef = np.zeros((2, 5))
    for _ in range(3):
        A = X[keep]
        B = Y_t[keep]
        coef = np.linalg.lstsq(A, B, rcond=None)[0].T  # (2,5)
        res = np.linalg.norm(X @ coef.T - Y_t, axis=1)
        med = np.median(res[keep])
        mad = np.median(np.abs(res[keep] - med)) + 1e-9
        keep = res <= med + 4.0 * 1.4826 * mad
    return coef


def predict_B(P: np.ndarray, tcent, tval, ccoef) -> np.ndarray:
    Y, Cb, Cr = ycc(P)
    Yp = tone_fn(Y, tcent, tval)
    dY = Y - 0.5
    X = np.stack([Cb, Cr, np.ones_like(Cb), dY * Cb, dY * Cr], 1)
    CB = X @ ccoef.T
    return from_ycc(Yp, CB[:, 0], CB[:, 1])


def fit_B(P, J):
    Yp, Cbp, Crp = ycc(P)
    Yj, Cbj, Crj = ycc(J)
    tcent, tval = fit_tone(Yp, Yj)
    ccoef = fit_chroma(Yp, Cbp, Crp, Cbj, Crj)
    return tcent, tval, ccoef


def chroma_report(ccoef) -> dict:
    """在 Yp=0.5 处给出 2x2、饱和度增益、色相最大偏移、中性偏色。"""
    M2 = ccoef[:, :2]
    off = ccoef[:, 2]
    s = np.linalg.svd(M2, compute_uv=False)
    gains, hshifts = [], []
    for k in range(8):
        ang = 2 * np.pi * k / 8
        v = np.array([np.cos(ang), np.sin(ang)]) * 0.06
        w = M2 @ v
        gains.append(float(np.linalg.norm(w) / np.linalg.norm(v)))
        dh = np.degrees(np.arctan2(w[1], w[0]) - ang)
        dh = (dh + 180) % 360 - 180
        hshifts.append(dh)
    return dict(
        matrix=M2.tolist(),
        offset=off.tolist(),
        sv=[float(x) for x in s],
        gain_mean=float(np.mean(gains)),
        gain_min=float(np.min(gains)),
        gain_max=float(np.max(gains)),
        hue_max_deg=float(np.max(np.abs(hshifts))),
    )


def neutral_cast(P0, J0, tcent, tval, ccoef):
    """中性灰点（P 的 Lab a=b≈0 像素）：B 自身引入的偏色 + 拟合残差。"""
    lab = srgb_lab(P0)
    chroma = np.hypot(lab[:, 1], lab[:, 2])
    sel = chroma < np.percentile(chroma, 15)
    if sel.sum() < 100:
        return None
    Bp = predict_B(P0[sel], tcent, tval, ccoef)
    d_self = (srgb_lab(Bp) - lab[sel]).mean(0)
    d_res = (srgb_lab(J0[sel]) - srgb_lab(Bp)).mean(0)
    return dict(B_minus_P_Lab=[float(x) for x in d_self],
                J_minus_B_Lab=[float(x) for x in d_res])


# --------------------------------------------------------------------------- 映射自检
def map_check(lin_s, J, recipes, claimed, idx_pool):
    """在抽样的候选像素上逐配方算 P，返回 (claimed dE00, best lid, best dE00)。"""
    js = J[idx_pool]
    res = {}
    for lid in LOOKS:
        mat, gam, coef8, grid = recipes[lid]
        Pc = render_look(lin_s[idx_pool], mat, gam, coef8, grid)
        ok = (Pc.min(1) > 0.02) & (Pc.max(1) < 0.96)
        if ok.sum() < 200:
            continue
        res[lid] = float(np.mean(de00(Pc[ok], js[ok])))
    best = min(res, key=res.get)
    return res.get(claimed, float("nan")), best, res[best]


# --------------------------------------------------------------------------- 单对处理
def process_pair(arw: Path, jpg: Path, claimed: str, recipes, scale: int,
                 map_check_on: bool, rng):
    lin_raw, look, _ = ET.load(arw, "Standard", scale=scale)
    lin_raw = np.asarray(lin_raw, np.float64)
    H, W = lin_raw.shape[:2]
    lin_s = lin_raw.reshape(-1, 3)
    J2 = load_jpg(jpg, (W, H))
    J = J2.reshape(-1, 3)

    map_info = None
    if map_check_on and claimed != "off":
        pool_ok = ((lin_s.max(1) < 0.96 * ET.FULL14) & (lin_s.max(1) > 30.0)
                   & (J.min(1) > 0.03) & (J.max(1) < 0.96))
        pool = np.flatnonzero(pool_ok)
        if pool.size > 6000:
            pool = pool[rng.choice(pool.size, 6000, replace=False)]
        map_info = map_check(lin_s, J, recipes, claimed, pool)

    if claimed == "off":
        P = edit_display01(lin_raw, look).reshape(-1, 3)
    else:
        mat, gam, coef8, grid = recipes[claimed]
        P = render_look(lin_s, mat, gam, coef8, grid)

    mask = build_mask(P, J, lin_s, (H, W))
    n = int(mask.sum())
    if n < 2000:
        return dict(error=f"too few valid pixels ({n})")
    idx = np.flatnonzero(mask)
    if idx.size > 150000:
        idx = idx[rng.choice(idx.size, 150000, replace=False)]
    Pm, Jm = P[idx], J[idx]

    before = de00(Pm, Jm)
    tcent, tval, ccoef = fit_B(Pm, Jm)
    Bp = predict_B(Pm, tcent, tval, ccoef)
    after = de00(Bp, Jm)

    # tone 形态：仅在观测中心覆盖范围内报告 Δ（8-bit 码），范围外置 NaN，避免端点外推假值
    lo, hi = float(tcent[0]), float(tcent[-1])
    in_range = (KNOTS >= lo) & (KNOTS <= hi)
    tv = np.interp(KNOTS, tcent, tval)
    tone_delta8 = np.where(in_range, (tv - KNOTS) * 255.0, np.nan)
    # 跨半图交叉验证
    rows = idx // W
    top = rows < H // 2
    cv = None
    if top.sum() > 500 and (~top).sum() > 500:
        Ypt, Cbpt, Crpt = ycc(Pm[top])
        Yjt, Cbjt, Crjt = ycc(Jm[top])
        tc, tvv = fit_tone(Ypt, Yjt)
        cc = fit_chroma(Ypt, Cbpt, Crpt, Cbjt, Crjt)
        Bv = predict_B(Pm[~top], tc, tvv, cc)
        cv = dict(before=float(np.mean(de00(Pm[~top], Jm[~top]))),
                  after=float(np.mean(de00(Bv, Jm[~top]))))
    # 四象限残差（Lab 差 J - B(P)）
    quad = []
    for qy in (0, 1):
        for qx in (0, 1):
            sel = ((rows >= qy * H // 2) & (rows < (qy + 1) * H // 2)
                   & ((idx % W) >= qx * W // 2) & ((idx % W) < (qx + 1) * W // 2))
            if sel.sum() > 200:
                d = (srgb_lab(Jm[sel]) - srgb_lab(Bp[sel])).mean(0)
                quad.append([float(x) for x in d])
            else:
                quad.append(None)

    # 亮度/彩度偏差（B(P) vs P 的 global 统计）
    Yp, Cbp, Crp = ycc(Pm)
    Yj, Cbj, Crj = ycc(Jm)
    cb = chroma_report(ccoef)
    cb["neutral_cast"] = neutral_cast(Pm, Jm, tcent, tval, ccoef)

    return dict(
        stem=arw.stem, slot=claimed, n_valid=n,
        raw=dict(de00_mean=float(before.mean()), p95=float(np.percentile(before, 95)),
                 Y=float(np.mean(Yj - Yp)), C=float(np.mean(np.hypot(Cbj, Crj) - np.hypot(Cbp, Crp)))),
        after=dict(de00_mean=float(after.mean()), p95=float(np.percentile(after, 95))),
        cv=cv,
        tone=dict(knots=KNOTS.tolist(), delta8=[None if not np.isfinite(x) else float(x) for x in tone_delta8],
                  observed_range=[lo, hi],
                  y_mean_delta8=float(np.mean(Yj - Yp) * 255)),
        chroma=cb,
        quad_lab_resid=quad,
        map=map_info,
        exif=exif_brief(jpg),
    )


# --------------------------------------------------------------------------- 主流程
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--set", default="all", help="v5 / v6 / all")
    ap.add_argument("--scale", type=int, default=8)
    ap.add_argument("--shots", default="all",
                    help="all 或逗号分隔的 1..13 序号（1=off）")
    ap.add_argument("--no-map-check", action="store_true")
    ap.add_argument("--out", default=str(HERE / "fit_base_results.json"))
    args = ap.parse_args()

    rng = np.random.default_rng(0)
    sets = ["v5", "v6"] if args.set == "all" else [args.set]
    want = None if args.shots == "all" else {int(x) for x in args.shots.split(",")}
    all_out = {}
    for name in sets:
        rdir_name, folder = SETS[name]
        rdir = REPO / "tmp" / "grid_nz" / rdir_name
        recipes = {lid: load_recipe(rdir, lid) for lid in LOOKS}
        stems = list_pairs(folder)
        if len(stems) != len(SHOT_ORDER):
            print(f"[warn] {name}: {len(stems)} pairs != {len(SHOT_ORDER)} expected; 按顺序截断/报错")
        print(f"\n=== {name} ({rdir_name}) pairs={len(stems)} ===")
        print("exif sample: " + exif_brief(folder / f"{stems[0]}.JPG"))
        rows = []
        for i, stem in enumerate(stems):
            order = i + 1
            if want is not None and order not in want:
                continue
            claimed = SHOT_ORDER[i] if i < len(SHOT_ORDER) else f"extra-{order}"
            r = process_pair(folder / f"{stem}.ARW", folder / f"{stem}.JPG",
                             claimed, recipes, args.scale,
                             not args.no_map_check, rng)
            r["set"] = name
            r["order"] = order
            rows.append(r)
            if "error" in r:
                print(f"  [{order:02d}] {stem} {claimed}: ERROR {r['error']}")
                continue
            raw, af = r["raw"], r["after"]
            cb = r["chroma"]
            print(f"  [{order:02d}] {stem} {claimed:13s} n={r['n_valid']:6d} "
                  f"raw dE00={raw['de00_mean']:.2f}/p95={raw['p95']:.2f} "
                  f"-> fit dE00={af['de00_mean']:.2f}/p95={af['p95']:.2f} "
                  f"dY(8bit)={raw['Y']*255:+.1f} dC={raw['C']:+.4f} "
                  f"gain={cb['gain_mean']:.3f} hue={cb['hue_max_deg']:+.1f}deg")
            if r["cv"]:
                c = r["cv"]
                td = [None if x is None else round(x, 1) for x in r["tone"]["delta8"]]
                print(f"        cv(bottom): {c['before']:.2f} -> {c['after']:.2f}  "
                      f"tone_d8={td}")
            if r["map"]:
                cl, best, bv = r["map"]
                flag = "" if best == claimed else f"  <-- MISMATCH best={best} ({bv:.2f})"
                print(f"        map: claimed={cl:.2f} best={best}:{bv:.2f}{flag}")
        all_out[name] = rows

    Path(args.out).write_text(json.dumps(all_out, ensure_ascii=False, indent=1), encoding="utf-8")
    print(f"\nwrote {args.out}")


if __name__ == "__main__":
    main()
