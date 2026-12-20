# -*- coding: utf-8 -*-
"""v17 混合包：槽 1–8 取 v14（Sony 原槽，holdout 更优），槽 9–18 取 v17
（富士 8 槽换新源 + 理光 2 槽）。

两包均为 ZVLOOK01 v2、2204 B/条、18 条，逐条按字节拼接后重算 CRC32。
校验：
  - 头部 magic/version/count/esize；
  - 槽 1–8 与 v14 条目逐字节一致，槽 9–18 与 v17 条目逐字节一致；
  - 每条均可 replay.decode_entry 且 id 顺序与 look_layout.LAYOUT 一致。

输出：tmp/grid_nz/final_v17_v2/looks/a7c_retrained18_newsrc_v17_hybrid.bin
用法（cwd = a7c_custom_lut 仓库根）：python -B new_training_v11/B_fit/ops/make_v17_hybrid.py
"""
from __future__ import annotations

import hashlib
import struct
import sys
import zlib
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
ROOT = REPO / "new_training_v11"
for p in (ROOT, REPO / "tools", REPO / "tools" / "look"):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

import look_layout  # noqa: E402
from pipeline import replay  # noqa: E402

V14 = REPO / "tmp" / "grid_nz" / "final_v14_v2" / "looks" / "a7c_retrained18_snap_v14_v2.bin"
V17 = REPO / "tmp" / "grid_nz" / "final_v17_v2" / "looks" / "a7c_retrained18_newsrc_v17.bin"
OUT = REPO / "tmp" / "grid_nz" / "final_v17_v2" / "looks" / "a7c_retrained18_newsrc_v17_hybrid.bin"
SPLIT = 8  # 1..8 取 v14，9..18 取 v17


def parse(path: Path):
    raw = path.read_bytes()
    magic, ver, count, esize = struct.unpack_from("<8sIII", raw, 0)
    assert magic == b"ZVLOOK01" and ver == 2, (path.name, magic, ver)
    assert len(raw) == 20 + count * esize + 4, (path.name, len(raw), count, esize)
    entries = [raw[20 + i * esize: 20 + (i + 1) * esize] for i in range(count)]
    crc = struct.unpack_from("<I", raw, len(raw) - 4)[0]
    assert crc == (zlib.crc32(raw[:-4]) & 0xFFFFFFFF), (path.name, "crc mismatch")
    return raw, count, esize, entries


def info(entry: bytes):
    d = replay.decode_entry(entry)
    return d["id"], d["name"], d["revision"]


def main() -> int:
    _, c14, e14, ent14 = parse(V14)
    _, c17, e17, ent17 = parse(V17)
    assert c14 == c17 == 18 and e14 == e17 == 2204, (c14, c17, e14, e17)
    expect = [lid for _, lid, _, _ in look_layout.LAYOUT]
    ids14 = [info(e)[0] for e in ent14]
    ids17 = [info(e)[0] for e in ent17]
    assert ids14 == ids17 == expect, (ids14, ids17, expect)
    print("source bundles: 18 entries x 2204 B (v2), ids match look_layout.LAYOUT")

    hybrid_entries = ent14[:SPLIT] + ent17[SPLIT:]
    assert hybrid_entries[:SPLIT] == ent14[:SPLIT]
    assert hybrid_entries[SPLIT:] == ent17[SPLIT:]
    for i, e in enumerate(hybrid_entries):
        lid, name, rev = info(e)
        src = "v14" if i < SPLIT else "v17"
        print(f"slot {i + 1:2d} {lid:14s} rev {rev} <- {src}")
        assert lid == expect[i]

    # 按 v2 包结构重建：同一头部 + 18 条 + 包尾 CRC32
    body = struct.pack("<8sIII", b"ZVLOOK01", 2, 18, 2204) + b"".join(hybrid_entries)
    bundle = body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)
    assert len(bundle) == 20 + 18 * 2204 + 4
    OUT.write_bytes(bundle)
    print(f"wrote {OUT}")
    print(f"bytes {len(bundle)}, looks 18, crc32 {zlib.crc32(bundle[:-4]) & 0xFFFFFFFF:08x}, "
          f"sha256 {hashlib.sha256(bundle).hexdigest()}")

    # 回读复核
    _, c, es, ent = parse(OUT)
    assert ent[:SPLIT] == ent14[:SPLIT] and ent[SPLIT:] == ent17[SPLIT:]
    print("verify: 1-8 identical to v14, 9-18 identical to v17, crc ok")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
