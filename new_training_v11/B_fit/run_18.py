# -*- coding: utf-8 -*-
"""按预设训练全部 18 槽并打包（默认 v4）。

预设（VARIANTS）已固化每轮的 fit_18 参数，不用再手敲一长串：
  v4 = 显示域目标（--cube-base edit）+ coef 自由   -> a7c_retrained18_new_v4.bin  ← 默认
  a  = scene-linear 目标 + coef 自由               -> a7c_retrained18_new_v3.bin
  b  = scene-linear 目标 + coef 固定中性           -> a7c_retrained18_new_v3b.bin
  a2 = a + 曝光标定（EXPOSURE_EV）+ 目标饱和 ×1.15  -> a7c_retrained18_new_v3a2.bin
公共项：--grid-limits 63 --no-int-search --base-rounds 1 --polish-rounds 1
+ 逐槽曝光锚点（见 ANCHORS；两个 Ricoh DCP 槽不带锚点）。

临时改单个参数用 --set，不要再拼 --fit-args 长串：
  python -B new_training/B_fit/run_18.py --slots 9 --set matrix-band=1014,1034 \
      --set matrix-prior-weight=12
键名与 fit_18.py 的参数同名（去掉 --），无值键按布尔开关处理。

持久化: bridge 与 style pack 都有 vendor 副本（new_training/vendor/recovered/），
tmp 被清空后本脚本仍可直接跑；训练帧优先取 vendor/recovered/shots，其次 tmp/shots。
"""
from __future__ import annotations

import argparse
import json
import os
import shlex
import shutil
import struct
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
# 本副本管线（new_training_v11）：real_frames / vendor 是指向 new_training 的 junction，
# 代码与产物一律走本目录，避免误驱动 new_training/B_fit/fit_18.py。
IMPL = HERE.parent
FIT18 = HERE / "fit_18.py"

# bridge 从回收站恢复的旧 pyc 集（含 A7C legacy 路径：0x7800 矩阵 / 无 0x780f）
BRIDGE_CANDIDATES = [
    ROOT / "tmp" / "sony-look-bridge-a7c" / "sonylook",
    IMPL / "vendor" / "recovered" / "sonylook_a7c",
]
BRIDGE = next((p for p in BRIDGE_CANDIDATES
               if (p / "sony_render.py").exists() or (p / "sony_render.pyc").exists()),
              BRIDGE_CANDIDATES[-1])

VARIANTS = {
    "a": dict(out="final_A18", bundle="a7c_retrained18_new_v3.bin",
              old="a7c_retrained18_new_v3.bin",
              coef=["--coef-prior", "identity"]),
    "b": dict(out="final_B18", bundle="a7c_retrained18_new_v3b.bin",
              old="a7c_retrained18_new_v3.bin",
              coef=["--coef-fixed", "0,0,0,0,128,128,128,128"]),
    # a2 = a + 曝光标定（EXPOSURE_EV）+ 目标饱和 ×1.15（全局 A 组）
    "a2": dict(out="final_A18_v2", bundle="a7c_retrained18_new_v3a2.bin",
               old="a7c_retrained18_new_v3.bin",
               coef=["--coef-prior", "identity"], ev=True, sat=1.15),
    # v4 = 全部 18 槽的 cube 目标改到显示域（--cube-base edit）：
    # 目标 = Edit Standard 渲染，与 LUT 的实际用法一致（docs/30-色彩与训练/29）
    "v4": dict(out="final_v4", bundle="a7c_retrained18_new_v4.bin",
               old="a7c_retrained18_new_v3.bin",
               coef=["--coef-prior", "identity"], cube_base="edit"),
    # v5 = v4 目标 + 全局彩度 ×0.70（绕 Rec.709 亮度缩放，亮度不变）。
    # 依据：机内四点回归（NC/FL3 × v4/V3.2）反解出 NC ×0.71、FL3 ×0.72，
    # 即"正确彩度介于 V3.2 与 v4 之间"对应 k≈0.7；DCP 17/18 带是反的，保持 1.0。
    "v5": dict(out="final_v5", bundle="a7c_retrained18_new_v5.bin",
               old="a7c_retrained18_new_v3.bin",
               coef=["--coef-prior", "identity"], cube_base="edit", sat=0.70),
    # v6 = DCP 路线：Fuji 8 槽（9..16）换成 ILCE-7CM2 的 MTriton DCP，其余 10 槽
    # （ST/PT/NT/FL/FL2/FL3/IN/SH + 两个 Ricoh）沿用 v5。DCP 目标用 raw 基座 +
    # color-only 曲线（dcp_probe：8 款 Fuji 彩度落在 V3.2/v4 带内且亮度不增）；
    # DCP 槽 sat=1.0，cube 槽沿用 v5 的 0.70。
    "v6": dict(out="final_v6", bundle="a7c_retrained18_new_v6.bin",
               old="a7c_retrained18_new_v3.bin",
               coef=["--coef-prior", "identity"], cube_base="edit", layout="dcp",
               dcp_base="raw", dcp_tone="color-only", sat=0.70, sat_dcp=1.0),
    # v7 = Sony 槽也换 DCP：1-8 用 Adobe 相机匹配 look（ILCE-7CM2 套 + RX1RM3 嫁接的
    # FL2/FL3），raw 基座 + 各 look 自带色调曲线（full），彩度全部自然落带内；
    # 9-16 与 v6 相同（MTriton raw+color-only），17/18 沿用 v4 Ricoh。
    "v7": dict(out="final_v7", bundle="a7c_retrained18_new_v7.bin",
               old="a7c_retrained18_new_v3.bin",
               coef=["--coef-prior", "identity"], cube_base="edit", layout="adobe",
               dcp_base="raw",
               dcp_tone_slot={**{s: "full" for s in range(1, 9)},
                              **{s: "color-only" for s in range(9, 19)}},
               sat=1.0),
    # v8 = v7 的白点修正版：DCP raw 槽不再复用 cube 曝光锚点（见下方
    # "white 跨域" 注释），9-16 按 DCP 的 RAW 白点归一化后重训；
    # 1-8 与 17/18 复用 v7 结果（索尼 full 曲线已在锚点口径下校准）。
    "v8": dict(out="final_v8", bundle="a7c_retrained18_new_v8.bin",
               old="a7c_retrained18_new_v3.bin",
               coef=["--coef-prior", "identity"], cube_base="edit", layout="adobe",
               dcp_base="raw",
               dcp_tone_slot={**{s: "full" for s in range(1, 9)},
                              **{s: "color-only" for s in range(9, 19)}},
               sat=1.0),
    # v9 = v8 + DCP raw 白点标定（DCP_WHITE）。v8 的 RAW_WHITE=0.25 只是物理常数，
    # 不是相机曝光锚点：16 个 DCP 槽的目标亮度比 "cube 挂在 Edit 显示渲染上" 的参考
    # 低 0.10-0.20 Y（索尼 Y 0.46 vs 0.60，富士 0.47 vs 0.64）。v9 逐槽二分 white
    # 使目标 Y 对齐参考（tmp/zv_vs_a7c/calib_dcp_white.py），彩度仍由 DCP 自己渲染。
    "v9": dict(out="final_v9", bundle="a7c_retrained18_new_v9.bin",
               old="a7c_retrained18_new_v3.bin",
               coef=["--coef-prior", "identity"], cube_base="edit",
               layout="adobe-gr4", dcp_base="raw", calib_white=True,
               cube_base_slot={17: "linear", 18: "linear"},
               dcp_tone_slot={**{s: "full" for s in range(1, 9)},
                              **{s: "color-only" for s in range(9, 17)}},
               sat=1.0),
    # v10 = 固定基座版：唯一基座 = 白平衡后的 camera-linear（注入链入口），
    # 不再有 cube_base=edit（Edit 是注入点下游，当真值会把相机渲染算两遍），
    # DCP raw 白点一律回物理 RAW_WHITE（不传 --white-point），17/18 保持
    # GR4 cube + scene-linear。目标亮度不再追 Edit 渲染的参考（v9 的 DCP_WHITE 作废）。
    # 网格不设人为限制：限幅取容器上限（signed-7，[-64,63]）、不做 deadband、
    # 开启整数搜索，让网格按目标自己决定用多少自由度（nz 只作为观测值）。
    "v10": dict(out="final_v10", bundle="a7c_retrained18_new_v10.bin",
                old="a7c_retrained18_new_v3.bin",
                coef=["--coef-prior", "identity"],
                layout="adobe-gr4", dcp_base="raw",
                dcp_tone_slot={**{s: "full" for s in range(1, 9)},
                               **{s: "color-only" for s in range(9, 17)}},
                sat=1.0, grid_limits=63, int_search=True),
    # v10cube = v10 但 1-16 用原版 cube 目标（v3.2 口径：scene-linear 基座 +
    # 逐槽 ANCHORS 曝光锚点），用于对照 Adobe DCP 目标偏淡的问题。kinds 表随
    # layout=cube 正确取到 cube_pp/cube，white 走 ANCHORS（0.40-0.80）而非
    # DCP 的 RAW_WHITE 规则。注意 LAYOUTS["cube"] 的 17/18 是 Ricoh GR III DCP
    # （非 GR4 cube），本变体只用于 1-16 的对照试点。
    "v10cube": dict(out="final_v10cube", bundle="a7c_retrained18_new_v10.bin",
                    old="a7c_retrained18_new_v3.bin",
                    coef=["--coef-prior", "identity"],
                    layout="cube",
                    sat=1.0, grid_limits=63, int_search=True),
    # v11 = 固定基座 + 作者域目标（三条已确认规则）：
    #   1. 唯一基座 = 注入点入口 camera-linear，白点固定物理常量 RAW_WHITE；
    #   2. 目标按 LUT 作者域逐槽取基座（--cube-base auto 读 look_layout.SLOT_DOMAIN）：
    #      Sony ProPhoto cube 1-8 -> scene-linear，富士 sRGB cube 9-16 -> 相机 Edit
    #      渲染，17/18 GR4 cube 暂按 scene-linear；
    #   3. 不设 ANCHORS / target-sat / exposure-ev / DCP_WHITE，设备与离线的彩度差
    #      交给模型（mask 分段 1/3/5/8/B/f 定位），不用目标侧补偿。
    "v11": dict(out="final_v11", bundle="a7c_retrained18_new_v11.bin",
                old="a7c_retrained18_new_v3.bin",
                coef=["--coef-prior", "identity"],
                layout="cube-gr4", cube_base="auto", fixed_white=True,
                sat=1.0, grid_limits=63, int_search=True),
    # v12 = v11 的富士 8 槽重做：9/10/12/13/15/16 换 Snapseed 的 sRGB 显示域 LUT
    # （灰轴近恒等，套在 Edit 渲染上不会像 abpy cube 那样 +1EV 过曝），
    # 11/14 换 ILCE-7CM2 的 MTriton DCP（raw + color-only，与 v8 已上机口径一致）。
    # 1-8 与 17/18 沿用 v11；白点仍固定 RAW_WHITE，无 ANCHORS。
    "v12": dict(out="final_v12", bundle="a7c_retrained18_snap_v12.bin",
                old="a7c_retrained18_new_v3.bin",
                coef=["--coef-prior", "identity"],
                layout="snap-v12", cube_base="auto", fixed_white=True,
                dcp_base="raw", dcp_tone="color-only",
                sat=1.0, grid_limits=63, int_search=True),
    # v13 = v12 + coef 控制带：v4–v12 只有 --coef-prior identity 软先验，coef 反复
    # 撞容器边（gain 255≈2x、shear -256≈-1x），网格吸收过冲后上机色偏/曝光漂移。
    # 受控 A/B（tmp/grid_nz/v12_bandC，槽 4/8/10）显示收带后贴边槽 de00 反而更好
    # 且 rail_hits=0，这里把 shear ±192 / gain [40,200] 固化为 v13 默认。
    "v13": dict(out="final_v13", bundle="a7c_retrained18_snap_v13.bin",
                old="a7c_retrained18_new_v3.bin",
                coef=["--coef-prior", "identity", "--coef-shear", "192",
                      "--coef-gain", "40,200"],
                layout="snap-v12", cube_base="auto", fixed_white=True,
                dcp_base="raw", dcp_tone="color-only",
                sat=1.0, grid_limits=63, int_search=True),
    # v14 = v13 + 显式 nonlinear 网格模型（2026-12-15 设备饱和探针判定，docs/30-色彩与训练/14 §6.13；
    # grid405 默认也已切为 nonlinear，这里显式固化进清单与命令行以便复现/对比）。
    "v14": dict(out="final_v14", bundle="a7c_retrained18_snap_v14.bin",
                old="a7c_retrained18_new_v3.bin",
                coef=["--coef-prior", "identity", "--coef-shear", "192",
                      "--coef-gain", "40,200"],
                layout="snap-v12", cube_base="auto", fixed_white=True,
                dcp_base="raw", dcp_tone="color-only",
                grid_model="nonlinear",
                sat=1.0, grid_limits=63, int_search=True),
    # v15 = v14 其余 10 槽不变，仅富士 8 槽（9-16）改用 tools/looks-src-18 的
    # abpy cube。注意：v15 误把 abpy cube 当 gamma=1 线性域用（--cube-input linear：
    # 解码成线性光喂、输出再编码），实测整体压暗 0.7-1EV、暗部压死，已被 v16 取代
    # （保留此预设仅作历史对照；src18-fuji 布局现在走 display 输入，重跑不再复现 v15）。
    "v15": dict(out="final_v15", bundle="a7c_retrained18_src18_v15.bin",
                old="a7c_retrained18_new_v3.bin",
                coef=["--coef-prior", "identity", "--coef-shear", "192",
                      "--coef-gain", "40,200"],
                layout="src18-fuji", cube_base="linear", fixed_white=True,
                grid_model="nonlinear",
                sat=1.0, grid_limits=63, int_search=True),
    # v16 = v15 的输入空间修正版：abpy cube 是 display sRGB 输入/输出（--cube-input
    # display：srgb_encode(camera-linear/white) 直接喂 cube，输出即显示 sRGB）。
    # 白点按槽区分（anchor_slots=9..16）：9-16 用逐槽 ANCHORS（display 口径下固定
    # RAW_WHITE 比 Edit Standard 亮约 +0.3EV，ANCHORS 与 Edit 渲染亮度对齐，
    # tmp/cube_space_probe2.py）；1-8 与 17-18 复用 v14 manifest，必须保持
    # RAW_WHITE=0.250015，否则从零重跑与已打包的 v16 不一致（docs/30-色彩与训练/31 E6/F4）。
    # src18-fuji 布局无 DCP 槽，不写 dcp_base/dcp_tone（旧写法残留是潜伏陷阱，
    # docs/30-色彩与训练/31 E4/F3）。1-8 与 17/18 沿用 v14 manifest，仅 9-16 重训。
    "v16": dict(out="final_v16", bundle="a7c_retrained18_src18_v16.bin",
                old="a7c_retrained18_new_v3.bin",
                coef=["--coef-prior", "identity", "--coef-shear", "192",
                      "--coef-gain", "40,200"],
                layout="src18-fuji", cube_base="linear",
                anchor_slots=list(range(9, 17)),
                grid_model="nonlinear",
                sat=1.0, grid_limits=63, int_search=True),
}

# 显示域目标：cube 的基座从 scene-linear 换成 Edit render（v4 起为默认路线）

# 1..16 是 cube（逐槽锚点）；17/18 在 v9 起也回到 cube（GR4 Positive/Negative），
# 锚点用 RAW_WHITE 0.25 —— 这就是通过版 gr4_fix/out* 的口径（white 0.25、
# exposure_normalized=True，rms 0.086/0.026；white=None 时 cube 看不到白点，
# rms 恶化到 0.281、dE00 9.4）。
# 锚点来源（docs/30-色彩与训练/26 §4.1，docs/30-色彩与训练/31 F7）：
#   1-8  历史口径（归档 24，曾按 train+dev pre ΔE00 选点），已冻结，仅用于旧路线复现；
#   9-16 由 DSC09374 对齐 Edit Standard 平均亮度标定（tmp/cube_space_probe2.py）。
#         F1 的 auto scene_map（seed 0）切分下 DSC09374 属于 train（train=[studio,
#         lowlight, DSC09374], dev=[DSC09288], test=[DSC09316]），不再触碰留出集；
#         v16 只启用 9-16（anchor_slots=9..16），1-8/17-18 固定 RAW_WHITE。
#        今后重新标定一律只用 train 帧，dev/test 只报告。
ANCHORS = {1: 0.40, 2: 0.40, 3: 0.40, 4: 0.55, 5: 0.55, 6: 0.60,
           7: 0.65, 8: 0.80, 9: 0.36, 10: 0.38, 11: 0.40, 12: 0.38,
           13: 0.38, 14: 0.36, 15: 0.38, 16: 0.38, 17: 0.25, 18: 0.25}

# DCP raw 白点标定（v9）：逐槽二分 white，使 DCP 目标的平均亮度（掩掉近黑像素的
# Rec.709 Y）等于 "cube 挂在 Edit 显示渲染上" 的参考亮度。求解脚本
# tmp/zv_vs_a7c/calib_dcp_white.py（DSC09374 求解、DSC09316 校验，Y 差 ≤0.03）。
# 索尼 1-8（full 曲线）落在 0.22-0.26，即旧锚点 0.40-0.80 把目标压暗了 0.8-1.7EV；
# 富士 9-16（color-only）落在 0.12-0.13，约为 RAW_WHITE 的一半。
DCP_WHITE = {1: 0.2332, 2: 0.2332, 3: 0.2249, 4: 0.2483, 5: 0.2461, 6: 0.2506,
             7: 0.2551, 8: 0.2645, 9: 0.1242, 10: 0.1288, 11: 0.1265,
             12: 0.1242, 13: 0.1220, 14: 0.1265, 15: 0.1242, 16: 0.1242}

# 曝光标定（EV，>0 = 目标比相机 Standard JPEG 暗，需要提亮）。
# 来源：baseline/iso100.arw 与其同名相机 JPEG 同帧中调中位数比对
# （tmp/grid_nz/calibrate_tone_sat.py）。white_eff = anchor / 2**ev。
# 17/18 为 Ricoh DCP 路径，无同帧参照，保持 0。
EXPOSURE_EV = {1: 0.25, 2: 0.18, 3: 0.23, 4: 0.53, 5: 0.28, 6: 0.30,
               7: 0.12, 8: -0.33, 9: 0.28, 10: 0.42, 11: 0.21, 12: 0.29,
               13: 0.35, 14: 0.28, 15: 0.13, 16: 0.22, 17: 0.0, 18: 0.0}

# 残余修正：输出域线性曝光（EV），用于 white 无效或响应非线性的槽：
#   8 (SH)：cube 高光平坦区对白点只响应约 0.5 增益，需再压暗到总 -0.40EV 对齐相机；
#   17/18 (Ricoh, DcpTarget edit 基座，white 无效)：提亮 +0.46/+0.42EV 追平相机。
# 值由 verify_a2.py（真实像素 vs 相机 JPEG）两轮迭代收敛到 |EV|≤0.01。
DISPLAY_EV = {8: -0.40, 17: 0.46, 18: 0.42}

BASELINE_ARWS = ["baseline/iso100.arw", "baseline/iso200.arw", "baseline/iso6400.arw",
                 "baseline/iso100_lowlight.arw", "baseline/iso200_lowlight.arw",
                 "baseline/iso6400_lowlight.arw"]
# 原 3 张训练帧（DSC09287/09317/09375）已丢失，用回收站恢复的同场景相邻帧替代
SHOT_NAMES = ["DSC09288.ARW", "DSC09316.ARW", "DSC09374.ARW"]
SHOT_DIRS = [IMPL / "vendor" / "recovered" / "shots", ROOT / "tmp" / "shots"]


def arw_list() -> list[str]:
    shots = []
    for name in SHOT_NAMES:
        hit = next((d / name for d in SHOT_DIRS if (d / name).exists()), None)
        if hit is None:
            raise SystemExit(f"missing training frame {name}; looked in "
                             f"{[str(d) for d in SHOT_DIRS]}")
        shots.append(str(hit))
    return [str(ROOT / rel) for rel in BASELINE_ARWS] + shots


def resolve_old(name: str) -> Path:
    """旧基线包：先找原名，再找带 <MMDD>-<digest> 后缀的最新交付件（docs/30-色彩与训练/25 §2.1）。"""
    path = ROOT / "looks" / name
    if path.exists():
        return path
    stem = Path(name).stem
    cands = sorted((ROOT / "looks").glob(f"{stem}-*.bin"),
                   key=lambda q: q.stat().st_mtime)
    return cands[-1] if cands else path


def run(argv: list[str], log: Path, tag: str) -> bool:
    t0 = time.time()
    print(f"=== {tag} ===", flush=True)
    env = dict(os.environ, SONY_LOOK_BRIDGE=str(BRIDGE))
    with log.open("w", encoding="utf-8") as fh:
        proc = subprocess.run(argv, cwd=str(ROOT), env=env,
                              stdout=fh, stderr=subprocess.STDOUT)
    tail = log.read_text(encoding="utf-8", errors="replace").strip().splitlines()[-2:]
    print(f"{tag}: rc={proc.returncode} {time.time() - t0:.0f}s | " + " | ".join(tail), flush=True)
    return proc.returncode == 0


def parse_set(items: list[str]) -> list[str]:
    """--set key=value / key -> 追加给 fit_18 的参数列表。"""
    extra: list[str] = []
    for item in items or []:
        key, sep, value = item.partition("=")
        key = key.strip().lstrip("-")
        if not key:
            raise SystemExit(f"bad --set {item!r}")
        extra.append(f"--{key}")
        if sep and value.strip():
            extra.append(value.strip())
    return extra


def run_all(*, variant: str = "v4", slots: str = "", schema: str = "v2",
            force: bool = False, seed: int = 0, out_suffix: str = "",
            fit_args: str = "", overrides: list[str] | None = None,
            dry_run: bool = False, holdout: str = "auto") -> int:
    v = VARIANTS[variant]
    v2 = schema == "v2"
    out = ROOT / "tmp" / "grid_nz" / (v["out"] + ("_v2" if v2 else "") + out_suffix)
    logs = out / "logs"
    bundle = v["bundle"][:-4] + "_v2.bin" if v2 else v["bundle"]
    old = resolve_old(v["old"])
    common = ["--out", str(out), "--grid-limits", str(v.get("grid_limits", 63))]
    if not v.get("int_search"):
        common += ["--no-int-search"]
    common += ["--base-rounds", "1", "--polish-rounds", "1",
               *v["coef"], "--old-bundle", str(old), "--schema", schema,
               "--seed", str(seed), "--holdout", holdout]
    # 网格稀疏化：deadband 把 |v|<=n 的节点残差归零，lams 提供更强的平滑候选。
    # 网格只是注入链末端的局部修正器（405 节点、三线性插值），不该承担主映射。
    if v.get("grid_deadband"):
        common += ["--grid-deadband", str(v["grid_deadband"])]
    if v.get("lams"):
        common += ["--lams", v["lams"]]
    if v.get("cube_base"):
        common += ["--cube-base", v["cube_base"]]
    if v.get("layout"):
        common += ["--layout", v["layout"]]
    if v.get("dcp_base"):
        common += ["--dcp-base", v["dcp_base"]]
    if v.get("dcp_tone"):
        common += ["--dcp-tone", v["dcp_tone"]]
    if v.get("grid_model"):
        common += ["--grid-model", v["grid_model"]]
    if fit_args:
        common += shlex.split(fit_args)
    common += parse_set(overrides)
    wanted = ([int(x) for x in slots.split(",") if x.strip()]
              if slots else list(range(1, 19)))

    if not any((BRIDGE / name).exists() for name in ("sony_render.py", "sony_render.pyc")):
        print(f"bridge missing: {BRIDGE}", flush=True)
        return 1
    ARWS = arw_list()
    logs.mkdir(parents=True, exist_ok=True)
    print(f"variant {variant} [{schema}]: {' '.join(v['coef'])} | "
          f"out {out.name} | bundle {bundle} | old {old.name}", flush=True)
    sat = float(v.get("sat", 1.0))
    # 逐槽 sat：DCP 槽的控制量是 DCP 自带的色调曲线，不需要 cube 的补偿系数；
    # cube 槽（v6 里 5 个无 DCP 的槽）沿用 v5 的 0.70。
    sys.path.insert(0, str(IMPL))
    import look_layout  # noqa: E402
    from pipeline.targets import RAW_WHITE  # noqa: E402
    kinds = {slot: src[0] for slot, _, _, src in look_layout.LAYOUTS[v.get("layout", "cube")]}
    argv_log = {}
    anchor_slots = v.get("anchor_slots")
    for slot in wanted:
        use_anchor = (slot in set(anchor_slots) if anchor_slots is not None
                      else not v.get("fixed_white"))
        if not use_anchor:
            # v11：白点固定为物理常量（注入点入口的 camera-linear 归一化）
            white = RAW_WHITE
        else:
            white = ANCHORS[slot]
            # white 跨域：cube 槽的 white 是"曝光锚点"（display01 缩放）；DCP raw 槽
            # 的 white 是 RawDcpTarget 里的 RAW 白点分母。把 0.36-0.80 的 cube 锚点
            # 传给 DCP raw 会按 log2(anchor/0.25) 直接压暗（0.6-1.7EV）；full tone 尚能
            # 靠曲线拉回，color-only 没有曲线，观感发灰（v7 富士 9-16 实测 Y 0.37 vs
            # 源 0.475）。DCP raw 槽一律回到 RAW_WHITE，曝光交给 exposure_ev。
            if white is not None and kinds.get(slot) == "dcp" \
                    and v.get("dcp_base") == "raw":
                white = None
            # v9：DCP raw 槽用标定白点替换 RAW_WHITE（1-16；17/18 Ricoh 不参与标定）
            if white is None and v.get("calib_white") and slot in DCP_WHITE:
                white = DCP_WHITE[slot]
            if white is not None and v.get("ev"):
                white = white / (2.0 ** EXPOSURE_EV[slot])
        disp_ev = DISPLAY_EV.get(slot, 0.0) if v.get("ev") else 0.0
        slot_sat = float(v.get("sat_dcp", sat)) if kinds.get(slot) == "dcp" else sat
        tone_slot = ((v.get("dcp_tone_slot") or {}).get(slot)
                     if kinds.get(slot) == "dcp" else None)
        tag = (f"slot{slot:02d} white={white if white is None else round(white, 4)} "
               f"sat={slot_sat} ev={disp_ev:+.2f}"
               + (f" tone={tone_slot}" if tone_slot else ""))
        manifest = out / f"targetfit_Standard_{look_id(slot)}.json"
        if manifest.exists() and not (force or dry_run):
            print(f"skip {tag} (manifest exists)", flush=True)
            continue
        argv = [sys.executable, "-B", str(FIT18),
                "--slots", str(slot), *common, "--arw", *ARWS,
                "--target-sat", f"{slot_sat:.3f}", "--exposure-ev", f"{disp_ev:.3f}"]
        if white is not None:
            argv += ["--white-point", f"{white:.6f}"]
        if tone_slot:
            argv += ["--dcp-tone", tone_slot]
        # 逐槽 cube 基座：理光两槽复刻通过版，GR4 cube 仍挂 scene-linear
        slot_base = (v.get("cube_base_slot") or {}).get(slot)
        if slot_base:
            argv += ["--cube-base", slot_base]
        argv_log[f"{slot:02d}"] = argv
        if dry_run:
            print(" ".join(argv), flush=True)
            continue
        if not run(argv, logs / f"slot{slot:02d}.log", tag):
            print(f"ABORT at slot {slot}, see {logs / f'slot{slot:02d}.log'}", flush=True)
            return 1

    if not dry_run:
        (out / "argv.json").write_text(json.dumps(argv_log, ensure_ascii=False, indent=2),
                                       encoding="utf-8")
    if wanted != list(range(1, 19)):
        return 0

    # 全部 manifest 就位后，复用 manifest 打包（不再拟合）
    pack_argv = [sys.executable, "-B", str(FIT18),
                 "--resume", *common, "--arw", *ARWS, "--bundle-name", bundle,
                 "--white-point", "0.400", "--target-sat", f"{sat:.3f}"]
    if dry_run:
        print(" ".join(pack_argv), flush=True)
        return 0
    if not run(pack_argv, logs / "pack.log", "pack 18"):
        return 1

    src = out / "looks" / bundle
    raw = src.read_bytes()
    sys.path.insert(0, str(ROOT / "tools" / "look"))
    from look_schema import bundle_digest  # noqa: E402
    digest = bundle_digest(raw)
    dst = ROOT / "looks" / (f"{Path(bundle).stem}-{time.strftime('%m%d')}-"
                            f"{digest:08x}.bin")
    shutil.copyfile(src, dst)
    print(f"copied -> {dst.name} ({dst.stat().st_size} B) digest {digest:08x}",
          flush=True)
    magic, ver, count, size = struct.unpack_from("<8sIII", raw, 0)
    print(f"bundle {magic.decode()} v{ver} count={count} stride={size}", flush=True)
    print(f"{'slot':>4} {'id':14s} {'rev':>3} {'test':>6} {'all':>6} {'hold':>6} "
          f"{'grid_nz':>8} {'rows':>18} {'coef'}", flush=True)
    for slot in range(1, 19):
        lid = look_id(slot)
        fit = json.loads((out / f"{lid}.fit.json").read_text(encoding="utf-8"))
        rec = json.loads((out / f"{lid}.json").read_text(encoding="utf-8"))
        mat = rec["matrix"]
        rows = [sum(mat[0:3]), sum(mat[3:6]), sum(mat[6:9])]
        nz = sum(1 for x in rec["grid_1620"] for b in x.to_bytes(4, "little") if b)
        coef_show = rec.get("coef24", [None] * 8)[:8] if v2 else rec["coef"]
        hold = (fit.get("holdout") or {}).get("aggregate", {}).get("grid_de00_mean")
        hold_txt = f"{hold:6.2f}" if hold is not None else "   n/a"
        print(f"{slot:4d} {lid:14s} {fit['revision']:3d} "
              f"{fit['metrics']['test']['post']['de00_mean']:6.2f} "
              f"{fit['metrics']['all']['post']['de00_mean']:6.2f} "
              f"{hold_txt} "
              f"{nz:4d}/1215 {str(rows):>18} base={coef_show}", flush=True)
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--variant", choices=tuple(VARIANTS), default="v4",
                    help="v4（默认，显示域目标）| a | b | a2")
    ap.add_argument("--slots", default="", help="comma separated 1..18, default all")
    ap.add_argument("--schema", choices=("v1", "v2"), default="v2",
                    help="recipe schema; default v2 packs a 24-item coef "
                         "(base + Delta1/2), pass v1 to emit 8-coef entries")
    ap.add_argument("--force", action="store_true", help="ignore existing manifests")
    ap.add_argument("--seed", type=int, default=0, help="split/sampling seed")
    ap.add_argument("--out-suffix", default="",
                    help="append to the output directory name (isolate experiments)")
    ap.add_argument("--set", dest="overrides", action="append", default=[],
                    metavar="KEY=VALUE", help="覆盖 fit_18 参数，如 --set matrix-band=1014,1034")
    ap.add_argument("--fit-args", default="", help="（兼容旧用法）extra fit_18 flags 字符串")
    ap.add_argument("--dry-run", action="store_true", help="只打印每个槽的完整命令，不执行")
    ap.add_argument("--holdout", default="auto",
                    help="F1 留出集，默认 auto=baseline/holdout_2026；none 关闭")
    args = ap.parse_args()
    return run_all(variant=args.variant, slots=args.slots, schema=args.schema,
                   force=args.force, seed=args.seed, out_suffix=args.out_suffix,
                   fit_args=args.fit_args, overrides=args.overrides,
                   dry_run=args.dry_run, holdout=args.holdout)


def look_id(slot: int) -> str:
    ids = ["zv1m2-st", "zv1m2-pt", "zv1m2-nt", "zv1m2-fl", "sony-fl2", "sony-fl3",
           "zv1m2-in", "zv1m2-sh", "fuji-cc", "fuji-nc", "fuji-nn", "fuji-astia",
           "fuji-velvia", "fuji-pnh", "fuji-pns", "fuji-provia",
           "ricoh-gr-pos", "ricoh-gr-neg"]
    return ids[slot - 1]


if __name__ == "__main__":
    sys.path.insert(0, str(IMPL))
    raise SystemExit(main())
