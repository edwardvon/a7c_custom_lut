"""复用 final_v12_v2 的 argv，跑 coef 控制带 B/C 的受控 A/B。"""
import concurrent.futures
import json
import subprocess
import sys
from pathlib import Path

BASE = Path(r"e:\coding\sony\a7c_custom_lut")
ARGV_JSON = BASE / "tmp" / "grid_nz" / "final_v12_v2" / "argv.json"
TEMPLATE = json.loads(ARGV_JSON.read_text(encoding="utf-8"))["10"]

VARIANTS = {
    "B": ["--coef-shear", "224", "--coef-gain", "32,224"],
    "C": ["--coef-shear", "192", "--coef-gain", "40,200"],
}
SLOTS = [4, 8, 10]  # 4/6 是 v12 继承的 shear 贴边槽，8 是 gain=255 贴边槽，10 是 fuji-nc


def build_cmd(variant, slot):
    out = BASE / "tmp" / "grid_nz" / f"v12_band{variant}"
    out.mkdir(parents=True, exist_ok=True)
    cmd = list(TEMPLATE)
    i = cmd.index("--slots")
    cmd[i + 1] = str(slot)
    j = cmd.index("--out")
    cmd[j + 1] = str(out)
    cmd += VARIANTS[variant]
    return cmd, out


def run_one(job):
    variant, slot = job
    cmd, out = build_cmd(variant, slot)
    log = out / f"run_slot{slot}.log"
    with log.open("w", encoding="utf-8") as fh:
        rc = subprocess.call(cmd, stdout=fh, stderr=subprocess.STDOUT)
    return variant, slot, rc, str(log)


def main():
    jobs = [(v, s) for v in VARIANTS for s in SLOTS]
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        for variant, slot, rc, log in pool.map(run_one, jobs):
            print(f"{variant} slot{slot} rc={rc} log={log}", flush=True)


if __name__ == "__main__":
    main()
