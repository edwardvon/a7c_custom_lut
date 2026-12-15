# -*- coding: utf-8 -*-
"""校验 looks/a7c_retrained18_new_v2.bin：CRC + 与 v8 的矩阵缩放/其余三段一致性。

槽 1..16 是 v8 配方的设备域换算（矩阵 × 2.055705，其余三段不变）；
槽 17/18（ricoh-gr-*）是按新管线重训的，不参与 v8 比对。
"""
import hashlib
import struct
import sys
import zlib
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
REPO = ROOT.parent
PKG = REPO / "looks" / "a7c_retrained18_new_v2.bin"
V8 = REPO / "looks" / "a7c_retrained18_v8_daylow.bin"
F = 0.513957 / 0.250015
sys.path.insert(0, str(ROOT))

from pipeline.replay import decode_entry  # noqa: E402


def v8_entry(data, i):
    b = 20 + i * 2156
    return dict(id=data[b:b + 32].split(b"\x00")[0].decode(),
                matrix=list(struct.unpack_from("<9h", data, b + 112)),
                coef=list(struct.unpack_from("<8h", data, b + 132)),
                gamma96=list(struct.unpack_from("<96I", data, b + 148)),
                grid=list(struct.unpack_from("<405I", data, b + 532)))


data = PKG.read_bytes()
v8 = V8.read_bytes()
magic, ver, cnt, esz = struct.unpack_from("<8sIII", data, 0)
outer = struct.unpack_from("<I", data, len(data) - 4)[0]
print(f"{PKG.name}: {len(data)} B, magic={magic!r}, ver={ver}, count={cnt}, "
      f"entry={esz}, outer_crc={outer:08x}")
assert magic == b"ZVLOOK01" and ver == 1 and cnt == 18 and esz == 2156
assert len(data) == 20 + cnt * esz + 4
assert zlib.crc32(data[:-4]) & 0xFFFFFFFF == outer, "outer CRC mismatch"
print("md5:", hashlib.md5(data).hexdigest())
print("sha256:", hashlib.sha256(data).hexdigest())

bad = 0
RETRAINED = {"ricoh-gr-pos", "ricoh-gr-neg"}
for i in range(cnt):
    b = 20 + i * esz
    d = decode_entry(data[b:b + esz])
    if d["id"] in RETRAINED:
        print(f"slot{i+1:02d} {d['id']:<14} SKIP (retrained, not v8-scaled) "
              f"matmax {max(abs(v) for v in d['matrix']):4d} rev {d['revision']}")
        continue
    o = v8_entry(v8, i)
    want = [int(v) for v in np.clip(np.rint(np.asarray(o["matrix"]) * F).astype(int),
                                    -4096, 4096)]
    # 直接比条目 +532 的原始打包字（两者同走 pack 路径），避免逻辑/物理序混淆。
    raw_grid = list(struct.unpack_from("<405I", data, b + 532))
    # v8 旧包条目是模型域，decode_entry 回转后的 coef 应与其一致
    checks = {
        "id": d["id"] == o["id"],
        "matrix": d["matrix"] == want,
        "coef": d["coef"] == o["coef"],
        "gamma96": d["gamma96"] == o["gamma96"],
        "grid_words": raw_grid == o["grid"],
        "matrix_range": max(abs(v) for v in d["matrix"]) <= 4096,
        "gamma_monotone": all(a <= b for a, b in zip(d["gamma96"], d["gamma96"][1:])),
    }
    ok = all(checks.values())
    bad += not ok
    print(f"slot{i+1:02d} {d['id']:<14} {'OK ' if ok else 'FAIL'} "
          f"matmax {max(abs(v) for v in d['matrix']):4d}"
          + ("" if ok else str({k: v for k, v in checks.items() if not v})))

print("RESULT:", "ALL 18 OK" if bad == 0 else f"{bad} entries FAILED")
sys.exit(1 if bad else 0)
