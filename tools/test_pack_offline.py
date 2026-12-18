"""A7C 多包存储/导入引擎离线主机单测（Windows + zig 主机 DLL）。

不触碰相机与项目外路径：所有 /setting、/src 访问经 pack_host_shim.c 映射到
项目内 tmp/pack_offline_work 下的临时根目录，测试结束即删除。
运行：python tools\\test_pack_offline.py
"""
import ctypes
import os
import shutil
import struct
import subprocess
import sys
import unittest
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "src" / "zvc_boot"
BUILD_DIR = ROOT / "tmp" / "pack_offline_build"
WORK_DIR = ROOT / "tmp" / "pack_offline_work"
BUNDLE_SRC = ROOT / "looks" / "a7c_retrained18_new_v10_v2-1214-9948ce94.bin"

BUNDLE_MAX = 39696
ENTRY = 2204


def find_zig():
    for cand in (os.environ.get("ZVC_ZIG"),
                 ROOT.parent / "a7c_wifi_agent" / "toolchain" / "zig" / "ziglang" / "zig.exe",
                 shutil.which("zig")):
        if cand and Path(cand).is_file():
            return str(cand)
    return None


def ensure_dll():
    BUILD_DIR.mkdir(parents=True, exist_ok=True)
    dll = BUILD_DIR / "pack_host.dll"
    srcs = [SRC / "pack_store.c", SRC / "pack_import.c", SRC / "pack_import_sd.c",
            SRC.parent / "sd_import" / "zvc_fsys.c",
            SRC / "tests" / "pack_host_shim.c", SRC / "tests" / "pack_host_bridge.c"]
    headers = [SRC / "pack_store.h", SRC / "pack_import.h", SRC / "pack_import_sd.h",
               SRC / "look_bundle.h", SRC.parent / "sd_import" / "zvc_fsys.h",
               SRC / "tests" / "pack_host.h", SRC.parent / "fl4_kmod" / "dyn_look.h",
               SRC.parent / "zvc_cfg.h"]
    need = not dll.is_file()
    if not need:
        newest = max(p.stat().st_mtime for p in srcs + headers if p.is_file())
        need = dll.stat().st_mtime < newest
    if need:
        zig = find_zig()
        if not zig:
            raise unittest.SkipTest("未找到 zig，跳过主机离线单测")
        env = dict(os.environ)
        env["ZIG_LOCAL_CACHE_DIR"] = str(BUILD_DIR / "zcache")
        env["ZIG_GLOBAL_CACHE_DIR"] = str(BUILD_DIR / "zcache-g")
        cmd = [zig, "cc", "-target", "x86_64-windows-gnu", "-shared",
               "-DZVC_PACK_HOST", "-I", str(SRC), "-I", str(SRC / "tests")]
        cmd += [str(p) for p in srcs] + ["-o", str(dll)]
        subprocess.run(cmd, check=True, env=env)
    return dll


def fix_entry(e):
    e = bytearray(e)
    struct.pack_into("<I", e, len(e) - 4, zlib.crc32(bytes(e[:-4])) & 0xFFFFFFFF)
    return bytes(e)


def rebuild(entries, version=2):
    stride = len(entries[0])
    hdr = struct.pack("<8sIII", b"ZVLOOK01", version, len(entries), stride)
    body = hdr + b"".join(entries)
    return body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)


_BASE = None


def base_entries():
    global _BASE
    if _BASE is None:
        data = BUNDLE_SRC.read_bytes()
        magic, ver, count, stride = struct.unpack_from("<8sIII", data, 0)
        assert magic == b"ZVLOOK01" and ver == 2 and stride == ENTRY and count == 18
        _BASE = [data[20 + i * stride:20 + (i + 1) * stride] for i in range(count)]
    return _BASE


def bundle_n(n, salt=0):
    es = []
    for i in range(n):
        e = bytearray(base_entries()[i % 18])
        if salt:
            struct.pack_into("<I", e, 96, salt * 100 + i + 1)
        es.append(fix_entry(e))
    return rebuild(es)


def entry_adjust(e):
    return (struct.unpack_from("<b", e, 104)[0],
            struct.unpack_from("<b", e, 107)[0],
            struct.unpack_from("<b", e, 105)[0],
            struct.unpack_from("<b", e, 106)[0],
            e[108], e[109])


def crc32(b):
    return zlib.crc32(b) & 0xFFFFFFFF


def build_legacy_cfg(ids, adjusts, sharps, sel_slot):
    """构造 268 B ZvcConfigState（与 src/zvc_cfg.h 布局一致）。"""
    blob = bytearray(268)
    struct.pack_into("<IIII", blob, 0, 0x4143565A, 1,
                     ids[sel_slot] if sel_slot < len(ids) else 0, len(ids))
    for j, (lid, a) in enumerate(zip(ids, adjusts)):
        con, sat, hi, sh, fade, st10 = a
        struct.pack_into("<IbbbbBB2x", blob, 16 + 12 * j,
                         lid, con, sat, hi, sh, fade, st10)
    for j, s in enumerate(sharps):
        struct.pack_into("<b", blob, 244 + j, s)
    blob[263] = sel_slot
    struct.pack_into("<I", blob, 264, crc32(bytes(blob[:264])))
    return bytes(blob)


class PackHost:
    def __init__(self, dll):
        self.lib = ctypes.CDLL(str(dll))
        c = ctypes
        self.c = c

        def f(name, res, args):
            fn = getattr(self.lib, name)
            fn.restype = res
            fn.argtypes = args
            return fn

        c_void = c.c_void_p
        c_int = c.c_int
        c_u32 = c.c_uint32
        c_char = c.c_char_p
        self.set_root = f("th_set_root", None, [c_char])
        self.validate = f("th_validate", c_int, [c_char, c_int])
        self.name_valid = f("th_name_valid", c_int, [c_char])
        self.compare = f("th_compare", c_int, [c_char, c_char])
        self.read_pack = f("th_read_pack", c_int, [c_char, c_void, c_u32])
        self.write_pack = f("th_write_pack", c_int, [c_char, c_char, c_u32])
        self.delete_pack = f("th_delete_pack", c_int, [c_char])
        self.active_name = f("th_active_name", c_int, [c_void])
        self.write_active_name = f("th_write_active_name", c_int, [c_char])
        self.clear_active_name = f("th_clear_active_name", c_int, [])
        self.prepare_pack = f("th_prepare_pack", c_int, [])
        self.view_load = f("th_view_load", c_int, [c_char, c_int])
        self.view_stash = f("th_view_stash", None, [])
        self.view_fp = f("th_view_fingerprint", c_u32, [])
        self.view_slots = f("th_view_slots", c_u32, [])
        self.view_look_id = f("th_view_look_id", c_u32, [c_int])
        self.view_look_crc = f("th_view_look_crc", c_u32, [c_int])
        self.view_set_adjust = f("th_view_set_adjust", None,
                                 [c_int] * 8)
        self.view_get_adjust = f("th_view_get_adjust", None, [c_int, c_void])
        self.view_set_saved_adjust = f("th_view_set_saved_adjust", None, [c_int] * 8)
        self.view_set_saved_sel = f("th_view_set_saved_sel", None, [c_int])
        self.view_remember = f("th_view_remember", c_int, [c_int])
        self.view_restore = f("th_view_restore", c_int, [c_u32, c_int])
        self.view_recall = f("th_view_recall", c_int, [])
        self.view_remember_selection = f("th_view_remember_selection", c_int, [])
        self.view_switch_remember = f("th_view_switch_remember", c_int, [])
        self.view_migrate = f("th_view_migrate", c_int, [])
        self.act_reset = f("th_import_reset_activation", None, [])
        self.act_fail = f("th_import_set_activate_fail", None, [c_int])
        self.act_calls = f("th_import_activate_calls", c_int, [])
        self.act_last = f("th_import_activated_last", c_char, [])
        self.import_scan = f("th_import_scan", c_int,
                             [c_char, c_u32, c.POINTER(c_u32), c_void, c_u32])
        self.scan_item = f("th_scan_item", c_int,
                           [c_int, c.POINTER(c_u32), c.POINTER(c_u32), c.POINTER(c_u32)])
        self._import_one = f("th_import_one", c_int, [c_char, c_char, c_int])
        self._import_batch = f("th_import_batch", c_int,
                               [c_char, c.POINTER(c_u32), c_u32, c_int,
                                c.POINTER(c_u32)])
        self._activate_stored = f("th_activate_stored", c_int, [c_char])
        self._fault_import_one = f("th_fault_import_one", c_int,
                                   [c_char, c_char, c_int, c_int, c_int,
                                    c_int, c_int])
        self.sd_reset = f("th_sd_reset", None, [])
        self.sd_set_mounted = f("th_sd_set_mounted", None, [c_int])
        self._sd_add = f("th_sd_add", c_int, [c_char, c_void, c_u32, c_u32])
        self._sd_scan = f("th_sd_scan", c_int,
                          [c_u32, c.POINTER(c_u32), c_void, c_u32])
        self._sd_pair_scan = f("th_sd_pair_scan", c_int,
                               [c_char, c_u32, c.POINTER(c_u32), c_void, c_u32])
        self._sd_import_one = f("th_sd_import_one", c_int, [c_char, c_int])
        self._sd_pair_import_one = f("th_sd_pair_import_one", c_int,
                                     [c_char, c_char, c_int])
        self.sd_last_open = f("th_sd_last_open", c_char, [])
        self.sd_opens = f("th_sd_opens", c_int, [])

    def _b(self, v):
        return v if isinstance(v, bytes) else str(v).encode("utf-8")

    def import_one(self, d, name, make_active):
        return self._import_one(self._b(d), self._b(name), make_active)

    def import_batch(self, d, indices, count, make_active, out_done):
        return self._import_batch(self._b(d), indices, count, make_active,
                                  out_done)

    def activate_stored(self, name):
        return self._activate_stored(self._b(name))

    def fault_import_one(self, d, name, make_active, fail_activate,
                         write_fail_at, delete_fail_at, set_active_fail_at):
        return self._fault_import_one(
            self._b(d), self._b(name), make_active, fail_activate,
            write_fail_at, delete_fail_at, set_active_fail_at)

    # ---- 便捷封装 ----
    def setroot(self, root):
        self.set_root(str(root).encode("utf-8"))

    def write_pack_buf(self, name, data):
        return self.write_pack(name.encode("utf-8"), data, len(data))

    def read_pack_buf(self, name):
        buf = (ctypes.c_ubyte * BUNDLE_MAX)()
        n = self.read_pack(name.encode("utf-8"), ctypes.cast(buf, ctypes.c_void_p),
                           BUNDLE_MAX)
        return n, bytes(buf[:n]) if n > 0 else b""

    def active(self):
        out = ctypes.create_string_buffer(256)
        self.active_name(ctypes.cast(out, ctypes.c_void_p))
        return out.value.decode("utf-8")

    def set_adjust(self, slot, con, sat, hi, sh, fade, st10, sharp):
        self.view_set_adjust(slot, con, sat, hi, sh, fade, st10, sharp)

    def get_adjust(self, slot):
        out = (ctypes.c_int * 7)()
        self.view_get_adjust(slot, ctypes.cast(out, ctypes.c_void_p))
        return tuple(out)

    def scan(self, vdir, cap=32):
        cnt = ctypes.c_uint32(999)
        names = ctypes.create_string_buffer(8192)
        rc = self.import_scan(str(vdir).encode("utf-8"), cap, ctypes.byref(cnt),
                              ctypes.cast(names, ctypes.c_void_p), 8192)
        return rc, cnt.value, names.value.decode("utf-8")

    def add_sd(self, name, data, attr=0):
        return self._sd_add(name.encode("utf-8"), data, len(data), attr)

    def scan_sd(self, cap=32):
        cnt = ctypes.c_uint32(999)
        names = ctypes.create_string_buffer(8192)
        rc = self._sd_scan(cap, ctypes.byref(cnt),
                           ctypes.cast(names, ctypes.c_void_p), 8192)
        return rc, cnt.value, names.value.decode("utf-8")

    def scan_pair(self, vdir, cap=32):
        cnt = ctypes.c_uint32(999)
        names = ctypes.create_string_buffer(8192)
        rc = self._sd_pair_scan(str(vdir).encode("utf-8"), cap,
                                ctypes.byref(cnt),
                                ctypes.cast(names, ctypes.c_void_p), 8192)
        return rc, cnt.value, names.value.decode("utf-8")

    def sd_import_one(self, name, make_active):
        return self._sd_import_one(self._b(name), make_active)

    def sd_pair_import_one(self, d, name, make_active):
        return self._sd_pair_import_one(self._b(d), self._b(name), make_active)


P = None
_SAVED_ROOT = None


def setUpModule():
    global P, _SAVED_ROOT
    if os.name != "nt":
        raise unittest.SkipTest("仅 Windows 主机离线单测")
    dll = ensure_dll()
    P = PackHost(dll)
    _SAVED_ROOT = os.getcwd()


def tearDownModule():
    global P
    P = None
    # 构建缓存目录保留以便复测（临时目录，提交前由人工清理）；仅清测试根目录。
    if WORK_DIR.exists():
        shutil.rmtree(WORK_DIR, ignore_errors=True)


class Base(unittest.TestCase):
    def setUp(self):
        self.root = WORK_DIR / self.id().split(".")[-1]
        if self.root.exists():
            shutil.rmtree(self.root, ignore_errors=True)
        (self.root / "setting" / "a7c").mkdir(parents=True)
        (self.root / "src").mkdir(parents=True)
        P.setroot(self.root)
        P.act_reset()
        P.act_fail(0)
        P.sd_reset()

    def tearDown(self):
        P.act_fail(0)
        shutil.rmtree(self.root, ignore_errors=True)

    def write_src(self, name, data):
        (self.root / "src" / name).write_bytes(data)


class TestValidate(Base):
    def test_valid_and_errors(self):
        good = bundle_n(2)
        self.assertEqual(P.validate(good, len(good)), 0)
        self.assertEqual(P.validate(good[:40], 40), -22)
        self.assertEqual(P.validate(good, len(good) + 1), -22)
        bad_outer = bytearray(good)
        bad_outer[-1] ^= 1
        self.assertEqual(P.validate(bytes(bad_outer), len(good)), -22)
        bad_inner = bytearray(good)
        bad_inner[20 + 100] ^= 1
        self.assertEqual(P.validate(bytes(bad_inner), len(good)), -22)
        # 条目 adjust 越界（contrast=10）但 CRC 正确
        e = bytearray(base_entries()[0])
        struct.pack_into("<b", e, 104, 10)
        bad_adj = rebuild([fix_entry(e)])
        self.assertEqual(P.validate(bad_adj, len(bad_adj)), -22)
        # 重复 id：复制第二条并修 CRC
        e0 = base_entries()[0]
        dup = rebuild([fix_entry(e0), fix_entry(e0)])
        self.assertEqual(P.validate(dup, len(dup)), -22)
        # 超长尾随
        extra = rebuild([fix_entry(e0)]) + b"\x00\x00\x00\x00"
        self.assertEqual(P.validate(extra, len(extra)), -22)

    def test_v1_accepted(self):
        # v1 包：2156 字节条目（取 v2 条目前 2152 + CRC）直接兼容
        e2 = base_entries()[0]
        e1 = fix_entry(e2[:2152] + b"\x00\x00\x00\x00")
        v1 = rebuild([e1], version=1)
        self.assertEqual(P.validate(v1, len(v1)), 0)
        # v1 coef 越界仍拒绝（后 4 项必须 0..255）
        bad = bytearray(e1)
        struct.pack_into("<h", bad, 132 + 2 * 4, -1)
        self.assertEqual(P.validate(rebuild([fix_entry(bad)], version=1),
                                   len(rebuild([fix_entry(bad)], version=1))), -22)
        # v2 头但条目 flags bit1 清除视为损坏
        e = bytearray(e2)
        flags = struct.unpack_from("<I", e, 100)[0] & ~2
        struct.pack_into("<I", e, 100, flags)
        self.assertEqual(P.validate(rebuild([fix_entry(e)]), len(rebuild([fix_entry(e)]))), -22)


class TestNames(Base):
    def test_name_valid(self):
        for good in ("A", "Pack-1", "中文名", "\u00e9look", "a" * 251):
            self.assertEqual(P.name_valid(good.encode("utf-8")), 1, good)
        for bad in ("", ".", "..", ".hidden", "a/b", "a\\b", "a\x01b",
                    "a\x7fb", "a" * 252, b"\xffbad", b"\xc0\xaf"):
            self.assertEqual(P.name_valid(bad if isinstance(bad, bytes)
                                          else bad.encode("utf-8")), 0, bad)

    def test_compare(self):
        self.assertLess(P.compare(b"Pack1", b"Pack2"), 0)
        self.assertLess(P.compare(b"Pack2", b"Pack10"), 0)
        self.assertEqual(P.compare(b"abc", b"abc"), 0)
        self.assertLess(P.compare(b"Pack", b"Pack1"), 0)
        self.assertGreater(P.compare(b"a", b"B"), 0)  # 字节序：'a'(0x61) > 'B'(0x42)


class TestStore(Base):
    def test_io_and_active(self):
        data = bundle_n(2)
        self.assertEqual(P.write_pack_buf("Pack1", data), 0)
        self.assertTrue((self.root / "setting" / "a7c" / "packs" / "Pack1.bin").is_file())
        n, got = P.read_pack_buf("Pack1")
        self.assertEqual((n, got), (len(data), data))
        self.assertEqual(P.read_pack_buf("Missing")[0], -2)
        self.assertEqual(P.write_active_name(b"Pack1"), 0)
        self.assertEqual(P.active(), "Pack1")
        self.assertEqual(P.write_active_name(b"bad/name"), -22)
        self.assertEqual(P.clear_active_name(), 0)
        self.assertEqual(P.active(), "")
        self.assertEqual(P.delete_pack(b"Pack1"), 0)
        self.assertEqual(P.read_pack_buf("Pack1")[0], -2)
        self.assertEqual(P.delete_pack(b"Pack1"), 0)  # 已删亦为 0

    def test_prepare_migrates_legacy_look(self):
        data = bundle_n(2)
        (self.root / "setting" / "a7c" / "a7c_looks.bin").write_bytes(data)
        self.assertEqual(P.prepare_pack(), 0)
        n, got = P.read_pack_buf("Default")
        self.assertEqual((n, got), (len(data), data))
        self.assertEqual(P.active(), "Default")
        # 已存在活动包时保持幂等
        self.assertEqual(P.prepare_pack(), 0)
        self.assertEqual(P.active(), "Default")

    def test_prepare_no_legacy(self):
        self.assertEqual(P.prepare_pack(), 0)
        self.assertEqual(P.active(), "")


class TestView(Base):
    def test_view_defaults_and_isolation(self):
        a = bundle_n(2)
        b = bundle_n(3)  # 不同指纹但共享前两条 recipe
        e1, e2 = base_entries()[0], base_entries()[1]
        self.assertEqual(P.view_load(a, len(a)), 0)
        self.assertEqual(P.view_slots(), 3)
        self.assertNotEqual(P.view_fp(), 0)
        fp_a = P.view_fp()
        self.assertEqual(P.view_look_id(1), crc32(e1[:32]))
        self.assertEqual(P.view_look_crc(1), crc32(e1[:-4]))
        exp1 = entry_adjust(e1)
        got1 = P.get_adjust(1)
        self.assertEqual(got1, exp1 + (127,))
        self.assertEqual(P.get_adjust(2), entry_adjust(e2) + (127,))
        # 修改并记住（selected=2）
        P.set_adjust(1, -3, 4, -2, 1, 5, 8, -5)
        P.set_adjust(2, 1, 2, 3, 4, 5, 6, 9)
        self.assertEqual(P.view_remember(2), 0)
        # 换包恢复：指纹无关，记忆按 recipe_crc 生效
        self.assertEqual(P.view_load(b, len(b)), 0)
        fp_b = P.view_fp()
        self.assertNotEqual(fp_a, fp_b)
        self.assertEqual(P.view_recall(), 0)  # B 包无选中记录
        self.assertEqual(P.view_restore(0, 0), 2)
        got_b1 = P.get_adjust(1)
        self.assertEqual(got_b1, (-3, 4, -2, 1, 5, 8, -5))
        self.assertEqual(P.get_adjust(2), (1, 2, 3, 4, 5, 6, 9))
        self.assertEqual(P.get_adjust(3), entry_adjust(base_entries()[2]) + (127,))
        # 原包恢复与 legacy 掩码跳过
        self.assertEqual(P.view_load(a, len(a)), 0)
        P.set_adjust(1, 0, 0, 0, 0, 0, 10, 127)
        self.assertEqual(P.view_restore(0, 0), 2)
        self.assertEqual(P.get_adjust(1), (-3, 4, -2, 1, 5, 8, -5))
        self.assertEqual(P.view_restore(1 << 1, 0), 1)
        self.assertEqual(P.get_adjust(1), (-3, 4, -2, 1, 5, 8, -5))
        self.assertEqual(P.get_adjust(2), (1, 2, 3, 4, 5, 6, 9))

    def test_selection_memory_and_switch(self):
        a = bundle_n(2)
        b = bundle_n(2, salt=1)
        self.assertEqual(P.view_load(a, len(a)), 0)
        P.set_adjust(1, -3, 4, -2, 1, 5, 8, -5)
        self.assertEqual(P.view_remember(2), 0)
        self.assertEqual(P.view_recall(), 2)
        self.assertEqual(P.view_load(b, len(b)), 0)
        self.assertEqual(P.view_recall(), 0)
        # 切包记忆：old 有 saved 状态，now 为 B
        self.assertEqual(P.view_load(a, len(a)), 0)
        P.view_set_saved_sel(2)
        P.set_adjust(1, 1, 1, 1, 1, 1, 10, 3)
        P.view_set_saved_adjust(1, 1, 1, 1, 1, 1, 10, 3)
        P.view_stash()
        self.assertEqual(P.view_load(b, len(b)), 0)
        self.assertEqual(P.view_switch_remember(), 0)
        self.assertEqual(P.view_recall(), 0)  # 当前 B 无记录
        self.assertEqual(P.view_load(a, len(a)), 0)
        self.assertEqual(P.view_recall(), 2)
        P.view_set_saved_sel(1)
        self.assertEqual(P.view_remember_selection(), 0)
        self.assertEqual(P.view_recall(), 1)

    def test_migrate_legacy_cfg(self):
        a = bundle_n(2)
        self.assertEqual(P.view_load(a, len(a)), 0)
        id1, id2 = P.view_look_id(1), P.view_look_id(2)
        adj1 = (-3, 4, -2, 1, 2, 7)
        adj2 = (1, -1, 0, 2, 0, 10)
        cfg = build_legacy_cfg([0, id1, id2], [(0, 0, 0, 0, 0, 10), adj1, adj2],
                               [127, -5, 127], 2)
        (self.root / "setting" / "a7c" / "a7c.cfg").write_bytes(cfg)
        self.assertEqual(P.view_migrate(), 2)
        self.assertTrue((self.root / "setting" / "a7c" / "look_adj.bin").is_file())
        # 再次迁移：look_adj.bin 已存在，直接返回 0
        P.set_adjust(1, 0, 0, 0, 0, 0, 10, 127)
        P.set_adjust(2, 0, 0, 0, 0, 0, 10, 127)
        self.assertEqual(P.view_migrate(), 0)
        P.set_adjust(1, 0, 0, 0, 0, 0, 10, 127)
        P.set_adjust(2, 0, 0, 0, 0, 0, 10, 127)
        # 新视图从 look_adj.bin 恢复
        self.assertEqual(P.view_load(a, len(a)), 0)
        self.assertEqual(P.view_restore(0, 0), 2)
        self.assertEqual(P.get_adjust(1), adj1 + (-5,))
        self.assertEqual(P.get_adjust(2), adj2 + (127,))
        self.assertEqual(P.view_recall(), 2)

    def test_migrate_invalid_cfg(self):
        a = bundle_n(2)
        self.assertEqual(P.view_load(a, len(a)), 0)
        bad = bytearray(build_legacy_cfg([0, 1, 2], [(0, 0, 0, 0, 0, 10)] * 3,
                                         [127] * 3, 0))
        bad[-1] ^= 1
        (self.root / "setting" / "a7c" / "a7c.cfg").write_bytes(bytes(bad))
        self.assertEqual(P.view_migrate(), -22)


class TestImport(Base):
    def test_scan_and_import_one(self):
        self.write_src("Pack10.bin", bundle_n(1, salt=10))
        self.write_src("Pack2.bin", bundle_n(1, salt=2))
        self.write_src("Pack1.bin", bundle_n(1, salt=1))
        self.write_src("Corrupt.bin", b"not-a-bundle")
        self.write_src("ok.TXT", bundle_n(1, salt=3))
        v1_bytes = rebuild([fix_entry(base_entries()[0][:2152] +
                                      b"\x00\x00\x00\x00")], version=1)
        self.write_src("v1.bin", v1_bytes)
        rc, cnt, names = P.scan(self.root / "src")
        self.assertEqual(rc, 0)
        self.assertEqual(names, "Pack1\nPack2\nPack10\nv1")
        self.assertEqual(cnt, 4)
        sz, dig, fp = ctypes.c_uint32(), ctypes.c_uint32(), ctypes.c_uint32()
        self.assertEqual(P.scan_item(0, ctypes.byref(sz), ctypes.byref(dig),
                                     ctypes.byref(fp)), 0)
        data1 = bundle_n(1, salt=1)
        self.assertEqual((sz.value, dig.value), (len(data1), struct.unpack_from("<I", data1, len(data1) - 4)[0]))
        self.assertNotEqual(fp.value, 0)
        # 导入并激活
        d = self.root / "src"
        self.assertEqual(P.import_one(d, "Pack1", 1), 0)
        self.assertEqual(P.active(), "Pack1")
        self.assertEqual(P.act_calls(), 1)
        self.assertEqual(P.act_last(), b"Pack1")
        self.assertEqual(P.read_pack_buf("Pack1")[1], data1)
        # 非激活导入不触发 activate
        self.assertEqual(P.import_one(d, "Pack2", 0), 0)
        self.assertEqual(P.act_calls(), 1)
        self.assertEqual(P.active(), "Pack1")
        self.assertEqual(P.read_pack_buf("Pack2")[0], len(bundle_n(1, salt=2)))
        # 覆盖当前活动包同名会重新激活
        self.assertEqual(P.import_one(d, "Pack1", 0), 0)
        self.assertEqual(P.act_calls(), 2)
        self.assertEqual(P.act_last(), b"Pack1")
        # v1 兼容：可直接导入并激活
        self.assertEqual(P.import_one(d, "v1", 1), 0)
        self.assertEqual(P.active(), "v1")
        self.assertEqual(P.read_pack_buf("v1")[1], v1_bytes)
        self.assertEqual(P.act_calls(), 3)
        # 缺失/坏包
        self.assertEqual(P.import_one(d, "Missing", 1), -2)
        self.write_src("Bad.bin", b"broken")
        self.assertEqual(P.import_one(d, "Bad", 1), -22)
        self.assertEqual(P.act_calls(), 3)

    def test_batch_and_empty(self):
        d = self.root / "src"
        for i in range(1, 4):
            self.write_src(f"P{i}.bin", bundle_n(1, salt=i))
        self.assertEqual(P.import_batch(d, ctypes.POINTER(ctypes.c_uint32)(), 0, 0,
                                        ctypes.byref(ctypes.c_uint32())), 0)
        idx = (ctypes.c_uint32 * 3)(2, 0, 1)
        done = ctypes.c_uint32(99)
        self.assertEqual(P.import_batch(d, idx, 2, 1, ctypes.byref(done)), 0)
        self.assertEqual(done.value, 2)
        self.assertTrue((self.root / "setting" / "a7c" / "packs" / "P3.bin").is_file())
        self.assertTrue((self.root / "setting" / "a7c" / "packs" / "P1.bin").is_file())
        self.assertFalse((self.root / "setting" / "a7c" / "packs" / "P2.bin").is_file())
        self.assertEqual(P.active(), "P1")
        # 越界：前一个成功，第二个失败
        idx2 = (ctypes.c_uint32 * 2)(1, 99)
        done = ctypes.c_uint32(99)
        self.assertEqual(P.import_batch(d, idx2, 2, 0, ctypes.byref(done)), -22)
        self.assertEqual(done.value, 1)
        self.assertTrue((self.root / "setting" / "a7c" / "packs" / "P2.bin").is_file())

    def test_full_limit_and_overwrite(self):
        d = self.root / "src"
        names = [f"P{i:02d}" for i in range(1, 19)]
        for i, n in enumerate(names, 1):
            self.write_src(f"{n}.bin", bundle_n(1, salt=i))
            self.assertEqual(P.import_one(d, n, 0), 0)
        # 第 19 个新包被拒
        self.write_src("P19.bin", bundle_n(1, salt=19))
        self.assertEqual(P.import_one(d, "P19", 1), -122)
        self.assertFalse((self.root / "setting" / "a7c" / "packs" / "P19.bin").is_file())
        # 满库覆盖已有包成功
        new1 = bundle_n(2, salt=100)
        self.write_src("P01.bin", new1)
        self.assertEqual(P.import_one(d, "P01", 0), 0)
        self.assertEqual(P.read_pack_buf("P01")[1], new1)

    def test_import_activation_rollback(self):
        d = self.root / "src"
        a = bundle_n(1, salt=1)
        b = bundle_n(1, salt=2)
        self.write_src("A.bin", a)
        self.write_src("B.bin", b)
        # 新包激活失败：回滚删除新包并清除活动名
        self.assertEqual(P.fault_import_one(d, "A", 1, 1, 0, 0, 0), -5)
        self.assertFalse((self.root / "setting" / "a7c" / "packs" / "A.bin").exists())
        self.assertEqual(P.active(), "")
        # 正常存入 A 并激活，再覆盖 A 激活失败：恢复旧包与旧活动名
        self.assertEqual(P.import_one(d, "A", 1), 0)
        self.assertEqual(P.active(), "A")
        a2 = bundle_n(2, salt=3)
        self.write_src("A.bin", a2)
        self.assertEqual(P.fault_import_one(d, "A", 1, 1, 0, 0, 0), -5)
        self.assertEqual(P.read_pack_buf("A")[1], a)
        self.assertEqual(P.active(), "A")
        # 写盘失败直接返回 -5 且旧包不变
        self.assertEqual(P.fault_import_one(d, "A", 1, 0, 1, 0, 0), -5)
        self.assertEqual(P.read_pack_buf("A")[1], a)
        # 失败回滚也失败 -> -117：删除新包失败
        self.assertEqual(P.fault_import_one(d, "B", 1, 1, 0, 1, 0), -117)
        self.assertTrue((self.root / "setting" / "a7c" / "packs" / "B.bin").exists())
        self.assertEqual(P.active(), "A")
        # 清理上一步残留的 B，再测恢复活动名失败 -> -117
        self.assertEqual(P.delete_pack(b"B"), 0)
        self.assertEqual(P.fault_import_one(d, "B", 1, 1, 0, 0, 2), -117)
        self.assertEqual(P.active(), "B")  # 恢复失败，保留失败前写入的新活动名
        self.assertFalse((self.root / "setting" / "a7c" / "packs" / "B.bin").exists())

    def test_activate_stored(self):
        d = self.root / "src"
        self.write_src("A.bin", bundle_n(1, salt=1))
        self.write_src("B.bin", bundle_n(1, salt=2))
        self.assertEqual(P.import_one(d, "A", 1), 0)
        self.assertEqual(P.import_one(d, "B", 0), 0)
        self.assertEqual(P.active(), "A")
        P.act_reset()
        self.assertEqual(P.activate_stored("B"), 0)
        self.assertEqual(P.active(), "B")
        self.assertEqual(P.act_calls(), 1)
        self.assertEqual(P.act_last(), b"B")
        self.assertEqual(P.activate_stored("Missing"), -2)
        (self.root / "setting" / "a7c" / "packs" / "Bad.bin").write_bytes(b"bad")
        self.assertEqual(P.activate_stored("Bad"), -22)
        self.assertEqual(P.active(), "B")
        # 激活回调失败：恢复旧活动名
        P.act_reset()
        P.act_fail(1)
        self.assertEqual(P.activate_stored("A"), -5)
        self.assertEqual(P.active(), "B")


class TestImportSd(Base):
    """SD 原始扫描源（Fsys B:/7CM/LUTS）+ 与内部暂存合并的 pair 源。"""

    def test_sd_scan_filters_and_imports(self):
        good1 = bundle_n(2, salt=5)
        good2 = bundle_n(1, salt=6)
        self.assertGreaterEqual(P.add_sd("SDPACK.BIN", good1), 0)
        self.assertGreaterEqual(P.add_sd("sdlow.bin", good2), 0)
        P.add_sd("BAD.BIN", b"not-a-bundle")
        P.add_sd("NOTE.TXT", good1)
        P.add_sd("DIR1.BIN", good1, attr=0x10)
        P.add_sd("VOL.BIN", good1, attr=0x08)
        P.add_sd("HUGE.BIN", good1 + b"\x00" * BUNDLE_MAX)
        e1 = fix_entry(base_entries()[0][:2152] + b"\x00\x00\x00\x00")
        P.add_sd("OLDPACK.BIN", rebuild([e1], version=1))
        rc, cnt, names = P.scan_sd()
        self.assertEqual(rc, 0)
        self.assertEqual(cnt, 3)  # 坏包/超长包在读入校验阶段被过滤；v1 兼容保留
        self.assertEqual(names, "OLDPACK\nSDPACK\nsdlow")
        # 读：.bin 未命中回退 .BIN
        self.assertEqual(P.sd_import_one("SDPACK", 1), 0)
        self.assertEqual(P.active(), "SDPACK")
        self.assertEqual(P.read_pack_buf("SDPACK")[1], good1)
        self.assertEqual(P.act_calls(), 1)
        self.assertEqual(P.sd_last_open(), b"B:/7CM/LUTS/SDPACK.BIN")
        # 原名命中 .bin
        self.assertEqual(P.sd_import_one("sdlow", 0), 0)
        self.assertEqual(P.read_pack_buf("sdlow")[1], good2)
        self.assertEqual(P.sd_last_open(), b"B:/7CM/LUTS/sdlow.bin")
        self.assertEqual(P.act_calls(), 1)
        # v1 包兼容导入
        old_bytes = rebuild([e1], version=1)
        self.assertEqual(P.sd_import_one("OLDPACK", 0), 0)
        self.assertEqual(P.read_pack_buf("OLDPACK")[1], old_bytes)
        # 坏包 / 超长 / 不存在
        self.assertEqual(P.sd_import_one("BAD", 0), -22)
        self.assertEqual(P.sd_import_one("HUGE", 0), -27)
        self.assertEqual(P.sd_import_one("Missing", 0), -117)
        self.assertEqual(P.sd_import_one("DIR1", 0), -117)  # 仅校验名合法后读 SD

    def test_sd_not_mounted(self):
        P.add_sd("SDPACK.BIN", bundle_n(1, salt=1))
        P.sd_set_mounted(0)
        rc, cnt, names = P.scan_sd()
        self.assertEqual((rc, cnt, names), (0, 0, ""))
        self.assertEqual(P.sd_import_one("SDPACK", 0), -117)
        d = self.root / "src"
        rc, cnt, names = P.scan_pair(d)
        self.assertEqual((rc, cnt, names), (0, 0, ""))

    def test_pair_prefers_sd_and_falls_back(self):
        inner = self.root / "setting" / "a7c" / "import"
        inner.mkdir(parents=True)
        sd_dup = bundle_n(2, salt=9)
        in_dup = bundle_n(1, salt=8)
        sd_box = bundle_n(1, salt=10)
        in_only = bundle_n(1, salt=7)
        self.assertGreaterEqual(P.add_sd("DUP.BIN", sd_dup), 0)
        self.assertGreaterEqual(P.add_sd("SDBOX.BIN", sd_box), 0)
        (inner / "DUP.bin").write_bytes(in_dup)
        (inner / "INNER.bin").write_bytes(in_only)
        rc, cnt, names = P.scan_pair(inner)
        self.assertEqual(rc, 0)
        self.assertEqual(cnt, 3)
        self.assertEqual(names, "DUP\nINNER\nSDBOX")
        # 同名以 SD 为准
        self.assertEqual(P.sd_pair_import_one(inner, "DUP", 0), 0)
        self.assertEqual(P.read_pack_buf("DUP")[1], sd_dup)
        # SD 无此包时回退内部暂存
        self.assertEqual(P.sd_pair_import_one(inner, "INNER", 0), 0)
        self.assertEqual(P.read_pack_buf("INNER")[1], in_only)
        self.assertEqual(P.sd_last_open(), b"B:/7CM/LUTS/INNER.BIN")  # SD 先试 .bin/.BIN 均未命中

    def test_pair_missing_internal_dir(self):
        self.assertGreaterEqual(P.add_sd("SDBOX.BIN", bundle_n(1, salt=3)), 0)
        missing = self.root / "setting" / "a7c" / "import"
        rc, cnt, names = P.scan_pair(missing)
        self.assertEqual((rc, cnt, names), (0, 1, "SDBOX"))
        self.assertEqual(P.sd_pair_import_one(missing, "SDBOX", 0), 0)
        self.assertTrue((self.root / "setting" / "a7c" / "packs" / "SDBOX.bin").is_file())

    def test_pair_scan_cap(self):
        inner = self.root / "setting" / "a7c" / "import"
        inner.mkdir(parents=True)
        for n in ("SDCAP.BIN",):
            P.add_sd(n, bundle_n(1, salt=1))
        (inner / "INCAP.bin").write_bytes(bundle_n(1, salt=2))
        rc, cnt, _ = P.scan_pair(inner, cap=1)
        self.assertEqual(rc, -28)
        self.assertEqual(cnt, 1)


if __name__ == "__main__":
    unittest.main(verbosity=2)
