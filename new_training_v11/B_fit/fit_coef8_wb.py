#!/usr/bin/env python3
"""Low-order model of the 8 chroma coefficients vs the per-shot WB parameters.

The Edit legacy chain runs its chroma stage in a YCbCr space whose weights are
blended from the white balance (MakerNote 0x7841..0x7848).  The four-stage model
uses fixed weights, so one coef8 only holds for one WB.  Here coef8 is regressed
on the 1-D WB coordinate implied by ``ycc_params``:

    t = <ycc - ycc_day, ycc_tung - ycc_day> / ||ycc_tung - ycc_day||^2
    coef8(t) = c0 + c1 t + c2 t^2        (rounded to integers on export)

Two solves are reported: a least-squares regression on per-point coef8 (coefficient
space) and a joint pixel-space fit of the same polynomial over all WB points.  The
deployed degree/method is chosen on the synthetic intermediate points, which
neither method was fitted on.

Training targets are synthetic camera-RGB samples through the Edit teacher; the
real frames are only used to validate the resulting coefficients.

    python new_training/B_fit/fit_coef8_wb.py [--style Standard] [--samples 60000] [--out DIR]
    python new_training/B_fit/fit_coef8_wb.py --extra tmp/shots/DSC09159.ARW
"""
import argparse
import json
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
REPO = ROOT.parent
for _p in (HERE, ROOT, REPO / "tools", REPO / "tools" / "look"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import edit_truth as ET  # noqa: E402
import fit_grid_synthetic as FS  # noqa: E402
import grid405 as G  # noqa: E402
import sony_render as R  # noqa: E402
from pipeline.wb_poly import design, joint_poly, stage3_rms  # noqa: E402

DEFAULT_GROUPS = [
    dict(tag="daylight", table="baseline/iso100.arw",
         frames=["baseline/iso100.arw", "baseline/iso200.arw", "baseline/iso6400.arw"]),
    dict(tag="tungsten", table="baseline/iso100_lowlight.arw",
         frames=["baseline/iso100_lowlight.arw", "baseline/iso200_lowlight.arw",
                 "baseline/iso6400_lowlight.arw", "tmp/shots/DSC09287.ARW"]),
    dict(tag="DSC09317", table="tmp/shots/DSC09317.ARW", frames=["tmp/shots/DSC09317.ARW"]),
    dict(tag="DSC09375", table="tmp/shots/DSC09375.ARW", frames=["tmp/shots/DSC09375.ARW"]),
]
INTERMEDIATE = (0.4, 0.6, 0.8)


def load_table(arw, style):
    looks = R.load_looks(arw)
    look = R.Look(style, looks)
    return np.asarray(look.ycc_params, np.float64), look, looks


def fit_at(cam, full, mq10, g96, coef8, lams):
    """Fit a grid for a candidate coef8 on already-sampled synthetic pixels."""
    pre = ET.student_prefix(cam * ET.FULL14, mq10, g96, coef8)
    lum = full @ ET.MODEL_LUMA
    train, tune = FS.split(lum, 0.67, 0, 120000, 60000)
    lam, grid = G.fit_grid(pre, full, train, tune, grid_model="nonlinear", lams=lams)
    post = G.apply_grid(pre, grid, "nonlinear")
    a, b, c = ET.to8(pre[tune]), ET.to8(post[tune]), ET.to8(full[tune])
    return dict(best_lam=float(lam), grid=grid,
                grid_range=[int(grid.min()), int(grid.max())],
                pre_de76=float(G.delta_e76(a, c).mean()),
                post_de76=float(G.delta_e76(b, c).mean()))


def load_groups(path):
    """WB groups from JSON (list of tag/table/frames) or the built-in defaults."""
    if not path:
        return DEFAULT_GROUPS
    groups = json.loads(Path(path).read_text(encoding="utf-8"))
    if len(groups) < 2:
        raise SystemExit("--groups needs at least a daylight and a tungsten group")
    return groups


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--style", default="Standard")
    ap.add_argument("--samples", type=int, default=60000)
    ap.add_argument("--coef-sample", type=int, default=40000)
    ap.add_argument("--joint-sample", type=int, default=6000,
                    help="pixels per WB point for the joint polynomial pixel fit")
    ap.add_argument("--no-joint", action="store_true",
                    help="skip the joint pixel fit, keep only the coefficient regression")
    ap.add_argument("--lams", default="0.12,0.22,0.34")
    ap.add_argument("--scale", type=int, default=8)
    ap.add_argument("--out", help="output directory under the repository root (JSON)")
    ap.add_argument("--extra", nargs="*", default=[],
                    help="real ARWs to validate out of sample (never used for fitting)")
    ap.add_argument("--groups",
                    help="JSON list of {tag,table,frames} WB groups "
                         "(default: built-in daylight/tungsten + two real shots)")
    ap.add_argument("--shared-grid", action="store_true",
                    help="also fit one 405 grid over all WB points and compare it")
    args = ap.parse_args()
    lams = tuple(float(v) for v in args.lams.split(","))
    if args.out:
        out = Path(args.out).resolve()
        if ET.REPO not in out.parents and out != ET.REPO:
            raise SystemExit(f"--out must stay under {ET.REPO}")

    version, sha = ET.edit_build()
    groups = load_groups(args.groups)
    y_day, look, looks = load_table(groups[0]["table"], args.style)
    mq10 = ET.matrix_q10(looks[args.style])
    g96 = ET.sample_gamma96(look.gamma)

    # Every group shares stage-1/2 tables; only ycc_params may differ.
    for g in groups:
        y, lk, lks = load_table(g["table"], args.style)
        if not np.array_equal(ET.matrix_q10(lks[args.style]), mq10):
            raise SystemExit(f"matrix differs for {g['tag']}")
        if not np.array_equal(ET.sample_gamma96(lk.gamma), g96):
            raise SystemExit(f"gamma differs for {g['tag']}")
        g["ycc"] = y
    y_tung = groups[1]["ycc"]
    axis = y_tung - y_day
    t_of = lambda y: float((y - y_day) @ axis / (axis @ axis))
    for g in groups:
        g["t"] = t_of(g["ycc"])

    m = np.asarray(mq10, np.float64).reshape(3, 3) / 1024.0
    cam = FS.sample_camera(args.samples, 0, np.linalg.inv(m))
    lin = (cam * ET.FULL14).reshape(-1, 1, 3)

    points = sorted([g["t"] for g in groups] + list(INTERMEDIATE))
    pts = []
    for t in points:
        look.ycc_params = [int(round(v)) for v in y_day + t * axis]
        teacher = ET.teacher_stages(look, lin)
        tgt3 = np.stack([p.astype(np.float64) for p in teacher["rgb14"]], -1).reshape(-1, 3) / ET.FULL14
        full = np.asarray(look.render(lin), np.float64).reshape(-1, 3) / ET.FULL14
        valid = ((tgt3.min(axis=1) > 0.0) & (tgt3.max(axis=1) < 1.0)
                 & (full.min(axis=1) > 0.0) & (full.max(axis=1) < 1.0))
        s2 = ET.apply_gamma96(ET.apply_matrix(cam[valid], mq10), g96)
        coef8, rms = ET.fit_coef8(s2, tgt3[valid], sample=args.coef_sample, seed=0)
        train, tune = FS.split(full[valid] @ ET.MODEL_LUMA, 0.67, 0, 120000, 60000)
        ref = fit_at(cam[valid], full[valid], mq10, g96, coef8, lams)
        pts.append(dict(t=float(t), n=int(valid.sum()), coef8=coef8, fit_rms=float(rms),
                        cam=cam[valid], full=full[valid], tgt3=tgt3[valid], ref=ref,
                        train=int(len(train)), tune=int(len(tune))))
        print(f"t={t:5.3f}  n={valid.sum():6d}  coef8 {coef8.tolist()}  "
              f"rms {rms:.4f}  ref post dE76 {ref['post_de76']:.3f}")

    obs = [p for p in pts if any(abs(p["t"] - g["t"]) < 1e-9 for g in groups)]
    inter = [p for p in pts if not any(abs(p["t"] - g["t"]) < 1e-9 for g in groups)]
    obs_t = np.array([p["t"] for p in obs])
    obs_y = np.stack([p["coef8"] for p in obs]).astype(np.float64)

    models = {}
    for deg in (1, 2):
        poly = np.linalg.lstsq(design(obs_t, deg), obs_y, rcond=None)[0]
        loo = []
        for i in range(len(obs)):
            keep = np.arange(len(obs)) != i
            p = np.linalg.lstsq(design(obs_t[keep], deg), obs_y[keep], rcond=None)[0]
            pred = design(obs_t[i], deg) @ p
            loo.append(dict(t=float(obs_t[i]),
                            max_abs=int(np.abs(np.rint(pred) - obs_y[i]).max()),
                            coef_pred=[int(v) for v in np.rint(pred).ravel()],
                            coef_opt=[int(v) for v in obs_y[i]]))
        models[deg] = dict(poly=poly.tolist(), loo=loo,
                           loo_max=max(r["max_abs"] for r in loo))
        print(f"deg {deg}: LOO max |coef err| = {models[deg]['loo_max']}  "
              f"poly {np.round(poly, 3).tolist()}")

    # Joint pixel-space fit: one polynomial, solved against all observed WB points
    # at once.  Regression above matches coefficients; this matches pixels.
    joint = {}
    if not args.no_joint:
        for deg in (1, 2):
            poly_j, rms_j = joint_poly(obs, mq10, g96, deg,
                                       models[deg]["poly"], args.joint_sample)
            joint[deg] = dict(poly=poly_j.tolist(), fit_rms=rms_j)
            print(f"deg {deg}: joint pixel fit rms {rms_j:.6f}  "
                  f"poly {np.round(poly_j, 3).tolist()}")

    # Pick (degree, method) on the synthetic points neither method was fitted on.
    candidates = []
    for deg in (1, 2):
        reg = [stage3_rms(p, models[deg]["poly"], deg, mq10, g96) for p in inter]
        candidates.append((float(np.mean(reg)) if reg else np.inf, deg, "regression"))
        if deg in joint:
            jnt = [stage3_rms(p, joint[deg]["poly"], deg, mq10, g96) for p in inter]
            candidates.append((float(np.mean(jnt)) if jnt else np.inf, deg, "joint"))
    _, dep_deg, dep_method = min(candidates, key=lambda c: (c[0], c[2] != "regression"))
    if dep_method == "joint":
        models[dep_deg]["regression_poly"] = models[dep_deg]["poly"]
        models[dep_deg]["poly"] = joint[dep_deg]["poly"]
        models[dep_deg]["joint_rms"] = joint[dep_deg]["fit_rms"]
    dep = np.asarray(models[dep_deg]["poly"])
    for score, deg, method in sorted(candidates):
        print(f"  candidate deg {deg} {method:10s} intermediate stage-3 rms {score:.6f}")
    print(f"deployed poly order {dep_deg} ({dep_method})")

    # Cross-check: a quadratic through all seven (four WB + three synthetic) points.
    all_t = np.array([p["t"] for p in pts])
    all_y = np.stack([p["coef8"] for p in pts]).astype(np.float64)
    poly2_all = np.linalg.lstsq(design(all_t, 2), all_y, rcond=None)[0]
    res2_obs = np.abs(design(obs_t, 2) @ poly2_all - obs_y).max(axis=1)
    print("deg 2 on all 7 pts: |resid| at observed WBs =",
          [int(round(v)) for v in res2_obs])

    inter = [p for p in pts if not any(abs(p["t"] - g["t"]) < 1e-9 for g in groups)]
    for p in inter:
        pred = np.rint(design(p["t"], dep_deg) @ dep).ravel().astype(np.int64)
        m_pred = fit_at(p["cam"], p["full"], mq10, g96, pred, lams)
        p["pred_coef8"] = pred
        p["pred"] = m_pred
        print(f"t={p['t']:5.3f}  coef8 opt {p['coef8'].tolist()}  pred {pred.tolist()}  "
              f"dE76 ref {p['ref']['post_de76']:.3f} vs pred {m_pred['post_de76']:.3f}")

    # Deployed model: polynomial over the WB axis, evaluated on real frames.
    for g in groups:
        g["pred_coef8"] = np.rint(design(g["t"], dep_deg) @ dep).ravel().astype(np.int64)
        obs_p = next(p for p in obs if abs(p["t"] - g["t"]) < 1e-9)
        g["grid_fit"] = fit_at(obs_p["cam"], obs_p["full"], mq10, g96, g["pred_coef8"], lams)
        g["frames_eval"] = []
        for arw in g["frames"]:
            y, _, _ = load_table(arw, args.style)
            coef_frame = np.rint(design(t_of(y), dep_deg) @ dep).ravel().astype(np.int64)
            r = FS.evaluate(arw, args.style, coef_frame, g["grid_fit"]["grid"], "nonlinear", args.scale)
            g["frames_eval"].append(r)
            print(f"{Path(arw).name:24s} t={t_of(y):5.3f}  coef {coef_frame.tolist()}  "
                  f"pre dE76 {r['pre_de76']:.3f}  grid dE76 {r['grid_de76']:.3f}")

    # Out-of-sample check: real ARWs whose WB is not one of the four training groups.
    # Fit the optimal coef8 at each one's own ycc_params, compare with the deployed
    # polynomial, then run the full four-stage model on the real pixels.
    extras = []
    for arw in args.extra:
        y, lk, lks = load_table(arw, args.style)
        gamma_ok = np.array_equal(ET.sample_gamma96(lk.gamma), g96)
        look.ycc_params = [int(round(v)) for v in y]
        teacher = ET.teacher_stages(look, lin)
        tgt3 = np.stack([p.astype(np.float64) for p in teacher["rgb14"]], -1).reshape(-1, 3) / ET.FULL14
        full = np.asarray(look.render(lin), np.float64).reshape(-1, 3) / ET.FULL14
        valid = ((tgt3.min(axis=1) > 0.0) & (tgt3.max(axis=1) < 1.0)
                 & (full.min(axis=1) > 0.0) & (full.max(axis=1) < 1.0))
        s2 = ET.apply_gamma96(ET.apply_matrix(cam[valid], mq10), g96)
        coef_opt, rms = ET.fit_coef8(s2, tgt3[valid], sample=args.coef_sample, seed=0)
        t = t_of(y)
        pred = np.rint(design(t, dep_deg) @ dep).ravel().astype(np.int64)
        off = float(np.linalg.norm((y - y_day) - t * axis))
        ref = fit_at(cam[valid], full[valid], mq10, g96, coef_opt, lams)
        dep_fit = fit_at(cam[valid], full[valid], mq10, g96, pred, lams)
        r = FS.evaluate(arw, args.style, pred, dep_fit["grid"], "nonlinear", args.scale)
        dmax = int(np.abs(pred - coef_opt).max())
        extras.append(dict(arw=arw, t=float(t), offaxis=off,
                           offaxis_rel=off / float(np.linalg.norm(axis)),
                           gamma_ok=bool(gamma_ok), fit_rms=float(rms),
                           coef_opt=[int(v) for v in coef_opt],
                           coef_pred=[int(v) for v in pred], coef_max_abs=dmax,
                           ref_post_de76=ref["post_de76"],
                           pred_post_de76=dep_fit["post_de76"], frame=r))
        print(f"{Path(arw).name:24s} t={t:5.3f} off {off:6.2f} "
              f"({off / float(np.linalg.norm(axis)):.3f})  gamma_ok {gamma_ok}  "
              f"|pred-opt| {dmax:2d}  ref dE76 {ref['post_de76']:.3f}  "
              f"grid dE76 {r['grid_de76']:.3f}")

    # Optional: one 405 grid for the whole axis.  Stage 3 already removes the
    # WB-dependent chroma, so the pre -> full residual should be WB-invariant.
    shared = None
    if args.shared_grid:
        parts, tr, tu, off = [], [], [], 0
        for p in pts:
            pre_p = ET.student_prefix(p["cam"] * ET.FULL14, mq10, g96, p["coef8"])
            t_p, u_p = FS.split(p["full"] @ ET.MODEL_LUMA, 0.67, 0,
                                min(20000, 120000), min(10000, 60000))
            parts.append((pre_p, p["full"]))
            tr.append(t_p + off)
            tu.append(u_p + off)
            off += len(pre_p)
        pre_all = np.vstack([q[0] for q in parts])
        full_all = np.vstack([q[1] for q in parts])
        train_all, tune_all = np.concatenate(tr), np.concatenate(tu)
        lam_s, grid_s = G.fit_grid(pre_all, full_all, train_all, tune_all,
                                   grid_model="nonlinear", lams=lams)
        scores = []
        for p in pts:
            pre_p = ET.student_prefix(p["cam"] * ET.FULL14, mq10, g96, p["coef8"])
            _, u_p = FS.split(p["full"] @ ET.MODEL_LUMA, 0.67, 0, 120000, 60000)
            post_p = G.apply_grid(pre_p, grid_s, "nonlinear")
            a, b, c = ET.to8(pre_p[u_p]), ET.to8(post_p[u_p]), ET.to8(p["full"][u_p])
            scores.append(dict(t=p["t"], per_de76=float(p["ref"]["post_de76"]),
                               shared_de76=float(G.delta_e76(b, c).mean())))
        shared = dict(best_lam=float(lam_s), grid_range=[int(grid_s.min()), int(grid_s.max())],
                      train=int(len(train_all)), tune=int(len(tune_all)), points=scores)
        print(f"\nshared 405 grid: lam {lam_s}  range {shared['grid_range']}  "
              f"train {shared['train']} tune {shared['tune']}")
        for s in scores:
            print(f"  t={s['t']:5.3f}  per-point dE76 {s['per_de76']:.3f}  "
                  f"shared {s['shared_de76']:.3f}")
        for g in groups:
            g["shared_frames_eval"] = []
            for arw in g["frames"]:
                y, _, _ = load_table(arw, args.style)
                coef_frame = np.rint(design(t_of(y), dep_deg) @ dep).ravel().astype(np.int64)
                r = FS.evaluate(arw, args.style, coef_frame, grid_s, "nonlinear", args.scale)
                g["shared_frames_eval"].append(r)
                print(f"  {Path(arw).name:24s} shared grid dE76 {r['grid_de76']:.3f}")

    if args.out:
        data = dict(style=args.style, edit_version=version, edit_arm64_sha256=sha,
                    table=dict(matrix_q10=[int(v) for v in mq10],
                               gamma96=[int(v) for v in g96]),
                    axis=dict(y_day=[float(v) for v in y_day],
                              direction=[float(v) for v in axis],
                              denom=float(axis @ axis)),
                    groups=[dict(tag=g["tag"], t=float(g["t"]),
                                 ycc=[float(v) for v in g["ycc"]],
                                 coef8=[int(v) for v in g["pred_coef8"]],
                                 frames_eval=g["frames_eval"],
                                 shared_frames_eval=g.get("shared_frames_eval")) for g in groups],
                    observed=[dict(t=p["t"], coef8=[int(v) for v in p["coef8"]],
                                   fit_rms=p["fit_rms"],
                                   ref_post_de76=p["ref"]["post_de76"]) for p in obs],
                    intermediate=[dict(t=p["t"], coef8=[int(v) for v in p["coef8"]],
                                       pred_coef8=[int(v) for v in p["pred_coef8"]],
                                       ref_post_de76=p["ref"]["post_de76"],
                                       pred_post_de76=p["pred"]["post_de76"]) for p in inter],
                    models={str(k): dict(loo_max=v["loo_max"], loo=v["loo"],
                                         poly=[[float(x) for x in row] for row in v["poly"]])
                            for k, v in models.items()},
                    deg2_all_poly=[[float(x) for x in row] for row in poly2_all],
                    deg2_all_resid_observed=[int(round(v)) for v in res2_obs],
                    deployed_deg=dep_deg, deployed_method=dep_method,
                    joint_models={str(k): dict(fit_rms=v["fit_rms"],
                                               poly=[[float(x) for x in row]
                                                     for row in v["poly"]])
                                  for k, v in joint.items()},
                    extra=extras,
                    shared_grid=(dict(shared, grid=[[int(v) for v in row] for row in grid_s])
                                 if shared else None))
        out.mkdir(parents=True, exist_ok=True)
        path = out / f"coef8_wb_{args.style}.json"
        path.write_text(json.dumps(data, indent=1), encoding="utf-8")
        print(f"\nwrote {path}")


if __name__ == "__main__":
    main()
