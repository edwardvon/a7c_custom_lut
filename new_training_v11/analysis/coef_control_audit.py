"""只读核对：各轮训练产物的 coef8 取值范围、控制参数与拟合指标。"""
import json
import pathlib
import sys

ROOT = pathlib.Path(r"e:\coding\sony\a7c_custom_lut")
REF = [-32, -32, -32, -32, 128, 128, 128, 128]
IDENT = [-42, -86, -42, -86, 64, 64, 64, 64]


def walk_cmds(x, out):
    if isinstance(x, list) and x and isinstance(x[0], str):
        out.append(x)
    elif isinstance(x, dict):
        for v in x.values():
            walk_cmds(v, out)


def recipe_coef(r):
    if "coef24" in r:
        base = r["coef24"][:8]
        return [b + t for b, t in zip(base, REF)]  # 模型域有效 coef8（= 原 C，T 对旋转不变）
    return r.get("coef")


def main():
    nz = ROOT / "tmp" / "grid_nz"
    for d in sorted(nz.glob("final_*")):
        cmds = []
        argv = d / "argv.json"
        if argv.exists():
            try:
                walk_cmds(json.loads(argv.read_text(encoding="utf-8")), cmds)
            except Exception:
                pass
        c = cmds[0] if cmds else []

        def get(flag, default="-"):
            return c[c.index(flag) + 1] if flag in c else default

        coefs = {}
        for p in sorted(d.glob("*.json")):
            if p.name.endswith(".fit.json"):
                continue
            try:
                r = json.loads(p.read_text(encoding="utf-8"))
            except Exception:
                continue
            coef = recipe_coef(r)
            if coef:
                coefs[p.stem] = coef
        fits = []
        for p in sorted(d.glob("*.fit.json")):
            try:
                r = json.loads(p.read_text(encoding="utf-8"))
            except Exception:
                continue
            de = r.get("metrics", {}).get("all", {}).get("post", {}).get("de00_mean")
            if de is not None:
                fits.append(de)
        vals = list(coefs.values())
        if vals:
            lo = [min(v[k] for v in vals) for k in range(8)]
            hi = [max(v[k] for v in vals) for k in range(8)]
            dev = [max(abs(v[k] - IDENT[k]) for v in vals) for k in range(8)]
        else:
            lo = hi = dev = None
        mean = round(sum(fits) / len(fits), 3) if fits else None
        print(
            f"{d.name:26s} n={len(vals):2d} de={mean} "
            f"shear={get('--coef-shear')} gain={get('--coef-gain')} "
            f"dev={get('--coef-dev')} ident={('--coef-identity' in c)} "
            f"fixed={get('--coef-fixed')} prior={get('--coef-prior')}"
        )
        if lo:
            print("   lo", lo, "hi", hi, "max|coef-ident|", dev)


if __name__ == "__main__":
    main()
