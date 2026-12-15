# -*- coding: utf-8 -*-
"""把重训好的 GR 两条替换进 new_v2 包，前 16 条保持字节不变。

输入：
  looks/a7c_retrained18_new_v2.bin              现有包
  tmp/retrain18_grfix/out/ricoh-gr-{pos,neg}.json  新管线重训的 GR 配方
输出：
  tmp/p2_check/newv2_grfix_looks/a7c_retrained18_new_v2_grfix.bin
校验：
  1..16 条目与 new_v2 逐字节一致；包尾 CRC32 与打印 sha256。
"""
from __future__ import annotations

import hashlib
import json
import struct
import sys
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
REPO = ROOT.parent
for _p in (ROOT, ROOT / "B_fit", REPO / "tools", REPO / "tools" / "look"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import look_schema  # noqa: E402
from pipeline import replay  # noqa: E402
import look_layout  # noqa: E402

BASE = REPO / "looks" / "a7c_retrained18_new_v2.bin"
GRFIX = REPO / "tmp" / "retrain18_grfix" / "out"
OUT = REPO / "tmp" / "p2_check" / "newv2_grfix_looks" / "a7c_retrained18_new_v2_grfix.bin"


def load_entries(path: Path):
    raw = path.read_bytes()
    magic, ver, count, esize = struct.unpack_from("<8sIII", raw, 0)
    assert magic == b"ZVLOOK01" and ver == 1, (magic, ver)
    assert len(raw) == 20 + count * esize + 4, (len(raw), count, esize)
    entries = [raw[20 + i * esize: 20 + (i + 1) * esize] for i in range(count)]
    return raw, entries


def main() -> int:
    raw, old_entries = load_entries(BASE)
    print(f"new_v2: {len(raw)} B, {len(old_entries)} entries, "
          f"crc32 {zlib.crc32(raw[:-4]) & 0xFFFFFFFF:08x}, "
          f"sha256 {hashlib.sha256(raw).hexdigest()}")

    recipes = []
    for i, entry in enumerate(old_entries[:16], start=1):
        d = replay.decode_entry(entry)
        recipes.append(replay.build_recipe(
            matrix_q10=d["matrix"], coef8=d["coef"], gamma96=d["gamma96"],
            grid=d["grid"], look_id=d["id"], name=d["name"],
            revision=d["revision"]))

    # GR 两条用新管线重训结果；revision 必须比 new_v2 现有条目 +1，
    # 否则机内会把它当成旧版本（fit_18 默认从 installed.bak 读，只有 4）。
    for lid, entry in (("ricoh-gr-pos", old_entries[16]),
                       ("ricoh-gr-neg", old_entries[17])):
        rec = json.loads((GRFIX / f"{lid}.json").read_text(encoding="utf-8"))
        old_rev = replay.decode_entry(entry)["revision"]
        rec = dict(rec, revision=old_rev + 1)
        recipes.append(rec)
        print(f"spliced {lid}: matrix={rec['matrix']} coef={rec['coef']} "
              f"revision {old_rev}->{rec['revision']}")

    ids = [r["id"] for r in recipes]
    expect = [lid for _, lid, _, _ in look_layout.LAYOUT]
    assert ids == expect, (ids, expect)

    bundle = look_schema.pack_bundle(recipes)
    entries = [bundle[20 + i * 2156: 20 + (i + 1) * 2156] for i in range(18)]

    for i in range(16):
        if entries[i] != old_entries[i]:
            raise SystemExit(f"entry {i + 1} ({ids[i]}) changed!")
    print("entries 1..16 byte-identical: OK")

    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_bytes(bundle)
    print(f"wrote {OUT}")
    print(f"bytes {len(bundle)}, count {len(recipes)}, "
          f"crc32 {zlib.crc32(bundle[:-4]) & 0xFFFFFFFF:08x}, "
          f"sha256 {hashlib.sha256(bundle).hexdigest()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
