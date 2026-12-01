#!/usr/bin/env python3
"""Offline tests for tools/hot_import.py (no camera, no network beyond loopback)."""
import base64
import contextlib
import gzip
import hashlib
import io
import os
import shlex
import socket
import struct
import threading
import unittest
import zlib
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

import hot_import as h
from camera_install import CameraError, UnknownResult


def make_bundle(count=2, entry_size=h.ENTRY_SIZE):
    body = b"".join(bytes([i]) * entry_size for i in range(count))
    data = h.MAGIC + struct.pack("<III", 1, count, entry_size) + body
    return data + struct.pack("<I", zlib.crc32(data) & 0xFFFFFFFF)


class TestCheckBundle(unittest.TestCase):
    def test_accepts_valid_bundle(self):
        count, digest = h.check_bundle(make_bundle(3))
        self.assertEqual(count, 3)
        self.assertEqual(digest, zlib.crc32(make_bundle(3)[:-4]) & 0xFFFFFFFF)

    def test_rejects_each_envelope_field(self):
        good = make_bundle()
        cases = {
            "bad magic: expected ZVLOOK01": good[:1] + b"X" + good[2:],
            "outside 1..18": good[:12] + struct.pack("<I", 19) + good[16:],
            "entry size": good[:16] + struct.pack("<I", 2048) + good[20:],
            "CRC32 mismatch": good[:-1] + bytes([good[-1] ^ 0xFF]),
            "shorter than the 24-byte envelope": good[:6],
            "expected 4336": good + b"\0",
        }
        for message, blob in cases.items():
            with self.subTest(message):
                with self.assertRaisesRegex(h.HotImportError, message):
                    h.check_bundle(blob)


class FakeShell:
    """Scripted stand-in for WiFiShell that models device /tmp state."""

    def __init__(self, module_loaded=True, loader_output=b"loaded=0x2\n", loader_rc=0, corrupt_push=False):
        self.module_loaded = module_loaded
        self.loader_output = loader_output
        self.loader_rc = loader_rc
        self.corrupt_push = corrupt_push
        self.files = {}
        self.calls = []

    def run(self, command):
        self.calls.append(("run", command))
        if command == "cat /proc/modules":
            return b"zvc_fl4 12345 0 - Live 0x00000000\n" if self.module_loaded else b""
        if command.startswith("busybox md5sum "):
            lines = []
            for path in command.split()[2:]:
                data = self.files.get(path, b"")
                lines.append(f"{hashlib.md5(data).hexdigest()}  {path}")
            return ("\n".join(lines) + "\n").encode()
        if command.startswith("chmod"):
            return self.loader_output + f"rc={self.loader_rc}\n".encode()
        if command.startswith("busybox rm -f"):
            for path in command.split()[3:]:
                self.files.pop(path, None)
            return b"cleaned\n"
        if command.startswith("for f in"):
            left = [p for p in command.split()[3:-1] if p in self.files]
            return ("\n".join(left) + "\ndone\n").encode()
        raise AssertionError(f"unexpected command: {command}")

    def push(self, remote, data):
        self.calls.append(("push", remote, len(data)))
        self.files[remote] = data[:-1] if self.corrupt_push else data


class TestRunImport(unittest.TestCase):
    def setUp(self):
        self.bundle = make_bundle(2)
        self.loader = b"\x7fELF fake loader"

    def import_with(self, shell, keep=False):
        return h.run_import(shell, self.bundle, self.loader, 2, keep)

    def test_success_pushes_commits_and_cleans_up(self):
        shell = FakeShell()
        self.assertEqual(self.import_with(shell), 2)
        self.assertEqual(shell.files, {})
        self.assertIn(("push", h.REMOTE_BUNDLE, len(self.bundle)), shell.calls)

    def test_refuses_when_module_absent(self):
        shell = FakeShell(module_loaded=False)
        with self.assertRaisesRegex(h.HotImportError, "zvc_fl4 is not loaded"):
            self.import_with(shell)

    def test_detects_push_corruption(self):
        shell = FakeShell(corrupt_push=True)
        with self.assertRaisesRegex(h.HotImportError, "readback mismatch"):
            self.import_with(shell)
        self.assertEqual(shell.files, {}, "cleanup must still run on failure")

    def test_reports_sealed_catalog(self):
        shell = FakeShell(loader_output=b"aborted: catalog sealed; cold boot required\n", loader_rc=5)
        with self.assertRaisesRegex(h.HotImportError, "sealed for this boot"):
            self.import_with(shell)

    def test_rejects_partial_staging(self):
        shell = FakeShell(loader_output=b"loaded=0x1\n")
        with self.assertRaisesRegex(h.HotImportError, "staged 1/2"):
            self.import_with(shell)

    def test_fails_on_nonzero_exit(self):
        shell = FakeShell(loader_output=b"loaded=0x2\n", loader_rc=5)
        with self.assertRaisesRegex(h.HotImportError, "loader exited 5"):
            self.import_with(shell)

    def test_silent_match_is_noop_success(self):
        shell = FakeShell(loader_output=b"")
        self.assertIsNone(self.import_with(shell))

    def test_keep_leaves_files(self):
        shell = FakeShell()
        self.import_with(shell, keep=True)
        self.assertIn(h.REMOTE_BUNDLE, shell.files)

    def test_warns_on_residue(self):
        class NoDeleteShell(FakeShell):
            def run(self, command):
                if command.startswith("busybox rm -f"):
                    return b"cleaned\n"
                return super().run(command)

        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.import_with(NoDeleteShell())
        self.assertIn("device residue", err.getvalue())


class FakeUsbCamera:
    """Stand-in for camera_install.JiritsuCamera."""

    def __init__(self, reply="", error=None): 
        self.reply = reply
        self.error = error
        self.files = {}
        self.commands = []

    def shell(self, command):
        self.commands.append(command)
        if self.error is not None:
            raise self.error
        return self.reply

    def write_stage(self, data, path):
        if self.error is not None:
            raise self.error
        self.files[path] = data
        return path


class TestJiritsuShell(unittest.TestCase):
    def test_run_returns_bytes(self):
        camera = FakeUsbCamera(reply="zvc_fl4 1 0 - Live")
        self.assertEqual(h.JiritsuShell(camera).run("cat /proc/modules"), b"zvc_fl4 1 0 - Live")

    def test_push_delegates_to_write_stage(self):
        camera = FakeUsbCamera()
        h.JiritsuShell(camera).push("/tmp/x", b"payload")
        self.assertEqual(camera.files, {"/tmp/x": b"payload"})

    def test_camera_errors_become_hot_import_errors(self):
        shell = h.JiritsuShell(FakeUsbCamera(error=CameraError("bad exit")))
        with self.assertRaisesRegex(h.HotImportError, "bad exit"):
            shell.run("false")
        with self.assertRaisesRegex(h.HotImportError, "push /tmp/x failed"):
            shell.push("/tmp/x", b"payload")

    def test_unknown_result_becomes_hot_import_error(self):
        shell = h.JiritsuShell(FakeUsbCamera(error=UnknownResult("no reply")))
        with self.assertRaisesRegex(h.HotImportError, "no reply"):
            shell.run("true")

    def test_import_runs_end_to_end_over_jiritsu(self):
        camera = FakeUsbCamera()

        def shell(command):
            if command == "cat /proc/modules":
                return "zvc_fl4 1 0 - Live\n"
            if command.startswith("chmod"):
                return "loaded=0x2\nrc=0\n"
            if command.startswith("busybox rm -f"):
                camera.files.clear()
                return "cleaned\n"
            return "done\n"

        camera.shell = shell
        camera.write_stage = lambda data, path: camera.files.__setitem__(path, data)
        with patch.object(h, "remote_digest", return_value={
            h.REMOTE_BUNDLE: hashlib.md5(make_bundle()).hexdigest(),
            h.REMOTE_LOADER: hashlib.md5(b"\x7fELF").hexdigest(),
        }):
            self.assertEqual(h.run_import(h.JiritsuShell(camera), make_bundle(), b"\x7fELF", 2), 2)
        self.assertEqual(camera.files, {})


class TestSvcShell(unittest.TestCase):
    def make(self):
        return h.SvcShell(script=Path("pmca_control.py"), python=Path("python"))

    def test_strips_decorations_and_prompt(self):
        stdout = (
            "[switch] 相机在 MSC 态，切换到服务态...\n[auth] ok\n[term] 等待相机 shell 就绪...\n"
            "/usr/share/app # busybox md5sum /tmp/a\nabc123  /tmp/a\n/usr/share/app # \n"
            "[mode] 会话结束，相机已回到 MSC\n"
        )
        result = SimpleNamespace(returncode=0, stdout=stdout, stderr="")
        with patch.object(h.subprocess, "run", return_value=result) as run:
            output = self.make().run("busybox md5sum /tmp/a")
        self.assertEqual(output.decode(), "abc123  /tmp/a")
        self.assertEqual(run.call_args.args[0][3], "busybox md5sum /tmp/a")

    def test_nonzero_exit_raises(self):
        result = SimpleNamespace(returncode=1, stdout="", stderr="[error] 相机没有切到服务态")
        with patch.object(h.subprocess, "run", return_value=result):
            with self.assertRaisesRegex(h.HotImportError, "没有切到服务态"):
                self.make().run("true")

    def test_missing_script_is_a_clean_error(self):
        result = SimpleNamespace(returncode=1, stdout="", stderr="no such file")
        with patch.object(h.subprocess, "run", side_effect=OSError("not found")):
            with self.assertRaisesRegex(h.HotImportError, "service shell failed"):
                self.make().run("true")

    def test_push_writes_base64_chunks_and_decodes(self):
        commands = []

        def fake(argv, **kwargs):
            commands.append(argv[3])
            return SimpleNamespace(returncode=0, stdout="", stderr="")

        data = bytes(range(256)) * 40
        with patch.object(h.subprocess, "run", side_effect=fake):
            self.make().push("/tmp/x", data)
        blob = ""
        for command in commands:
            for part in command.split("; "):
                words = shlex.split(part)
                if len(words) == 5 and words[:2] == ["printf", "%s"] and words[3] == ">>":
                    blob += words[2]
        self.assertEqual(gzip.decompress(base64.b64decode(blob)), data)
        self.assertTrue(any("base64 -d" in c for c in commands))
        self.assertTrue(any("gunzip -c" in c for c in commands))
        self.assertTrue(commands[-1].startswith("busybox rm -f"))

    def test_run_import_parses_echoed_terminal_output(self):
        shell = self.make()

        def run(command):
            if command == "cat /proc/modules":
                return b"/usr/share/app # cat /proc/modules\nzvc_fl4 1 0 - Live\n/usr/share/app # "
            if command.startswith("chmod"):
                return (
                    b"/usr/share/app # chmod 755 /tmp/zvc_import_load_looks && "
                    b"/tmp/zvc_import_load_looks /tmp/zvc_import.bin; echo rc=$?\n"
                    b"loaded=0x00000002\nrc=0\n/usr/share/app # "
                )
            return b"done\n"

        shell.run = run
        shell.push = lambda remote, data: None
        bundle = make_bundle(2)
        with patch.object(h, "remote_digest", return_value={
            h.REMOTE_BUNDLE: hashlib.md5(bundle).hexdigest(),
            h.REMOTE_LOADER: hashlib.md5(b"\x7fELF").hexdigest(),
        }):
            self.assertEqual(h.run_import(shell, bundle, b"\x7fELF", 2), 2)


def transport_args(**kw):
    return SimpleNamespace(
        transport=kw.get("transport", "auto"), ip=kw.get("ip", ""), port=7777,
        timeout=1, jiritsu_root=Path("."), pmca_script=Path("pmca_control.py"),
    )


class TestResolveTransport(unittest.TestCase):
    def test_auto_uses_wifi_when_ip_given(self):
        with patch.dict(os.environ, {}, clear=True):
            self.assertEqual(h.resolve_transport(transport_args(ip="10.0.0.1")), "wifi")

    def test_auto_uses_wifi_when_env_ip_set(self):
        with patch.dict(os.environ, {"CAM_IP": "10.0.0.2"}, clear=True):
            self.assertEqual(h.resolve_transport(transport_args()), "wifi")

    def test_auto_falls_back_to_jiritsu(self):
        with patch.dict(os.environ, {}, clear=True):
            self.assertEqual(h.resolve_transport(transport_args()), "jiritsu")

    def test_explicit_choice_wins(self):
        with patch.dict(os.environ, {"CAM_IP": "10.0.0.2"}, clear=True):
            self.assertEqual(h.resolve_transport(transport_args(transport="svc")), "svc")

    def test_wifi_without_ip_is_an_error(self):
        with patch.dict(os.environ, {}, clear=True):
            with self.assertRaisesRegex(h.HotImportError, "needs --ip"):
                h.build_shell(transport_args(transport="wifi"))


class FakeCamera(threading.Thread):
    """One-shot loopback agent speaking the documented RUN/PUSH protocol."""

    def __init__(self, reply=b"OUT 3\nabc", push_reply=b"OK\n"):
        super().__init__(daemon=True)
        self.reply = reply
        self.push_reply = push_reply
        self.received = {}
        self.server = socket.create_server(("127.0.0.1", 0))
        self.port = self.server.getsockname()[1]
        self.error = None

    def run(self):
        try:
            conn, _ = self.server.accept()
            with conn:
                while True:
                    header = b""
                    while not header.endswith(b"\n"):
                        chunk = conn.recv(1)
                        if not chunk:
                            return
                        header += chunk
                    kind, size = header.split()
                    blob = b""
                    while len(blob) < int(size):
                        blob += conn.recv(int(size) - len(blob))
                    self.received[kind] = blob
                    conn.sendall(self.push_reply if kind == b"PUSH" else self.reply)
        except Exception as exc:  # surfaced by the test
            self.error = exc
        finally:
            self.server.close()


class TestWiFiShellProtocol(unittest.TestCase):
    def test_run_and_push_framing(self):
        cam = FakeCamera()
        cam.start()
        shell = h.WiFiShell("127.0.0.1", cam.port, timeout=5)
        try:
            self.assertEqual(shell.run("echo hi"), b"abc")
            shell.push("/tmp/x", b"payload")
        finally:
            shell.close()
        cam.join(5)
        self.assertIsNone(cam.error)
        self.assertEqual(cam.received[b"RUN"], b"echo hi")
        self.assertEqual(cam.received[b"PUSH"], b"/tmp/x\0payload")

    def test_error_reply_raises(self):
        cam = FakeCamera(push_reply=b"ERR no space\n")
        cam.start()
        shell = h.WiFiShell("127.0.0.1", cam.port, timeout=5)
        try:
            with self.assertRaisesRegex(h.HotImportError, "push /tmp/x failed: ERR no space"):
                shell.push("/tmp/x", b"payload")
        finally:
            shell.close()
        cam.join(5)


if __name__ == "__main__":
    unittest.main()
