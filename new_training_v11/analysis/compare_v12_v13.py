"""对比 v12 与 v13（coef 控制带）全部 18 槽的 de00 与 coef 贴边。"""
import json
import sys
from pathlib import Path

BASE = Path(r"e:\coding\sony\a7c_custom_lut")
sys.path.insert(0, str(BASE / "tools" / "look"))
from look_schema import _rot_dev  # noqa: E402

REF = [-32, -32, -32, -32, 128, 128, 128, 128]
DIRS = {"v12": BASE / "tmp" / "grid_nz" / "final_v12_v2",
        "v13": BASE / "tmp" / "grid_nz" / "final_v13_v2"}
IDS = ["zv1m2-st", "zv1m2-pt", "zv1m2-nt", "zv1m2-fl", "sony-fl2", "sony-fl3",
       "zv1m2-in", "zv1m2-sh", "fuji-cc", "fuji-nc", "fuji-nn", "fuji-astia",
       "fuji-velvia", "fuji-pnh", "fuji-pns", "fuji-provia",
       "ricoh-gr-pos", "ricoh-gr-neg"]


def rail(c):
    return sum(1 for v in c[:4] if v <= -240 or v >= 248) + \
        sum(1 for v in c[4:] if v <= 15 or v >= 248)


def load(tag, look):
    d = DIRS[tag]
    rec = json.loads((d / f"{look}.json").read_text(encoding="utf-8"))
    fit = json.loads((d / f"{look}.fit.json").read_text(encoding="utf-8"))
    c = [x + y for x, y in zip(_rot_dev(rec["coef24"][:8]), REF)]
    p = fit["metrics"]["all"]["post"]
    return c, rail(c), p["de00_mean"], p["de00_p95"], p["skin"]["de00_mean"], \
        p["hue_track"]["p95_abs_deg"], p["sat_ratio"]["ratio"]


def main():
    print(f"{'slot':>4} {'id':14s} {'de00 A':>6} {'de00 C':>6} {'p95 A':>5} {'p95 C':>5} "
          f"{'skin A':>6} {'skin C':>6} {'hue A':>5} {'hue C':>5} {'railA':>5} {'railC':>5}")
    for i, look in enumerate(IDS, 1):
        a = load("v12", look)
        b = load("v13", look)
        print(f"{i:4d} {look:14s} {a[2]:6.3f} {b[2]:6.3f} {a[3]:5.2f} {b[3]:5.2f} "
              f"{a[4]:6.3f} {b[4]:6.3f} {a[5]:5.2f} {b[5]:5.2f} {a[1]:5d} {b[1]:5d}")


if __name__ == "__main__":
    main()
