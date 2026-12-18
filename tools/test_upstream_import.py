# -*- coding: utf-8 -*-
"""import_upstream_bundle 的离线验收：R_{+1} 转包、v1 参考态、拒绝非法输入。"""
import shutil
import struct
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE / "look"))

import import_upstream_bundle as U  # noqa: E402
import look_schema as L  # noqa: E402

IDENTITY = [256, 0, 0, 0, 256, 0, 0, 0, 256]
GAMMA = [min(1023, i * 10) for i in range(96)]
BASE = [-40, -20, -30, -10, 90, 100, 110, 120]
D1 = [1, 2, 3, 4, -5, -6, -7, -8]
D2 = [-1, -2, -3, -4, 5, 6, 7, 8]


def upstream_entry(seed, base=None, d1=None, d2=None):
    """造一条「上游风格」的 v2 条目：coef24 原样写，不做旋转。"""
    body = bytearray(U.E2 - 4)
    ident = f"up-{seed:02d}".encode()
    body[0:len(ident)] = ident
    name = f"Upstream Look {seed:02d}".encode()
    body[32:32 + len(name)] = name
    struct.pack_into("<I", body, 96, seed + 1)
    struct.pack_into("<I", body, 100, 2)          # bit1 = v2，无 grid
    struct.pack_into("<9h", body, 112, *IDENTITY)
    for i, v in enumerate(GAMMA):
        struct.pack_into("<I", body, 148 + 4 * i, v)
    body[109] = 5                                  # strength10 = 5
    struct.pack_into("<24h", body, 2152,
                     *((base or BASE) + (d1 or D1) + (d2 or D2)))
    return bytes(body) + struct.pack("<I", zlib.crc32(bytes(body)) & 0xFFFFFFFF)


def upstream_bundle(entries=None):
    entries = entries or [upstream_entry(s) for s in range(3)]
    blob = struct.pack("<8sIII", L.BUNDLE_MAGIC, 2, len(entries), U.E2) + b"".join(entries)
    return blob + struct.pack("<I", zlib.crc32(blob) & 0xFFFFFFFF)


class ConvertV2(unittest.TestCase):
    def setUp(self):
        self.v2, self.v1 = U.convert_bundle(upstream_bundle())

    def test_header_and_entry_crc(self):
        magic, version, count, es = struct.unpack_from("<8sIII", self.v2, 0)
        self.assertEqual((magic, version, count, es), (L.BUNDLE_MAGIC, 2, 3, U.E2))
        self.assertEqual(len(self.v2), 20 + 3 * U.E2 + 4)
        self.assertEqual(struct.unpack_from("<I", self.v2, len(self.v2) - 4)[0],
                         zlib.crc32(self.v2[:-4]) & 0xFFFFFFFF)
        for i in range(count):
            e = self.v2[20 + i * U.E2: 20 + (i + 1) * U.E2]
            self.assertEqual(struct.unpack_from("<I", e, U.E2 - 4)[0],
                             zlib.crc32(e[:-4]) & 0xFFFFFFFF)

    def test_three_blocks_rotated(self):
        for i in range(3):
            e = self.v2[20 + i * U.E2: 20 + (i + 1) * U.E2]
            stored = list(struct.unpack_from("<24h", e, 2152))
            self.assertEqual(stored[:8], U.rot_dev(BASE))
            self.assertEqual(stored[8:16], U.rot_dev(D1))
            self.assertEqual(stored[16:24], U.rot_dev(D2))

    def test_reference_state_and_model_coef(self):
        e = self.v2[20:20 + U.E2]
        stored = list(struct.unpack_from("<24h", e, 2152))
        effective = [b + t for b, t in zip(stored[:8], U.REFERENCE_T)]
        self.assertEqual(effective, U.rot_dev([b + t for b, t in zip(BASE, U.REFERENCE_T)]))
        recipe = U.decode_entry(e)
        # 解码口径与 pack_recipe_entry 一致：base 回模型域，Δ 保持设备域原样
        self.assertEqual(recipe["coef24"][:8], BASE)
        self.assertEqual(recipe["coef24"][8:16], U.rot_dev(D1))
        self.assertEqual(recipe["coef24"][16:24], U.rot_dev(D2))
        self.assertEqual(recipe["gamma96"], GAMMA)
        self.assertFalse(recipe["grid_enabled"])

    def test_device_domain_guard(self):
        bad = upstream_bundle([upstream_entry(0, base=[300, -20, -30, -10,
                                                       100, 110, 120, 130])])
        with self.assertRaises(ValueError) as ctx:
            U.convert_bundle(bad)
        self.assertIn("越界", str(ctx.exception))


class ConvertV1Twin(unittest.TestCase):
    def test_reference_state_only(self):
        v2, v1 = U.convert_bundle(upstream_bundle())
        magic, version, count, es = struct.unpack_from("<8sIII", v1, 0)
        self.assertEqual((magic, version, count, es), (L.BUNDLE_MAGIC, 1, 3, U.E1))
        e1 = v1[20:20 + U.E1]
        e2 = v2[20:20 + U.E2]
        self.assertEqual(struct.unpack_from("<I", e1, 100)[0] & 2, 0)
        self.assertEqual(list(struct.unpack_from("<8h", e1, 132)),
                         [b + t for b, t in zip(U.rot_dev(BASE), U.REFERENCE_T)])
        # 除 coef/flags/CRC 外，v1 与 v2 前 2152 B 一致（flags 的 bit1 是故意清掉的）
        self.assertEqual(e1[:100], e2[:100])
        self.assertEqual(e1[104:132], e2[104:132])
        self.assertEqual(e1[148:U.E1 - 4], e2[148:U.E1 - 4])

    def test_no_v1(self):
        v2, v1 = U.convert_bundle(upstream_bundle(), emit_v1=False)
        self.assertIsNone(v1)
        self.assertEqual(len(v2), 20 + 3 * U.E2 + 4)


class RejectBadInput(unittest.TestCase):
    def test_v1_bundle_rejected(self):
        recipe = {"schema": L.SCHEMA, "id": "v1-00", "name": "V1", "revision": 1,
                  "matrix": list(IDENTITY), "coef": [-5, -3, -2, -1, 100, 110, 120, 130],
                  "gamma96": list(GAMMA), "grid_enabled": False, "grid_1620": [],
                  "defaults": {}}
        with self.assertRaises(ValueError):
            U.convert_bundle(L.pack_bundle([recipe]))

    def test_magic_crc_truncated(self):
        good = upstream_bundle()
        cases = {
            "magic": b"XXXXXXXX" + good[8:],
            "bundle_crc": good[:-4] + b"\x00\x00\x00\x00",
            "truncated": good[:-10],
        }
        for name, data in cases.items():
            with self.assertRaises(ValueError, msg=name):
                U.convert_bundle(data)

    def test_entry_crc(self):
        good = bytearray(upstream_bundle())
        good[20 + 2152] ^= 0xFF                       # 改坏第 1 槽的 coef 数据
        struct.pack_into("<I", good, len(good) - 4,
                         zlib.crc32(bytes(good[:-4])) & 0xFFFFFFFF)  # 让包尾 CRC 重新自洽
        with self.assertRaises(ValueError) as ctx:
            U.convert_bundle(bytes(good))
        self.assertIn("entry CRC", str(ctx.exception))


class CommandLine(unittest.TestCase):
    def tearDown(self):
        if getattr(self, "tmp", None) is not None:
            shutil.rmtree(self.tmp, ignore_errors=True)

    def test_writes_both_variants_and_refuses_overwrite(self):
        self.tmp = Path(tempfile.mkdtemp(dir=HERE.parent / "tmp", prefix="upstream_import_"))
        tmp = self.tmp
        src = tmp / "src.bin"
        src.write_bytes(upstream_bundle())
        out = tmp / "out"
        self.assertEqual(U.main([str(src), "--out", str(out)]), 0)
        files = sorted(p.name for p in out.glob("*.bin"))
        self.assertEqual(len(files), 2)
        self.assertTrue(any("-a7crot-" in n for n in files))
        self.assertTrue(any("-a7crot-v1-" in n for n in files))
        for p in out.glob("*.bin"):
            blob = p.read_bytes()
            self.assertIn(f"{L.bundle_digest(blob):08x}", p.name)
        # 已存在且不带 --force => 失败码 1，不覆盖
        before = {p.name: p.read_bytes() for p in out.glob("*.bin")}
        self.assertEqual(U.main([str(src), "--out", str(out)]), 1)
        self.assertEqual({p.name: p.read_bytes() for p in out.glob("*.bin")}, before)


if __name__ == "__main__":
    unittest.main()
