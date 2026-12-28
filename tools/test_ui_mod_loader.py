"""动态模块装载/解析/服务主机测试（docs/40-UI与菜单/42 §9.3 阶段 B2）。

生成真实 ARM `.7CM` 夹具（经 build_ui_mod.py），构造畸形样本，编译
tools/ui_mod_host_test.c（及核心 parse/loader/arena）为主机可执行文件，
按子场景逐进程运行断言。
"""
import json
import shutil
import struct
import subprocess
import sys
import unittest
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ROOT / "tools"
SRC = ROOT / "src"
sys.path.insert(0, str(TOOLS))
import build_ui_mod  # noqa: E402

# 与 src/ui_core/a7c_mod_parse.h 一致
OK = 0
TOOBIG = 3
HEADER = 5
ELF = 6
RELOC = 7
NOENTRY = 8
ABI_FAIL = 13
HOOK_FAIL = 14
CMD_FAIL = 15

HDR = 48
MAX_FILE = 96 * 1024
MAX_SPAN = 128 * 1024
TOTAL_SPAN = 384 * 1024

FIXTURE_TPL = """{abi_define}#include "a7c_ui_mod.h"

#define A7C_UI_MOD_RAM_BUDGET {budget}u

static const char {id}_title[] = "{id}";
char zvc_{id}_bss[64];
const char *const zvc_{id}_title_ptr = {id}_title;
static const char *const {id}_pool[2] = {{ "one", "two" }};
const char *const *volatile zvc_{id}_pool_ptr = {id}_pool;
{extra}
static int32_t {id}_enter(ZvcUi *ui, uint32_t route)
{{
    (void)ui;
    (void)route;
    return 1;
}}

static int32_t {id}_action(ZvcUi *ui, ZvcUiKey key)
{{
    (void)ui;
    (void)key;
    return 0;
}}

static void {id}_draw(ZvcUi *ui)
{{
    (void)ui;
}}

static int32_t {id}_leave(ZvcUi *ui)
{{
    (void)ui;
    return ZVC_UI_LEAVE_STAY;
}}

const A7cUiModule zvc_mod_{id} = {{
    sizeof(A7cUiModule),
    "{id}",
    0xFFFFu,
    {route}u,
    {kind},
    2u,
    2u,
    {order},
    {id}_enter,
    {id}_action,
    {id}_draw,
    {id}_leave,
}};
"""

# 声明式原生钩子 + 命令模块 dogfood 夹具（测试钩子表/命令表解析、装载器顺序
# 与核心命令页；真实设备上 hook 站点偏移仅为示例，原字节门禁会拒绝安装）。
NATIVE_EXTRA = """
static uint32_t fx_native_toggle_state = 0;
static uint32_t fx_native_toggle_get(uint32_t id)
{ (void)id; return fx_native_toggle_state; }
static int32_t fx_native_toggle_set(uint32_t id, uint32_t v)
{ (void)id; fx_native_toggle_state = v ? 1u : 0u; return 0; }
static uint32_t fx_native_cycle_get(uint32_t id) { (void)id; return 1u; }
static int32_t fx_native_cycle_set(uint32_t id, uint32_t v)
{ (void)id; return (int32_t)v; }
static int32_t fx_native_action_set(uint32_t id, uint32_t v)
{ (void)id; (void)v; return 0; }
static const uint32_t fx_native_opts[2] = { 1u, 2u };
static int32_t fx_native_handler(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{ (void)a; (void)b; (void)c; (void)d; return 0; }
__attribute__((visibility("default")))
const A7cNativeHookDef a7c_mod_hooks = {
    A7C_NHOOK_MAGIC, A7C_NHOOK_VERSION, 2u,
    {
        { A7C_NHOOK_BASE_LIBOBJ, 0x1000u, 12u,
          (uint32_t)(uintptr_t)fx_native_handler, 0x11u,
          A7C_NHOOK_MODE_REPLACE,
          { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 } },
        { A7C_NHOOK_BASE_ABS, 0x20000000u, 8u, 0xAABBCCDDu, 0u,
          A7C_NHOOK_MODE_WORD_PATCH,
          { 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17 } },
    }
};
__attribute__((visibility("default")))
const A7cCmdDef a7c_mod_cmds = {
    3u,
    {
        { 1u, 0x21u, A7C_CMD_TOGGLE, 10, fx_native_toggle_get,
          fx_native_toggle_set, 0, 0u },
        { 2u, 0x22u, A7C_CMD_CYCLE, 20, fx_native_cycle_get,
          fx_native_cycle_set, fx_native_opts, 2u },
        { 3u, 0x23u, A7C_CMD_ACTION, 30, 0, fx_native_action_set, 0, 0u },
    }
};
"""


def fixture_src(mod_id, budget, route, order, extra="", required_abi=None,
                kind="ZVC_UI_KIND_PAGE"):
    abi_define = ""
    if required_abi is not None:
        abi_define = f"#define A7C_UI_MOD_REQUIRED_ABI {required_abi}u\n"
    return FIXTURE_TPL.format(
        abi_define=abi_define,
        id=mod_id,
        budget=budget,
        route=route,
        order=order,
        extra=extra,
        kind=kind,
    )


# ---------------- ELF32 辅助 ----------------
class Elf:
    def __init__(self, pl: bytes):
        self.pl = bytes(pl)
        (self.phoff,) = struct.unpack_from("<I", pl, 28)
        (self.shoff,) = struct.unpack_from("<I", pl, 32)
        self.phentsize, self.phnum = struct.unpack_from("<HH", pl, 42)
        self.shentsize, self.shnum = struct.unpack_from("<HH", pl, 46)
        self.segs = []
        self.dyn = None
        for i in range(self.phnum):
            o = self.phoff + i * self.phentsize
            (pt, poff, pvaddr, _pp, pfilesz, pmemsz, pflags, _pa) = (
                struct.unpack_from("<8I", pl, o)
            )
            if pt == 1:
                self.segs.append((poff, pvaddr, pfilesz, pmemsz, pflags))
            elif pt == 2:
                self.dyn = (poff, pfilesz)
        self.dyn_tags = {}
        if self.dyn:
            doff, dsz = self.dyn
            for i in range(dsz // 8):
                tag, val = struct.unpack_from("<II", pl, doff + i * 8)
                if tag == 0:
                    break
                self.dyn_tags.setdefault(tag, val)
        self.shdrs = []
        for i in range(self.shnum):
            o = self.shoff + i * self.shentsize
            (name, typ, flags, addr, off, size, link, info, align, entsize) = (
                struct.unpack_from("<10I", pl, o)
            )
            self.shdrs.append(
                dict(
                    type=typ, off=off, size=size, link=link, entsize=entsize
                )
            )

    def vaddr_to_off(self, v):
        for off, vaddr, filesz, _memsz, _flags in self.segs:
            if vaddr <= v < vaddr + filesz:
                return off + (v - vaddr)
        return None

    @property
    def rel_off(self):
        return self.vaddr_to_off(self.dyn_tags[17])

    @property
    def rel_count(self):
        return self.dyn_tags.get(18, 0) // 8

    @property
    def dynsym(self):
        for sh in self.shdrs:
            if sh["type"] == 11:
                return sh
        return None

    def dynstr(self):
        ds = self.dynsym
        return self.shdrs[ds["link"]]

    def find_entry(self, pl: bytearray):
        ds = self.dynsym
        strsh = self.dynstr()
        n = ds["size"] // 16
        for i in range(1, n):
            o = ds["off"] + i * 16
            (st_name, st_value, st_size, st_info, st_other, st_shndx) = (
                struct.unpack_from("<IIIBBH", pl, o)
            )
            no = strsh["off"] + st_name
            end = pl.find(b"\0", no)
            if bytes(pl[no:end]) == b"a7c_mod_entry":
                return o, no, len(b"a7c_mod_entry")
        return None


def set_u32(b: bytearray, off, v):
    struct.pack_into("<I", b, off, v & 0xFFFFFFFF)


class UiModHostTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = ROOT / "build" / "ui_mod_test_run"
        shutil.rmtree(cls.work, ignore_errors=True)
        src_root = cls.work / "src"
        out_dir = cls.work / "out"
        cls.mods = {}

        specs = [
            ("fx_a", 4096, 10, 5, "", None),
            ("fx_b", 0, 11, 6, "", None),
            ("fx_ram", 20480, 12, 7, "", None),
            ("fx_abi6", 0, 14, 9, "", 6),
            (
                "fx_big",
                0,
                13,
                8,
                "static const unsigned char fx_big_blob[85000] = {1, 2, 3, 4};\n"
                "const unsigned char *const volatile zvc_fx_big_blob_ptr = "
                "fx_big_blob;\n",
                None,
            ),
        ]
        specs.append(
            ("fx_native", 0, 0, 15, NATIVE_EXTRA, None, "ZVC_UI_KIND_CMD")
        )
        for spec in specs:
            if len(spec) == 7:
                mod_id, budget, route, order, extra, req_abi, kind = spec
            else:
                mod_id, budget, route, order, extra, req_abi = spec
                kind = "ZVC_UI_KIND_PAGE"
            d = src_root / mod_id
            d.mkdir(parents=True)
            (d / f"{mod_id}.c").write_text(
                fixture_src(
                    mod_id, budget, route, order, extra,
                    required_abi=req_abi, kind=kind,
                ),
                encoding="utf-8",
            )
            meta = build_ui_mod.build_module(d, out_dir)
            cls.mods[mod_id] = meta

        # 检查构建产物与头部
        for mod_id, meta in cls.mods.items():
            path = Path(meta["container"])
            data = path.read_bytes()
            cls_check_header(cls, data, meta)
        fx_a = cls.mods["fx_a"]
        assert fx_a["host_abi"] == 7
        assert cls.mods["fx_abi6"]["host_abi"] == 6
        assert fx_a["services"] == []
        assert fx_a["ram_budget"] == 4096
        assert fx_a["reloc_count"] > 0
        assert fx_a["stack_max"] <= 2048
        assert cls.mods["fx_b"]["ram_budget"] == 0
        assert cls.mods["fx_ram"]["ram_budget"] == 20480
        big = cls.mods["fx_big"]
        assert big["span"] > TOTAL_SPAN // 5  # 5 个必超 384K
        assert big["span"] <= MAX_SPAN
        assert big["container_size"] <= MAX_FILE
        nat = cls.mods["fx_native"]
        assert nat["hooks_vaddr"] is not None and nat["hooks_count"] == 2
        assert nat["cmds_vaddr"] is not None and nat["cmds_count"] == 3

        # 畸形样本
        bad_dir = cls.work / "bad"
        bad_dir.mkdir(parents=True)
        cls.bad = {}
        base = Path(fx_a["container"]).read_bytes()
        hdr = base[:HDR]
        pl = bytearray(base[HDR:])
        ram = 4096

        def add(name, raw):
            p = bad_dir / name
            p.write_bytes(raw)
            cls.bad[name] = p

        def mut_hdr(field_off, value):
            b = bytearray(base)
            set_u32(b, field_off, value)
            return bytes(b)

        def repack(payload):
            return build_ui_mod.pack_7cm(bytes(payload), ram)

        add("short.7CM", base[:20])
        add("too_big.7CM", hdr + bytes(MAX_FILE + 16))
        add("bad_magic.7CM", (lambda b: (b.__setitem__(0, ord("X")), bytes(b))[1])(bytearray(base)))
        add("bad_hdrsize.7CM", mut_hdr(0x08, 47))
        add("bad_abi.7CM", mut_hdr(0x0C, 4))
        add("bad_abi_hi.7CM", mut_hdr(0x0C, 8))
        add("bad_psize.7CM", mut_hdr(0x10, fx_a["payload_size"] + 1))
        add("bad_flags.7CM", mut_hdr(0x18, 2))
        add("bad_ram.7CM", mut_hdr(0x1C, 24577))
        add("bad_reserved.7CM", mut_hdr(0x20, 1))
        add("bad_crc.7CM", mut_hdr(0x14, struct.unpack_from("<I", base, 0x14)[0] ^ 1))
        b = bytearray(base)
        b[-1] ^= 1
        add("crc_payload.7CM", bytes(b))

        elf = Elf(bytes(pl))

        def mut_pl(fn):
            p = bytearray(pl)
            fn(p)
            return repack(p)

        def set_u16(b, off, v):
            struct.pack_into("<H", b, off, v)

        add("elf_magic.7CM", mut_pl(lambda p: p.__setitem__(0, p[0] ^ 1)))
        add("elf_machine.7CM", mut_pl(lambda p: set_u16(p, 18, 3)))
        add("elf_eabi.7CM", mut_pl(lambda p: set_u32(p, 36, 0x06000000)))
        add("elf_class.7CM", mut_pl(lambda p: p.__setitem__(4, 2)))
        add("elf_interp.7CM", mut_pl(lambda p: (struct.pack_into("<I", p, 0, 0x1000), 0)))
        add("rel_type.7CM", mut_pl(lambda p: set_u32(p, elf.rel_off + 4, 22)))
        add("rel_sym.7CM", mut_pl(lambda p: set_u32(p, elf.rel_off + 4, (1 << 8) | 23)))
        add("rel_align.7CM", mut_pl(lambda p: set_u32(
            p, elf.rel_off,
            struct.unpack_from("<I", p, elf.rel_off)[0] | 1)))
        add("rel_target.7CM", mut_pl(lambda p: set_u32(p, elf.rel_off, 0x7F000000)))
        add("rela_tag.7CM", mut_pl(cls._mut_dyn_tag(elf, 17, 7)))
        add("needed_tag.7CM", mut_pl(cls._mut_dyn_tag(elf, 14, 1)))

        def mut_entry_undef(p):
            o, _no, _ln = elf.find_entry(p)
            set_u16(p, o + 14, 0)

        def mut_entry_zero(p):
            o, _no, _ln = elf.find_entry(p)
            set_u32(p, o + 4, 0)

        def mut_entry_oob(p):
            o, _no, _ln = elf.find_entry(p)
            set_u32(p, o + 4, 0x100000)

        def mut_no_entry(p):
            o, no, ln = elf.find_entry(p)
            p[no : no + ln] = b"a7c_mod_entrY"

        def mut_aeabi(p):
            o, no, ln = elf.find_entry(p)
            lit = b"__aeabi_ent"
            p[no : no + ln] = lit + b"\0" * (ln - len(lit))

        add("sym_undef.7CM", mut_pl(mut_entry_undef))
        add("entry_zero.7CM", mut_pl(mut_entry_zero))
        add("entry_oob.7CM", mut_pl(mut_entry_oob))
        add("no_entry.7CM", mut_pl(mut_no_entry))
        add("aeabi_sym.7CM", mut_pl(mut_aeabi))

        # 声明式 hooks/cmds 表畸形样本（保持容器 CRC 合法，仅破坏表内容）
        nat = cls.mods["fx_native"]
        nat_pl = bytearray(Path(nat["container"]).read_bytes()[HDR:])
        nat_elf = Elf(bytes(nat_pl))
        hooks_off = nat_elf.vaddr_to_off(nat["hooks_vaddr"])
        cmds_off = nat_elf.vaddr_to_off(nat["cmds_vaddr"])
        assert hooks_off is not None and cmds_off is not None

        def nat_mut(fn):
            p = bytearray(nat_pl)
            fn(p)
            return build_ui_mod.pack_7cm(bytes(p), 0)

        add("hooks_magic.7CM", nat_mut(
            lambda p: set_u32(p, hooks_off, 0x12345678)))
        add("hooks_ver.7CM", nat_mut(
            lambda p: set_u32(p, hooks_off + 4, 2)))
        add("hooks_count.7CM", nat_mut(
            lambda p: set_u32(p, hooks_off + 8, 9)))
        add("hooks_base.7CM", nat_mut(
            lambda p: set_u32(p, hooks_off + 12, 9)))
        add("hooks_origlen.7CM", nat_mut(
            lambda p: set_u32(p, hooks_off + 12 + 8, 7)))
        add("hooks_handler.7CM", nat_mut(
            lambda p: set_u32(p, hooks_off + 12 + 12, 0x20001)))
        add("hooks_mode.7CM", nat_mut(
            lambda p: set_u32(p, hooks_off + 12 + 20, 3)))
        add("cmds_count.7CM", nat_mut(
            lambda p: set_u32(p, cmds_off, 9)))
        add("cmds_type.7CM", nat_mut(
            lambda p: set_u32(p, cmds_off + 4 + 8, 7)))
        add("cmds_get.7CM", nat_mut(
            lambda p: set_u32(p, cmds_off + 4 + 16, 0)))
        add("cmds_opts.7CM", nat_mut(
            lambda p: set_u32(p, cmds_off + 4 + 32 + 28, 0)))

        # 编译主机测试 exe
        zig = build_ui_mod._zig_path()
        cls.exe = cls.work / "ui_mod_host_test.exe"
        cmd = [
            zig,
            "cc",
            "-std=c11",
            "-O1",
            "-w",
            "-DZVC_PACK_HOST",
            f"-I{SRC / 'ui_core'}",
            f"-I{SRC}",
            "-o",
            str(cls.exe),
            str(TOOLS / "ui_mod_host_test.c"),
            str(SRC / "ui_core" / "a7c_mod_parse.c"),
            str(SRC / "ui_core" / "a7c_mod_loader.c"),
            str(SRC / "ui_core" / "a7c_ui_arena.c"),
            str(SRC / "ui_core" / "a7c_native_hooks.c"),
            str(SRC / "ui_core" / "ui_cmd_page.c"),
            str(SRC / "host_svc" / "a7c_ui_wifi.c"),
            str(SRC / "host_svc" / "a7c_ui_svc.c"),
        ]
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=300)
        if r.returncode != 0:
            raise RuntimeError(
                f"host test build failed:\n{r.stdout}\n{r.stderr}"
            )

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.work, ignore_errors=True)

    @staticmethod
    def _mut_dyn_tag(elf, tag, new_tag):
        def fn(p):
            doff, dsz = elf.dyn
            for i in range(dsz // 8):
                o = doff + i * 8
                t, _v = struct.unpack_from("<II", p, o)
                if t == tag:
                    struct.pack_into("<I", p, o, new_tag)
                    return
            raise AssertionError(f"dyn tag {tag} not found")
        return fn

    def mod_path(self, mod_id):
        return Path(self.mods[mod_id]["container"])

    def run_case(self, *args):
        r = subprocess.run(
            [str(self.exe), *[str(a) for a in args]],
            capture_output=True,
            text=True,
            timeout=60,
        )
        self.assertEqual(
            r.returncode,
            0,
            f"case {args} failed\nstdout:\n{r.stdout}\nstderr:\n{r.stderr}",
        )
        return r.stdout

    def test_parse_valid(self):
        cases = [
            ("fx_a", 4096, 7),
            ("fx_b", 0, 7),
            ("fx_big", 0, 7),
            ("fx_ram", 20480, 7),
            ("fx_abi6", 0, 6),
            ("fx_native", 0, 7),
        ]
        for mod_id, ram, abi in cases:
            out = self.run_case("parse", OK, self.mod_path(mod_id))
            self.assertIn(f"parse rc={OK}", out)
            self.assertIn(f"ram={ram}", out)
            self.assertIn(f"abi={abi}", out)

    def test_parse_invalid(self):
        expects = {
            "short.7CM": HEADER,
            "too_big.7CM": TOOBIG,
            "bad_magic.7CM": HEADER,
            "bad_hdrsize.7CM": HEADER,
            "bad_abi.7CM": ABI_FAIL,
            "bad_abi_hi.7CM": ABI_FAIL,
            "bad_psize.7CM": HEADER,
            "bad_flags.7CM": HEADER,
            "bad_ram.7CM": HEADER,
            "bad_reserved.7CM": HEADER,
            "bad_crc.7CM": HEADER,
            "crc_payload.7CM": HEADER,
            "elf_magic.7CM": ELF,
            "elf_machine.7CM": ELF,
            "elf_eabi.7CM": ELF,
            "elf_class.7CM": ELF,
            "rel_type.7CM": RELOC,
            "rel_sym.7CM": RELOC,
            "rel_align.7CM": RELOC,
            "rel_target.7CM": RELOC,
            "rela_tag.7CM": RELOC,
            "needed_tag.7CM": ELF,
            "sym_undef.7CM": ELF,
            "entry_zero.7CM": NOENTRY,
            "entry_oob.7CM": NOENTRY,
            "no_entry.7CM": NOENTRY,
            "aeabi_sym.7CM": ELF,
            "hooks_magic.7CM": HOOK_FAIL,
            "hooks_ver.7CM": HOOK_FAIL,
            "hooks_count.7CM": HOOK_FAIL,
            "hooks_base.7CM": HOOK_FAIL,
            "hooks_origlen.7CM": HOOK_FAIL,
            "hooks_handler.7CM": HOOK_FAIL,
            "hooks_mode.7CM": HOOK_FAIL,
            "cmds_count.7CM": CMD_FAIL,
            "cmds_type.7CM": CMD_FAIL,
            "cmds_get.7CM": CMD_FAIL,
            "cmds_opts.7CM": CMD_FAIL,
        }
        for name, rc in expects.items():
            out = self.run_case("parse", rc, self.bad[name])
            self.assertIn(f"parse rc={rc}", out, f"{name}: {out}")

    def test_build_image(self):
        out = self.run_case("build_image", self.mod_path("fx_a"))
        self.assertIn("build ok", out)
        self.assertNotIn("relocs=0", out)
        self.assertNotIn("tail=0", out)

    def test_loader_success(self):
        out = self.run_case(
            "loader_success", self.mod_path("fx_a"), self.mod_path("fx_b")
        )
        self.assertIn("loader_success ok", out)

    def test_loader_limits(self):
        out = self.run_case(
            "loader_limits",
            self.mod_path("fx_a"),
            self.mod_path("fx_big"),
            self.mod_path("fx_ram"),
        )
        self.assertIn("loader_limits ok", out)

    def test_loader_failures(self):
        out = self.run_case(
            "loader_failures",
            self.mod_path("fx_a"),
            self.mod_path("fx_b"),
            self.bad["bad_crc.7CM"],
        )
        self.assertIn("loader_failures ok", out)

    def test_arena(self):
        out = self.run_case("arena")
        self.assertIn("arena ok", out)

    def test_titles(self):
        out = self.run_case("titles")
        self.assertIn("titles ok", out)

    def test_hooks(self):
        out = self.run_case("hooks")
        self.assertIn("hooks ok", out)

    def test_touch(self):
        out = self.run_case("touch")
        self.assertIn("touch ok", out)

    def test_pool(self):
        out = self.run_case("pool")
        self.assertIn("pool ok", out)

    def test_host_enter(self):
        out = self.run_case("host_enter")
        self.assertIn("host_enter ok", out)

    def test_dev(self):
        out = self.run_case("dev", self.mod_path("fx_a"))
        self.assertIn("dev ok", out)

    def test_route_rule(self):
        out = self.run_case("route_rule")
        self.assertIn("route_rule ok", out)

    def test_wifi_service(self):
        out = self.run_case("wifi")
        self.assertIn("wifi ok", out)

    def test_host_views(self):
        out = self.run_case("host_views")
        self.assertIn("host_views ok", out)

    def test_loader_abi_views(self):
        out = self.run_case(
            "loader_abi", self.mod_path("fx_abi6"), self.mod_path("fx_a")
        )
        self.assertIn("loader_abi ok", out)

    def test_services(self):
        out = self.run_case("services")
        self.assertIn("services ok", out)

    def test_native_hooks(self):
        out = self.run_case("native_hooks")
        self.assertIn("native_hooks ok", out)

    def test_cmd_page(self):
        out = self.run_case("cmd_page")
        self.assertIn("cmd_page ok", out)

    def test_loader_native(self):
        out = self.run_case("loader_native", self.mod_path("fx_native"))
        self.assertIn("loader_native ok", out)

    def test_bad_hooks_cmds_rejected_at_build(self):
        bad_src = fixture_src(
            "badnat", 0, 0, 1,
            extra=NATIVE_EXTRA.replace(
                "A7C_NHOOK_MAGIC, A7C_NHOOK_VERSION",
                "0x12345678u, A7C_NHOOK_VERSION"),
            kind="ZVC_UI_KIND_CMD",
        )
        d = self.work / "src" / "badnat"
        d.mkdir(parents=True)
        (d / "badnat.c").write_text(bad_src, encoding="utf-8")
        with self.assertRaises(build_ui_mod.BuildError):
            build_ui_mod.build_module(d, self.work / "out_bad")
        bad_cmd = fixture_src(
            "badcmd", 0, 0, 1,
            extra=NATIVE_EXTRA.replace(
                "A7C_CMD_ACTION, 30",
                "9u, 30"),
            kind="ZVC_UI_KIND_CMD",
        )
        d = self.work / "src" / "badcmd"
        d.mkdir(parents=True)
        (d / "badcmd.c").write_text(bad_cmd, encoding="utf-8")
        with self.assertRaises(build_ui_mod.BuildError):
            build_ui_mod.build_module(d, self.work / "out_bad")

    def test_lcd_cal_module_builds(self):
        mod_dir = ROOT / "src" / "mods" / "lcd_cal"
        meta = build_ui_mod.build_module(mod_dir, self.work / "out_real")
        self.assertEqual(meta["id"], "lcd_cal")
        self.assertEqual(meta["ram_budget"], 0)
        # lcd_cal 通过 SD 服务持久化校准参数（A7C_UI_SVC_SD）。
        self.assertEqual(meta["services"], [{"id": 5, "version": 1}])
        self.assertEqual(meta["hooks_vaddr"], None)
        self.assertEqual(meta["cmds_vaddr"], None)
        self.assertGreater(meta["span"], 0)
        self.assertLessEqual(meta["span"], MAX_SPAN)
        self.assertLessEqual(meta["container_size"], MAX_FILE)
        self.assertGreater(meta["reloc_count"], 0)
        self.assertLessEqual(meta["stack_max"], 2048)
        data = Path(meta["container"]).read_bytes()
        cls_check_header(self, data, meta)

    def test_real_page7_modules_parse(self):
        """ABI v7 的 a7c_mod_page7（68 B）应被主机解析器接受。"""
        expected_svc = {
            "lutsel": [
                {"id": 0x0001, "version": 2},  # A7C_UI_SVC_FS v2
                {"id": 0x0005, "version": 1},  # A7C_UI_SVC_SD
                {"id": 0x0006, "version": 1},  # A7C_UI_SVC_KMOD
                {"id": 0x0007, "version": 1},  # A7C_UI_SVC_MEM
            ],
            "lutmgr": [
                {"id": 0x0001, "version": 2},  # A7C_UI_SVC_FS v2
                {"id": 0x0005, "version": 1},  # A7C_UI_SVC_SD
                {"id": 0x0007, "version": 1},  # A7C_UI_SVC_MEM
            ],
            "phonelink": [
                {"id": 0x0001, "version": 2},  # A7C_UI_SVC_FS v2
                {"id": 0x0002, "version": 1},  # A7C_UI_SVC_TIME
                {"id": 0x0005, "version": 1},  # A7C_UI_SVC_SD
                {"id": 0x0007, "version": 2},  # A7C_UI_SVC_MEM v2
                {"id": 0x0008, "version": 1},  # A7C_UI_SVC_HOOK
                {"id": 0x000C, "version": 1},  # A7C_UI_SVC_NET
                {"id": 0x000D, "version": 1},  # A7C_UI_SVC_PM
            ],
            "lcd_cal": [
                {"id": 0x0005, "version": 1},  # A7C_UI_SVC_SD
            ],
            "wifi_shell": [
                {"id": 0x0001, "version": 2},  # A7C_UI_SVC_FS v2
                {"id": 0x0003, "version": 1},  # A7C_UI_SVC_IPC
                {"id": 0x0007, "version": 1},  # A7C_UI_SVC_MEM
                {"id": 0x0009, "version": 1},  # A7C_UI_SVC_PROC
                {"id": 0x000B, "version": 1},  # A7C_UI_SVC_WIDGET
                {"id": 0x000D, "version": 1},  # A7C_UI_SVC_PM
            ],
        }
        for mod_id in ("lutsel", "lutmgr", "lcd_cal", "phonelink", "wifi_shell"):
            meta = build_ui_mod.build_module(
                ROOT / "src" / "mods" / mod_id, self.work / "out_real" / mod_id
            )
            self.assertIsNotNone(meta["page7_vaddr"])
            self.assertEqual(meta["host_abi"], 7)
            self.assertEqual(meta["services"], expected_svc[mod_id])
            out = self.run_case("parse", OK, Path(meta["container"]))
            self.assertIn("parse rc=0", out)

    def test_service_deps_bad_abi_rejected(self):
        d = self.work / "svc_bad_abi"
        d.mkdir(parents=True, exist_ok=True)
        (d / "svc_bad_abi.c").write_text(
            "#define A7C_UI_MOD_REQUIRED_ABI 6u\n"
            "#define A7C_UI_MOD_SERVICES {{A7C_UI_SVC_FS, 1u}}\n"
            + fixture_src("svc_bad_abi", 0, 15, 1),
            encoding="utf-8",
        )
        with self.assertRaises(build_ui_mod.BuildError):
            build_ui_mod.build_module(d, self.work / "out_bad")


def cls_check_header(_case, data: bytes, meta: dict):
    assert data[:8] == b"7CMOD001", repr(data[:8])
    hdr_size, abi, psize, crc, flags, ram = struct.unpack_from(
        "<6I", data, 8
    )
    assert hdr_size == HDR, hdr_size
    assert abi == meta["host_abi"], (abi, meta["host_abi"])
    assert abi == meta["required_abi"], (abi, meta["required_abi"])
    assert build_ui_mod.MIN_ABI <= abi <= build_ui_mod.HOST_ABI, abi
    assert psize == len(data) - HDR, (psize, len(data))
    assert psize == meta["payload_size"]
    assert crc == (zlib.crc32(data[HDR:]) & 0xFFFFFFFF)
    assert flags == meta.get("flags", 0)
    assert ram == meta["ram_budget"]
    assert data[32:48] == bytes(16), data[32:48]
    for k in ("span", "reloc_count", "stack_max"):
        assert k in meta, k
    assert meta["header_size"] == HDR
    json_meta = json.loads(Path(meta["metadata"]).read_text(encoding="utf-8"))
    assert json_meta["id"] == meta["id"]


if __name__ == "__main__":
    unittest.main()
