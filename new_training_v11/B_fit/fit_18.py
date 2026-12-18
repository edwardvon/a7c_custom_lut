#!/usr/bin/env python3
"""Fit the 18 installed A7C looks with the new_training pipeline and pack them.

Unlike ``training/retrain_18.py`` (synthetic sRGB samples), every look here is
fitted on the nine real ARW scenes the acceptance run used, split by scene group.
The ProPhoto DXO cubes go through ``--cube-input prophoto``, the Fuji recipes
through ``--cube-input display`` (sRGB codes), and the two Ricoh looks through
``--dcp --dcp-tone full``.  Stage-1 matrix / MainGamma are refit per look
(``--fit-matrix --fit-gamma``) so each recipe keeps the same degrees of freedom
as v7/v8.

All ARWs are loaded once per process (``--cache-loads``) and each look writes its
own ``targetfit_*.json``; the recipes are then packed into a 18-entry bundle with
``pipeline.replay`` + ``tools/look/look_schema``.

    python new_training/B_fit/fit_18.py --out tmp/retrain18_new1_newpipe/out
    python new_training/B_fit/fit_18.py --slots 10 --out tmp/retrain18_new1_newpipe/out
"""
from __future__ import annotations

import argparse
import json
import sys
import time
import zlib

import numpy as np
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
REPO = ROOT.parent
for _p in (HERE, ROOT, REPO / "tools", REPO / "tools" / "look"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import fit_target  # noqa: E402
import look_layout  # noqa: E402
import look_schema  # noqa: E402
from pipeline import replay  # noqa: E402
from pipeline import meta_gate as MG  # noqa: E402
import calibrate_a7c as CAL  # noqa: E402

DEFAULT_ARWS = [
    "baseline/iso100.arw",
    "baseline/iso200.arw",
    "baseline/iso6400.arw",
    "baseline/iso100_lowlight.arw",
    "baseline/iso200_lowlight.arw",
    "baseline/iso6400_lowlight.arw",
    "tmp/shots/DSC09287.ARW",
    "tmp/shots/DSC09317.ARW",
    "tmp/shots/DSC09375.ARW",
]
DEFAULT_OLD_BUNDLE = REPO / "tmp" / "a7c_looks.installed.bak"
# F1 独立自然场景留出集（baseline 被 .gitignore 忽略，不进发布）
DEFAULT_HOLDOUT = REPO / "baseline" / "holdout_2026"


def resolve_holdout(value):
    """解析 --holdout：auto=默认留出集（不存在则空）；none/空=关闭；目录递归取 ARW。"""
    text = str(value or "").strip()
    if not text or text.lower() in ("none", "off"):
        return []
    if text.lower() == "auto":
        if not DEFAULT_HOLDOUT.is_dir():
            return []
        value = str(DEFAULT_HOLDOUT)
    p = Path(value)
    if p.is_dir():
        return sorted(q for q in p.rglob("*") if q.suffix.lower() == ".arw")
    if p.exists():
        return [p]
    raise SystemExit(f"holdout path not found: {value}")


def check_holdout_disjoint(train_arws, holdout):
    """留出帧不得同时出现在训练/切分集合里（会破坏 protect 隔离）。"""
    train = {Path(p).resolve() for p in train_arws}
    clash = sorted(str(p) for p in holdout if Path(p).resolve() in train)
    if clash:
        raise SystemExit(f"holdout overlaps training arws: {clash}")


def holdout_labels(holdout_manifest=None):
    """读取留出集 manifest 的 文件名 -> 场景标签 映射。"""
    path = Path(holdout_manifest) if holdout_manifest else DEFAULT_HOLDOUT / "holdout_2026.json"
    if not path.exists():
        return {}
    data = json.loads(path.read_text(encoding="utf-8"))
    return {f["file"]: f.get("label") for f in data.get("frames", [])}


def summarise_holdout(protect, labels=None, groups=None):
    """汇总 metrics['protect']：逐帧 + 像素加权/帧均值 ΔE00，并按 analysis_group 分层。"""
    if not protect:
        return None
    labels = labels or {}
    groups = groups or {}
    px = np.asarray([p["pixels"] for p in protect], np.float64)
    de = np.asarray([p["grid_de00"] for p in protect], np.float64)
    pre = np.asarray([p["pre_de00"] for p in protect], np.float64)
    total = float(px.sum()) or 1.0
    frames = []
    for p in protect:
        name = Path(p["arw"]).name
        frames.append(dict(
            file=name, label=labels.get(name), group=groups.get(name),
            t=p["t"], off_rel=p["off_rel"],
            pixels=p["pixels"], pre_de00=p["pre_de00"], grid_de00=p["grid_de00"],
            grid_de00_p95=p["grid_de00_p95"]))
    by_group = {}
    for g in sorted({f["group"] for f in frames if f["group"] is not None}):
        sel = [i for i, f in enumerate(frames) if f["group"] == g]
        gp = px[sel]
        gd = de[sel]
        gpre = pre[sel]
        gt = float(gp.sum()) or 1.0
        by_group[g] = dict(
            n_frames=len(sel), pixels=int(gp.sum()),
            pre_de00_mean=float((gpre * gp).sum() / gt),
            grid_de00_mean=float((gd * gp).sum() / gt),
            grid_de00_frame_mean=float(gd.mean()),
            grid_de00_frame_max=float(gd.max()),
        )
    return dict(
        frames=frames,
        aggregate=dict(
            n_frames=len(protect), pixels=int(px.sum()),
            pre_de00_mean=float((pre * px).sum() / total),
            grid_de00_mean=float((de * px).sum() / total),
            grid_de00_frame_mean=float(de.mean()),
            grid_de00_frame_p95=float(np.percentile(de, 95)),
            grid_de00_frame_max=float(de.max()),
            grid_de00_p95_mean=float(np.mean([p["grid_de00_p95"] for p in protect])),
        ),
        groups=by_group)


def auto_scene_map(arws):
    """按拍摄内容自动折叠同场景多曝光（docs/30-色彩与训练/31 E1/F1）。

    影棚三档 ISO（iso100/200/6400）同场景 → studio；低照三档 → lowlight；
    其余回收帧各自成组。原实现未传 --scene-map，导致 iso100 与 iso200/iso6400
    跨 train/test 泄漏。
    """
    mapping = {}
    for p in arws:
        path = Path(p)
        stem = path.stem.lower()
        if stem.startswith("iso") and stem[3:].isdigit():
            label = "studio"
        elif stem.startswith("iso") and stem.endswith("_lowlight"):
            label = "lowlight"
        else:
            label = path.stem
        for key in (path.name, str(path), str(path.resolve())):
            mapping[key] = label
    return mapping


def target_args(kind, path, args):
    if kind == "dcp":
        argv = ["--dcp", str(path), "--dcp-kelvin", str(args.dcp_kelvin),
                "--dcp-base", args.dcp_base]
        if args.dcp_tone:
            argv += ["--dcp-tone", args.dcp_tone]
        if getattr(args, "base_dcp", None):
            argv += ["--base-dcp", str(args.base_dcp)]
        return argv
    if kind == "cube_pp":
        argv = ["--cube", str(path), "--cube-input", "prophoto"]
    elif kind == "cube":
        # display sRGB 输入/输出（abpy 富士 cube、Snapseed、GR4 均属此类）
        argv = ["--cube", str(path), "--cube-input", "display"]
    else:
        raise ValueError(f"unsupported target kind {kind!r}")
    if getattr(args, "base_matrix", None):
        argv += ["--base-matrix", str(args.base_matrix)]
    return argv


def summarise(manifest, labels=None, holdout_groups=None):
    fit = manifest["fit"]
    metrics = manifest["metrics"]
    report = dict(
        fit_rms=fit["fit_rms"], best_lam=fit["best_lam"],
        grid_model=fit["grid_model"], grid_range=fit["grid_range"],
        replay=dict(passed=manifest["replay"].get("passed"),
                    entry_bytes=manifest["replay"].get("entry_bytes"),
                    crc32=manifest["replay"].get("crc32")),
        metrics={k: dict(pre=metrics[k]["pre"], post=metrics[k]["post"],
                         qualify=metrics[k]["qualify"])
                 for k in ("all", "train", "dev", "test")},
    )
    holdout = summarise_holdout(metrics.get("protect"), labels, holdout_groups)
    if holdout is not None:
        report["holdout"] = holdout
    if "base" in fit:
        report["base"] = dict(
            retrained=True, fit_matrix=fit["base"]["fit_matrix"],
            fit_gamma=fit["base"]["fit_gamma"], rounds=fit["base"]["rounds"],
            frozen_test=fit["base"]["frozen"]["pooled"]["test"]["post"],
            steps=[dict(before_rms=s["before_rms"], after_rms=s["after_rms"],
                        matrix_delta=s["matrix_delta"],
                        gamma_max_abs=s["gamma_max_abs"]) for s in fit["base"]["steps"]])
    if "integer_search" in fit:
        report["integer_search"] = dict(
            accepted=fit["integer_search"]["accepted"],
            before=fit["integer_search"]["before"],
            after=fit["integer_search"]["after"])
    # Upstream training/README plausibility gate: a clean ST-sRGB cube quantises
    # to Valid dE00 ~0.5-2.0; anything >5 usually means an input-space mismatch or
    # contrast beyond the 5x9x9 grid, not a better fit.
    post_all = metrics["all"]["post"]
    post_test = metrics["test"]["post"]
    audit = (manifest.get("target") or {}).get("audit") or {}
    reasons = []
    if float(post_all.get("de00_mean", 0.0)) > 5.0:
        reasons.append(f"all ΔE00 {post_all['de00_mean']:.2f} > 5.0: "
                       "check target input space / grid range")
    if float(post_test.get("de00_mean", 0.0)) > 5.0:
        reasons.append(f"test ΔE00 {post_test['de00_mean']:.2f} > 5.0")
    report["quality_gate"] = dict(
        valid_de00_all=float(post_all.get("de00_mean", 0.0)),
        valid_de00_test=float(post_test.get("de00_mean", 0.0)),
        level="warn" if reasons else "ok", reasons=reasons,
        target_audit=dict(ok=audit.get("ok"), warnings=audit.get("warnings", []),
                          notes=audit.get("notes", [])))
    report["endpoints"] = post_all.get("endpoints")
    return report


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=str(REPO / "tmp" / "retrain18_new1_newpipe" / "out"))
    ap.add_argument("--slots", default="", help="comma separated 1..18, default all")
    ap.add_argument("--arw", nargs="+", default=DEFAULT_ARWS)
    ap.add_argument("--scene-map", default="auto",
                    help="scene group map JSON；auto（默认）按内容折叠同场景多曝光，"
                         "none 退回一帧一组")
    ap.add_argument("--protect", nargs="*", default=[])
    ap.add_argument("--holdout", default="auto",
                    help="F1 独立自然场景留出集：默认 auto 指向 baseline/holdout_2026，"
                         "none 关闭，也可传目录或单文件；帧不参与切分/拟合，只做 protect 回放")
    ap.add_argument("--metadata-gate", choices=("strict", "warn", "off"), default="strict",
                    help="前段元数据门禁：strict 校验失败直接退出（默认），warn 仅记录，off 关闭")
    ap.add_argument("--style", default="Standard")
    ap.add_argument("--pack", default=None)
    ap.add_argument("--dcp-kelvin", type=float, default=5200.0)
    ap.add_argument("--layout", choices=("cube", "dcp", "adobe", "adobe-gr4",
                                         "cube-gr4", "snap-v12", "src18-fuji",
                                         "newsrc-v17"),
                    default="cube",
                    help="槽位目标来源表：cube（v4 现状）、dcp（Fuji 槽换 DCP）、"
                         "adobe（全部 18 槽换 DCP）、cube-gr4（v11）、snap-v12"
                         "（富士 6 槽 Snapseed cube + 2 槽 MTriton DCP）或 "
                         "src18-fuji（富士 8 槽 tools/looks-src-18 abpy cube，"
                         "display sRGB 输入）")
    ap.add_argument("--dcp-tone", choices=("full", "color-only"), default=None,
                    help="默认不指定：fit_target 按基座自动选（raw→full, edit→color-only）")
    ap.add_argument("--dcp-base", choices=("raw", "edit"), default="edit",
                    help="DCP 目标基座：edit 叠在 Edit 渲染上（旧默认），raw 直接渲染 raw")
    ap.add_argument("--base-dcp", default=None,
                    help="raw DCP 基座：与跨机型目标 DCP 配对的本机（A7C）Standard DCP，"
                         "用其 ColorMatrix 把相机 RGB 映射到共同线性场景空间，并按"
                         "（目标−本机）BaselineExposureOffset 相对曝光渲染")
    ap.add_argument("--base-matrix", default=None,
                    help="cube/LinearBase 基座：calibrate_base.py 生成的 3x3 矩阵 JSON，"
                         "把白平衡后的相机线性 RGB 校到线性 sRGB 再编码（默认不启用）")
    ap.add_argument("--cube-base", choices=("linear", "edit", "auto"), default="linear",
                    help="cube target base: linear (scene-linear, legacy), "
                         "edit (the camera's Edit render, i.e. the LUT's normal use), "
                         "or auto (per slot from look_layout.SLOT_DOMAIN, v11)")
    ap.add_argument("--old-bundle", default=str(DEFAULT_OLD_BUNDLE))
    ap.add_argument("--bundle-name", default="a7c_retrained18_new1.bin")
    ap.add_argument("--resume", action="store_true",
                    help="reuse an existing manifest instead of fitting that look again")
    ap.add_argument("--no-int-search", action="store_true")
    ap.add_argument("--synthetic", type=int, default=0,
                    help="extra display-sRGB coverage samples for the joint fit")
    ap.add_argument("--synthetic-weight", type=float, default=1.0,
                    help="weight of a synthetic sample relative to a real pixel")
    ap.add_argument("--synthetic-chroma-weight", type=float, default=0.0,
                    help="extra weight for saturated synthetic samples: 1 + k*(C*/ref)^2")
    ap.add_argument("--synthetic-chroma-ref", type=float, default=50.0,
                    help="CIELAB C* at which the extra synthetic weight equals k")
    ap.add_argument("--polish-rounds", type=int, default=1,
                    help="joint ΔE00 polish rounds of matrix+coef8+gamma")
    ap.add_argument("--polish-samples", type=int, default=3000,
                    help="train pixels used by the joint polish")
    ap.add_argument("--polish-nfev", type=int, default=180,
                    help="max_nfev per joint polish pass")
    ap.add_argument("--milp-samples", type=int, default=512,
                    help="train pixels used by the integer search surrogate")
    ap.add_argument("--base-rounds", type=int, default=2,
                    help="alternating base rounds when polish is disabled")
    ap.add_argument("--white-point", default="none",
                    help="exposure anchor forwarded to fit_target: none|auto|<float>")
    ap.add_argument("--target-sat", type=float, default=1.0,
                    help="scale the target's chroma about Rec.709 luma (1.0 = off)")
    ap.add_argument("--exposure-ev", type=float, default=0.0,
                    help="linear exposure applied to the target output (0 = off)")
    ap.add_argument("--schema", choices=("v1", "v2"), default="v2",
                    help="recipe schema (default v2: 24-item coef base+Delta1/2); "
                         "pass v1 to emit 8-coef entries")
    ap.add_argument("--calibration", default=str(CAL.DEFAULT_CALIB),
                    help="A7C v2 calibration JSON")
    ap.add_argument("--highlight-weight", type=float, default=1.0,
                    help="extra weight for target display luma >= --highlight-luma")
    ap.add_argument("--highlight-luma", type=float, default=0.8,
                    help="display-luma threshold for --highlight-weight")
    ap.add_argument("--grid-model", default=None,
                    help="stage-4 grid model: nonlinear|linear (default: fit_target default)")
    ap.add_argument("--stock-matrix", action="store_true",
                    help="keep stage-1 at the style pack matrix and let gamma/coef8/grid "
                         "absorb the look (no matrix gain scaling)")
    ap.add_argument("--coef-shear", type=int, default=None,
                    help="hard-clip the four coef8 shears to +-this")
    ap.add_argument("--coef-gain", default=None,
                    help="hard-clip the four coef8 gains to LO,HI")
    ap.add_argument("--matrix-band", default=None,
                    help="row-sum band for a fitted matrix (default fit_target: 900,1215)")
    ap.add_argument("--matrix-prior-weight", type=float, default=None,
                    help="soft prior pulling the fitted matrix to the style pack")
    ap.add_argument("--stage-weights", default="",
                    help="P1 two-stage polish 'L,C,H;L,C,H'")
    ap.add_argument("--neutral-floor", type=float, default=None,
                    help="P2 neutral ΔE00 weight floor in the tone stage")
    ap.add_argument("--grid-neutral-anchor", type=float, default=None,
                    help="P3 ridge pulling neutral-axis grid nodes to zero residual")
    ap.add_argument("--seed", type=int, default=0,
                    help="split/sampling seed (P4 stability runs)")
    ap.add_argument("--coef-identity", action="store_true",
                    help="hold coef8 at identity; gamma + grid carry the look")
    ap.add_argument("--coef-fixed", default=None,
                    help="hold coef8 at these 8 integers, e.g. 0,0,0,0,128,128,128,128 "
                         "(external plugin neutral)")
    ap.add_argument("--coef-dev", type=int, default=None,
                    help="clip coef8 to identity +-this (fine-tune band)")
    ap.add_argument("--coef-prior", default=None,
                    choices=("gain1", "identity", "none"),
                    help="joint-polish coef8 soft-prior anchor (default fit_target: gain1)")
    ap.add_argument("--f-scale", type=float, default=None,
                    help="soft-L1 scale for the joint polish (default fit_target: 2.5)")
    ap.add_argument("--grid-limits", type=float, default=None,
                    help="scale the 405 grid clip so the largest limit is this (45 stock, 63 max)")
    ap.add_argument("--lams", default=None,
                    help="comma separated grid regularizer candidates, e.g. 0.02,0.05,0.08"
                         " (default fit_target: 0.12,0.22,0.34,0.49)")
    ap.add_argument("--grid-deadband", type=int, default=0,
                    help="snap grid residuals with |v| <= this to 0 (sparser grid)")
    ap.add_argument("--refine-grid", type=int, default=0,
                    help="ΔE00 refinement of the integer 405 grid (L-BFGS-B iterations)")
    ap.add_argument("--refine-grid-max-delta", type=float, default=6.0,
                    help="max grid-unit move per node during ΔE00 refinement")
    ap.add_argument("--refine-grid-smooth", type=float, default=0.0,
                    help="Laplacian ridge on the grid change during ΔE00 refinement")
    ap.add_argument("--refine-grid-samples", type=int, default=60000,
                    help="train pixels per ΔE00 objective evaluation")
    ap.add_argument("--refine-grid-power", type=float, default=1.0,
                    help="power mean of ΔE00 during refinement (>1 targets the tail)")
    ap.add_argument("--refine-grid-mix", type=float, default=0.0,
                    help="blend of the ΔE00 tail term into the mean objective")
    args = ap.parse_args()

    layout = look_layout.LAYOUTS[args.layout]
    revisions = (look_layout.old_revisions(Path(args.old_bundle))
                 if Path(args.old_bundle).exists() else {})
    out = Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    arws = [str(Path(p).resolve()) for p in args.arw]
    holdout = resolve_holdout(args.holdout)
    check_holdout_disjoint(arws, holdout)
    holdout_resolved = [str(p.resolve()) for p in holdout]
    labels = holdout_labels()
    gate = None
    if args.metadata_gate != "off":
        gate = MG.run_gate(arws, holdout_resolved, style=args.style)
        for w in gate.get("warnings", []):
            print(f"[meta-gate][warn] {w}", flush=True)
        for e in gate.get("errors", []):
            print(f"[meta-gate][error] {e}", flush=True)
        if not gate.get("ok"):
            if args.metadata_gate == "strict":
                raise SystemExit("前段元数据门禁未通过（--metadata-gate warn 可降级为警告）")
            print("[meta-gate][warn] 门禁存在错误，按 --metadata-gate warn 继续", flush=True)
        else:
            print(f"[meta-gate] ok  train={len(gate['train']['frames'])}f "
                  f"holdout={len(gate['holdout']['frames'])}f"
                  + (f"  holdout组={len(gate['holdout']['groups']['analysis_group'])}"
                     if gate.get("holdout") else ""), flush=True)
    holdout_groups = gate["holdout"].get("by_file", {}) if gate else {}
    wanted = {int(x) for x in args.slots.split(",") if x.strip()}
    calib = CAL.load_calibration(args.calibration) if args.schema == "v2" else None
    scene_map_path = None
    if args.scene_map and args.scene_map != "none":
        if args.scene_map == "auto":
            scene_map_path = out / "scene_map.json"
            scene_map_path.write_text(
                json.dumps(auto_scene_map(arws), ensure_ascii=False, indent=1),
                encoding="utf-8")
        else:
            scene_map_path = Path(args.scene_map).resolve()

    recipes, rows = {}, []
    for slot, lid, name, src in layout:
        if wanted and slot not in wanted:
            continue
        kind, target = src
        manifest_path = out / f"targetfit_{args.style}_{lid}.json"
        t0 = time.time()
        if args.resume and manifest_path.exists():
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
            print(f"[{slot:2d}] {name:14s} resume {manifest_path.name}", flush=True)
        else:
            argv = [str(HERE / "fit_target.py"), "--arw", *arws, "--style", args.style,
                    "--out", str(out), "--group", lid, "--fit-matrix", "--fit-gamma",
                    "--cache-loads", "--seed", str(args.seed),
                    # DCP targets need the Edit render, which expects an image; the
                    # flat synthetic colour samples have no well-defined target there.
                    "--synthetic", str(0 if kind == "dcp" else args.synthetic),
                    "--synthetic-weight", str(args.synthetic_weight),
                    "--synthetic-chroma-weight", str(args.synthetic_chroma_weight),
                    "--synthetic-chroma-ref", str(args.synthetic_chroma_ref),
                    "--polish-rounds", str(args.polish_rounds),
                    "--polish-samples", str(args.polish_samples),
                    "--polish-nfev", str(args.polish_nfev),
                    "--milp-samples", str(args.milp_samples),
                    "--base-rounds", str(args.base_rounds),
                    "--white-point", str(args.white_point),
                    "--target-sat", str(args.target_sat),
                    "--exposure-ev", str(args.exposure_ev),
                    "--highlight-weight", str(args.highlight_weight),
                    "--highlight-luma", str(args.highlight_luma)]
            if scene_map_path is not None:
                argv += ["--scene-map", str(scene_map_path)]
            argv += target_args(kind, target, args)
            # auto：布局级覆盖优先，其次按作者域逐槽决定基座
            # （look_layout.cube_base_for / SLOT_DOMAIN）
            cube_base = args.cube_base
            if cube_base == "auto":
                cube_base = look_layout.cube_base_for(args.layout, slot)
            if cube_base != "linear":
                argv += ["--cube-base", cube_base]
            if args.schema == "v2":
                argv += ["--schema", "v2", "--calibration", str(args.calibration)]
            if args.grid_model:
                argv += ["--grid-model", args.grid_model]
            if args.stock_matrix:
                argv += ["--stock-matrix"]
            if args.coef_shear is not None:
                argv += ["--coef-shear", str(args.coef_shear)]
            if args.coef_gain:
                argv += ["--coef-gain", str(args.coef_gain)]
            if args.matrix_band:
                argv += ["--matrix-band", str(args.matrix_band)]
            if args.matrix_prior_weight is not None:
                argv += ["--matrix-prior-weight", str(args.matrix_prior_weight)]
            if args.stage_weights:
                argv += ["--stage-weights", args.stage_weights]
            if args.neutral_floor is not None:
                argv += ["--neutral-floor", str(args.neutral_floor)]
            if args.grid_neutral_anchor is not None:
                argv += ["--grid-neutral-anchor", str(args.grid_neutral_anchor)]
            if args.coef_identity:
                argv += ["--coef-identity"]
            if args.coef_fixed:
                argv += ["--coef-fixed", args.coef_fixed]
            if args.coef_dev is not None:
                argv += ["--coef-dev", str(args.coef_dev)]
            if args.coef_prior:
                argv += ["--coef-prior", args.coef_prior]
            if args.f_scale is not None:
                argv += ["--f-scale", str(args.f_scale)]
            if args.grid_limits is not None:
                argv += ["--grid-limits", str(args.grid_limits)]
            if args.lams:
                argv += ["--lams", args.lams]
            if args.grid_deadband:
                argv += ["--grid-deadband", str(args.grid_deadband)]
            if args.refine_grid:
                argv += ["--refine-grid", str(args.refine_grid),
                         "--refine-grid-max-delta", str(args.refine_grid_max_delta),
                         "--refine-grid-samples", str(args.refine_grid_samples),
                         "--refine-grid-power", str(args.refine_grid_power),
                         "--refine-grid-mix", str(args.refine_grid_mix)]
                if args.refine_grid_smooth:
                    argv += ["--refine-grid-smooth", str(args.refine_grid_smooth)]
            if args.pack:
                argv += ["--pack", args.pack]
            protect_all = [str(Path(p).resolve()) for p in args.protect] + holdout_resolved
            if protect_all:
                argv += ["--protect", *protect_all]
            if args.no_int_search:
                argv += ["--no-int-search"]
            saved = sys.argv
            sys.argv = argv
            try:
                fit_target.main()
            finally:
                sys.argv = saved
            manifest = json.loads(manifest_path.read_text(encoding="utf-8"))

        export = manifest["export"]
        prev = revisions.get(lid, {}).get("revision", 0)
        coef24 = None
        if calib is not None:
            reference_t = list(calib["reference_t"])
            base_model = [int(c) - int(t) for c, t in
                          zip(export["coef8"], CAL.rot_model(reference_t))]
            coef24 = base_model + list(calib["delta1"]) + list(calib["delta2"])
        recipe = replay.build_recipe(
            matrix_q10=export["matrix_q10"], coef8=export["coef8"],
            gamma96=export["gamma96"], grid=export["grid"],
            look_id=lid, name=name, revision=prev + 1, coef24=coef24)
        (out / f"{lid}.json").write_text(json.dumps(recipe, ensure_ascii=False, indent=1),
                                         encoding="utf-8")
        report = summarise(manifest, labels, holdout_groups)
        report.update(dict(slot=slot, source=str(target), source_kind=kind,
                           revision=prev + 1, seconds=round(time.time() - t0, 1),
                           target_fit=manifest["target"],
                           holdout_arws=holdout_resolved,
                           groups=manifest.get("data", {}).get("groups")))
        (out / f"{lid}.fit.json").write_text(json.dumps(report, ensure_ascii=False, indent=2),
                                             encoding="utf-8")
        recipes[slot] = recipe
        t = report["metrics"]["test"]["post"]["de00_mean"]
        a = report["metrics"]["all"]["post"]["de00_mean"]
        pre = report["metrics"]["all"]["pre"]["de00_mean"]
        hold = (report.get("holdout") or {}).get("aggregate", {})
        grid = np.asarray(manifest["fit"]["grid"])
        gnz = int(np.count_nonzero(grid))
        rows.append(dict(slot=slot, look=lid, name=name, de00_all=a, de00_test=t,
                         pre_all=pre, seconds=report["seconds"],
                         groups=report.get("groups"),
                         holdout_de00_mean=hold.get("grid_de00_mean"),
                         holdout_de00_frame_mean=hold.get("grid_de00_frame_mean"),
                         holdout_de00_frame_max=hold.get("grid_de00_frame_max"),
                         holdout_frames=hold.get("n_frames", 0),
                         holdout_groups={g: v.get("grid_de00_mean") for g, v in
                                         (report.get("holdout") or {}).get("groups", {}).items()},
                         grid_nz=gnz, grid_n=int(grid.size),
                         endpoints=report["endpoints"],
                         quality_gate=report["quality_gate"]["level"],
                         target_audit_ok=report["quality_gate"]["target_audit"]["ok"]))
        hold_txt = (f"  holdout {hold['grid_de00_mean']:5.2f} "
                    f"({hold['n_frames']}f)" if hold else "")
        print(f"[{slot:2d}] {name:14s} all dE00 {pre:5.2f} -> {a:5.2f}  test {t:5.2f}"
              f"{hold_txt}  "
              f"grid nz {gnz}/{grid.size}  "
              f"replay {'PASS' if report['replay']['passed'] else 'FAIL'}  "
              f"{report['seconds']}s", flush=True)

    if len(recipes) != len(layout):
        print(f"pack skipped: {len(recipes)}/{len(layout)} looks fitted", flush=True)
        return

    ordered = [recipes[slot] for slot, _, _, _ in layout]
    bundle = look_schema.pack_bundle(ordered)
    dest = out / "looks" / args.bundle_name
    dest.parent.mkdir(parents=True, exist_ok=True)
    dest.write_bytes(bundle)
    print(f"\n{dest}: {len(bundle)} bytes, {len(ordered)} looks, "
          f"CRC32 {zlib.crc32(bundle[:-4]) & 0xFFFFFFFF:08x}")
    bad = [r["look"] for r in rows
           if not json.loads((out / f"{r['look']}.fit.json")
                             .read_text(encoding="utf-8"))["replay"]["passed"]]
    if bad:
        print(f"replay FAILED for {bad}")
    summary = dict(bundle=str(dest), bundle_bytes=len(bundle),
                   bundle_crc32=f"{zlib.crc32(bundle[:-4]) & 0xFFFFFFFF:08x}",
                   arws=arws, style=args.style,
                   config=dict(dcp_base=args.dcp_base, base_dcp=args.base_dcp,
                               base_matrix=args.base_matrix,
                               synthetic=args.synthetic,
                               synthetic_weight=args.synthetic_weight,
                               synthetic_chroma_weight=args.synthetic_chroma_weight,
                               synthetic_chroma_ref=args.synthetic_chroma_ref,
                               polish_rounds=args.polish_rounds,
                               polish_samples=args.polish_samples,
                               milp_samples=args.milp_samples,
                               base_rounds=args.base_rounds,
                               white_point=args.white_point,
                               target_sat=args.target_sat,
                               exposure_ev=args.exposure_ev,
                               highlight_weight=args.highlight_weight,
                               highlight_luma=args.highlight_luma,
                               coef_prior=args.coef_prior,
                               f_scale=args.f_scale,
                               holdout=holdout_resolved,
                               metadata_gate=args.metadata_gate,
                               scene_map=(None if scene_map_path is None
                                          else str(scene_map_path))),
                   metadata_gate=gate,
                   looks=rows)
    (out / "summary.json").write_text(json.dumps(summary, ensure_ascii=False, indent=2),
                                      encoding="utf-8")
    print("wrote", out / "summary.json")


if __name__ == "__main__":
    main()
