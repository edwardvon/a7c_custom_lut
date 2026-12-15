# -*- coding: utf-8 -*-
"""把 v8 配方换算到 new_v1 的曝光域：stage1 矩阵 × f，其余四段不变。

v8 训练域的白点是 0.513957，设备域（new_v1 实测曝光正确）是 0.250015。
stage1 是纯线性矩阵，所以 v8(2.0557·x) ≡ (2.0557·M)(x)，只需缩放矩阵，
gamma96 / coef8 / 405 格点原样保留，输出逐像素一致（仅矩阵取整误差）。
"""
import struct
import sys
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
REPO = ROOT.parent
for p in (ROOT, ROOT / "B_fit", REPO / "tools", REPO / "tools" / "look"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import look_layout  # noqa: E402
import look_schema  # noqa: E402
from pipeline import replay  # noqa: E402

V8 = REPO / "looks" / "a7c_retrained18_v8_daylow.bin"
OUT = REPO / "tmp" / "newv2_matrixscale"
F = 0.513957 / 0.250015
NAMES = {lid: name for _, lid, name, _ in look_layout.LAYOUT}


def read_entry(data, i):
    b = 20 + i * 2156
    lid = data[b:b + 32].split(b"\x00")[0].decode()
    name = data[b + 32:b + 96].split(b"\x00")[0].decode()
    rev, flags = struct.unpack_from("<II", data, b + 96)
    mat = list(struct.unpack_from("<9h", data, b + 112))
    dev_coef = list(struct.unpack_from("<8h", data, b + 132))
    gamma = list(struct.unpack_from("<96I", data, b + 148))
    grid = replay.unpack_grid(struct.unpack_from("<405I", data, b + 532))
    # v8 包是旧口径：条目里的 coef 直接就是模型域，不做 R 还原。
    coef = list(dev_coef)
    return dict(lid=lid, name=name, rev=rev, flags=flags, mat=mat, coef=coef,
                gamma=gamma, grid=grid)


def main():
    data = V8.read_bytes()
    cnt = struct.unpack_from("<I", data, 12)[0]
    print(f"v8 entries {cnt}  f={F:.6f}")
    recipes = []
    for i in range(cnt):
        e = read_entry(data, i)
        mat = np.clip(np.rint(np.asarray(e["mat"], np.float64) * F).astype(int),
                      -4096, 4096)
        recipes.append(dict(
            schema="zve10-look/1", id=e["lid"], name=e["name"], revision=e["rev"] + 1,
            matrix=[int(v) for v in mat], coef=[int(v) for v in e["coef"]],
            gamma96=[int(v) for v in e["gamma"]],
            grid_enabled=bool(e["flags"] & 1),
            grid_1620=replay.pack_grid(e["grid"]),
            defaults=dict(contrast=0, highlights=0, shadows=0, fade=0,
                          saturation=0, strength10=10)))
        print(f"  {e['lid']:14s} rev {e['rev']}->{e['rev'] + 1}  "
              f"mat max {int(np.abs(mat).max())}")
    bundle = look_schema.pack_bundle(recipes)
    OUT.mkdir(parents=True, exist_ok=True)
    dst = OUT / "a7c_retrained18_new_v2.bin"
    dst.write_bytes(bundle)
    print(f"wrote {dst}  {len(bundle)} B")

    # 校验：补包头 CRC，再逐条独立解码，矩阵=缩放值，其余三项与 v8 完全一致
    import zlib
    body, crc = bundle[:-4], struct.unpack_from("<I", bundle, len(bundle) - 4)[0]
    assert zlib.crc32(body) & 0xFFFFFFFF == crc, "bundle CRC"
    for i in range(cnt):
        e = replay.decode_entry(bundle[20 + i * 2156:20 + (i + 1) * 2156])
        o = read_entry(data, i)
        want = [int(v) for v in np.clip(np.rint(np.asarray(o["mat"]) * F).astype(int),
                                        -4096, 4096)]
        assert e["matrix"] == want, e["id"]
        assert e["coef"] == o["coef"] and e["gamma96"] == o["gamma"], e["id"]
        assert np.array_equal(e["grid"], o["grid"]), e["id"]
    print(f"decode check: 18 entries OK  bundle crc {crc:08x}")


if __name__ == "__main__":
    main()
