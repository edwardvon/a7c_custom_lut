"""Offline regressions for the A7C installers, bundle CLI and mailbox transport."""
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from types import SimpleNamespace
from unittest.mock import MagicMock, patch

from camera_install import (
    BUNDLE, CONFIG, Camera, CameraError, DEVICE_DIR, DISABLED, FILES, GUARD,
    JiritsuCamera, LOCK, MANIFEST, PRELOAD, PRELOAD_LINE, RELEASES, ROOT,
    UnknownResult, WiFiCamera, camera_for, cleanup, device_path, md5,
    read_payloads, release_of,
)
from install import install
from uninstall import disable

FIXTURE_RECIPE = {
    "schema": "zve10-look/1",
    "id": "fixture",
    "name": "Fixture",
    "matrix": [1024, 0, 0, 0, 1024, 0, 0, 0, 1024],
    "coef": [0, 0, 0, 0, 128, 128, 128, 128],
    "gamma96": [i * 1023 // 95 for i in range(96)],
}

BUILD_OUTPUTS = {
    "zvc_fl4.ko": ROOT / "src/fl4_kmod/build/zvc_fl4.ko",
    "style_menu.bin": ROOT / "src/style_menu/build/style_menu.bin",
    "lut_view.bin": ROOT / "src/lut_view_v2/build/lut_view_v2.bin",
    "zvc_boot.elf": ROOT / "src/zvc_boot/build/zvc_boot.elf",
    "libzvc_preload.so": ROOT / "src/zvc_boot/build/libzvc_preload.so",
}


def write_payloads(directory):
    """Materialize a payload dir from build artifacts plus a minimal bundle."""
    from look_schema import pack_bundle

    directory = Path(directory)
    payloads = {name: path.read_bytes() for name, path in BUILD_OUTPUTS.items()}
    payloads[BUNDLE] = pack_bundle([FIXTURE_RECIPE])
    entries = {}
    for name, data in payloads.items():
        (directory / name).write_bytes(data)
        entries[name] = {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
    generation = release_of(payloads)
    (directory / "manifest.json").write_text(
        json.dumps({"files": entries, "generation": generation}), encoding="utf-8",
    )
    return payloads


def make_payloads():
    with tempfile.TemporaryDirectory() as tmp:
        write_payloads(tmp)
        return read_payloads(Path(tmp))


class MemoryCamera:
    """In-memory camera that answers the exact shell commands the tools issue."""

    def __init__(self, payloads):
        self.bundled = payloads
        self.release = release_of(payloads)
        self.files = {
            device_path(name, self.release): b"prior:" + name.encode() for name in FILES
        }
        self.files.update({
            CONFIG: b"user adjustments",
            GUARD: b"fused guard",
            PRELOAD: b"/etc/another.so\n",
        })
        self.commands = []
        self.fail = None
        self.promotions = []
        self.locked = False

    def check(self):
        pass

    def entries(self, directory):
        prefix = directory + "/"
        return sorted({
            path[len(prefix):].split("/")[0]
            for path in self.files if path.startswith(prefix)
        })

    def isdir(self, path):
        return any(p.startswith(path + "/") for p in self.files)

    def shell(self, cmd):
        self.commands.append(cmd)
        if cmd == f"busybox mkdir {LOCK}":
            if self.locked:
                raise CameraError("maintenance already active")
            self.locked = True
        elif cmd == f"busybox rmdir {LOCK}":
            self.locked = False
        if cmd.startswith("(set -C; : > "):
            assert DISABLED not in self.files
            self.files[DISABLED] = b""
        listing = re.fullmatch(
            r"if \[ -d (.+?) \]; then busybox ls -A (.+?); else echo __absent__; fi", cmd,
        )
        if listing:
            directory = listing.group(1)
            return "\n".join(self.entries(directory)) if self.isdir(directory) else "__absent__"
        existence = re.fullmatch(r"if \[ -e (.+?) \]; then echo present; else echo absent; fi", cmd)
        if existence:
            path = existence.group(1)
            return "present" if path in self.files or self.isdir(path) else "absent"
        directory = re.fullmatch(r"if \[ -d (.+?) \]; then echo yes; else echo no; fi", cmd)
        if directory:
            return "yes" if self.isdir(directory.group(1)) else "no"
        executable = re.fullmatch(r"if \[ -x (.+?) \]; then echo yes; else echo no; fi", cmd)
        if executable:
            return "yes" if executable.group(1) in self.files else "no"
        if cmd.startswith("busybox rm -rf "):
            victim = cmd.split(" ", 3)[3]
            for path in list(self.files):
                if path == victim or path.startswith(victim + "/"):
                    del self.files[path]
            return ""
        return ""

    def digest(self, path):
        value = self.files.get(path)
        return md5(value) if value is not None else None

    def verify(self, path, digest):
        self.assert_digest(path, digest)

    def assert_digest(self, path, digest):
        if self.digest(path) != digest:
            raise CameraError(f"readback mismatch: {path}")

    def read(self, path, digest):
        self.verify(path, digest)
        return self.files[path]

    def write_stage(self, data, path):
        if self.fail == "stage":
            raise CameraError("failed staging")
        self.files[path] = data

    def copy_verified(self, source, destination, checksum):
        self.files[destination] = self.read(source, checksum)

    def promote(self, source, destination, checksum):
        self.files[destination] = self.files.pop(source)
        self.promotions.append(destination)
        if isinstance(self.fail, tuple) and self.fail[0] == destination:
            _, error = self.fail
            self.fail = None
            raise error
        self.verify(destination, checksum)

    def remove(self, path):
        self.files.pop(path, None)
        self.verify(path, None)


class PublicInstallTest(unittest.TestCase):
    def setUp(self):
        for redirect in (contextlib.redirect_stdout, contextlib.redirect_stderr):
            manager = redirect(io.StringIO())
            manager.__enter__()
            self.addCleanup(manager.__exit__, None, None, None)
        self.payloads = make_payloads()

    def manifest(self, camera):
        return json.loads(camera.files[MANIFEST])

    def test_install_writes_manifest_and_reinstall_is_a_no_op(self):
        camera = MemoryCamera(self.payloads)
        install(camera, camera.bundled)
        manifest = self.manifest(camera)
        self.assertEqual(manifest["schema"], "zvc-install/1")
        self.assertEqual(manifest["generation"], camera.release)
        self.assertEqual(manifest["release_dir"], f"{RELEASES}/{camera.release}")
        self.assertEqual(manifest["preload"]["line"], PRELOAD_LINE.decode())
        expected = {device_path(name, camera.release) for name in FILES}
        self.assertEqual(set(manifest["files"]), expected)
        for path in expected:
            self.assertEqual(manifest["files"][path]["md5"], md5(camera.files[path]))
        before = camera.files.copy()
        seen = len(camera.commands)
        install(camera, camera.bundled)
        self.assertEqual(camera.files, before)
        self.assertFalse(any(c.startswith("busybox rm -rf ") for c in camera.commands[seen:]))

    def test_upgrade_removes_the_old_generation_before_installing(self):
        camera = MemoryCamera(self.payloads)
        camera.files[f"{RELEASES}/deadbeefdeadbeefdeadbeef/zvc_fl4.ko"] = b"old generation"
        camera.files[f"{DEVICE_DIR}/backup-old/zvc_fl4.ko"] = b"old backup"
        old = camera.files.copy()
        install(camera, camera.bundled)
        self.assertEqual(camera.files[CONFIG], old[CONFIG])
        self.assertEqual(camera.files[f"{DEVICE_DIR}/{BUNDLE}"], old[f"{DEVICE_DIR}/{BUNDLE}"])
        self.assertNotIn(GUARD, camera.files)
        self.assertFalse(any(p.startswith(f"{RELEASES}/deadbeef") for p in camera.files))
        self.assertFalse(any(p.startswith(f"{DEVICE_DIR}/backup-old") for p in camera.files))
        self.assertEqual(camera.entries(RELEASES), [camera.release])
        for name in FILES:
            if name != BUNDLE:
                self.assertEqual(camera.files[device_path(name, camera.release)], camera.bundled[name])
        self.assertEqual(camera.files[PRELOAD], b"/etc/another.so\n" + PRELOAD_LINE + b"\n")
        self.assertNotIn(DISABLED, camera.files)

    def test_bundle_replacement_keeps_the_disable_flag(self):
        camera = MemoryCamera(self.payloads)
        camera.files[f"{DEVICE_DIR}/{BUNDLE}"] = b"user bundle"
        camera.files[DISABLED] = b""
        install(camera, camera.bundled, replace_bundle=True, skip_preload=True)
        self.assertEqual(camera.files[f"{DEVICE_DIR}/{BUNDLE}"], camera.bundled[BUNDLE])
        self.assertIn(DISABLED, camera.files)
        self.assertEqual(camera.files[PRELOAD], b"/etc/another.so\n")
        self.assertEqual(
            self.manifest(camera)["files"][f"{DEVICE_DIR}/{BUNDLE}"]["md5"],
            md5(camera.bundled[BUNDLE]),
        )

    def test_first_install_into_an_empty_camera(self):
        camera = MemoryCamera(self.payloads)
        camera.files.clear()
        install(camera, camera.bundled)
        for name in FILES:
            self.assertEqual(camera.files[device_path(name, camera.release)], camera.bundled[name])
        self.assertEqual(camera.files[PRELOAD], PRELOAD_LINE + b"\n")
        self.assertIn(MANIFEST, camera.files)
        self.assertNotIn(DISABLED, camera.files)

    def test_damaged_file_forces_a_clean_reinstall(self):
        camera = MemoryCamera(self.payloads)
        install(camera, camera.bundled)
        boot = device_path("zvc_boot.elf", camera.release)
        camera.files[boot] = b"truncated"
        camera.files[f"{RELEASES}/feedfacefeedfacefeedface/zvc_fl4.ko"] = b"stale"
        install(camera, camera.bundled)
        self.assertEqual(camera.files[boot], camera.bundled["zvc_boot.elf"])
        self.assertEqual(camera.entries(RELEASES), [camera.release])
        self.assertEqual(self.manifest(camera)["files"][boot]["md5"], md5(camera.bundled["zvc_boot.elf"]))

    def test_staging_error_leaves_no_half_generation(self):
        camera = MemoryCamera(self.payloads)
        camera.fail = "stage"
        with self.assertRaises(CameraError):
            install(camera, camera.bundled)
        self.assertEqual(camera.files[f"{DEVICE_DIR}/{BUNDLE}"], b"prior:a7c_looks.bin")
        self.assertEqual(camera.files[CONFIG], b"user adjustments")
        self.assertEqual(camera.files[PRELOAD], b"/etc/another.so\n")
        for name in FILES:
            if name != BUNDLE:
                self.assertNotIn(device_path(name, camera.release), camera.files)
        self.assertNotIn(DISABLED, camera.files)
        self.assertNotIn(MANIFEST, camera.files)

    def test_failed_readback_restores_preload_and_drops_partial_files(self):
        camera = MemoryCamera(self.payloads)
        camera.fail = (PRELOAD, CameraError("readback failed"))
        with self.assertRaises(CameraError):
            install(camera, camera.bundled)
        self.assertEqual(camera.files[PRELOAD], b"/etc/another.so\n")
        for name in FILES:
            if name != BUNDLE:
                self.assertNotIn(device_path(name, camera.release), camera.files)
        self.assertEqual(camera.files[f"{DEVICE_DIR}/{BUNDLE}"], b"prior:a7c_looks.bin")
        self.assertNotIn(DISABLED, camera.files)
        self.assertNotIn(MANIFEST, camera.files)

    def test_unknown_write_result_keeps_disable_flag_and_backups(self):
        camera = MemoryCamera(self.payloads)
        camera.fail = (device_path("zvc_fl4.ko", camera.release), UnknownResult("lost reply"))
        with self.assertRaises(UnknownResult):
            install(camera, camera.bundled)
        self.assertIn(DISABLED, camera.files)
        self.assertTrue(camera.locked)
        self.assertTrue(any(path.startswith(f"{DEVICE_DIR}/backup-") for path in camera.files))

    def test_second_maintenance_process_cannot_write(self):
        camera = MemoryCamera(self.payloads)
        camera.locked = True
        before = camera.files.copy()
        for action in (lambda: install(camera, camera.bundled), lambda: disable(camera)):
            with self.assertRaisesRegex(CameraError, "maintenance already active"):
                action()
        self.assertEqual(camera.files, before)
        self.assertTrue(camera.locked)

    def test_disable_and_remove_preserve_user_data_and_unrelated_preload(self):
        camera = MemoryCamera(self.payloads)
        original = b"# comment\r\n/setting/zvc/libzvc_preload.so\n\n /other.so  "
        camera.files[PRELOAD] = original
        disable(camera)
        self.assertEqual(camera.files[PRELOAD], original)
        disable(camera, remove_preload=True)
        self.assertEqual(camera.files[PRELOAD], b"# comment\r\n\n /other.so  ")
        self.assertTrue(any(p.endswith(".bak") and v == original for p, v in camera.files.items()))
        self.assertIn(f"{DEVICE_DIR}/zvc.cfg", camera.files)
        self.assertIn(f"{DEVICE_DIR}/{BUNDLE}", camera.files)
        self.assertFalse(any("rm -rf" in cmd for cmd in camera.commands))

    def test_purge_via_uninstall_removes_install_and_preload_entry(self):
        camera = MemoryCamera(self.payloads)
        install(camera, camera.bundled)
        self.assertIn(PRELOAD_LINE, camera.files[PRELOAD])
        disable(camera, purge=True)
        self.assertFalse(
            any(path == DEVICE_DIR or path.startswith(DEVICE_DIR + "/") for path in camera.files)
        )
        self.assertEqual(camera.files[PRELOAD], b"/etc/another.so\n")

    def test_cleanup_removes_every_recorded_file(self):
        camera = MemoryCamera(self.payloads)
        install(camera, camera.bundled)
        report = cleanup(camera)
        self.assertEqual(report["manifest"]["generation"], camera.release)
        self.assertIn(MANIFEST, report["removed"])
        self.assertIn(CONFIG, report["removed"])
        self.assertTrue(report["preload"])
        self.assertFalse(any(p.startswith(DEVICE_DIR) for p in camera.files))
        self.assertEqual(camera.files[PRELOAD], b"/etc/another.so\n")

    def test_cleanup_dry_run_changes_nothing(self):
        camera = MemoryCamera(self.payloads)
        install(camera, camera.bundled)
        before = camera.files.copy()
        report = cleanup(camera, dry_run=True)
        self.assertTrue(report["removed"])
        self.assertTrue(report["preload"])
        self.assertEqual(camera.files, before)

    def test_cleanup_without_a_manifest_still_purges(self):
        camera = MemoryCamera(self.payloads)
        report = cleanup(camera)
        self.assertIsNone(report["manifest"])
        self.assertIn(CONFIG, report["removed"])
        self.assertFalse(report["preload"])
        self.assertFalse(any(p.startswith(DEVICE_DIR) for p in camera.files))

    def test_cleanup_ignores_manifest_paths_outside_the_device_dir(self):
        camera = MemoryCamera(self.payloads)
        camera.files[MANIFEST] = json.dumps({
            "schema": "zvc-install/1",
            "generation": "0" * 24,
            "files": {
                "/etc/passwd": {"md5": "x"},
                "/setting/zvc/../etc/passwd": {"md5": "y"},
            },
        }).encode()
        camera.files["/etc/passwd"] = b"untouched"
        cleanup(camera)
        self.assertEqual(camera.files["/etc/passwd"], b"untouched")
        self.assertFalse(any(p.startswith(DEVICE_DIR) for p in camera.files))

    def test_preset_command_runs_from_checkout(self):
        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / "test.bin"
            recipe_path = Path(tmp) / "fixture.zvelook"
            recipe_path.write_text(json.dumps(FIXTURE_RECIPE), encoding="utf-8")
            subprocess.run(
                [sys.executable, "-B", "tools/pack_bundle.py", "-o", str(output),
                 str(recipe_path)],
                cwd=ROOT, capture_output=True, check=True,
            )
            data = output.read_bytes()
            self.assertEqual(data[:8], b"ZVLOOK01")
            self.assertEqual(int.from_bytes(data[12:16], "little"), 1)

    def test_manifest_round_trip_and_tamper_detection(self):
        with tempfile.TemporaryDirectory() as tmp:
            payloads = write_payloads(tmp)
            loaded = read_payloads(Path(tmp))
            self.assertEqual(set(loaded), set(FILES))
            self.assertEqual(loaded, payloads)
            tampered = bytearray(payloads[BUNDLE])
            tampered[8] ^= 1
            (Path(tmp) / BUNDLE).write_bytes(bytes(tampered))
            with self.assertRaises(ValueError):
                read_payloads(Path(tmp))


class JiritsuShellTest(unittest.TestCase):
    def camera(self, client):
        camera = JiritsuCamera(SimpleNamespace(jiritsu_root=ROOT.parent, expect_version=None))
        camera.client = client
        return camera

    def test_shell_parses_exit_status(self):
        client = MagicMock()
        client.filectl.return_value = (0, b"hello\n[exit=0]\n")
        with patch("camera_install.time.sleep"):
            self.assertEqual(self.camera(client).shell("echo hello"), "hello")
        client.delete_path.assert_called_once_with("/tmp/jiritsu/OUT")
        client.write.assert_called_once_with("/tmp/jiritsu/CMD.new", b"echo hello\n")
        self.assertEqual(client.filectl.call_args.args[:2], (2, "/tmp/jiritsu/OUT"))

    def test_shell_nonzero_exit_raises_camera_error(self):
        client = MagicMock()
        client.filectl.return_value = (0, b"boom\n[exit=2]\n")
        with patch("camera_install.time.sleep"):
            with self.assertRaises(CameraError):
                self.camera(client).shell("false")

    def test_shell_transport_failure_is_unknown(self):
        client = MagicMock()
        client.write.side_effect = OSError("usb gone")
        with self.assertRaises(UnknownResult):
            self.camera(client).shell("true")

    def test_shell_timeout_is_unknown(self):
        client = MagicMock()
        client.filectl.return_value = (0, b"partial")
        clock = {"t": 0}

        def monotonic():
            clock["t"] += 1
            return float(clock["t"])

        with patch("camera_install.time.sleep"), patch("camera_install.time.monotonic", monotonic):
            with self.assertRaises(UnknownResult):
                self.camera(client).shell("sleep 1")


class FakeSocket:
    """Serves scripted byte chunks and records everything written."""

    def __init__(self, chunks):
        self.chunks = list(chunks)
        self.sent = []
        self.timeout = None

    def settimeout(self, value):
        self.timeout = value

    def sendall(self, data):
        self.sent.append(data)

    def recv(self, size):
        if not self.chunks:
            raise OSError("timed out")
        chunk = self.chunks[0]
        if len(chunk) <= size:
            self.chunks.pop(0)
            return chunk
        self.chunks[0] = chunk[size:]
        return chunk[:size]

    def close(self):
        pass


def wifi_camera(sock=None):
    return WiFiCamera(SimpleNamespace(port=7777, timeout=5.0), "10.0.0.2")


class ReplyParsingTest(unittest.TestCase):
    def noise(self):
        return (b"ERROR: ld.so: object '/setting/zvc/libzvc_preload.so' from /etc/ld.so.preload "
                b"cannot be preloaded: ignored.\n")

    def test_ld_preload_noise_is_removed_from_the_body(self):
        checksum = md5(b"x")
        body = self.noise() + self.noise() + f"{checksum}  /setting/zvc/zvc.cfg\n[exit=0]\n".encode()
        self.assertEqual(Camera._reply("busybox md5sum x", body), f"{checksum}  /setting/zvc/zvc.cfg")

    def test_ld_preload_noise_does_not_hide_a_failure(self):
        body = self.noise() + b"boom\n[exit=3]\n"
        with self.assertRaises(CameraError):
            Camera._reply("false", body)

    def test_absent_after_noise_is_still_absent(self):
        body = self.noise() + self.noise() + b"absent\n[exit=0]\n"
        self.assertEqual(Camera._reply("true", body), "absent")


class WiFiShellTest(unittest.TestCase):
    def reply(self, body):
        return b"OUT %d\n" % len(body) + body

    def test_shell_appends_exit_marker_and_returns_body(self):
        sock = FakeSocket([self.reply(b'hello\n[exit=0]\n')])
        with patch("camera_install.socket.create_connection", return_value=sock):
            self.assertEqual(wifi_camera().shell("echo hello"), "hello")
        payload = b'echo hello; echo "[exit=$?]"'
        self.assertEqual(sock.sent[0], b"RUN %d\n" % len(payload) + payload)

    def test_shell_nonzero_exit_raises_camera_error(self):
        sock = FakeSocket([self.reply(b"boom\n[exit=2]\n")])
        with patch("camera_install.socket.create_connection", return_value=sock):
            with self.assertRaises(CameraError):
                wifi_camera().shell("false")

    def test_shell_transport_failure_is_unknown(self):
        sock = FakeSocket([])
        with patch("camera_install.socket.create_connection", return_value=sock):
            with self.assertRaises(UnknownResult):
                wifi_camera().shell("true")
        with patch("camera_install.socket.create_connection", side_effect=OSError("refused")):
            with self.assertRaises(UnknownResult):
                wifi_camera().shell("true")

    def test_write_stage_pushes_to_tmp_copies_and_cleans_up(self):
        camera = wifi_camera()
        sock = FakeSocket([b"OK\n"])
        camera._connect = lambda: sock
        data = b"payload"
        commands = []

        def fake_shell(command):
            commands.append(command)
            return f"{md5(data)}  somewhere" if "md5sum" in command else ""

        camera.shell = fake_shell
        camera.write_stage(data, f"{DEVICE_DIR}/stage-1/0")

        self.assertTrue(sock.sent[0].startswith(b"PUSH "))
        blob = sock.sent[0].split(b"\n", 1)[1]
        remote, body = blob.split(b"\0", 1)
        self.assertTrue(remote.startswith(b"/tmp/.zvc-stage-"))
        self.assertEqual(body, data)
        target = f"{DEVICE_DIR}/stage-1/0"
        self.assertTrue(any(command.startswith("busybox cp ") and target in command for command in commands))
        self.assertTrue(any(command.startswith("busybox rm -f ") and remote.decode() in command for command in commands))

    def test_camera_factory_picks_transport(self):
        def args(transport, ip):
            return SimpleNamespace(transport=transport, ip=ip, port=7777, timeout=5.0,
                                   jiritsu_root=ROOT.parent, expect_version=None)

        with patch.dict(os.environ, {"CAM_IP": ""}):
            self.assertIsInstance(camera_for(args("auto", "10.0.0.2")), WiFiCamera)
            self.assertIsInstance(camera_for(args("auto", "")), JiritsuCamera)
            self.assertIsInstance(camera_for(args("jiritsu", "10.0.0.2")), JiritsuCamera)
        with patch.dict(os.environ, {"CAM_IP": ""}), self.assertRaises(ValueError):
            camera_for(args("wifi", ""))


if __name__ == "__main__":
    unittest.main(verbosity=2)
