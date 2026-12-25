#!/usr/bin/env python3
"""dlna_raw 模块主机单测：假 MEM v2 + HOOK 服务驱动补丁 get/set 与打开事件钩子。"""
import subprocess
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
SRC = ROOT / "src"
sys.path.insert(0, str(HERE))
import build_ui_mod  # noqa: E402


class DlnaRawHostTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = ROOT / "build" / "dlna_raw_test"
        cls.work.mkdir(parents=True, exist_ok=True)
        zig = build_ui_mod._zig_path()
        cls.exe = cls.work / "dlna_raw_host_test.exe"
        cmd = [
            zig,
            "cc",
            "-std=c11",
            "-O1",
            "-w",
            "-DZVC_PACK_HOST",
            "-DA7C_UI_DYNAMIC",
            f"-I{SRC / 'ui_core'}",
            f"-I{SRC}",
            f"-I{SRC / 'mods' / 'dlna_raw'}",
            "-o",
            str(cls.exe),
            str(HERE / "dlna_raw_host_test.c"),
            str(SRC / "mods" / "dlna_raw" / "dlna_raw.c"),
        ]
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
        if r.returncode != 0:
            raise RuntimeError(
                f"dlna_raw host test build failed:\n{r.stdout}\n{r.stderr}"
            )

    def run_case(self, case):
        r = subprocess.run([str(self.exe), case], capture_output=True, text=True,
                           timeout=30)
        self.assertEqual(
            r.returncode, 0,
            f"case {case} failed\nstdout:\n{r.stdout}\nstderr:\n{r.stderr}",
        )
        self.assertIn(f"{case} ok", r.stdout)

    def test_normal(self):
        self.run_case("normal")

    def test_wait_open(self):
        self.run_case("wait_open")

    def test_open_other(self):
        self.run_case("open_other")

    def test_remap(self):
        self.run_case("remap")

    def test_bad_gate(self):
        self.run_case("bad_gate")

    def test_bad_gate_open(self):
        self.run_case("bad_gate_open")

    def test_bad_mid(self):
        self.run_case("bad_mid")

    def test_partial_retry(self):
        self.run_case("partial_retry")

    def test_restore_partial(self):
        self.run_case("restore_partial")

    def test_nosvc(self):
        self.run_case("nosvc")

    def test_mem_v1(self):
        self.run_case("mem_v1")

    def test_init(self):
        self.run_case("init")

    def test_init_nohook(self):
        self.run_case("init_nohook")

    def test_init_noreplay(self):
        self.run_case("init_noreplay")

    def test_hook_table(self):
        self.run_case("hook_table")

    def test_ids(self):
        self.run_case("ids")


if __name__ == "__main__":
    unittest.main()
