"""对比 v12 baseline 与 coef 控制带 B/C 的单槽指标与有效 coef。"""
import json
import sys
from pathlib import Path

BASE = Path(r"e:\coding\sony\a7c_custom_lut")
sys.path.insert(0, str(BASE / "tools" / "look"))
from look_schema import _rot_dev  # noqa: E402

REF = [-32, -32, -32, -32, 128, 128, 128, 128]
LOOKS = {4: "zv1m2-fl", 8: "zv1m2-sh", 10: "fuji-nc"}
RUNS = {"A": "final_v12_v2", "B": "v12_bandB", "C": "v12_bandC"}


def coef_device(recipe):
    if "coef24" in recipe:
        base = _rot_dev(recipe["coef24"][:8])
        return [x + y for x, y in zip(base, REF)]
    return list(recipe["coef"])


def rail_hits(c):
    return sum(1 for v in c[:4] if v <= -240 or v >= 248) + \
        sum(1 for v in c[4:] if v <= 15 or v >= 248)


def main():
    for slot, look in LOOKS.items():
        print(f"\n=== slot {slot} {look}")
        for tag, dname in RUNS.items():
            d = BASE / "tmp" / "grid_nz" / dname
            rpath = d / f"{look}.json"
            fpath = d / f"{look}.fit.json"
            if not rpath.exists() or not fpath.exists():
                print(f"  {tag}: missing ({dname})")
                continue
            r = json.loads(rpath.read_text(encoding="utf-8"))
            f = json.loads(fpath.read_text(encoding="utf-8"))
            p = f["metrics"]["all"]["post"]
            c = coef_device(r)
            print(f"  {tag}: shear={c[:4]} gain={c[4:]} rail={rail_hits(c)} "
                  f"de00={p['de00_mean']:.3f}/{p['de00_p95']:.2f} "
                  f"dark={p['neutral_dark']['de00_mean']:.3f} "
                  f"skin={p['skin']['de00_mean']:.3f} "
                  f"hue95={p['hue_track']['p95_abs_deg']:.2f} "
                  f"sat={p['sat_ratio']['ratio']:.3f} "
                  f"replay={f['replay'].get('passed')}")


if __name__ == "__main__":
    main()
