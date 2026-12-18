"""训练前段元数据门禁与分组（只读，不改 ARW/相机）。

在拟合与评测前读取 ARW 元数据，校验“稳定前段”契约：
  - 必需标签存在：0x7310 黑电平、0x7311 scale、0x7313 WB levels、0x7770 风格；
  - 数据集内黑电平/scale/k 一致，且单帧 RGGB 黑电平均匀；
  - 相机直写（没有 Edit develop settings），WB 走 as-shot（mode=1）；
  - 训练帧 Creative Look 滑块 C/S 必须为 0，否则 ARW 内 look 表会被机内改写；
  - holdout 允许非零 C/S，但按“C/S × 镜头”分组记录，供分层评测。

传感器温度在 ARW 静态元数据中不可读，统一记为 None。
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]          # new_training_v11
REPO = ROOT.parent                                  # a7c_custom_lut
for _p in (ROOT, REPO):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

# edit_truth 会选好桥目录并把 sonylook 加进 sys.path，与训练/教师渲染保持同一套桥。
import edit_truth as _ET  # noqa: E402,F401
import arw_looks as AL  # noqa: E402
import develop_settings as DS  # noqa: E402
import sony_frontend as F  # noqa: E402


def _ints(s) -> list[int]:
    return [int(v) for v in str(s).split()]


def _as_int(v, default=0) -> int:
    if isinstance(v, (list, tuple)):
        v = v[0] if v else default
    try:
        return int(v)
    except (TypeError, ValueError):
        return default


def _light_group(cct) -> str:
    """色温暖光 / 中间 / 日光三档（与审计脚本保持一致）。"""
    if cct is None:
        return "unknown"
    if cct < 4000:
        return "warm"
    if cct < 7000:
        return "mid"
    return "daylight"


def _lens_slug(model) -> str:
    s = str(model or "unknown").lower()
    for old, new in (("mm", ""), (" ", "_"), ("-", "_"), (".", "_")):
        s = s.replace(old, new)
    return s.strip("_")


def read_frame_meta(path) -> dict:
    """只读一帧 ARW 的前段元数据（不解码像素）。"""
    p = Path(path)
    tags = AL.main_tags(str(p))
    st = DS.read_settings(str(p))
    eff = DS.effective_settings(str(p))

    missing = [k for k in ("0x7310", "0x7311", "0x7313", "0x7770") if k not in tags]
    black = _ints(tags["0x7310"]) if "0x7310" in tags else []
    levels = _ints(tags["0x7313"]) if "0x7313" in tags else []
    scale = int(tags["0x7311"]) if "0x7311" in tags else None
    k = int(tags.get("0x7809", 256))
    style = str(tags.get("0x7770", "Standard")).strip()

    wb_mode = int(st.get(DS.WB_MODE, 1))
    temperature = st.get(DS.WB_TEMPERATURE, 6000)
    tint = _as_int(st.get(DS.WB_TINT, 0))
    exposure = _as_int(st.get(DS.EXPOSURE, 0))
    rb_factor = _as_int(st.get(DS.RB_FACTOR, 0))

    gains = None
    if levels and wb_mode != 3:
        try:
            temp_table = F.wb_temperature_table(tags)
            presets = F.wb_presets(tags)
            gains = [float(x) for x in F.wb_gains(
                levels, k, tint, exposure, mode=wb_mode, temperature=temperature,
                temp_table=temp_table, presets=presets, rb_factor=rb_factor)]
        except Exception:
            gains = None
    cct = None
    if levels:
        try:
            cct = float(F._cct_from_red(levels[0], F.wb_temperature_table(tags)))
        except Exception:
            cct = None

    try:
        look_set = AL.look_settings(str(p))
    except Exception:
        look_set = {}

    iso = None
    lens_model = None
    white_level = None
    try:
        import rawpy
        with rawpy.imread(str(p)) as r:
            o = r.other
            iso = getattr(o, "iso_speed", None)
            ln = r.lens
            lens_model = getattr(ln, "model", None)
            wl = getattr(r, "white_level", None)
            white_level = int(wl) if wl is not None else None
    except Exception:
        pass

    return dict(
        file=p.name, path=str(p), iso=int(iso) if iso is not None else None,
        cct=cct, style=style, black=black, scale=scale, k=k, wb_mode=wb_mode,
        wb_gains_rggb=gains, saved_dev=bool(st),
        contrast=int(look_set.get("contrast", 0)),
        saturation=int(look_set.get("saturation", 0)),
        lens=lens_model, white_level=white_level,
        dist=_as_int(eff.get(DS.DISTORTION, 0)),
        ca=_as_int(eff.get(DS.CA_CORRECTION, 0)),
        missing=missing,
        temperature_c=None,
    )


def _counts(values) -> dict:
    out = {}
    for v in values:
        out[v] = out.get(v, 0) + 1
    return out


def evaluate_frames(metas, split="train", style="Standard") -> dict:
    """对一组已读取的帧元数据做契约校验并生成分组标签。"""
    errors, warnings = [], []
    frames = []
    for m in metas:
        name = m.get("file", "?")
        if m.get("missing"):
            errors.append(f"{name}: 缺少必需元数据标签 {m['missing']}")
        if m.get("style") != style:
            errors.append(f"{name}: 风格 0x7770={m.get('style')!r}，期望 {style!r}")
        if m.get("saved_dev"):
            errors.append(f"{name}: 含 Edit develop settings（前端会改读 Edit 的 WB 参数）")
        black = list(m.get("black") or [])
        if len(black) != 4:
            errors.append(f"{name}: 0x7310 黑电平不是 4 通道 RGGB: {black}")
        elif len(set(black)) != 1:
            errors.append(f"{name}: 0x7310 黑电平 RGGB 不均匀: {black}")
        c, s = int(m.get("contrast") or 0), int(m.get("saturation") or 0)
        if split == "train" and (c or s):
            errors.append(f"{name}: 训练帧 Creative Look 滑块非零 C={c} S={s}"
                          "（机内滑块会改写 ARW 里的 look 表）")
        light = _light_group(m.get("cct"))
        lens_slug = _lens_slug(m.get("lens"))
        if split == "train":
            group = f"iso{int(m.get('iso') or 0)}_{light}"
        else:
            group = f"c{c}_s{s}_{lens_slug}"
        frames.append(dict(
            file=name, iso=m.get("iso"), cct=m.get("cct"), light=light,
            lens=m.get("lens"), lens_slug=lens_slug, look_cs=f"c{c}_s{s}",
            contrast=c, saturation=s, dist=m.get("dist"), ca=m.get("ca"),
            black=black, scale=m.get("scale"), k=m.get("k"), style=m.get("style"),
            wb_mode=m.get("wb_mode"), wb_gains_rggb=m.get("wb_gains_rggb"),
            saved_dev=bool(m.get("saved_dev")), white_level=m.get("white_level"),
            temperature_c=None, analysis_group=group))

    if frames:
        blacks = {tuple(f["black"]) for f in frames if len(f["black"]) == 4}
        if len(blacks) > 1:
            errors.append(f"帧间黑电平不一致: {sorted(blacks)}")
        scales = {f["scale"] for f in frames}
        if scales != {256}:
            errors.append(f"0x7311 scale 不为 256: {sorted(x for x in scales if x is not None)}")
        ks = {f["k"] for f in frames}
        if ks != {256}:
            errors.append(f"0x7809 k 不为 256: {sorted(ks)}")

        whites = {f["white_level"] for f in frames if f["white_level"] is not None}
        if len(whites) > 1:
            warnings.append(f"白电平存在多值 {sorted(whites)}（前端缩放不依赖该字段，可忽略）")

        dist = _counts(f["dist"] for f in frames)
        ca = _counts(f["ca"] for f in frames)
        if len(dist) > 1 or len(ca) > 1:
            warnings.append(f"帧间 dist/CA 开关不一致 DIST={dist} CA={ca}"
                            "（当前 lens=False 已屏蔽，开启镜头校正前需分组）")

        cs_counts = _counts(f["look_cs"] for f in frames)
        nonzero = {k: v for k, v in cs_counts.items() if k != "c0_s0"}
        if split == "holdout" and nonzero:
            warnings.append(f"holdout 存在非零 Creative Look 滑块 {nonzero}，"
                            "look 表与训练基线不同，已按 analysis_group 分组")

    return dict(
        split=split, ok=not errors, errors=errors, warnings=warnings,
        temperature_available_offline=False,
        groups=dict(
            light=_counts(f["light"] for f in frames),
            lens=_counts(f["lens"] for f in frames),
            look_cs=_counts(f["look_cs"] for f in frames),
            analysis_group=_counts(f["analysis_group"] for f in frames),
        ),
        frames=frames,
        by_file={f["file"]: f["analysis_group"] for f in frames},
    )


def run_gate(arws, holdout=None, style="Standard") -> dict:
    """读取训练帧与 holdout 并返回合并后的门禁报告。"""
    train_metas = [read_frame_meta(p) for p in arws]
    hold_metas = [read_frame_meta(p) for p in (holdout or [])]
    train_rep = evaluate_frames(train_metas, "train", style)
    hold_rep = evaluate_frames(hold_metas, "holdout", style)
    return dict(
        ok=train_rep["ok"] and hold_rep["ok"],
        style=style,
        temperature_available_offline=False,
        errors=train_rep["errors"] + hold_rep["errors"],
        warnings=train_rep["warnings"] + hold_rep["warnings"],
        train=train_rep,
        holdout=hold_rep,
    )


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--arw", nargs="+", required=True)
    ap.add_argument("--holdout", nargs="*", default=[])
    ap.add_argument("--style", default="Standard")
    args = ap.parse_args()
    rep = run_gate(args.arw, args.holdout, args.style)
    print(json.dumps(rep, ensure_ascii=False, indent=1))
    if not rep["ok"]:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
