# -*- coding: utf-8 -*-
"""ZVE10 18-slot bundle (default-18-film.bin) offline analysis.

Q1: do the stored coef8 need R_{+1} (device lane rotation)?
Q2: how do these recipes render through the A7C new_training pipeline?

Renders (model domain, i.e. no rotation applied at render time):
    V1  = ZVE10 full recipe (matrix + gamma96 + coef8 + grid) on A7C front-end
    V1r = V1 with coef8 rotated R_{+1}
    V2  = A7C base pack (Standard matrix/gamma) + ZVE10 coef8 + ZVE10 grid
    V2r = V2 with coef8 rotated R_{+1}
    REF = ZVE10 reference implementation (training/pipeline_model.forward_four_stage)
          on the same input -> checks our pipeline renders the data faithfully.
"""
import json
import os
import struct
import sys
import time
import zlib
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

A7C = Path(__file__).resolve().parents[2]
ZVE = Path(os.environ.get("ZVE10_REPO", A7C.parent / "ZV-E10-Custom-LUT"))
if not (ZVE / "training").is_dir():
    raise SystemExit(f"ZVE10 repo not found: {ZVE} (set ZVE10_REPO)")
OUT = A7C / "tmp" / "p2_check"
BUNDLE = ZVE / "looks" / "bundles" / "default-18-film.bin"
ARW = A7C / "baseline" / "DSC09779.ARW"

for p in (A7C / "new_training", A7C / "tools", A7C / "tools" / "look"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import edit_truth as ET  # noqa: E402
import grid405 as G  # noqa: E402

sys.path.insert(0, str(ZVE / "training"))
import pipeline_model as ZM  # noqa: E402
import zve10_grid_forward as ZG  # noqa: E402

REF_T = [-32] * 4 + [128] * 4


def rot_plus1(c):
    c = [int(v) for v in c]
    return [c[1], c[2], c[3], c[0], c[5], c[6], c[7], c[4]]


def scale_mat(mat, f):
    """Stage-1 matrix * f (training domain -> A7C device domain), Q10 rounding."""
    return [int(np.clip(round(v * f), -4096, 4096)) for v in mat]


DEV_FACTOR = 2.055705  # A7C training white 0.513957 / device white 0.250015 (new_v2)


def decode_bundle(path):
    raw = path.read_bytes()
    magic, ver, cnt, esz = struct.unpack_from("<8sIII", raw, 0)
    if magic != b"ZVLOOK01" or ver != 2 or esz != 2204:
        raise SystemExit(f"unexpected header {magic!r} v{ver} entry={esz}")
    tail = struct.unpack_from("<I", raw, len(raw) - 4)[0]
    if zlib.crc32(raw[:-4]) & 0xFFFFFFFF != tail:
        raise SystemExit("bundle CRC mismatch")
    looks = []
    for i in range(cnt):
        e = raw[20 + i * esz:20 + (i + 1) * esz]
        if zlib.crc32(e[:-4]) & 0xFFFFFFFF != struct.unpack_from("<I", e, esz - 4)[0]:
            raise SystemExit(f"entry {i + 1} CRC mismatch")
        ident, name, rev, flags, *adj = struct.unpack_from("<32s64sIIbbbbBB2x", e, 0)
        coef24 = list(struct.unpack_from("<24h", e, 2152))
        coef8 = [min(max(v + t, lo), hi) for v, t, lo, hi in
                 zip(coef24[:8], REF_T, [-256] * 4 + [0] * 4, [255] * 8)]
        looks.append(dict(
            slot=i + 1,
            id=ident.split(b"\x00")[0].decode("utf-8", "replace"),
            name=name.split(b"\x00")[0].decode("utf-8", "replace"),
            revision=rev, grid_enabled=bool(flags & 1),
            matrix=list(struct.unpack_from("<9h", e, 112)),
            gamma96=list(struct.unpack_from("<96I", e, 148)),
            grid=ZG.decode_packed(e[532:532 + 1620]),
            coef8=coef8, coef24=coef24,
        ))
    return looks


def subsample(idx, n, seed=0):
    if idx.size <= n:
        return idx
    rng = np.random.default_rng(seed)
    return rng.choice(idx, size=n, replace=False)


def lab_stats(rgb01, lab8):
    lab = G.srgb_to_lab(lab8)
    c = np.hypot(lab[:, 1], lab[:, 2])
    return dict(meanL=float(lab[:, 0].mean()), meanC=float(c.mean()),
                clip8=float(np.mean((rgb01 <= 1e-6) | (rgb01 >= 1 - 1e-6))))


def lab_lch(lab):
    c = np.hypot(lab[:, 1], lab[:, 2])
    h = np.degrees(np.arctan2(lab[:, 2], lab[:, 1])) % 360.0
    return lab[:, 0], c, h


def hue_delta(lab_a, lab_b, sel):
    _, ca, ha = lab_lch(lab_a)
    _, cb, hb = lab_lch(lab_b)
    keep = sel & (ca > 15.0) & (cb > 15.0)
    if keep.sum() == 0:
        return 0.0, 0
    d = np.abs((ha[keep] - hb[keep] + 180.0) % 360.0 - 180.0)
    return float(d.mean()), int(keep.sum())


def render(flat, mat, gam, coef, grid, model="a7c"):
    if model == "a7c":
        y = ET.apply_gamma96(ET.apply_matrix(flat, mat), gam)
        y = ET.chroma_quantized(y, coef)
        if grid is not None:
            y = G.apply_grid(y, grid, "linear")
        return y
    return ZM.forward_four_stage(flat, mat, coef, gam, grid_405x3=grid)


def to_img(y, shape, width):
    im = (np.clip(y.reshape(shape), 0, 1) * 255.0).astype(np.uint8)
    img = Image.fromarray(im)
    h = max(1, round(img.height * width / img.width))
    return img.resize((width, h), Image.LANCZOS)


def draw_label(img, text):
    canvas = Image.new("RGB", (img.width, img.height + 16), (20, 20, 20))
    canvas.paste(img, (0, 16))
    ImageDraw.Draw(canvas).text((3, 3), text, fill=(235, 235, 235))
    return canvas


def sheet(images, cols, path, title):
    w = images[0].width
    h = max(i.height for i in images)
    rows = (len(images) + cols - 1) // cols
    canvas = Image.new("RGB", (cols * (w + 4) + 4, rows * (h + 4) + 24), (12, 12, 12))
    ImageDraw.Draw(canvas).text((6, 6), title, fill=(250, 250, 250))
    for k, im in enumerate(images):
        x = 4 + (k % cols) * (w + 4)
        y = 24 + (k // cols) * (h + 4)
        canvas.paste(im, (x, y))
    canvas.save(path)
    print("saved", path)


def main():
    t0 = time.time()
    looks = decode_bundle(BUNDLE)
    print(f"decoded {len(looks)} looks from {BUNDLE.name}")
    import pipeline.grid_perm as GP
    print("A7C grid permutation == ZVE10 permutation:",
          list(ZG.PERM) == list(GP.PERMUTATION))

    print("\n%-3s %-22s %-8s %s" % ("slot", "name", "grid", "coef8 / R+1(coef8)"))
    for lk in looks:
        print("%-4d %-22s %-8s %s" % (lk["slot"], lk["name"][:22],
                                      "yes" if lk["grid_enabled"] else "no",
                                      lk["coef8"]))
        print("%35s R+1 -> %s  same=%s" % ("", rot_plus1(lk["coef8"]),
                                           rot_plus1(lk["coef8"]) == lk["coef8"]))

    # ---------------------------------------------------------------- pixels
    # A7C device-domain base: decode our current pack and take the Standard slot.
    import pipeline.replay as RP
    a7c_path = A7C / "looks" / "a7c_retrained18_new_v2.bin"
    raw = a7c_path.read_bytes()
    magic, ver, cnt, esz = struct.unpack_from("<8sIII", raw, 0)
    ours = [RP.decode_entry(raw[20 + i * esz:20 + (i + 1) * esz]) for i in range(cnt)]
    base = next(a for a in ours if a["name"].strip().upper() == "ST")
    print("A7C base = slot %r (device domain), %d slots in %s"
          % (base["name"], cnt, a7c_path.name))

    lin, _, _ = ET.load(ARW, "Standard", scale=8)
    shape = np.asarray(lin).shape
    flat_hi = (np.asarray(lin, np.float64) / ET.FULL14).reshape(-1, 3)
    idx = subsample(np.arange(flat_hi.shape[0]), 250000)
    flat = flat_hi[idx]
    ref8 = np.clip(flat * 255.0, 0, 255)
    ref_lab = G.srgb_to_lab(ref8)

    rows = []
    for lk in looks:
        g = np.asarray(lk["grid"], np.int64) if lk["grid_enabled"] else None
        v1 = render(flat, lk["matrix"], lk["gamma96"], lk["coef8"], g)
        v1s = render(flat, scale_mat(lk["matrix"], DEV_FACTOR), lk["gamma96"], lk["coef8"], g)
        v1r = render(flat, lk["matrix"], lk["gamma96"], rot_plus1(lk["coef8"]), g)
        v2 = render(flat, base["matrix"], base["gamma96"], lk["coef8"], g)
        v2r = render(flat, base["matrix"], base["gamma96"], rot_plus1(lk["coef8"]), g)
        zref = render(flat, lk["matrix"], lk["gamma96"], lk["coef8"], g, model="zve10")

        def de(a, b):
            la = G.srgb_to_lab(np.clip(a * 255.0, 0, 255))
            lb = G.srgb_to_lab(np.clip(b * 255.0, 0, 255))
            d = np.linalg.norm(la - lb, axis=1)
            return float(d.mean()), float(np.percentile(d, 95))

        fid = de(v1, zref)
        rot1 = de(v1, v1r)
        rot2 = de(v2, v2r)
        tr = de(v1, v2)
        blue = (flat[:, 2] > flat[:, 0]) & (flat[:, 2] > flat[:, 1]) & (flat[:, 2] > 0.02)
        h_rot, nb = hue_delta(G.srgb_to_lab(np.clip(v2 * 255.0, 0, 255)),
                              G.srgb_to_lab(np.clip(v2r * 255.0, 0, 255)), blue)
        s1, s2 = lab_stats(v1, v1 * 255), lab_stats(v2, v2 * 255)
        ss = lab_stats(v1s, v1s * 255)
        rows.append(dict(slot=lk["slot"], id=lk["id"], name=lk["name"],
                         fid_mean=fid[0], fid_p95=fid[1],
                         rot_full_mean=rot1[0], rot_full_p95=rot1[1],
                         rot_base_mean=rot2[0], rot_base_p95=rot2[1],
                         transplant_mean=tr[0], transplant_p95=tr[1],
                         blue_hue_rot=h_rot, blue_px=nb,
                         v1_meanL=s1["meanL"], v2_meanL=s2["meanL"],
                         v1s_meanL=ss["meanL"],
                         v1_meanC=s1["meanC"], v2_meanC=s2["meanC"],
                         v1s_meanC=ss["meanC"],
                         v2_clip=s2["clip8"]))
        print("slot %2d %-20s fid %.2f | rot(full) %.2f | rot(base) %.2f | "
              "V1->V2 %.2f | L* raw %.1f scaled %.1f | blue dH %.1f deg (%d px)"
              % (lk["slot"], lk["name"][:20], fid[0], rot1[0], rot2[0], tr[0],
                 s1["meanL"], ss["meanL"], h_rot, nb))

    print("\nmean: fid %.2f  rot(full) %.2f  rot(base) %.2f  transplant %.2f"
          % (np.mean([r["fid_mean"] for r in rows]),
             np.mean([r["rot_full_mean"] for r in rows]),
             np.mean([r["rot_base_mean"] for r in rows]),
             np.mean([r["transplant_mean"] for r in rows])))
    print("mean L*: V1 %.1f  V1x%.3f %.1f  V2 %.1f (input %.1f)"
          % (np.mean([r["v1_meanL"] for r in rows]), DEV_FACTOR,
             np.mean([r["v1s_meanL"] for r in rows]),
             np.mean([r["v2_meanL"] for r in rows]), np.mean(ref_lab[:, 0])))
    print("mean C*: V1 %.1f V2 %.1f (input %.1f)"
          % (np.mean([r["v1_meanC"] for r in rows]),
             np.mean([r["v2_meanC"] for r in rows]), np.mean(np.hypot(ref_lab[:, 1], ref_lab[:, 2]))))

    (OUT / "zve10_18_analysis.json").write_text(
        json.dumps(dict(bundle=str(BUNDLE), arw=str(ARW), rows=rows), indent=2),
        encoding="utf-8")

    # ---------------------------------------------------------------- contact sheets
    lin4, _, _ = ET.load(ARW, "Standard", scale=4)
    shape4 = np.asarray(lin4).shape
    flat4 = (np.asarray(lin4, np.float64) / ET.FULL14).reshape(-1, 3)
    thumbs_v1, thumbs_v2 = [], []
    for lk in looks:
        g = np.asarray(lk["grid"], np.int64) if lk["grid_enabled"] else None
        v1 = render(flat4, lk["matrix"], lk["gamma96"], lk["coef8"], g)
        v2 = render(flat4, base["matrix"], base["gamma96"], lk["coef8"], g)
        thumbs_v1.append(draw_label(to_img(v1, shape4, 260), "%d %s" % (lk["slot"], lk["name"][:16])))
        thumbs_v2.append(draw_label(to_img(v2, shape4, 260), "%d %s" % (lk["slot"], lk["name"][:16])))
    sheet(thumbs_v1, 6, OUT / "zve10_18_v1_sheet.png", "V1: ZVE10 full recipe (model domain) on A7C front-end")
    sheet(thumbs_v2, 6, OUT / "zve10_18_v2_sheet.png", "V2: A7C ST base (device domain) + ZVE10 coef8+grid")

    # rot panel on the two looks with the largest rot sensitivity
    worst = sorted(rows, key=lambda r: r["rot_base_mean"], reverse=True)[:2]
    panels = []
    for wr in worst:
        lk = looks[wr["slot"] - 1]
        g = np.asarray(lk["grid"], np.int64) if lk["grid_enabled"] else None
        v2 = render(flat4, base["matrix"], base["gamma96"], lk["coef8"], g)
        v2r = render(flat4, base["matrix"], base["gamma96"], rot_plus1(lk["coef8"]), g)
        panels.append(draw_label(to_img(v2, shape4, 420), "%d %s  model domain" % (lk["slot"], lk["name"][:16])))
        panels.append(draw_label(to_img(v2r, shape4, 420), "%d %s  +R+1" % (lk["slot"], lk["name"][:16])))
    sheet(panels, 2, OUT / "zve10_rot_panel.png", "rot sensitivity (A7C base + ZVE10 look)")

    # ------------------------------------------------ our current A7C 18-look pack
    print("\nA7C current pack %s: %d slots" % (a7c_path.name, cnt))

    def norm(s):
        k = "".join(ch for ch in s.lower() if ch.isalnum())
        return k.replace("positivefilm", "positive").replace("negativefilm", "negative")

    ours_by = {norm(a["name"]): a for a in ours}
    pairs, cmp_rows = [], []
    for lk in looks:
        ae = ours_by.get(norm(lk["name"]))
        if ae is None:
            print("slot %2d %-20s (no matching look in A7C pack)" % (lk["slot"], lk["name"][:20]))
            continue
        y_ours = ET.apply_gamma96(ET.apply_matrix(flat, ae["matrix"]), ae["gamma96"])
        y_ours = ET.chroma_quantized(y_ours, ae["coef"])
        y_ours = G.apply_grid(y_ours, ae["grid"], "linear")
        g = np.asarray(lk["grid"], np.int64) if lk["grid_enabled"] else None
        v1 = render(flat, lk["matrix"], lk["gamma96"], lk["coef8"], g)
        v1s = render(flat, scale_mat(lk["matrix"], DEV_FACTOR), lk["gamma96"], lk["coef8"], g)
        v2 = render(flat, base["matrix"], base["gamma96"], lk["coef8"], g)
        l_lab = G.srgb_to_lab(np.clip(y_ours * 255.0, 0, 255))
        la = G.srgb_to_lab(np.clip(v1 * 255.0, 0, 255))
        ls = G.srgb_to_lab(np.clip(v1s * 255.0, 0, 255))
        lb = G.srgb_to_lab(np.clip(v2 * 255.0, 0, 255))
        d1 = np.linalg.norm(la - l_lab, axis=1)
        ds = np.linalg.norm(ls - l_lab, axis=1)
        d2 = np.linalg.norm(lb - l_lab, axis=1)
        cmp_rows.append(dict(slot=lk["slot"], zve10=lk["name"], a7c=ae["name"],
                             de76_raw_mean=float(d1.mean()), de76_raw_p95=float(np.percentile(d1, 95)),
                             de76_scaled_mean=float(ds.mean()), de76_scaled_p95=float(np.percentile(ds, 95)),
                             de76_v2_mean=float(d2.mean()), de76_v2_p95=float(np.percentile(d2, 95)),
                             a7c_meanL=float(l_lab[:, 0].mean()),
                             scaled_meanL=float(ls[:, 0].mean()),
                             v2_meanL=float(lb[:, 0].mean()),
                             a7c_meanC=float(np.hypot(l_lab[:, 1], l_lab[:, 2]).mean()),
                             scaled_meanC=float(np.hypot(ls[:, 1], ls[:, 2]).mean()),
                             v2_meanC=float(np.hypot(lb[:, 1], lb[:, 2]).mean())))
        print("slot %2d %-20s vs %-20s  dE76 raw %.2f  xdev %.2f  STbase+look %.2f"
              % (lk["slot"], lk["name"][:20], ae["name"][:20], d1.mean(), ds.mean(), d2.mean()))

        yo = render(flat4, ae["matrix"], ae["gamma96"], ae["coef"], ae["grid"])
        v24 = render(flat4, base["matrix"], base["gamma96"], lk["coef8"],
                     np.asarray(lk["grid"], np.int64) if lk["grid_enabled"] else None)
        v14 = render(flat4, lk["matrix"], lk["gamma96"], lk["coef8"],
                     np.asarray(lk["grid"], np.int64) if lk["grid_enabled"] else None)
        v1s4 = render(flat4, scale_mat(lk["matrix"], DEV_FACTOR), lk["gamma96"], lk["coef8"],
                      np.asarray(lk["grid"], np.int64) if lk["grid_enabled"] else None)
        ims = [to_img(yo, shape4, 170), to_img(v1s4, shape4, 170),
               to_img(v24, shape4, 170), to_img(v14, shape4, 170)]
        pair = Image.new("RGB", (sum(i.width for i in ims) + 12, ims[0].height + 16), (20, 20, 20))
        x = 0
        for im in ims:
            pair.paste(im, (x, 16))
            x += im.width + 4
        ImageDraw.Draw(pair).text((3, 3), "%d %s  [A7C pack | ZVE10 xdev | ZVE10 on ST base | ZVE10 raw]"
                                  % (lk["slot"], lk["name"][:14]), fill=(235, 235, 235))
        pairs.append(pair)
    if pairs:
        sheet(pairs, 3, OUT / "zve10_vs_a7c_pack.png",
              "per cell: our new_v2 | ZVE10 recipe xdf | ZVE10 coef+grid on A7C ST base | ZVE10 raw")
    if cmp_rows:
        print("mean dE76 vs our new_v2 (matched looks):  raw %.2f  xdev %.2f  STbase+look %.2f"
              % (np.mean([c["de76_raw_mean"] for c in cmp_rows]),
                 np.mean([c["de76_scaled_mean"] for c in cmp_rows]),
                 np.mean([c["de76_v2_mean"] for c in cmp_rows])))
    (OUT / "zve10_vs_a7c_pack.json").write_text(
        json.dumps(cmp_rows, indent=2), encoding="utf-8")

    print("done in %.1fs" % (time.time() - t0))


if __name__ == "__main__":
    main()
