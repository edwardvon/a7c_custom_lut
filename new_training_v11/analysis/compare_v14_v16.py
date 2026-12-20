#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""对比 v14 与 v16 富士 8 槽训练指标、门禁与包条目（只读）。

v16 = v14 其余 10 槽 manifest 原样复用，仅槽 9-16 换 tools/looks-src-18 的
abpy cube（display sRGB 输入 + scene-linear 基座 + 逐槽 ANCHORS 白点），
修正 v15 误用 linear 输入导致的整体压暗/暗部压死。因此：
  1. 逐槽打印 v14/v15/v16 对各自目标的拟合残差与 replay/qualify 门禁；
  2. 逐条比对 v14/v16 两个 bundle：槽 1-8/17/18 必须逐字节一致，槽 9-16 应不同。
"""
from __future__ import annotations

import glob
import hashlib
import json
import struct
import sys
import zlib
from pathlib import Path

REPO = Path(r"e:\coding\sony\a7c_custom_lut")
A = REPO / "tmp" / "grid_nz" / "final_v14_v2"
B = REPO / "tmp" / "grid_nz" / "final_v16_v2"
C = REPO / "tmp" / "grid_nz" / "final_v15_v2"
FUJI = [("fuji-cc", "ClassicChrome"), ("fuji-nc", "ClassicNeg"),
        ("fuji-nn", "NostalgicNeg"), ("fuji-astia", "Astia"),
        ("fuji-velvia", "Velvia"), ("fuji-pnh", "ProNegHi"),
        ("fuji-pns", "ProNegStd"), ("fuji-provia", "Provia")]
ALL_IDS = ["zv1m2-st", "zv1m2-pt", "zv1m2-nt", "zv1m2-fl", "sony-fl2", "sony-fl3",
           "zv1m2-in", "zv1m2-sh", "fuji-cc", "fuji-nc", "fuji-nn", "fuji-astia",
           "fuji-velvia", "fuji-pnh", "fuji-pns", "fuji-provia",
           "ricoh-gr-pos", "ricoh-gr-neg"]
ENTRY = 2204


def load(base: Path, lid: str):
    f = base / f"targetfit_Standard_{lid}.json"
    return json.loads(f.read_text(encoding="utf-8"))


def brief(d):
    m = d["metrics"]
    fit = d["fit"]
    q = m["all"].get("qualify")
    return dict(
        de00_all=m["all"]["post"]["de00_mean"], pre_all=m["all"]["pre"]["de00_mean"],
        de00_test=m["test"]["post"]["de00_mean"], pre_test=m["test"]["pre"]["de00_mean"],
        p95=m["all"]["post"]["de00_p95"], max=m["all"]["post"]["de00_max"],
        lam=fit["best_lam"], replay=d["replay"].get("passed"),
        qualify=(q.get("passed") if isinstance(q, dict) else q),
        src=Path(d["target"].get("path", "")).name,
        input_space=d["target"].get("input_space"),
        edit_base=d["target"].get("edit_base"),
        white=d["target"].get("base", {}).get("white_point"),
    )


def bundles():
    pa = sorted(glob.glob(str(REPO / "looks" / "a7c_retrained18_snap_v14_v2-*.bin")))
    pb = sorted(glob.glob(str(REPO / "looks" / "a7c_retrained18_src18_v16_v2-*.bin")))
    if not pa or not pb:
        raise SystemExit(f"bundle missing: v14={pa} v16={pb}")
    return Path(pa[-1]), Path(pb[-1])


def main():
    print("== 富士 8 槽拟合指标（对各自目标的残差，跨目标不直接比绝对值）==")
    rows = []
    for lid, name in FUJI:
        a, b = brief(load(A, lid)), brief(load(B, lid))
        c = brief(load(C, lid)) if (C / f"targetfit_Standard_{lid}.json").exists() else None
        rows.append((lid, a, b))
        print(f"{lid:12s} {name:13s} v14 all {a['de00_all']:.4f} test {a['de00_test']:.4f} "
              f"p95 {a['p95']:.2f} max {a['max']:.2f} replay {a['replay']} qual {a['qualify']}")
        if c:
            print(f"{'':12s} {'':13s} v15 all {c['de00_all']:.4f} test {c['de00_test']:.4f} "
                  f"p95 {c['p95']:.2f} max {c['max']:.2f} replay {c['replay']} "
                  f"qual {c['qualify']} (input={c['input_space']}, white={c['white']})")
        print(f"{'':12s} {'':13s} v16 all {b['de00_all']:.4f} test {b['de00_test']:.4f} "
              f"p95 {b['p95']:.2f} max {b['max']:.2f} replay {b['replay']} qual {b['qualify']}")
        print(f"{'':12s} {'':13s} src v14={a['src']} | v16={b['src']} "
              f"(input={b['input_space']}, edit_base={b['edit_base']}, white={b['white']})")
    n = len(rows)
    for tag, key in (("de00_all", "de00_all"), ("de00_test", "de00_test")):
        print(f"\n富士 8 槽均值 {tag}: v14 {sum(r[1][key] for r in rows)/n:.4f} "
              f"v16 {sum(r[2][key] for r in rows)/n:.4f}")
    print(f"replay 通过: v14 {sum(bool(r[1]['replay']) for r in rows)}/{n} "
          f"v16 {sum(bool(r[2]['replay']) for r in rows)}/{n}")

    print("\n== bundle 逐条比对 ==")
    pa, pb = bundles()
    ba, bb = pa.read_bytes(), pb.read_bytes()
    for tag, p, b in (("v14", pa, ba), ("v16", pb, bb)):
        magic, ver, cnt, esz = struct.unpack_from("<8sIII", b, 0)
        crc = struct.unpack_from("<I", b, len(b) - 4)[0]
        digest = zlib.crc32((bytearray(b[8:20]) + b"".join(
            b[20 + (i + 1) * esz - 4:20 + (i + 1) * esz] for i in range(cnt)))) & 0xFFFFFFFF
        print(f"{tag} {p.name}: {len(b)} B {magic.decode()} v{ver} count={cnt} "
              f"entry={esz} crc={crc:08x} digest=0x{digest:08x} "
              f"md5={hashlib.md5(b).hexdigest()} "
              f"sha256={hashlib.sha256(b).hexdigest()}")
    if esz != ENTRY or len(ba) != len(bb):
        raise SystemExit("entry layout mismatch")
    same, diff = [], []
    for i, lid in enumerate(ALL_IDS):
        ea = ba[20 + i * ENTRY:20 + (i + 1) * ENTRY]
        eb = bb[20 + i * ENTRY:20 + (i + 1) * ENTRY]
        (same if ea == eb else diff).append(f"{i + 1:02d}:{lid}")
    print(f"条目一致 ({len(same)}): {', '.join(same)}")
    print(f"条目不同 ({len(diff)}): {', '.join(diff)}")
    expect_same = {f"{i + 1:02d}:{lid}" for i, lid in enumerate(ALL_IDS) if not 8 <= i < 16}
    expect_diff = {f"{i + 1:02d}:{lid}" for i, lid in enumerate(ALL_IDS) if 8 <= i < 16}
    ok = set(same) == expect_same and set(diff) == expect_diff
    print("AB 隔离校验:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
