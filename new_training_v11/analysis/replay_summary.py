# -*- coding: utf-8 -*-
"""打印 v12 基线与 refine_fail3 的 replay/指标对照。"""
import json
import os
import sys

BASE = r"e:\coding\sony\a7c_custom_lut\tmp\grid_nz\final_v12_v2"
NEW = r"e:\coding\sony\a7c_custom_lut\tmp\grid_nz\refine_fail3"

for name in sys.argv[1:] or ["fuji-nc", "fuji-velvia", "fuji-mtriton", "fuji-pns"]:
    for tag, d in (("base_v12", BASE), ("refine", NEW)):
        p = os.path.join(d, name + ".fit.json")
        if not os.path.exists(p):
            print(f"{name:14s} {tag:9s} missing")
            continue
        f = json.load(open(p, encoding="utf-8"))
        m = f["metrics"]["all"]["post"]
        r = f.get("replay", {})
        print("%-14s %-9s passed=%-5s de00 mean=%.3f p95=%.3f max=%.2f" % (
            name, tag, r.get("passed"), m["de00_mean"], m["de00_p95"], m["de00_max"]))
