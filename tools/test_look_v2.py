"""P1 offline acceptance tests for the zve10-look/2 (24-coef) container.

Covers docs/30-色彩与训练/19 §2.1 F1-F5 and F7:
  F1 entry round-trip (18 slots),  F2 reference-state zero drift,
  F3 R_{+1} rotation consistency,  F4 endpoint overflow rejection,
  F5 v1 -> v2 legacy upgrade,       F7 grid permute round-trip.
P3HostLoadSimulation mirrors load_looks.c + stage_look() against the real
v2 bundle (header/CRC, 2096-byte packet, coef24 domain, gamma range).

Pure stdlib + the 405-entry permutation table; no device, no numpy.
"""
import re
import struct
import sys
import unittest
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
FIXTURES = HERE / "testdata"


def fixture(rel):
    """Resolve a legacy bundle fixture; archived copies live in tools/testdata/."""
    path = ROOT / rel
    return path if path.is_file() else FIXTURES / Path(rel).name
sys.path.insert(0, str(HERE / "look"))
sys.path.insert(0, str(HERE.parent / "new_training" / "pipeline"))

import look_schema as L
import pack_bundle as P
from grid_perm import PERMUTATION

V2 = L.BUNDLE_ENTRY_SIZE_V2
V1 = L.BUNDLE_ENTRY_SIZE
IDENTITY = [256, 0, 0, 0, 256, 0, 0, 0, 256]
GAMMA = [min(1023, i * 10) for i in range(96)]


def rot_dev(c):
    return [c[1], c[2], c[3], c[0], c[5], c[6], c[7], c[4]]


def rot_model(d):
    return [d[3], d[0], d[1], d[2], d[7], d[4], d[5], d[6]]


def pack_grid(logical):
    words = [0] * 405
    for i, (a, b, c) in enumerate(logical):
        words[PERMUTATION[i]] = ((a & 0x7F) << 16) | ((b & 0x7F) << 8) | (c & 0x7F)
    return words


def unpack_grid(words):
    out = []
    for i in range(405):
        x = words[PERMUTATION[i]]
        comps = ((x >> 16) & 0x7F, (x >> 8) & 0x7F, x & 0x7F)
        out.append(tuple(v - 0x80 if v & 0x40 else v for v in comps))
    return out


def make_grid(seed):
    return [(((i * 7 + seed) % 127) - 64,
             ((i * 3 + seed * 2) % 127) - 64,
             ((i * 5 + seed * 3) % 127) - 64) for i in range(405)]


def make_base(seed, zero_delta=False):
    # 基值需满足设备域约束：前 4 项加 reference_t(-32) 落在 [-256,255]，
    # 后 4 项加 reference_t(+128) 落在 [0,255]。
    base = [((seed * 37 + i * 11) % 401) - 200 for i in range(4)]
    base += [((seed * 37 + i * 11) % 256) - 128 for i in range(4, 8)]
    if zero_delta:
        return base + [0] * 16
    return (base
            + [((seed + i) % 5) - 2 for i in range(8)]
            + [((seed + i) % 4) - 1 for i in range(8)])


def recipe_v2(seed, grid=True, coef24=None):
    return {
        "schema": L.SCHEMA_V2, "id": f"v2-{seed:02d}", "name": f"V2 Look {seed}",
        "revision": seed + 1, "matrix": list(IDENTITY),
        "coef24": coef24 if coef24 is not None else make_base(seed),
        "gamma96": list(GAMMA), "grid_enabled": grid,
        "grid_1620": pack_grid(make_grid(seed)) if grid else [], "defaults": {},
    }


def recipe_v1(seed):
    return {
        "schema": L.SCHEMA, "id": f"v1-{seed:02d}", "name": f"V1 Look {seed}",
        "revision": seed + 1, "matrix": list(IDENTITY),
        "coef": [((seed * 13 + i * 7) % 401) - 200 if i < 4 else (seed + i) % 128
                 for i in range(8)],
        "gamma96": list(GAMMA), "grid_enabled": seed % 2 == 0,
        "grid_1620": pack_grid(make_grid(seed)) if seed % 2 == 0 else [], "defaults": {},
    }


def decode_v2(entry):
    """Independent decoder: never calls look_schema or replay."""
    assert len(entry) == V2, len(entry)
    body = entry[:-4]
    assert zlib.crc32(body) & 0xFFFFFFFF == struct.unpack_from("<I", entry, V2 - 4)[0]
    revision, flags = struct.unpack_from("<II", body, 96)
    return dict(
        revision=revision, flags=flags,
        stored=list(struct.unpack_from("<24h", body, 2152)),
        reserved_coef=list(struct.unpack_from("<8h", body, 132)),
        matrix=list(struct.unpack_from("<9h", body, 112)),
        gamma=list(struct.unpack_from("<96I", body, 148)),
        grid_words=list(struct.unpack_from("<405I", body, 532)),
    )


def decode_v1(entry):
    body = entry[:-4]
    assert zlib.crc32(body) & 0xFFFFFFFF == struct.unpack_from("<I", entry, V1 - 4)[0]
    return dict(
        coef_dev=list(struct.unpack_from("<8h", body, 132)),
        grid_words=list(struct.unpack_from("<405I", body, 532)),
    )


class F1EntryRoundTrip(unittest.TestCase):
    def test_eighteen_slots(self):
        recipes = [recipe_v2(s) for s in range(18)]
        bundle = L.pack_bundle(recipes)
        self.assertEqual(len(bundle), 20 + 18 * V2 + 4)
        for slot, recipe in enumerate(recipes):
            entry = bundle[20 + slot * V2: 20 + (slot + 1) * V2]
            d = decode_v2(entry)
            self.assertTrue(d["flags"] & 2, f"slot {slot + 1}: v2 flag missing")
            self.assertEqual(bool(d["flags"] & 1), recipe["grid_enabled"])
            self.assertEqual(d["reserved_coef"], [0] * 8, "offset 132 must stay zero")
            self.assertEqual(d["matrix"], recipe["matrix"])
            self.assertEqual(d["gamma"], recipe["gamma96"])
            self.assertEqual(d["grid_words"], recipe["grid_1620"])
            self.assertEqual(d["stored"][:8], rot_dev(recipe["coef24"][:8]))
            decoded = (rot_model(d["stored"][:8])
                       + d["stored"][8:16] + d["stored"][16:24])
            self.assertEqual(decoded, recipe["coef24"])


class F2ReferenceZeroDrift(unittest.TestCase):
    def test_eighteen_slots_bit_identical(self):
        for seed in range(18):
            v1 = recipe_v1(seed)
            coef = v1["coef"]
            v2 = recipe_v2(seed, grid=v1["grid_enabled"],
                           coef24=list(coef) + [0] * 16)
            e1 = L.pack_recipe_entry(v1)
            e2 = L.pack_recipe_entry(v2)
            d1, d2 = decode_v1(e1), decode_v2(e2)
            # 参考态：解码得到的模型域 coef 逐位相同 => 同图渲染 dE76 = 0.00。
            self.assertEqual(rot_model(d1["coef_dev"]), coef)
            self.assertEqual(rot_model(d2["stored"][:8]), coef)
            self.assertEqual(d2["stored"][8:16], [0] * 8)
            self.assertEqual(d2["stored"][16:24], [0] * 8)
            # 设备域字节也完全一致：v2 base 区 == v1 coef 区。
            self.assertEqual(d2["stored"][:8], d1["coef_dev"])


class F3Rotation(unittest.TestCase):
    def test_rotation_round_trip_and_misorder_detected(self):
        for seed in range(18):
            recipe = recipe_v2(seed, grid=False)
            entry = bytearray(L.pack_recipe_entry(recipe))
            base = recipe["coef24"][:8]
            self.assertEqual(decode_v2(entry)["stored"][:8], rot_dev(base))
            # 故意写入未旋转的 base（错序），CRC 重算后解码必须不等于原值。
            struct.pack_into("<8h", entry, 2152, *base)
            struct.pack_into("<I", entry, V2 - 4, zlib.crc32(bytes(entry[:-4])) & 0xFFFFFFFF)
            misordered = decode_v2(entry)["stored"][:8]
            if base != rot_dev(base):
                self.assertNotEqual(rot_model(misordered), base)


class F4EndpointOverflow(unittest.TestCase):
    def _expect(self, coef24, needle):
        obj = recipe_v2(0, grid=False, coef24=coef24)
        with self.assertRaises(ValueError) as ctx:
            L.validate_recipe(obj)
        self.assertIn(needle, str(ctx.exception))

    def test_base_and_delta_bounds(self):
        for i in range(8):
            low, high = L.COEF24_ENDPOINTS[i]
            base = [0] * 24
            base[i] = high
            base[8 + i] = 1 if i < 4 else 0
            # base 自身越界
            over = list(base)
            over[i] = high + 1
            self._expect(over, f"endpoint {i + 1}")
            # base + delta1 越界
            if i < 4:
                self._expect(base, f"endpoint {i + 1} (base+delta1")
            # base + delta2 越界
            base2 = [0] * 24
            base2[i] = high
            base2[16 + i] = 1
            self._expect(base2, f"endpoint {i + 1} (base+delta2")

    def test_unsigned_upper_bound(self):
        coef24 = [0] * 24
        coef24[4] = 32512
        coef24[8 + 4] = 1
        self._expect(coef24, "endpoint 5 (base+delta1")

    def test_device_domain_bound(self):
        # 设备域 effective = rot_dev(base) + reference_t 必须与内核 stage 校验一致。
        coef24 = [0] * 24
        coef24[5] = 128  # rot_dev -> device[4] = 128, effective = 256 > 255
        with self.assertRaises(ValueError) as ctx:
            L.validate_recipe(recipe_v2(0, grid=False, coef24=coef24))
        self.assertIn("device coef 5", str(ctx.exception))
        coef24 = [0] * 24
        coef24[1] = -225  # rot_dev -> device[0] = -225, effective = -257 < -256
        with self.assertRaises(ValueError) as ctx:
            L.validate_recipe(recipe_v2(0, grid=False, coef24=coef24))
        self.assertIn("device coef 1", str(ctx.exception))


class F5LegacyUpgrade(unittest.TestCase):
    def test_upgrade_preserves_reference_state(self):
        recipes = [recipe_v1(s) for s in range(18)]
        v1_bundle = L.pack_bundle(recipes)
        v2_bundle, upgraded = P.upgrade_v1_bundle(v1_bundle)
        magic, version, count, stride = struct.unpack_from("<8sIII", v2_bundle, 0)
        self.assertEqual((magic, version, count, stride), (L.BUNDLE_MAGIC, 2, 18, V2))
        for slot, original in enumerate(recipes):
            entry = v2_bundle[20 + slot * V2: 20 + (slot + 1) * V2]
            d = decode_v2(entry)
            self.assertEqual([b + t for b, t in
                              zip(rot_model(d["stored"][:8]),
                                  P.DEFAULT_REFERENCE_T)],
                             original["coef"])
            self.assertEqual(d["stored"][8:16], [0] * 8)
            self.assertEqual(d["stored"][16:24], [0] * 8)
            expected = original["grid_1620"] if original["grid_enabled"] else [0] * 405
            self.assertEqual(bool(d["flags"] & 1), original["grid_enabled"])
            self.assertEqual(d["grid_words"], expected)

    def test_upgrade_rejects_bad_input(self):
        bundle = L.pack_bundle([recipe_v1(0)])
        cases = {
            "magic": b"XXXXXXXX" + bundle[8:],
            "crc": bundle[:-4] + b"\x00\x00\x00\x00",
            "truncated": bundle[:-10],
        }
        for name, data in cases.items():
            with self.assertRaises(ValueError, msg=name):
                P.upgrade_v1_bundle(data)

    def test_upgrade_rejects_v2_bundle(self):
        v2_bundle = L.pack_bundle([recipe_v2(0)])
        with self.assertRaises(ValueError):
            P.parse_v1_bundle(v2_bundle)


class F7GridRoundTrip(unittest.TestCase):
    def test_eighteen_slots(self):
        self.assertEqual(sorted(PERMUTATION), list(range(405)))
        baked = [L.pack_bundle([recipe_v2(s)]) for s in range(18)]
        for seed in range(18):
            entry = baked[seed][20:20 + V2]
            words = decode_v2(entry)["grid_words"]
            self.assertEqual(unpack_grid(words), make_grid(seed))


class P2A7CCalibration(unittest.TestCase):
    """v2 coef24 用上游参考点：条目 base = 有效 coef - REFERENCE_T，Δ = 0。"""

    BUNDLES = ("looks/a7c_looks.bin", "looks/a7c_retrained18_newV3.2-1209-529fb574.bin")

    @classmethod
    def setUpClass(cls):
        import calibrate_a7c as CAL
        cls.CAL = CAL
        cls.calib = CAL.load_calibration()
        cls.cases = []
        for rel in cls.BUNDLES:
            entries, v1_recipes = CAL.load_v1_bundle(fixture(rel))
            v2_recipes = [CAL.build_v2_recipe(r, cls.calib) for r in v1_recipes]
            cls.cases.append((rel, entries, v1_recipes, v2_recipes,
                              L.pack_bundle(v2_recipes)))
        cls.reference_t = cls.calib["reference_t"]

    def test_bundle_header(self):
        for rel, _e, _v1, _v2, bundle in self.cases:
            with self.subTest(bundle=rel):
                magic, version, count, stride = struct.unpack_from("<8sIII", bundle, 0)
                self.assertEqual((magic, version, count, stride),
                                 (L.BUNDLE_MAGIC, 2, 18, V2))

    def test_f2_reference_state_bit_identical(self):
        for rel, entries, v1_recipes, _v2, bundle in self.cases:
            for slot in range(len(entries)):
                with self.subTest(bundle=rel, slot=slot + 1):
                    entry = bundle[20 + slot * V2: 20 + (slot + 1) * V2]
                    d = decode_v2(entry)
                    v1_dev = list(struct.unpack_from("<8h", entries[slot], 132))
                    effective = [b + r for b, r in zip(d["stored"][:8], self.reference_t)]
                    self.assertEqual(effective, v1_dev, "reference drift")
                    # 上游形态：条目存的就是「有效 coef - REFERENCE_T」。
                    self.assertEqual(d["stored"][:8],
                                     [v - t for v, t in zip(v1_dev, self.reference_t)])
                    # 模型域同样成立：base_model + rot_model(reference_t) == v1 模型域 coef
                    self.assertEqual(
                        [b + r for b, r in
                         zip(rot_model(d["stored"][:8]), rot_model(self.reference_t))],
                        v1_recipes[slot]["coef"])

    def test_f3_rotation_applied_once(self):
        for rel, _e, _v1, v2_recipes, bundle in self.cases:
            for slot, recipe in enumerate(v2_recipes):
                with self.subTest(bundle=rel, slot=slot + 1):
                    entry = bundle[20 + slot * V2: 20 + (slot + 1) * V2]
                    stored = list(struct.unpack_from("<8h", entry, 2152))
                    self.assertEqual(stored, rot_dev(recipe["coef24"][:8]))

    def test_deltas_are_zero(self):
        for rel, entries, _v1, _v2, bundle in self.cases:
            for slot in range(len(entries)):
                with self.subTest(bundle=rel, slot=slot + 1):
                    entry = bundle[20 + slot * V2: 20 + (slot + 1) * V2]
                    stored_d = list(struct.unpack_from("<16h", entry, 2152 + 16))
                    self.assertEqual(stored_d, [0] * 16)
                    self.assertEqual(stored_d, self.calib["delta1"] + self.calib["delta2"])

    def test_wrong_reference_is_detected(self):
        """Discriminating power: a zero reference must NOT reproduce v1."""
        for rel, entries, _v1, _v2, bundle in self.cases:
            for slot in range(len(entries)):
                with self.subTest(bundle=rel, slot=slot + 1):
                    d = decode_v2(bundle[20 + slot * V2: 20 + (slot + 1) * V2])
                    v1_dev = list(struct.unpack_from("<8h", entries[slot], 132))
                    self.assertNotEqual(d["stored"][:8], v1_dev)


class P3RuntimeInjection(unittest.TestCase):
    """P3: module constants mirror the calibration and the Δ picker is sane."""

    BUNDLES = ("looks/a7c_looks.bin", "looks/a7c_retrained18_newV3.2-1209-529fb574.bin")

    @classmethod
    def setUpClass(cls):
        import calibrate_a7c as CAL
        cls.CAL = CAL
        cls.calib = CAL.load_calibration()
        cls.hdr = (ROOT / "src" / "fl4_kmod" / "dyn_look.h").read_text()

    def _c_ints(self, name):
        m = re.search(rf"{name}\[8\]\s*=\s*\{{([^}}]*)\}}", self.hdr)
        self.assertIsNotNone(m, name)
        return [int(x) for x in re.findall(r"-?\d+", m.group(1))]

    def test_kmod_constants_match_calibration(self):
        self.assertEqual(self._c_ints("zvc_a7c_reference_t"),
                         self.calib["reference_t"])

    def _pick(self, native, margin=16):
        """Mirror of a7c_pick_delta(): nearest template, reference on ties."""
        ref = self.calib["reference_t"]
        d1, d2 = self.calib["delta1"], self.calib["delta2"]
        d0 = d1s = d2s = 0
        for n, r, a, b in zip(native, ref, d1, d2):
            drift = n - r
            d0 += abs(drift)
            d1s += abs(drift - a)
            d2s += abs(drift - b)
        if d1s + margin < d0 and d1s <= d2s:
            return 1
        if d2s + margin < d0 and d2s < d1s:
            return 2
        return 0

    def test_selection_templates(self):
        ref = self.calib["reference_t"]
        self.assertEqual(self._pick(ref), 0)
        # 上游形态：Δ1 / Δ2 全 0，模板与参考态重合，任何输入都不会选中 Δ。
        for native in (ref,
                       [r + d for r, d in zip(ref, self.calib["delta1"])],
                       [r + d for r, d in zip(ref, self.calib["delta2"])],
                       [v + 7 for v in ref]):
            self.assertEqual(self._pick(native), 0)

    def test_reference_noise_stays_reference(self):
        self.assertEqual(self._pick([v + 1 for v in self.calib["reference_t"]]), 0)

    def test_v2_effective_base_inside_device_domain(self):
        for rel in self.BUNDLES:
            entries, v1_recipes = self.CAL.load_v1_bundle(fixture(rel))
            bundle = L.pack_bundle(
                [self.CAL.build_v2_recipe(r, self.calib) for r in v1_recipes])
            for slot in range(len(entries)):
                with self.subTest(bundle=rel, slot=slot + 1):
                    d = decode_v2(bundle[20 + slot * V2: 20 + (slot + 1) * V2])
                    eff = [b + r for b, r in zip(d["stored"][:8],
                                                 self.calib["reference_t"])]
                    for i, v in enumerate(eff):
                        low = -256 if i < 4 else 0
                        self.assertTrue(low <= v <= 255,
                                        f"coef[{i}]={v} outside [{low},255]")


class P3HostLoadSimulation(unittest.TestCase):
    """Host mirror of load_looks.c (header/CRC) and module stage_look().

    Runs the real v2 bundle through the same checks the device performs before
    a slot is staged: 20-byte header, bundle/entry CRC, 2096-byte packet
    assembly, coef24 endpoints, base+REFERENCE_T device domain and the gamma range.
    """

    V2_REAL = "looks/a7c_looks_v2.bin"
    V2_BASE = "looks/a7c_looks.bin"

    @classmethod
    def setUpClass(cls):
        import calibrate_a7c as CAL
        cls.calib = CAL.load_calibration()
        cls.reference_t = cls.calib["reference_t"]

    @staticmethod
    def _read_bundle(raw):
        """load_looks.c: magic/version/length/bundle CRC, then per-entry CRC."""
        if len(raw) < 24 or raw[:8] != b"ZVLOOK01":
            raise ValueError("bad magic")
        ver, cnt, esz = struct.unpack_from("<III", raw, 8)
        if (ver, esz) == (1, V1):
            is_v2 = False
        elif (ver, esz) == (2, V2):
            is_v2 = True
        else:
            raise ValueError("bad hdr: version/entry size")
        if cnt == 0 or cnt > 18 or len(raw) != 20 + cnt * esz + 4:
            raise ValueError("bad hdr: count/length")
        tail = struct.unpack_from("<I", raw, len(raw) - 4)[0]
        if zlib.crc32(raw[:-4]) & 0xFFFFFFFF != tail:
            raise ValueError("bad bundle crc")
        entries = []
        for i in range(cnt):
            entry = raw[20 + i * esz:20 + (i + 1) * esz]
            ok = (zlib.crc32(entry[:-4]) & 0xFFFFFFFF
                  == struct.unpack_from("<I", entry, esz - 4)[0])
            entries.append((entry, ok))
        return is_v2, cnt, esz, entries

    @staticmethod
    def _packet(entry, slot, is_v2=True):
        """load_looks.c packet assembly (fields copied verbatim)."""
        flags = struct.unpack_from("<I", entry, 100)[0]
        return dict(
            slot_idx=slot, grid_enabled=flags & 1, pad0=0,
            matrix=list(struct.unpack_from("<9h", entry, 112)),
            coef=list(struct.unpack_from("<8h", entry, 132)),
            gamma=list(struct.unpack_from("<96I", entry, 148)),
            grid=list(struct.unpack_from("<405I", entry, 532)),
            coef24=(list(struct.unpack_from("<24h", entry, 2152))
                    if is_v2 else [0] * 24),
        )

    def _stage(self, pkt, staging_count):
        """module_fl4.c stage_look(): (ok, reason, rebuilt device coef)."""
        if pkt["slot_idx"] >= staging_count or pkt["grid_enabled"] > 1 or pkt["pad0"]:
            return False, "slot/grid/pad", None
        for v in pkt["matrix"]:
            if v < -4096 or v > 4096:
                return False, "matrix range", None
        c24 = pkt["coef24"]
        rebuilt = [0] * 8
        for i in range(8):
            low, high = (-32640, 32640) if i < 4 else (-32768, 32512)
            base = c24[i]
            if base < low or base > high:
                return False, f"coef24 endpoint {i}", None
            for j in (8, 16):
                if base + c24[j + i] < low or base + c24[j + i] > high:
                    return False, f"coef24 endpoint {i}", None
            v = base + self.reference_t[i]
            if v < (-256 if i < 4 else 0) or v > 255:
                return False, f"device domain {i}", None
            rebuilt[i] = v
        for i, g in enumerate(pkt["gamma"]):
            if g > 1023 or (i and g < pkt["gamma"][i - 1]):
                return False, f"gamma {i}", None
        return True, "ok", rebuilt

    def test_real_v2_bundle_loads_and_stages(self):
        is_v2, cnt, esz, entries = self._read_bundle(fixture(self.V2_REAL).read_bytes())
        self.assertTrue(is_v2)
        self.assertEqual((cnt, esz), (18, V2))
        self.assertTrue(all(ok for _e, ok in entries), "entry CRC failed")
        for slot, (entry, _ok) in enumerate(entries):
            with self.subTest(slot=slot + 1):
                pkt = self._packet(entry, slot, True)
                self.assertEqual(pkt["coef"], [0] * 8,
                                 "v2 offset 132 must stay zero")
                self.assertEqual(pkt["coef24"][8:16], self.calib["delta1"])
                self.assertEqual(pkt["coef24"][16:24], self.calib["delta2"])
                self.assertTrue(all(w & ~0x7F7F7F == 0 for w in pkt["grid"]),
                                "grid reserved bits must be zero")
                ok, why, rebuilt = self._stage(pkt, cnt)
                self.assertTrue(ok, f"stage_look rejected: {why}")
                self.assertEqual(len(rebuilt), 8)

    def test_real_v2_rebuild_matches_v1_pack(self):
        _, cnt, _e, entries = self._read_bundle(fixture(self.V2_REAL).read_bytes())
        is_v1, c1, _e1, v1_entries = self._read_bundle(
            fixture(self.V2_BASE).read_bytes())
        self.assertFalse(is_v1)
        self.assertEqual(c1, cnt)
        for slot, ((entry, _), (v1, crc_ok)) in enumerate(zip(entries, v1_entries)):
            with self.subTest(slot=slot + 1):
                self.assertTrue(crc_ok)
                pkt = self._packet(entry, slot, True)
                ok, why, rebuilt = self._stage(pkt, cnt)
                self.assertTrue(ok, why)
                # module rebuild == the v1 pack's device coef (F2 on real data)
                self.assertEqual(rebuilt, list(struct.unpack_from("<8h", v1, 132)))
                self.assertEqual(pkt["matrix"],
                                 list(struct.unpack_from("<9h", v1, 112)))
                self.assertEqual(pkt["gamma"],
                                 list(struct.unpack_from("<96I", v1, 148)))
                self.assertEqual(pkt["grid"],
                                 list(struct.unpack_from("<405I", v1, 532)))
                self.assertEqual(pkt["grid_enabled"],
                                 struct.unpack_from("<I", v1, 100)[0] & 1)

    def test_loader_rejects_bad_headers(self):
        raw = fixture(self.V2_REAL).read_bytes()
        cases = {
            "magic": b"XXXXXXXX" + raw[8:],
            "version": raw[:8] + struct.pack("<I", 3) + raw[12:],
            "entry_size": raw[:16] + struct.pack("<I", V1) + raw[20:],
            "count_zero": raw[:12] + struct.pack("<I", 0) + raw[16:],
            "count_over": raw[:12] + struct.pack("<I", 19) + raw[16:],
            "truncated": raw[:-10],
            "bundle_crc": raw[:-4] + bytes([raw[-4] ^ 0xFF]),
        }
        for name, data in cases.items():
            with self.subTest(case=name):
                with self.assertRaises(ValueError):
                    self._read_bundle(data)

    def test_bad_entry_is_skipped_so_commit_aborts(self):
        raw = bytearray(fixture(self.V2_REAL).read_bytes())
        raw[20 + 112] ^= 0xFF  # corrupt slot 1 matrix, keep bundle CRC valid
        struct.pack_into("<I", raw, len(raw) - 4,
                         zlib.crc32(bytes(raw[:-4])) & 0xFFFFFFFF)
        _v2, cnt, _e, entries = self._read_bundle(bytes(raw))
        loaded = sum(1 for _e, ok in entries if ok)
        self.assertLess(loaded, cnt, "corrupt entry must not be staged")

    def test_stage_look_rejects_bad_packets(self):
        _v2, cnt, _e, entries = self._read_bundle(fixture(self.V2_REAL).read_bytes())
        good = self._packet(entries[0][0], 0, True)
        self.assertTrue(self._stage(good, cnt)[0], "baseline packet must pass")

        def reject(mutate, needle):
            pkt = {k: (list(v) if isinstance(v, list) else v)
                   for k, v in good.items()}
            mutate(pkt)
            ok, reason, _ = self._stage(pkt, cnt)
            self.assertFalse(ok)
            self.assertIn(needle, reason)

        reject(lambda p: p.update(slot_idx=cnt), "slot")
        reject(lambda p: p.update(grid_enabled=2), "grid")
        reject(lambda p: p.update(matrix=[4097] + p["matrix"][1:]), "matrix")
        reject(lambda p: p.update(gamma=[1024] + p["gamma"][1:]), "gamma")
        reject(lambda p: p.update(gamma=p["gamma"][:1] + [p["gamma"][0] - 1]
                                  + p["gamma"][2:]), "gamma")

        def base_over(p):
            p["coef24"][0] = -32641
        reject(base_over, "coef24 endpoint 0")

        def delta_over(p):
            p["coef24"][0] = 32640
            p["coef24"][8] = 1
        reject(delta_over, "coef24 endpoint 0")

        def device_over(p):
            p["coef24"][0] = 320  # 320 + reference_t[0](-32) = 288 > 255
        reject(device_over, "device domain 0")


class P4BootFeedSimulation(unittest.TestCase):
    """Host mirror of zvc_boot feed_catalog().

    The boot path must feed the same packets as load_looks: 2048 B for v1 and
    2096 B (with the 48 B base/Δ1/Δ2 tail) for v2, while keeping v1 bundles
    working.
    """

    V2_REAL = "looks/a7c_looks_v2.bin"
    PKT_V1 = 2048
    PKT_V2 = 2096

    @classmethod
    def _feed(cls, raw):
        """zvc_boot.c: header, bundle CRC, then per-entry packets."""
        if len(raw) < 24 or raw[:8] != b"ZVLOOK01":
            raise ValueError("bad magic")
        ver, cnt, esz = struct.unpack_from("<III", raw, 8)
        v2 = (ver, esz) == (2, V2)
        v1 = (ver, esz) == (1, V1)
        if not (v1 or v2) or cnt == 0 or cnt > 18 or len(raw) != 20 + cnt * esz + 4:
            raise ValueError("bad header")
        if (zlib.crc32(raw[:-4]) & 0xFFFFFFFF
                != struct.unpack_from("<I", raw, len(raw) - 4)[0]):
            raise ValueError("bad crc")
        plen = cls.PKT_V2 if v2 else cls.PKT_V1
        packets = []
        for i in range(cnt):
            e = raw[20 + i * esz:20 + (i + 1) * esz]
            if (zlib.crc32(e[:-4]) & 0xFFFFFFFF
                    != struct.unpack_from("<I", e, esz - 4)[0]):
                continue
            pkt = bytearray(plen)
            struct.pack_into("<I", pkt, 0, i)
            struct.pack_into("<I", pkt, 4, struct.unpack_from("<I", e, 100)[0] & 1)
            pkt[8:26] = e[112:130]          # matrix
            pkt[26:42] = e[132:148]         # coef
            pkt[44:428] = e[148:532]        # gamma96
            pkt[428:2048] = e[532:2152]     # grid1620
            if v2:
                pkt[2048:2096] = e[2152:2200]
            packets.append(bytes(pkt))
        return v2, cnt, packets

    def test_v2_bundle_feeds_2096_packets(self):
        raw = fixture(self.V2_REAL).read_bytes()
        v2, cnt, packets = self._feed(raw)
        self.assertTrue(v2)
        self.assertEqual(cnt, 18)
        self.assertEqual(len(packets), 18)
        esz = V2
        for i, pkt in enumerate(packets):
            self.assertEqual(len(pkt), self.PKT_V2)
            entry = raw[20 + i * esz:20 + (i + 1) * esz]
            self.assertEqual(struct.unpack_from("<I", pkt, 0)[0], i)
            self.assertEqual(pkt[8:26], entry[112:130])
            self.assertEqual(pkt[26:42], entry[132:148])
            self.assertEqual(pkt[44:428], entry[148:532])
            self.assertEqual(pkt[428:2048], entry[532:2152])
            self.assertEqual(pkt[2048:2096], entry[2152:2200])

    def test_v1_bundle_still_feeds_2048_packets(self):
        """v2 entries truncated to the v1 body remain loadable (R9)."""
        raw = fixture(self.V2_REAL).read_bytes()
        _, cnt, _ = self._feed(raw)
        body = []
        for i in range(cnt):
            e = raw[20 + i * V2:20 + (i + 1) * V2]
            head = e[:V1 - 4]
            body.append(head + struct.pack("<I", zlib.crc32(head) & 0xFFFFFFFF))
        v1 = b"ZVLOOK01" + struct.pack("<III", 1, cnt, V1) + b"".join(body)
        v1 += struct.pack("<I", zlib.crc32(v1) & 0xFFFFFFFF)

        v2, n, packets = self._feed(v1)
        self.assertFalse(v2)
        self.assertEqual(n, cnt)
        for i, pkt in enumerate(packets):
            self.assertEqual(len(pkt), self.PKT_V1)
            self.assertEqual(pkt[2048:2048], b"")
            self.assertEqual(pkt[26:42], body[i][132:148])

    def test_boot_feed_rejects_bad_headers(self):
        raw = bytearray(fixture(self.V2_REAL).read_bytes())

        def reject(blob, needle):
            with self.assertRaises(ValueError) as cm:
                self._feed(bytes(blob))
            self.assertIn(needle, str(cm.exception))

        bad = bytearray(raw)
        bad[0] = 0
        reject(bad, "magic")

        bad = bytearray(raw)
        struct.pack_into("<I", bad, 8, 3)
        reject(bad, "header")

        bad = bytearray(raw)
        struct.pack_into("<I", bad, 12, 0)
        reject(bad, "header")

        bad = bytearray(raw)
        struct.pack_into("<I", bad, 12, 19)
        reject(bad, "header")

        reject(raw[:-1], "header")

        bad = bytearray(raw)
        bad[-1] ^= 0xFF
        reject(bad, "crc")


class P4HostReloadSimulation(unittest.TestCase):
    """Host mirror of lut_view.c lv_reload_bundle()（菜单第三行热加载）。

    顺序与返回码必须和 docs/archive/60-M8M10-热加载与刷新/
    26-LUT热加载-菜单刷新与结果弹层-方案与验收.md §6.4 一致：头 → STAGE → 逐条 CRC → LOAD →
    整包 digest → EOF → MATCH/COMMIT → MASK/apply。0 成功、1 已是最新、
    -1 未找到、-2 包错误、-3 整包 CRC、-4 条目 CRC、-5 模块拒绝、-6 IO。
    """

    V2_REAL = "looks/a7c_looks_v2.bin"
    VISIBLE = 18
    NAME_SZ = 32
    PKT_V1 = 2048
    PKT_V2 = 2096

    class Kmod:
        """catalog_control()/stage_look() 的最小状态机。"""

        def __init__(self):
            self.count = 0
            self.digest = 0
            self.staging = 0
            self.slots = 0
            self.commits = 0
            self.busy = False
            self.loads = []
            self.mask = None

        def control(self, command, digest):
            if command == 0x102:                      # MATCH
                return 0 if (self.count and self.digest == digest) else -22
            if command == 0x101:                      # ABORT
                self.staging = self.slots = 0
                return 0
            if command == 0x100:                      # COMMIT
                if (not self.staging or self.staging > P4HostReloadSimulation.VISIBLE
                        or self.slots != (1 << self.staging) - 1):
                    return -22
                self.count = self.staging
                self.digest = digest
                self.staging = self.slots = 0
                self.commits += 1
                return 0
            if not command or command > P4HostReloadSimulation.VISIBLE:
                return -22
            if self.busy or self.staging:
                return -16
            self.staging = command
            self.slots = 0
            return 0

        def load(self, slot, packet):
            if slot >= self.staging:
                return -22
            self.slots |= 1 << slot
            self.loads.append((slot, bytes(packet)))
            return 0

    @classmethod
    def _packet(cls, entry, slot, v2):
        plen = cls.PKT_V2 if v2 else cls.PKT_V1
        pkt = bytearray(plen)
        struct.pack_into("<I", pkt, 0, slot)
        struct.pack_into("<I", pkt, 4, struct.unpack_from("<I", entry, 100)[0] & 1)
        pkt[8:26] = entry[112:130]
        pkt[26:42] = entry[132:148]
        pkt[44:428] = entry[148:532]
        pkt[428:2048] = entry[532:2152]
        if v2:
            pkt[2048:2096] = entry[2152:2200]
        return bytes(pkt)

    def _run(self, data, mod, notri=False):
        """data=None 表示 open 失败；返回 (rc, names, ids)。"""
        if data is None:
            return -1, [], []
        pos = 0

        def read(n):
            nonlocal pos
            if pos + n > len(data):
                raise EOFError
            out = data[pos:pos + n]
            pos += n
            return out

        try:
            hdr = read(20)
        except EOFError:
            return -2, [], []
        if hdr[:8] != b"ZVLOOK01":
            return -2, [], []
        ver, cnt, esz = struct.unpack_from("<III", hdr, 8)
        v2 = (ver, esz) == (2, V2)
        v1 = (ver, esz) == (1, V1)
        if not (v1 or v2) or not (1 <= cnt <= self.VISIBLE):
            return -2, [], []
        bcrc = zlib.crc32(hdr) & 0xFFFFFFFF
        dcrc = zlib.crc32(hdr[8:20]) & 0xFFFFFFFF
        if mod.control(cnt, 0) != 0:
            return -5, [], []
        names, ids = [], []
        try:
            for i in range(cnt):
                rest = esz - 4
                entry = bytearray(read(rest))
                ecrc = zlib.crc32(entry) & 0xFFFFFFFF
                bcrc = zlib.crc32(entry, bcrc) & 0xFFFFFFFF
                n = entry.find(0, 32, 96)
                if n < 0:
                    n = 64
                else:
                    n -= 32
                raw_name = bytes(entry[32:32 + n])
                if len(raw_name) > self.NAME_SZ - 1:
                    cut = self.NAME_SZ - 1
                    while cut > 0 and (raw_name[cut] & 0xC0) == 0x80:
                        cut -= 1
                    raw_name = raw_name[:cut]
                names.append(raw_name.decode("utf-8", "replace"))
                ids.append(zlib.crc32(bytes(entry[:32])) & 0xFFFFFFFF)
                crc = struct.unpack_from("<I", read(4))[0]
                if ecrc != crc:
                    mod.control(0x101, 0)
                    return -4, [], []
                bcrc = zlib.crc32(struct.pack("<I", crc), bcrc) & 0xFFFFFFFF
                dcrc = zlib.crc32(struct.pack("<I", crc), dcrc) & 0xFFFFFFFF
                if mod.load(i, self._packet(entry, i, v2)) != 0:
                    mod.control(0x101, 0)
                    return -5, [], []
            if bcrc != struct.unpack_from("<I", read(4))[0]:
                mod.control(0x101, 0)
                return -3, [], []
            digest = dcrc
            if pos != len(data):                 # 必须恰好写在 tot 处 EOF
                mod.control(0x101, 0)
                return -2, [], []
        except EOFError:
            mod.control(0x101, 0)
            return -2, [], []

        if mod.control(0x102, digest) == 0:
            mod.control(0x101, 0)
            rc = 1
        elif mod.control(0x100, digest) != 0:
            mod.control(0x101, 0)
            return -5, [], []
        else:
            rc = 0
        mod.mask = 0x0F | (0x20 if (v2 and not notri) else 0)
        return rc, names, ids

    def _real(self):
        return fixture(self.V2_REAL).read_bytes()

    @staticmethod
    def _digest(data):
        """Device catalog digest: header fields + per-entry stored CRC words."""
        _ver, cnt, esz = struct.unpack_from("<III", data, 8)
        buf = bytearray(data[8:20])
        for i in range(cnt):
            stop = 20 + (i + 1) * esz
            buf += data[stop - 4:stop]
        return zlib.crc32(bytes(buf)) & 0xFFFFFFFF

    def test_v2_bundle_commits(self):
        raw = self._real()
        mod = self.Kmod()
        rc, names, ids = self._run(raw, mod)
        self.assertEqual(rc, 0)
        self.assertEqual(mod.count, 18)
        self.assertEqual(mod.digest, self._digest(raw))
        self.assertEqual(mod.commits, 1)
        self.assertEqual(mod.mask, 0x2F)          # matrix|coef|gamma|grid|trigroup
        self.assertEqual(len(names), 18)
        self.assertTrue(all(names))
        self.assertEqual(len(set(ids)), 18)
        self.assertEqual([len(p) for _, p in mod.loads], [self.PKT_V2] * 18)

    def test_identical_bundle_reports_latest(self):
        raw = self._real()
        mod = self.Kmod()
        self.assertEqual(self._run(raw, mod)[0], 0)
        rc, _, _ = self._run(raw, mod)
        self.assertEqual(rc, 1)
        self.assertEqual(mod.commits, 1)          # MATCH 后不得重复提交
        self.assertEqual(mod.mask, 0x2F)

    def test_repacked_content_is_not_reported_latest(self):
        """A new look generation must re-commit even though the trailing CRC
        (CRC residue) is identical for both bundles."""
        raw = bytearray(self._real())
        before = self._digest(bytes(raw))
        raw[20 + 32] ^= 0x01                     # slot 1 name byte
        entry = raw[20:20 + V2]
        struct.pack_into("<I", raw, 20 + V2 - 4,
                         zlib.crc32(bytes(entry[:-4])) & 0xFFFFFFFF)
        struct.pack_into("<I", raw, len(raw) - 4,
                         zlib.crc32(bytes(raw[:-4])) & 0xFFFFFFFF)
        after = self._digest(bytes(raw))
        self.assertNotEqual(before, after, "digest must follow entry content")
        # 换内容后整包尾字仍是同一个 CRC 残差（这就是旧逻辑失效的原因）。
        self.assertEqual(struct.unpack_from("<I", raw, len(raw) - 4)[0],
                         struct.unpack_from("<I", self._real(), len(raw) - 4)[0])

        mod = self.Kmod()
        self.assertEqual(self._run(self._real(), mod)[0], 0)
        self.assertEqual(self._run(bytes(raw), mod)[0], 0)
        self.assertEqual(mod.commits, 2)
        self.assertEqual(mod.digest, after)

    def test_entry_crc_rejected_keeps_catalog(self):
        raw = bytearray(self._real())
        mod = self.Kmod()
        self.assertEqual(self._run(bytes(raw), mod)[0], 0)
        raw[20 + 32] ^= 0x01                     # 首条 name 内翻一位
        rc, _, _ = self._run(bytes(raw), mod)
        self.assertEqual(rc, -4)
        self.assertEqual(mod.commits, 1)
        self.assertEqual(mod.staging, 0)

    def test_bundle_crc_rejected(self):
        raw = bytearray(self._real())
        raw[-1] ^= 0xFF                          # 整包 digest 不符
        mod = self.Kmod()
        self.assertEqual(self._run(bytes(raw), mod)[0], -3)
        self.assertEqual(mod.commits, 0)

    def test_truncated_bundle_rejected(self):
        raw = self._real()
        mod = self.Kmod()
        self.assertEqual(self._run(raw[:-1], mod)[0], -2)
        self.assertEqual(mod.commits, 0)

    def test_trailing_byte_rejected(self):
        raw = self._real() + b"\x00"
        mod = self.Kmod()
        self.assertEqual(self._run(raw, mod)[0], -2)
        self.assertEqual(mod.commits, 0)

    def test_bad_header_and_missing_file(self):
        raw = bytearray(self._real())
        self.assertEqual(self._run(None, self.Kmod())[0], -1)
        for off, val, want in ((0, 0, -2), (8, 3, -2), (12, 0, -2), (12, 19, -2)):
            bad = bytearray(raw)
            struct.pack_into("<I", bad, off, val) if off else bad.__setitem__(0, val)
            self.assertEqual(self._run(bytes(bad), self.Kmod())[0], want, off)

    def test_v1_bundle_commits_without_trigroup(self):
        raw = self._real()
        v2 = (struct.unpack_from("<I", raw, 8)[0],
              struct.unpack_from("<I", raw, 16)[0]) == (2, V2)
        self.assertTrue(v2)
        body = []
        for i in range(18):
            e = raw[20 + i * V2:20 + (i + 1) * V2]
            head = e[:V1 - 4]
            body.append(head + struct.pack("<I", zlib.crc32(head) & 0xFFFFFFFF))
        v1 = b"ZVLOOK01" + struct.pack("<III", 1, 18, V1) + b"".join(body)
        v1 += struct.pack("<I", zlib.crc32(v1) & 0xFFFFFFFF)
        mod = self.Kmod()
        rc, names, _ = self._run(v1, mod)
        self.assertEqual(rc, 0)
        self.assertEqual(mod.mask, 0x0F)          # v1 无三组系数
        self.assertEqual([len(p) for _, p in mod.loads], [self.PKT_V1] * 18)
        self.assertTrue(all(names))

    def test_notri_file_disables_trigroup(self):
        mod = self.Kmod()
        self.assertEqual(self._run(self._real(), mod, notri=True)[0], 0)
        self.assertEqual(mod.mask, 0x0F)

    def test_busy_module_refused(self):
        mod = self.Kmod()
        mod.busy = True
        self.assertEqual(self._run(self._real(), mod)[0], -5)
        self.assertEqual(mod.commits, 0)


if __name__ == "__main__":
    unittest.main()
