#!/usr/bin/env python3
"""wifi_shell 模块 UI 主机单测（docs/40-UI与菜单/42 §8.8 step 7）。

编译 tools/wifi_ui_host_test.c + src/mods/wifi_shell/ui_wifi.c 为主机可执行
文件，按子场景逐进程运行：正常按键序列/重复 enter-leave/失败注入。
"""
import subprocess
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
SRC = ROOT / "src"
sys.path.insert(0, str(HERE))
import build_ui_mod  # noqa: E402


class WifiUiHostTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = ROOT / "build" / "wifi_ui_test"
        cls.work.mkdir(parents=True, exist_ok=True)
        embed_dir = cls.work / "embed"
        embed_dir.mkdir(parents=True, exist_ok=True)
        r = subprocess.run(
            [sys.executable,
             str(SRC / "mods" / "wifi_shell" / "embed.py"),
             "--out-dir", str(embed_dir)],
            capture_output=True, text=True, timeout=300,
        )
        if r.returncode != 0:
            raise RuntimeError(
                f"wifi backend embed failed:\n{r.stdout}\n{r.stderr}"
            )
        zig = build_ui_mod._zig_path()
        cls.exe = cls.work / "wifi_ui_host_test.exe"
        cmd = [
            zig,
            "cc",
            "-std=c11",
            "-O1",
            "-w",
            "-DZVC_PACK_HOST",
            f"-I{SRC / 'ui_core'}",
            f"-I{SRC}",
            f"-I{embed_dir}",
            "-o",
            str(cls.exe),
            str(HERE / "wifi_ui_host_test.c"),
            str(SRC / "mods" / "wifi_shell" / "ui_wifi.c"),
            str(SRC / "mods" / "wifi_shell" / "wifi_snap.c"),
            str(SRC / "mods" / "wifi_shell" / "wifi_embed.c"),
            str(embed_dir / "embedded_backend.c"),
        ]
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=300)
        if r.returncode != 0:
            raise RuntimeError(
                f"wifi ui host test build failed:\n{r.stdout}\n{r.stderr}"
            )

    def run_case(self, case):
        r = subprocess.run(
            [str(self.exe), case],
            capture_output=True,
            text=True,
            timeout=60,
        )
        self.assertEqual(
            r.returncode,
            0,
            f"case {case} failed\nstdout:\n{r.stdout}\nstderr:\n{r.stderr}",
        )
        self.assertIn(f"{case} ok", r.stdout)

    def test_normal(self):
        self.run_case("normal")

    def test_pages(self):
        self.run_case("pages")

    def test_embed(self):
        self.run_case("embed")

    def test_autostart(self):
        self.run_case("autostart")

    def test_boot(self):
        self.run_case("boot")

    def test_restart_offline(self):
        self.run_case("restart_offline")

    def test_fail_pool(self):
        self.run_case("fail_pool")

    def test_fail_layer(self):
        self.run_case("fail_layer")

    def test_fail_label(self):
        self.run_case("fail_label")

    def test_fail_mem(self):
        self.run_case("fail_mem")

    def test_nosvc(self):
        self.run_case("nosvc")

    def test_partial(self):
        self.run_case("partial")

    def test_lowver(self):
        self.run_case("lowver")

    def test_corrupt(self):
        self.run_case("corrupt")

    def test_invalid_port(self):
        self.run_case("invalid_port")

    def test_pwd_edge(self):
        self.run_case("pwd_edge")

    def test_touch(self):
        self.run_case("touch")

    def test_pm(self):
        self.run_case("pm")

    def test_actions_sw(self):
        self.run_case("actions_sw")

    def test_sync(self):
        self.run_case("sync")

    def test_pump(self):
        self.run_case("pump")

    def test_backend_policy_contract(self):
        """后端源码契约：status 附带 job jseq；autostart=1 豁免 60s 自动关闭。"""
        backend = (SRC / "mods" / "wifi_shell" / "backend" / "wifi_shell.c").read_text(
            encoding="utf-8"
        )
        self.assertIn("daemon_auto_off_due(u32 *off_ticks, int pm_active, int autostart)", backend)
        self.assertIn("if (autostart) {", backend)
        self.assertIn("c.autostart", backend)
        self.assertIn('\\"jseq\\":', backend)
        header = (SRC / "mods" / "wifi_shell" / "backend" / "wifi_shell.h").read_text(
            encoding="utf-8"
        )
        self.assertIn("首次进入菜单", header)


if __name__ == "__main__":
    unittest.main()
