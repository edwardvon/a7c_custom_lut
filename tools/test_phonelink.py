#!/usr/bin/env python3
"""PHONELINK 模块主机单测：openView/DLNA 门禁、会话就绪、7790 HTTP、停止/超时/退出收尾。"""
import subprocess
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
SRC = ROOT / "src"
sys.path.insert(0, str(HERE))
import build_ui_mod  # noqa: E402


class PhonelinkHostTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = ROOT / "build" / "phonelink_test"
        cls.work.mkdir(parents=True, exist_ok=True)
        zig = build_ui_mod._zig_path()
        cls.exe = cls.work / "phonelink_host_test.exe"
        mod = SRC / "mods" / "phonelink"
        cmd = [
            zig,
            "cc",
            "-std=c11",
            "-O1",
            "-w",
            "-DZVC_PACK_HOST",
            "-DA7C_UI_DYNAMIC",
            "-DPHONELINK_HOST_TEST",
            f"-I{SRC / 'ui_core'}",
            f"-I{SRC}",
            f"-I{mod}",
            "-o",
            str(cls.exe),
            str(HERE / "phonelink_host_test.c"),
            str(mod / "ui_phonelink.c"),
            str(mod / "phonelink_web.c"),
            str(mod / "phonelink_store.c"),
            str(mod / "phonelink_view.c"),
            str(mod / "phonelink_dlna.c"),
            str(mod / "phonelink_bt.c"),
        ]
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
        if r.returncode != 0:
            raise RuntimeError(
                f"phonelink host test build failed:\n{r.stdout}\n{r.stderr}"
            )

    def test_session_and_http(self):
        sample = ROOT / "testdata" / "golden" / "sample18.bin"
        if not sample.is_file():
            sample = Path(r"e:\coding\sony\a7c_app\testdata\golden\sample18.bin")
        r = subprocess.run(
            [str(self.exe), str(sample)],
            capture_output=True,
            text=True,
            timeout=60,
        )
        self.assertEqual(
            r.returncode,
            0,
            f"phonelink host test failed\nstdout:\n{r.stdout}\nstderr:\n{r.stderr}",
        )
        self.assertIn("phonelink ok", r.stdout)


if __name__ == "__main__":
    unittest.main()
