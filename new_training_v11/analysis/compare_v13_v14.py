#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""对比 v13(linear) 与 v14(nonlinear) 全 18 槽逐槽拟合指标（只读）。

读取 tmp/grid_nz/final_v13_v2 与 final_v14_v2 下每槽 *.fit.json 的 metrics.post，
输出逐槽对比表、均值/胜槽数与 replay/qualify 门禁状态。
"""
from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(r"e:\coding\sony\a7c_custom_lut\tmp\grid_nz")
A = ROOT / "final_v13_v2"
B = ROOT / "final_v14_v2"
LOOKS = [
    "zv1m2-st", "zv1m2-pt", "zv1m2-nt", "zv1m2-fl", "zv1m2-in", "zv1m2-sh",
    "sony-fl2", "sony-fl3", "fuji-astia", "fuji-cc", "fuji-nc", "fuji-nn",
    "fuji-pnh", "fuji-pns", "fuji-provia", "fuji-velvia",
    "ricoh-gr-pos", "ricoh-gr-neg",
]


def load(base: Path, look: str):
    f = base / f"{look}.fit.json"
    if not f.exists():
        return None
    d = json.loads(f.read_text(encoding="utf-8"))
    out = {"model": d.get("grid_model"), "lam": d.get("best_lam"),
           "replay": d.get("replay", {}).get("passed")}
    for sp in ("all", "test"):
        p = d["metrics"][sp]["post"]
        q = d["metrics"][sp].get("qualify", {})
        out[sp] = dict(de00=p["de00_mean"], p95=p["de00_p95"],
                       de76=p["de76_mean"], mae8=p["mae8"],
                       qualify=q.get("passed") if isinstance(q, dict) else q)
    return out


def main():
    rows = []
    for i, look in enumerate(LOOKS, 1):
        a, b = load(A, look), load(B, look)
        if a is None or b is None:
            print(f"slot{i:02d} {look:13s} 缺失: v13={a is not None} v14={b is not None}")
            continue
        d_all = b["all"]["de00"] - a["all"]["de00"]
        d_test = b["test"]["de00"] - a["test"]["de00"]
        rows.append((i, look, a, b, d_all, d_test))
        print(f"slot{i:02d} {look:13s} "
              f"all {a['all']['de00']:.4f}->{b['all']['de00']:.4f} ({d_all:+.4f}) "
              f"test {a['test']['de00']:.4f}->{b['test']['de00']:.4f} ({d_test:+.4f}) "
              f"de76 {a['all']['de76']:.4f}->{b['all']['de76']:.4f} "
              f"lam {a['lam']}->{b['lam']} "
              f"replay {a['replay']}->{b['replay']} "
              f"qualify {a['all']['qualify']}->{b['all']['qualify']}")
    if not rows:
        print("无可对比槽")
        return 1
    n = len(rows)
    mean_a = sum(r[2]["all"]["de00"] for r in rows) / n
    mean_b = sum(r[3]["all"]["de00"] for r in rows) / n
    test_a = sum(r[2]["test"]["de00"] for r in rows) / n
    test_b = sum(r[3]["test"]["de00"] for r in rows) / n
    win = sum(1 for r in rows if r[5] < 0)
    print(f"\n{n} 槽平均 de00_all {mean_a:.4f} -> {mean_b:.4f} ({mean_b - mean_a:+.4f})")
    print(f"{n} 槽平均 de00_test {test_a:.4f} -> {test_b:.4f} ({test_b - test_a:+.4f})")
    print(f"test 更优槽数: {win}/{n}")
    print(f"replay 通过: v13 {sum(1 for r in rows if r[2]['replay'])}/{n} "
          f"v14 {sum(1 for r in rows if r[3]['replay'])}/{n}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
