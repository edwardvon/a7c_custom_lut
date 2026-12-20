"""并行跑 v13（v12 + coef 控制带）全部 18 槽，再调用 run_18 打包。

复用 run_18.py --dry-run 生成的逐槽命令，3 路并发以缩短墙钟时间。
"""
import concurrent.futures
import json
import os
import subprocess
import sys
from pathlib import Path

BASE = Path(r"e:\coding\sony\a7c_custom_lut")
B_FIT = BASE / "new_training_v11" / "B_fit"
RUN18 = B_FIT / "run_18.py"
OUT = BASE / "tmp" / "grid_nz" / "final_v13_v2"
sys.path.insert(0, str(B_FIT))
import run_18 as R  # noqa: E402


def dry_commands():
    proc = subprocess.run([sys.executable, "-B", str(RUN18), "--variant", "v13",
                           "--dry-run"], capture_output=True, text=True, cwd=str(BASE))
    cmds = []
    for line in proc.stdout.splitlines():
        if "fit_18.py" in line and "--resume" not in line and "--slots" in line:
            cmds.append(line.split())
    if len(cmds) != 18:
        raise SystemExit(f"expected 18 commands, got {len(cmds)}")
    return cmds


def run_one(cmd):
    slot = cmd[cmd.index("--slots") + 1]
    log = OUT / "logs" / f"slot{int(slot):02d}.log"
    env = dict(os.environ, SONY_LOOK_BRIDGE=str(R.BRIDGE))
    with log.open("w", encoding="utf-8") as fh:
        rc = subprocess.call(cmd, stdout=fh, stderr=subprocess.STDOUT, cwd=str(BASE), env=env)
    return slot, rc


def main():
    (OUT / "logs").mkdir(parents=True, exist_ok=True)
    cmds = dry_commands()
    with concurrent.futures.ThreadPoolExecutor(max_workers=3) as pool:
        for slot, rc in pool.map(run_one, cmds):
            print(f"slot {slot} rc={rc}", flush=True)
        results = list(pool.map(lambda c: None, []))
    missing = [s for s in range(1, 19)
               if not (OUT / f"targetfit_Standard_{R.look_id(s)}.json").exists()]
    if missing:
        raise SystemExit(f"missing manifests: {missing}")
    rc = subprocess.call([sys.executable, "-B", str(RUN18), "--variant", "v13"],
                         cwd=str(BASE))
    print(f"pack rc={rc}", flush=True)
    sys.exit(rc)


if __name__ == "__main__":
    main()
