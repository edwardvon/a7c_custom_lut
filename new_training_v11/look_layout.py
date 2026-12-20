# -*- coding: utf-8 -*-
"""18 款 look 的槽位表与已安装包 revision 读取（new_training 自带副本）。

Fitted looks are packed in slot order, so ``fit_18.py`` needs the same
``(slot, look_id, name, source)`` table the camera ships with.  Keep this copy
inside ``new_training`` so the new pipeline never imports ``training/``.
"""
from __future__ import annotations

import struct
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parent
WORKSPACE = REPO.parent

CUBE_ROOT = WORKSPACE / "tools" / "luts" / "cubes"
SONY_CUBES = CUBE_ROOT / "sony-creative-look"
FUJI_CUBES = CUBE_ROOT / "fuji-srgb"
RICOH_DCP = WORKSPACE / "tools" / "luts" / "a7c2-dcp-profiles" / "Ricoh-GRIII"

LAYOUT = [
    (1, "zv1m2-st", "ST", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-ST.cube")),
    (2, "zv1m2-pt", "PT", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-PT.cube")),
    (3, "zv1m2-nt", "NT", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-NT.cube")),
    (4, "zv1m2-fl", "FL", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-FL.cube")),
    (5, "sony-fl2", "FL2", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-FL2.cube")),
    (6, "sony-fl3", "FL3", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-FL3.cube")),
    (7, "zv1m2-in", "IN", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-IN.cube")),
    (8, "zv1m2-sh", "SH", ("cube_pp", SONY_CUBES / "sony-A7M5-Look-SH.cube")),
    (9, "fuji-cc", "ClassicChrome", ("cube", FUJI_CUBES / "classic_chrome_sRGB.cube")),
    (10, "fuji-nc", "ClassicNeg", ("cube", FUJI_CUBES / "classic_neg_sRGB.cube")),
    (11, "fuji-nn", "NostalgicNeg", ("cube", FUJI_CUBES / "nostalgic_neg_sRGB.cube")),
    (12, "fuji-astia", "Astia", ("cube", FUJI_CUBES / "astia_sRGB.cube")),
    (13, "fuji-velvia", "Velvia", ("cube", FUJI_CUBES / "velvia_sRGB.cube")),
    (14, "fuji-pnh", "ProNegHi", ("cube", FUJI_CUBES / "pro_neg_hi_sRGB.cube")),
    (15, "fuji-pns", "ProNegStd", ("cube", FUJI_CUBES / "pro_neg_std_sRGB.cube")),
    (16, "fuji-provia", "Provia", ("cube", FUJI_CUBES / "provia_sRGB.cube")),
    (17, "ricoh-gr-pos", "GR_Positive",
     ("dcp", RICOH_DCP / "Sony_ILCE-7CM2 RICOH GR III Camera Positive Film (GR Look, a7C2 WB).dcp")),
    (18, "ricoh-gr-neg", "GR_Negative",
     ("dcp", RICOH_DCP / "Sony_ILCE-7CM2 RICOH GR III Camera Negative Film (GR Look, a7C2 WB).dcp")),
]



# DCP 路线：Sony ILCE-7CM2 的既有风格 DCP（Fuji MTriton 8 款）。
# 动机：DCP 自带相机适配矩阵与色调曲线，不必猜 cube 的输入编码域——cube 挂在
# Edit 显示渲染上会被"二次上色"，彩度整体放大 ~1.9×（见 docs/30-色彩与训练/29 §4）。
# ZV-E10 的 FL/IN/SH 三款 DCP 未采用：机型 CFA 不同，raw+color-only 实测
# 偏暗偏灰（Y 0.396 / C 0.075，见 new_training_v11/analysis/dcp_probe.py）。
DCP_ROOT = WORKSPACE / "tools" / "luts" / "a7c2-dcp-profiles"
MT_DCP = DCP_ROOT / "Fuji-MTriton"

_DCP_OVERRIDE = {
    9: MT_DCP / "Sony_ILCE-7CM2_Classic_Chrome_MTriton.dcp",
    10: MT_DCP / "Sony_ILCE-7CM2_Classic_Negative_MTriton.dcp",
    11: MT_DCP / "Sony_ILCE-7CM2_Nostalgic_Negative_MTriton.dcp",
    12: MT_DCP / "Sony_ILCE-7CM2_Astia_MTriton.dcp",
    13: MT_DCP / "Sony_ILCE-7CM2_Velvia_MTriton.dcp",
    14: MT_DCP / "Sony_ILCE-7CM2_Pro_Neg_Hi_MTriton.dcp",
    15: MT_DCP / "Sony_ILCE-7CM2_Pro_Neg_Std_MTriton.dcp",
    16: MT_DCP / "Sony_ILCE-7CM2_Provia_MTriton.dcp",
}

# 没有 DCP 覆盖的槽（ST/PT/NT/FL/FL2/FL3/IN/SH）继续用 cube。
LAYOUT_DCP = [
    (slot, lid, name, ("dcp", _DCP_OVERRIDE[slot]) if slot in _DCP_OVERRIDE else src)
    for slot, lid, name, src in LAYOUT
]

# Adobe 相机匹配 look：LrC 自带的 ILCE-7CM2 套（ST/PT/NT/FL/IN/SH，Sony 官方 look 的
# Adobe 实测实现）+ RX1RM3 FL2/FL3 的 look 三标签嫁接件（Adobe 尚未给 A7 系做 FL2/FL3，
# 见 new_training_v11/analysis/dcp_splice_fl23.py）。DCP 文件在仓库外（Adobe 数据，仅本地使用）：
#   e:\coding\sony\tools\luts\adobe-cameramatching-local\
# 目标口径：dcp_base=raw + dcp_tone=full（各 look 自带色调曲线；probe 全部彩度自然
# 落 [V3.2, v4] 带内，无需 ×0.7）。9-16 沿用 MTriton（raw+color-only），17/18 Ricoh。
ADOBE_DCP = WORKSPACE / "tools" / "luts" / "adobe-cameramatching-local"
ADOBE = {lid: ADOBE_DCP / f"Sony_ILCE-7CM2_Camera_{lid}.dcp"
         for lid in ("ST", "PT", "NT", "FL", "IN", "SH")}

_ADOBE_OVERRIDE = {
    1: ADOBE["ST"], 2: ADOBE["PT"], 3: ADOBE["NT"], 4: ADOBE["FL"],
    5: ADOBE_DCP / "Sony_ILCE-7CM2_Camera_FL2_ported.dcp",
    6: ADOBE_DCP / "Sony_ILCE-7CM2_Camera_FL3_ported.dcp",
    7: ADOBE["IN"], 8: ADOBE["SH"],
    **_DCP_OVERRIDE,
    17: RICOH_DCP / "Sony_ILCE-7CM2 RICOH GR III Camera Positive Film (GR Look, a7C2 WB).dcp",
    18: RICOH_DCP / "Sony_ILCE-7CM2 RICOH GR III Camera Negative Film (GR Look, a7C2 WB).dcp",
}
LAYOUT_ADOBE = [
    (slot, lid, name, ("dcp", _ADOBE_OVERRIDE[slot]))
    for slot, lid, name, src in LAYOUT
]

# 理光两槽用 GR4 的 sRGB cube（= 最近通过验收的口径，pack 见
# looks/a7c_retrained18_newV3.2-gr4-v2 系列）。GR4 cube 当年挂在 scene-linear
# 基座上（gr4_fix/out*），因此这两个槽用 --cube-base linear 单独重训，
# 1-16 仍是 Adobe DCP；见 run_18 的 cube_base_slot。
GR4_CUBES = REPO / "tools" / "looks-src-external" / "ricoh-gr4"
_ADOBE_GR4 = {
    **{slot: ("dcp", _ADOBE_OVERRIDE[slot]) for slot in range(1, 17)},
    17: ("cube", GR4_CUBES / "GR4_PositiveFilm.cube"),
    18: ("cube", GR4_CUBES / "GR4_NegativeFilm.cube"),
}
LAYOUT_ADOBE_GR4 = [(slot, lid, name, _ADOBE_GR4[slot])
                    for slot, lid, name, src in LAYOUT]
# v11 作者域：每个槽的 LUT 在 v11（cube-gr4）里该挂在哪个基座上。
#   linear  = 注入点入口的 camera-linear（白点固定 RAW_WHITE，见 targets.py）
#   display = 相机 Edit 渲染（LUT 作者按显示域写，直接吃 Edit 输出）
# 1-8 的 Sony cube 是 ProPhoto γ1.8 的场景线性编码 -> linear；
# 9-16 的富士 cube 是给显示图用的 sRGB -> display（v11 口径，auto 映射为
# --cube-base edit）；
# 17/18 GR4 TITLE 标 sRGB（待复核），历史通过版是 white 0.25 的 scene-linear，
# 暂按 linear 处理。
SLOT_DOMAIN = {
    **{slot: "linear" for slot in range(1, 9)},
    **{slot: "display" for slot in range(9, 17)},
    17: "linear",
    18: "linear",
}

# 布局级基座覆盖（--cube-base auto，优先于 SLOT_DOMAIN）。
# src18-fuji（v15/v16）：9-16 的 abpy 富士 cube 吃 display sRGB 编码，但基座是
# scene-linear + 逐槽白点锚点（--cube-base linear --cube-input display，
# 即 srgb_encode(clip(camera-linear/white)) 直接喂 cube），不是 Edit 渲染
# （docs/30-色彩与训练/31 E8/F6）。若不覆盖，auto 会按 SLOT_DOMAIN="display" 误选 edit，
# 等于在目标上再叠一次相机 Standard 曲线，且与 v16 交付口径不一致。
LAYOUT_CUBE_BASE = {
    "src18-fuji": {slot: "linear" for slot in range(1, 19)},
}


def cube_base_for(layout_name: str, slot: int) -> str:
    """Return the per-slot ``--cube-base`` for ``auto``: layout override, then domain."""
    override = LAYOUT_CUBE_BASE.get(layout_name, {})
    if slot in override:
        return override[slot]
    return "edit" if SLOT_DOMAIN.get(slot) == "display" else "linear"

# v11：1-16 用各自的 cube（Sony ProPhoto / 富士 sRGB），17/18 用 GR4 的 sRGB cube，
# 基座逐槽按 SLOT_DOMAIN 决定（--cube-base auto）。
_CUBE_GR4 = {
    **{slot: src for slot, _, _, src in LAYOUT if slot <= 16},
    17: ("cube", GR4_CUBES / "GR4_PositiveFilm.cube"),
    18: ("cube", GR4_CUBES / "GR4_NegativeFilm.cube"),
}
LAYOUT_CUBE_GR4 = [(slot, lid, name, _CUBE_GR4[slot])
                   for slot, lid, name, src in LAYOUT]

# v12：富士 9-16 的 cube 源换成 Snapseed 的 sRGB 显示域 LUT（33³，灰轴近恒等：
# 0.5->0.50-0.53、0.9->0.79-0.87），可直接吃相机 Edit 渲染。abpy 的 fuji-srgb
# cube 要求 linear contrast 输入，v11 把它套在显示域上导致整体 +1EV 过曝；
# Snapseed 这批没有 NN / ProNegHi，这两槽由 ILCE-7CM2 的 MTriton DCP 补齐
# （raw + color-only，与 v8 已上机口径一致）。1-8 与 17/18 沿用 v11。
SNAP_CUBES = WORKSPACE / "tools" / "luts" / "Fujifilm_Snapseed_sRGB_LUTs"
_SNAP = {
    9: ("cube", SNAP_CUBES / "Fujifilm_CLASSIC_CHROME_Snapseed_sRGB_33.cube"),
    10: ("cube", SNAP_CUBES / "Fujifilm_CLASSIC_Neg_Snapseed_sRGB_33.cube"),
    11: ("dcp", MT_DCP / "Sony_ILCE-7CM2_Nostalgic_Negative_MTriton.dcp"),
    12: ("cube", SNAP_CUBES / "Fujifilm_ASTIA_Snapseed_sRGB_33.cube"),
    13: ("cube", SNAP_CUBES / "Fujifilm_Velvia_Snapseed_sRGB_33.cube"),
    14: ("dcp", MT_DCP / "Sony_ILCE-7CM2_Pro_Neg_Hi_MTriton.dcp"),
    15: ("cube", SNAP_CUBES / "Fujifilm_PRO_Neg_Std_Snapseed_sRGB_33.cube"),
    16: ("cube", SNAP_CUBES / "Fujifilm_PROVIA_Snapseed_sRGB_33.cube"),
}
_SNAP_GR4 = {
    **{slot: src for slot, _, _, src in LAYOUT if slot <= 8},
    **_SNAP,
    17: ("cube", GR4_CUBES / "GR4_PositiveFilm.cube"),
    18: ("cube", GR4_CUBES / "GR4_NegativeFilm.cube"),
}
LAYOUT_SNAP = [(slot, lid, name, _SNAP_GR4[slot])
               for slot, lid, name, src in LAYOUT]

# v15/v16：富士 8 槽换回 abpy/FujifilmCameraProfiles 的 32³ sRGB cube（工程内副本在
# tools/looks-src-18，与 v11 的 fuji-srgb 同源）。abpy README 的 "linear contrast"
# 指色调曲线线性（无 S 曲线）的显示编码图，不是 gamma=1 线性光：cube 吃
# display sRGB、吐 display sRGB（srgb_encode(clip(camera-linear/white)) 直接喂）。
# 用 provia.xml 的 ToneCurve 验证（tmp/cube_space_probe.py）：cube(srgb_encode(L))
# 与 srgb_encode(curve(L)) 灰轴 max diff 0.003 / RMS 0.0006。
# v15 误走 cube_lin（--cube-input linear：解码成线性光喂、输出再编码），整体压暗
# 0.7-1EV、暗部压死；v16 起 kind=cube -> fit_18 传 --cube-input display。
# 1-8 与 17/18 沿用 v14 的源（Sony cube_pp + GR4 cube）。
SRC18_CUBES = REPO / "tools" / "looks-src-18"
_SRC18_FUJI = {
    9: ("cube", SRC18_CUBES / "09-fuji-cc.cube"),
    10: ("cube", SRC18_CUBES / "10-fuji-nc.cube"),
    11: ("cube", SRC18_CUBES / "11-fuji-nn.cube"),
    12: ("cube", SRC18_CUBES / "12-fuji-astia.cube"),
    13: ("cube", SRC18_CUBES / "13-fuji-velvia.cube"),
    14: ("cube", SRC18_CUBES / "14-fuji-pnh.cube"),
    15: ("cube", SRC18_CUBES / "15-fuji-pns.cube"),
    16: ("cube", SRC18_CUBES / "16-fuji-provia.cube"),
}
_SRC18 = {
    **{slot: src for slot, _, _, src in LAYOUT if slot <= 8},
    **_SRC18_FUJI,
    17: ("cube", GR4_CUBES / "GR4_PositiveFilm.cube"),
    18: ("cube", GR4_CUBES / "GR4_NegativeFilm.cube"),
}
LAYOUT_SRC18 = [(slot, lid, name, _SRC18[slot])
                for slot, lid, name, src in LAYOUT]

LAYOUTS = {"cube": LAYOUT, "dcp": LAYOUT_DCP, "adobe": LAYOUT_ADOBE,
           "adobe-gr4": LAYOUT_ADOBE_GR4, "cube-gr4": LAYOUT_CUBE_GR4,
           "snap-v12": LAYOUT_SNAP, "src18-fuji": LAYOUT_SRC18}

# 2026-12-15 v17：富士 8 槽换用新筛选的源（docs/30-色彩与训练/31 §8.5）——
#   9  CC   lichtzeichner A7C Adobe Standard classic_chrome DCP（Edit 渲染 + color-only look）
#   10 NC   Seim Effects Classic Neg cube（Edit 渲染 + display 域 cube）
#   11 NN   MTriton DCP（Edit 渲染 + color-only look；新源无 NN）
#   12 Astia lichtzeichner A7C astia DCP（Edit 渲染 + color-only look）
#   13 Velvia lichtzeichner A7C velvia DCP（Edit 渲染 + color-only look）
#   14 PNH  MTriton DCP（Edit 渲染 + color-only look；新源无 PNH）
#   15 PNS  Stuart Sowerby X-Trans III pro_neg_std cube（Edit 渲染 + display 域 cube）
#   16 Provia lichtzeichner A7C provia DCP（Edit 渲染 + color-only look）
# 1-8 与 17/18 源与 v14 相同（Sony cube_pp 线性 / GR4 cube 线性）。
# 逐槽 target-sat / exposure-ev / cube_base / white_point 已落盘在
# new_training_v11/variants/v17.json，由 B_fit/run_v17.py 读取后单槽调用 fit_18。
_LICHT_DCP = WORKSPACE / "tools" / "luts" / "lichtzeichner_Fuji_DCP"
_SEIM_CUBE = WORKSPACE / "tools" / "luts" / "Seim_Fuji_ClassicNeg_free"
_STUART_CUBES = WORKSPACE / "tools" / "luts" / "Stuart_Sowerby_Fuji_XTransIII_cubes"
_NEWSRC = {
    **{slot: src for slot, _, _, src in LAYOUT if slot <= 8},
    9: ("dcp", _LICHT_DCP / "Sony ILCE-7C Adobe Standard classic_chrome.dcp"),
    10: ("cube", _SEIM_CUBE / "Fuji Classic Neg by Seim 1.1.cube"),
    11: ("dcp", MT_DCP / "Sony_ILCE-7CM2_Nostalgic_Negative_MTriton.dcp"),
    12: ("dcp", _LICHT_DCP / "Sony ILCE-7C Adobe Standard astia.dcp"),
    13: ("dcp", _LICHT_DCP / "Sony ILCE-7C Adobe Standard velvia.dcp"),
    14: ("dcp", MT_DCP / "Sony_ILCE-7CM2_Pro_Neg_Hi_MTriton.dcp"),
    15: ("cube", _STUART_CUBES / "fuji_xtrans3_pro_neg_std_srgb_17.cube"),
    16: ("dcp", _LICHT_DCP / "Sony ILCE-7C Adobe Standard provia.dcp"),
    17: ("cube", GR4_CUBES / "GR4_PositiveFilm.cube"),
    18: ("cube", GR4_CUBES / "GR4_NegativeFilm.cube"),
}
LAYOUT_NEWSRC = [(slot, lid, name, _NEWSRC[slot]) for slot, lid, name, src in LAYOUT]
LAYOUTS["newsrc-v17"] = LAYOUT_NEWSRC
LAYOUT_CUBE_BASE["newsrc-v17"] = {
    **{slot: "linear" for slot in range(1, 9)},
    10: "edit", 15: "edit",
    17: "linear", 18: "linear",
}


def old_revisions(bundle: Path) -> dict:
    """Read id/name/revision from the currently installed bundle so revisions bump by one."""
    rows = {}
    raw = bundle.read_bytes()
    count = struct.unpack_from("<I", raw, 12)[0]
    for i in range(count):
        e = raw[20 + i * 2156: 20 + (i + 1) * 2156]
        lid, name, rev = struct.unpack_from("<32s64sI", e, 0)
        rows[lid.rstrip(b"\x00").decode()] = {
            "slot": i + 1,
            "name": name.rstrip(b"\x00").decode(),
            "revision": rev,
        }
    return rows
