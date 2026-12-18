"""离线前段元数据审计：提取 9 帧训练集与 holdout 的 ISO、WB gain、黑电平、镜头状态、色温。

只读 ARW 元数据，不解码像素；输出 JSON/CSV 与终端表格。
用法：python new_training_v11/analysis/audit_frontend_meta.py [--out xxx.json] [--csv xxx.csv]
"""
from __future__ import annotations

import argparse
import csv
import hashlib
import json
import os
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
VENDOR_BRIDGE = REPO / "new_training" / "vendor" / "recovered" / "sonylook_a7c"


def _bridge_ok(path: Path) -> bool:
    return (path / "sony_render.py").exists() or (path / "sony_render.pyc").exists()


_env = os.environ.get("SONY_LOOK_BRIDGE")
_candidates = ([Path(_env)] if _env else []) + [
    REPO / "tmp" / "sony-look-bridge-a7c" / "sonylook",
    VENDOR_BRIDGE,
    REPO / "tmp" / "sony-look-bridge" / "sonylook",
]
BRIDGE = next((p for p in _candidates if _bridge_ok(p)), _candidates[-1])
sys.path.insert(0, str(BRIDGE))

import arw_looks as AL  # noqa: E402
import develop_settings as DS  # noqa: E402
import rawpy  # noqa: E402
import sony_frontend as F  # noqa: E402

TRAIN_FRAMES = [
    REPO / "baseline" / "iso100.arw",
    REPO / "baseline" / "iso200.arw",
    REPO / "baseline" / "iso6400.arw",
    REPO / "baseline" / "iso100_lowlight.arw",
    REPO / "baseline" / "iso200_lowlight.arw",
    REPO / "baseline" / "iso6400_lowlight.arw",
    REPO / "new_training" / "vendor" / "recovered" / "shots" / "DSC09288.ARW",
    REPO / "new_training" / "vendor" / "recovered" / "shots" / "DSC09316.ARW",
    REPO / "new_training" / "vendor" / "recovered" / "shots" / "DSC09374.ARW",
]
HOLDOUT_DIR = REPO / "baseline" / "holdout_2026"


def _sha(s: str, n: int = 12) -> str:
    return hashlib.sha256(s.encode()).hexdigest()[:n]


def _ints(s) -> list[int]:
    return [int(v) for v in str(s).split()]


def _tags(frame_tags: dict, key: str):
    v = frame_tags.get(key)
    return None if v is None else str(v)


def _plain(v):
    """numpy 数组/标量转成 JSON 可序列化的纯 Python 结构。"""
    if hasattr(v, "tolist"):
        return _plain(v.tolist())
    if isinstance(v, (list, tuple)):
        return [_plain(x) for x in v]
    if isinstance(v, (int, float, str, bool)) or v is None:
        return v
    return int(v)


def _light_group(cct) -> str:
    """按色温把光源分成暖光/中间/日光三档（阈值对应现有训练与 holdout 的分布）。"""
    if cct is None:
        return "unknown"
    if cct < 4000:
        return "warm"
    if cct < 7000:
        return "mid"
    return "daylight"


def _lens_slug(model) -> str:
    """镜头型号转成简短分组标识。"""
    s = str(model or "unknown").lower()
    for old, new in (("mm", ""), (" ", "_"), ("-", "_"), (".", "_")):
        s = s.replace(old, new)
    return s.strip("_")


def audit_frame(path: Path, split: str, label: str = "") -> dict:
    tags = AL.main_tags(str(path))
    st = DS.read_settings(str(path))          # Edit 保存的 develop 设置；相机直写应为空
    eff = DS.effective_settings(str(path))    # 相机/Edit 的 UI 开关（dist/CA/DRO 等）

    black = _ints(tags["0x7310"])
    levels = _ints(tags["0x7313"])
    k7809 = int(tags.get("0x7809", 256))
    s7311 = int(tags["0x7311"])

    # front_end_sony 默认取参（与 edit_truth.load 默认一致：wb 等 None，lens=False，dro=False）
    wb_mode = int(st.get(DS.WB_MODE, 1))
    temperature = st.get(DS.WB_TEMPERATURE, 6000)
    tint = int(st.get(DS.WB_TINT, 0))
    exposure = int(st.get(DS.EXPOSURE, 0))
    rb_factor = int(st.get(DS.RB_FACTOR, 0))

    try:
        temp_table = F.wb_temperature_table(tags)
    except Exception:
        temp_table = None
    try:
        presets = F.wb_presets(tags)
    except Exception:
        presets = None
    try:
        gains = F.wb_gains(levels, k7809, tint, exposure, mode=wb_mode,
                           temperature=temperature, temp_table=temp_table,
                           presets=presets, rb_factor=rb_factor) if wb_mode != 3 else None
    except Exception:
        gains = None
    try:
        cct = F._cct_from_red(levels[0], temp_table) if temp_table is not None else None
    except Exception:
        cct = None

    with rawpy.imread(str(path)) as r:
        o = r.other
        exif = {
            "iso": getattr(o, "iso_speed", None),
            "shutter_s": getattr(o, "shutter_speed", None),
            "fnumber": getattr(o, "aperture", None),
            "focal_mm": getattr(o, "focal_length", None),
            "timestamp": str(getattr(o, "timestamp", None) or ""),
            "make": getattr(r, "camera_make", None),
            "model": getattr(r, "camera_model", None),
        }
        ln = r.lens
        lens = {k: getattr(ln, k, None) for k in
                ("model", "make", "focal_length", "f_number", "focus_distance",
                 "min_focal", "max_focal", "min_aperture", "max_aperture", "flags")}
        raw = {
            "width": r.sizes.width,
            "height": r.sizes.height,
            "black_per_channel": [int(x) for x in r.black_level_per_channel] if r.black_level_per_channel is not None else None,
            "white_level": int(r.white_level) if r.white_level is not None else None,
            "camera_wb": [float(x) for x in r.camera_whitebalance] if r.camera_whitebalance is not None else None,
            "daylight_wb": [float(x) for x in r.daylight_whitebalance] if r.daylight_whitebalance is not None else None,
            "auto_wb": [float(x) for x in r.auto_whitebalance] if r.auto_whitebalance is not None else None,
            "pattern": _plain(r.raw_pattern),
            "color_desc": r.color_desc.decode() if isinstance(r.color_desc, bytes) else str(r.color_desc),
        }

    eff_view = {
        "wb_mode": int(eff.get(DS.WB_MODE, 1)),
        "wb_temp": int(eff.get(DS.WB_TEMPERATURE, 0)),
        "tint": int(eff.get(DS.WB_TINT, 0)),
        "exposure": int(eff.get(DS.EXPOSURE, 0)),
        "rb_factor": int(eff.get(DS.RB_FACTOR, 0)),
        "dro": int(eff.get(DS.DRO_ON, 0)),
        "distortion_switch": int(eff.get(DS.DISTORTION, 0)),
        "ca_switch": int(eff.get(DS.CA_CORRECTION, 0)),
        "fade": int(eff.get(DS.FADE, 0)),
        "clarity": int(eff.get(DS.CLARITY, 0)),
    }
    switch_state = lambda v: "on" if v in (-1, 1) else "off" if v in (0, 2, 3) else f"?{v}"
    lens_tags = {k: _tags(tags, k) for k in
                 ("0x7981", "0x7982", "0x7983", "0x797f", "0x7984", "0x7980", "0x7985", "0x78a2", "0x78a3")
                 if k in tags}
    table_hashes = {name: _sha(str(tags.get(tag, "")))
                    for name, tag in (("matrix_0x7800", "0x7800"), ("luma_0x7801", "0x7801"),
                                      ("gamma_in_0x7805", "0x7805"), ("gamma_out_0x7806", "0x7806"))}
    style = str(tags.get("0x7770", "")).strip()

    # 可能的温度类标签（SR2SubIFD 高位候选，仅记录原文以便核对）
    misc = {k: _tags(tags, k) for k in ("0x7870", "0x7871", "0x787a", "0x787b", "0x7882",
                                        "0x7883", "0x7886", "0x788f", "0x7891", "0x7892") if k in tags}
    # 机内 Creative Look 滑块（不是前段参数，但会改写 ARW 里的 look 表，审计时一并记录）
    try:
        look_set = AL.look_settings(str(path))
    except Exception:
        look_set = {}

    file_hash = hashlib.sha256(path.read_bytes()).hexdigest()[:16]
    g = [float(x) for x in gains] if gains is not None else None
    r_over_g = g[0] / g[1] if g and g[1] else None
    b_over_g = g[3] / g[1] if g and g[1] else None

    # 分组标签：训练按 ISO × 光源，holdout 按 look 滑块（C/S）× 镜头；不改像素，只用于分层统计。
    iso_int = int(exif["iso"]) if exif.get("iso") else 0
    light = _light_group(cct)
    contrast = int(look_set.get("contrast", 0))
    saturation = int(look_set.get("saturation", 0))
    if split == "train":
        analysis_group = f"iso{iso_int}_{light}"
    else:
        analysis_group = f"c{contrast}_s{saturation}_{_lens_slug(lens.get('model'))}"
    groups = {
        "wb_light": light,
        "analysis_group": analysis_group,
        "look_cs": f"c{contrast}_s{saturation}",
        "lens_slug": _lens_slug(lens.get("model")),
    }

    return {
        "split": split,
        "name": path.name,
        "label": label,
        "path": str(path.relative_to(REPO)),
        "file_sha256_16": file_hash,
        "exif": exif,
        "lens": {
            "model": lens.get("model"),
            "focal_mm": lens.get("focal_length"),
            "fnumber": lens.get("f_number"),
            "focus_distance": lens.get("focus_distance"),
            "distortion_switch": eff_view["distortion_switch"],
            "distortion_state": switch_state(eff_view["distortion_switch"]),
            "ca_switch": eff_view["ca_switch"],
            "ca_state": switch_state(eff_view["ca_switch"]),
            "frontend_lens_flag": False,
            "lens_tags_present": lens_tags,
        },
        "sensor": {
            "temperature_c": None,
            "note": "ARW 静态元数据未发现可读的成像器温度字段；运行期由 YC GetImagerTemperature 获取",
        },
        "raw": raw,
        "tags": {
            "black_0x7310": black,
            "scale_0x7311": s7311,
            "wb_levels_0x7313": levels,
            "wb_alt_0x7312": _ints(tags["0x7312"]) if "0x7312" in tags else None,
            "k_0x7809": k7809,
            "color_mode_0x7770": style,
            "look_settings": look_set,
            "table_hashes": table_hashes,
        },
        "frontend": {
            "bridge": str(BRIDGE.relative_to(REPO)),
            "lens": False,
            "dro": False,
            "saved_dev_settings": bool(st),
            "saved_settings_keys": sorted(st.keys()) if st else [],
            "effective_view": eff_view,
            "wb_mode_used_by_frontend": wb_mode,
            "wb_temperature_used_by_frontend": temperature if wb_mode == 2 else None,
            "wb_tint_used_by_frontend": tint,
            "wb_exposure_used_by_frontend": exposure,
            "wb_rb_factor_used_by_frontend": rb_factor,
            "wb_gains_rggb": g,
            "wb_r_over_g": r_over_g,
            "wb_b_over_g": b_over_g,
            "cct_estimate_k": cct,
        },
        "misc_tags": misc,
        "groups": groups,
    }


def collect() -> list[dict]:
    rows = []
    for p in TRAIN_FRAMES:
        if not p.exists():
            raise SystemExit(f"missing train frame: {p}")
        rows.append(audit_frame(p, "train", p.stem))
    hj = HOLDOUT_DIR / "holdout_2026.json"
    spec = json.load(open(hj, encoding="utf-8")) if hj.exists() else {"frames": []}
    meta = {f["file"]: f for f in spec.get("frames", [])}
    # Windows 文件系统大小写不敏感，*.ARW 与 *.arw 会匹配同一批文件，按名字去重。
    seen = set()
    for p in sorted(HOLDOUT_DIR.iterdir(), key=lambda x: x.name):
        if p.suffix.lower() != ".arw" or p.name in seen:
            continue
        seen.add(p.name)
        info = meta.get(p.name, {})
        rows.append(audit_frame(p, "holdout", info.get("label", "")))
    return rows


def summarize(rows: list[dict]) -> dict:
    def uniq(vals):
        out = []
        for v in vals:
            if v not in out:
                out.append(v)
        return out
    def counts(vals):
        out = {}
        for v in vals:
            out[v] = out.get(v, 0) + 1
        return out
    return {
        "temperature_available_offline": False,
        "count_train": sum(1 for r in rows if r["split"] == "train"),
        "count_holdout": sum(1 for r in rows if r["split"] == "holdout"),
        "styles": uniq(r["tags"]["color_mode_0x7770"] for r in rows),
        "models": uniq(r["exif"]["model"] for r in rows),
        "matrix_hashes": uniq(r["tags"]["table_hashes"]["matrix_0x7800"] for r in rows),
        "gamma_out_hashes": uniq(r["tags"]["table_hashes"]["gamma_out_0x7806"] for r in rows),
        "lens_models": uniq(r["lens"]["model"] for r in rows),
        "saved_dev_settings": [r["name"] for r in rows if r["frontend"]["saved_dev_settings"]],
        "iso_train": sorted(uniq(r["exif"]["iso"] for r in rows if r["split"] == "train")),
        "iso_holdout": sorted(uniq(r["exif"]["iso"] for r in rows if r["split"] == "holdout")),
        "wb_r_over_g_range": [min(r["frontend"]["wb_r_over_g"] for r in rows if r["frontend"]["wb_r_over_g"]),
                              max(r["frontend"]["wb_r_over_g"] for r in rows if r["frontend"]["wb_r_over_g"])],
        "wb_b_over_g_range": [min(r["frontend"]["wb_b_over_g"] for r in rows if r["frontend"]["wb_b_over_g"]),
                              max(r["frontend"]["wb_b_over_g"] for r in rows if r["frontend"]["wb_b_over_g"])],
        "cct_range": [min(r["frontend"]["cct_estimate_k"] for r in rows if r["frontend"]["cct_estimate_k"]),
                      max(r["frontend"]["cct_estimate_k"] for r in rows if r["frontend"]["cct_estimate_k"])],
        "black_levels": uniq(tuple(r["tags"]["black_0x7310"]) for r in rows),
        "white_levels": uniq(r["raw"]["white_level"] for r in rows),
        "scale_0x7311": uniq(r["tags"]["scale_0x7311"] for r in rows),
        "dist_states": uniq(r["lens"]["distortion_state"] for r in rows),
        "ca_states": uniq(r["lens"]["ca_state"] for r in rows),
        "lens_backends": uniq(r["frontend"]["bridge"] for r in rows),
        "look_settings": uniq(json.dumps(r["tags"]["look_settings"], sort_keys=True) for r in rows),
        "misc_distinct": {k: uniq(r["misc_tags"].get(k) for r in rows) for k in
                          sorted({k for r in rows for k in r["misc_tags"]})},
        "wb_light_groups": counts(r["groups"]["wb_light"] for r in rows),
        "train_groups": counts(r["groups"]["analysis_group"] for r in rows if r["split"] == "train"),
        "holdout_groups": counts(r["groups"]["analysis_group"] for r in rows if r["split"] == "holdout"),
    }


def print_table(rows: list[dict]) -> None:
    def fmt(v, n=2):
        return "-" if v is None else (f"{v:.{n}f}" if isinstance(v, float) else str(v))
    hdr = ["split", "name", "label", "ISO", "WB_use(R/G/B)", "CCT", "black", "lens_model",
           "dist/CA", "style", "C/S", "group", "saved"]
    print(" | ".join(hdr))
    print(" | ".join(["---"] * len(hdr)))
    for r in rows:
        fe = r["frontend"]
        print(" | ".join([
            r["split"], r["name"], r["label"], fmt(r["exif"]["iso"]),
            f'{fe["wb_gains_rggb"][0]:.0f}/{fe["wb_gains_rggb"][1]:.0f}/{fe["wb_gains_rggb"][3]:.0f}'
            if fe["wb_gains_rggb"] else "-",
            fmt(fe["cct_estimate_k"]),
            ",".join(map(str, r["tags"]["black_0x7310"])),
            str(r["lens"]["model"]),
            f'{r["lens"]["distortion_state"]}/{r["lens"]["ca_state"]}',
            r["tags"]["color_mode_0x7770"],
            f'{r["tags"]["look_settings"].get("contrast", 0)}/{r["tags"]["look_settings"].get("saturation", 0)}',
            r["groups"]["analysis_group"],
            "Y" if fe["saved_dev_settings"] else "N",
        ]))


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out")
    ap.add_argument("--csv")
    args = ap.parse_args()
    rows = collect()
    doc = {
        "tool": "audit_frontend_meta",
        "bridge": str(BRIDGE.relative_to(REPO)),
        "contract": {"lens": False, "dro": False, "style": "Standard",
                     "wb_mode_default": 1, "scale_7311": 256},
        "summary": summarize(rows),
        "frames": rows,
    }
    if args.out:
        Path(args.out).write_text(json.dumps(doc, ensure_ascii=False, indent=2), encoding="utf-8")
    if args.csv:
        cols = ["split", "name", "label", "iso", "shutter_s", "fnumber", "focal_mm", "lens_model",
                "style", "look_contrast", "look_saturation", "wb_light", "analysis_group",
                "wb_mode", "wb_temp", "wb_gains_rggb", "wb_r_over_g", "wb_b_over_g",
                "cct_estimate_k", "black_0x7310", "scale_0x7311", "k_0x7809",
                "rawpy_black", "white_level", "dist_switch", "ca_switch",
                "saved_dev_settings", "matrix_hash", "gamma_out_hash"]
        with open(args.csv, "w", newline="", encoding="utf-8-sig") as fh:
            w = csv.DictWriter(fh, fieldnames=cols)
            w.writeheader()
            for r in rows:
                fe = r["frontend"]
                w.writerow({
                    "split": r["split"], "name": r["name"], "label": r["label"],
                    "iso": r["exif"]["iso"], "shutter_s": r["exif"]["shutter_s"],
                    "fnumber": r["exif"]["fnumber"], "focal_mm": r["exif"]["focal_mm"],
                    "lens_model": r["lens"]["model"], "style": r["tags"]["color_mode_0x7770"],
                    "look_contrast": r["tags"]["look_settings"].get("contrast", 0),
                    "look_saturation": r["tags"]["look_settings"].get("saturation", 0),
                    "wb_light": r["groups"]["wb_light"],
                    "analysis_group": r["groups"]["analysis_group"],
                    "wb_mode": fe["wb_mode_used_by_frontend"],
                    "wb_temp": fe["wb_temperature_used_by_frontend"],
                    "wb_gains_rggb": " ".join(f"{x:.1f}" for x in fe["wb_gains_rggb"]) if fe["wb_gains_rggb"] else "",
                    "wb_r_over_g": "" if fe["wb_r_over_g"] is None else f"{fe['wb_r_over_g']:.4f}",
                    "wb_b_over_g": "" if fe["wb_b_over_g"] is None else f"{fe['wb_b_over_g']:.4f}",
                    "cct_estimate_k": fe["cct_estimate_k"],
                    "black_0x7310": " ".join(map(str, r["tags"]["black_0x7310"])),
                    "scale_0x7311": r["tags"]["scale_0x7311"], "k_0x7809": r["tags"]["k_0x7809"],
                    "rawpy_black": " ".join(map(str, r["raw"]["black_per_channel"])),
                    "white_level": r["raw"]["white_level"],
                    "dist_switch": r["lens"]["distortion_switch"], "ca_switch": r["lens"]["ca_switch"],
                    "saved_dev_settings": fe["saved_dev_settings"],
                    "matrix_hash": r["tags"]["table_hashes"]["matrix_0x7800"],
                    "gamma_out_hash": r["tags"]["table_hashes"]["gamma_out_0x7806"],
                })
    print_table(rows)
    print("\nSUMMARY")
    print(json.dumps(doc["summary"], ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
