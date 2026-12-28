"""wifi_shell_lite 独立模块主机单测（不依赖 Wi-Fi 管理模块 / wifi_mgmt）。"""

import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HERE = Path(__file__).resolve().parent
SRC = ROOT / "src"
sys.path.insert(0, str(HERE))
import build_ui_mod  # noqa: E402


class WshLiteHostTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = ROOT / "build" / "wsh_lite_test"
        cls.work.mkdir(parents=True, exist_ok=True)
        embed_dir = cls.work / "embed"
        embed_dir.mkdir(exist_ok=True)
        r = subprocess.run(
            [
                sys.executable,
                str(SRC / "mods" / "wifi_shell_lite" / "embed.py"),
                "--out-dir",
                str(embed_dir),
            ],
            cwd=SRC / "mods" / "wifi_shell_lite",
            capture_output=True,
            text=True,
        )
        if r.returncode != 0:
            raise AssertionError(
                f"wifi backend embed failed:\n{r.stdout}\n{r.stderr}"
            )
        zig = build_ui_mod._zig_path()
        cls.exe = cls.work / "wsh_lite_host_test.exe"
        r = subprocess.run(
            [
                zig,
                "cc",
                "-std=c11",
                "-O1",
                "-w",
                "-DZVC_PACK_HOST",
                f"-I{SRC / 'ui_core'}",
                f"-I{SRC}",
                f"-I{SRC / 'mods' / 'wifi_shell_lite'}",
                f"-I{embed_dir}",
                str(HERE / "wsh_lite_host_test.c"),
                str(SRC / "mods" / "wifi_shell_lite" / "ui_wsh.c"),
                str(SRC / "mods" / "wifi_shell_lite" / "wifi_snap.c"),
                str(SRC / "mods" / "wifi_shell_lite" / "wifi_embed.c"),
                str(embed_dir / "embedded_backend.c"),
                "-o",
                str(cls.exe),
            ],
            capture_output=True,
            text=True,
            timeout=300,
        )
        if r.returncode != 0:
            raise AssertionError(
                f"wifi_shell_lite host test build failed:\n{r.stdout}\n{r.stderr}"
            )

    def run_case(self, name: str):
        r = subprocess.run(
            [str(self.exe), name], capture_output=True, text=True, cwd=ROOT
        )
        self.assertEqual(r.returncode, 0, msg=f"{name}: {r.stdout}\n{r.stderr}")
        self.assertIn(f"{name} ok", r.stdout)

    def test_normal(self):
        self.run_case("normal")

    def test_start(self):
        self.run_case("start")

    def test_port(self):
        self.run_case("port")

    def test_autostart(self):
        self.run_case("autostart")

    def test_boot(self):
        self.run_case("boot")

    def test_timeout(self):
        self.run_case("timeout")


if __name__ == "__main__":
    unittest.main()
