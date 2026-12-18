#!/usr/bin/env python3
"""Offline acceptance tests for the installer/uninstaller (M5, no camera needed).

FakeCamera emulates the bits of the device shell/filesystem that
camera_install/persist use, so we can verify:
  * fresh install, unchanged reinstall and upgrade pruning keep M2/M3 state;
  * the Wi-Fi agent persistence (ld.so.preload boot_agent line, /setting/wifi_agent)
    is never overwritten or removed;
  * legacy a7c_looks.bin is seeded into packs/Default.bin exactly once;
  * a failed upgrade rolls back every payload and the preload to the old install;
  * disable / remove-preload / purge --dry-run / purge behave as documented.
"""
import contextlib
import hashlib
import io
import posixpath
from pathlib import Path
import re
import shlex
from types import SimpleNamespace
import sys
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import persist
from camera_install import (
    BUNDLE, CONFIG, DEVICE_DIR, DISABLED, FILES, GUARD, LOCK, LUT_DATA_DIR,
    MANIFEST, PRELOAD, PRELOAD_LINE, STATE, Camera, CameraError, md5,
)

PRELOAD_LINE_TEXT = PRELOAD_LINE.decode("ascii")


def make_payloads(tag):
    """Deterministic per-variant payload set (same names as prebuilt/)."""
    return {name: f"{tag}:{name}".encode() * 16 for name in FILES}


class FakeCamera(Camera):
    def __init__(self):
        super().__init__(SimpleNamespace(expect_version=None))
        self.files = {}
        self.dirs = {"/setting", "/etc", "/tmp"}
        self.modes = {}
        self.fail_promote = None

    # -- filesystem helpers ------------------------------------------------
    def add_file(self, path, data, mode="644"):
        if isinstance(data, str):
            data = data.encode()
        parent = posixpath.dirname(path)
        if parent:
            self.mkdirs(parent)
        self.files[path] = bytes(data)
        self.modes[path] = mode

    def add_dir(self, path):
        self.mkdirs(path)

    def mkdirs(self, path):
        current = path
        while current and current != "/":
            self.dirs.add(current)
            current = posixpath.dirname(current)

    def children(self, directory):
        prefix = directory.rstrip("/") + "/"
        names = set()
        for path in (*self.files, *self.dirs):
            if path.startswith(prefix):
                rest = path[len(prefix):]
                if rest:
                    names.add(rest.split("/", 1)[0])
        return sorted(names)

    def exists(self, path):
        return path in self.files or path in self.dirs

    def _remove_path(self, path):
        if path in self.files:
            del self.files[path]
            self.modes.pop(path, None)
            return
        prefix = path.rstrip("/") + "/"
        for key in [p for p in self.files if p.startswith(prefix)]:
            del self.files[key]
            self.modes.pop(key, None)
        for key in sorted([d for d in self.dirs if d == path or d.startswith(prefix)],
                          reverse=True):
            self.dirs.discard(key)

    # -- Camera primitives -------------------------------------------------
    def digest(self, path):
        if path in self.files:
            return hashlib.md5(self.files[path]).hexdigest()
        if path in self.dirs:
            raise CameraError(f"cannot verify a regular file: {path}")
        return None

    def read(self, path, checksum):
        data = self.files[path]
        if hashlib.md5(data).hexdigest() != checksum:
            raise CameraError(f"readback mismatch: {path}")
        return data

    def pull_files(self, paths):
        return {path: self.files.get(path) for path in paths}

    def cat(self, path):
        return self.files[path].decode("utf-8", "replace")

    def write_stage(self, data, path, label=None):
        self.add_file(path, data, mode="600")

    def write_stages(self, items):
        for path, data, label, mode in items:
            self.write_stage(data, path, label=label)
            self.modes[path] = mode

    def copy_verified(self, source, destination, checksum):
        if source not in self.files:
            raise CameraError(f"missing source: {source}")
        self.add_file(destination, self.files[source], self.modes.get(source, "644"))
        self.verify(destination, checksum)

    def promote(self, source, destination, checksum):
        if self.fail_promote == destination:
            self.fail_promote = None
            raise CameraError("simulated device error during promote")
        if source not in self.files:
            raise CameraError(f"missing staged file: {source}")
        mode = self.modes.pop(source)
        data = self.files.pop(source)
        self.add_file(destination, data, mode=mode)
        self.verify(destination, checksum)

    def promote_many(self, items):
        for source, destination, checksum in items:
            self.promote(source, destination, checksum)

    def remove(self, path):
        self._remove_path(path)
        if self.exists(path):
            raise CameraError(f"failed to remove {path}")

    # -- shell subset actually used by install/uninstall -------------------
    def shell(self, command):
        cmd = command.strip()
        if not cmd or cmd == "sync":
            return ""
        if cmd.startswith("if [ -d /setting ] && [ -w /setting ]"):
            return "yes"
        if cmd.startswith("(busybox df"):
            return ""
        if "__a7c_migrated__" in cmd:
            self.mkdirs(f"{LUT_DATA_DIR}/packs")
            self.mkdirs(f"{LUT_DATA_DIR}/import")
            for name in ("last-sd-lut", "look_adj.bin", "pack_sel.bin", "a7c_looks.bin"):
                old = f"{DEVICE_DIR}/{name}"
                new = f"{LUT_DATA_DIR}/{name}"
                if old in self.files and new not in self.files:
                    self.add_file(new, self.files[old])
            old_cfg, new_cfg = f"{DEVICE_DIR}/zvc.cfg", f"{LUT_DATA_DIR}/a7c.cfg"
            if old_cfg in self.files and new_cfg not in self.files:
                self.add_file(new_cfg, self.files[old_cfg])
            for sub in ("packs", "import"):
                old_dir = f"{DEVICE_DIR}/{sub}"
                for child in self.children(old_dir):
                    if child.endswith(".bin") and f"{LUT_DATA_DIR}/{sub}/{child}" not in self.files:
                        self.add_file(f"{LUT_DATA_DIR}/{sub}/{child}",
                                      self.files[f"{old_dir}/{child}"])
            return "__a7c_migrated__"
        if cmd.startswith(f"if [ -e {LUT_DATA_DIR}/last-sd-lut ]") and "echo active" in cmd:
            packs = [n for n in self.children(f"{LUT_DATA_DIR}/packs") if n.endswith(".bin")]
            if f"{LUT_DATA_DIR}/last-sd-lut" in self.files:
                return "active"
            if packs:
                return "packs"
            if f"{LUT_DATA_DIR}/{BUNDLE}" in self.files:
                return "legacy"
            return "none"
        if "echo __a7c_seeded__" in cmd:
            source = f"{LUT_DATA_DIR}/{BUNDLE}"
            if source not in self.files:
                return ""
            self.mkdirs(f"{LUT_DATA_DIR}/packs")
            self.add_file(f"{LUT_DATA_DIR}/packs/Default.bin", self.files[source])
            self.add_file(f"{LUT_DATA_DIR}/last-sd-lut", b"Default")
            return "__a7c_seeded__"
        if "echo __a7c_look_conf__" in cmd:
            match = re.search(r"printf '%s\\n' ('[^']*'|\"[^\"]*\"|\S+)", cmd)
            if not match:
                raise AssertionError(f"bad look.conf write command: {command!r}")
            value = shlex.split(match.group(1))[0]
            self.add_file(f"{LUT_DATA_DIR}/look.conf", (value + "\n").encode())
            return "__a7c_look_conf__"
        if cmd.startswith("if [ -x "):
            match = re.match(r"^if \[ -x '?([^' ]+)'? \]; then echo (\S+); else echo \S+; fi",
                             cmd)
            if match:
                path, token = match.groups()
                executable = self.modes.get(path, "644") in ("755", "0755", "777")
                return token if executable else token.replace("_ok", "_missing")
        if cmd.startswith("if [ -d "):
            match = re.match(r"^if \[ -d '?([^' ]+)'? \]; then echo yes; "
                             r"else echo no; fi$", cmd)
            if match:
                return "yes" if match.group(1) in self.dirs else "no"
            match = re.match(r"^if \[ -d '?([^' ]+)'? \]; then busybox ls -1A '?([^' ]+)'?; "
                             r"else echo __absent__; fi$", cmd)
            if match:
                path = match.group(1)
                if path not in self.dirs:
                    return "__absent__"
                return "\n".join(self.children(path))
        if cmd.startswith("if [ -e "):
            if "else echo absent" in cmd:
                matches = re.findall(r"if \[ -e '?([^' ]+)'? \]", cmd)
                assert len(matches) == 1, cmd
                return "present" if self.exists(matches[0]) else "absent"
            hits = []
            for match in re.finditer(
                    r"if \[ -e '?([^' ]+)'? \]; then echo \"present ([^\"]*)\"; fi", cmd):
                if self.exists(match.group(1)):
                    hits.append(f"present {match.group(2)}")
            return "\n".join(hits)
        if cmd.startswith("(set -C; : > "):
            match = re.match(r"^\(set -C; : > '?([^')]+)'?\)", cmd)
            if match:
                if match.group(1) in self.files:
                    raise CameraError(f"file exists: {match.group(1)}")
                self.add_file(match.group(1), b"")
                return ""
        outputs = []
        for segment in cmd.split(";"):
            segment = segment.strip()
            if not segment or segment == "sync":
                continue
            tokens = shlex.split(segment)
            if tokens[:1] == ["busybox"]:
                tokens = tokens[1:]
            if not tokens:
                continue
            verb = tokens[0]
            if verb == "mkdir":
                path = tokens[-1]
                if "-p" not in tokens and path in self.dirs:
                    raise CameraError(f"cannot create {path}: exists")
                self.mkdirs(path)
            elif verb == "rmdir":
                self.dirs.discard(tokens[-1])
            elif verb == "rm":
                for path in tokens[2:]:
                    self._remove_path(path)
            elif verb == "chmod":
                self.modes[tokens[2]] = tokens[1]
            elif verb == "mv":
                source, destination = tokens[1], tokens[2]
                if source not in self.files:
                    raise CameraError(f"mv: missing {source}")
                data = self.files.pop(source)
                mode = self.modes.pop(source, "644")
                self.add_file(destination, data, mode=mode)
            elif verb == "cp":
                source, destination = tokens[-2], tokens[-1]
                if source not in self.files:
                    raise CameraError(f"cp: missing {source}")
                self.add_file(destination, self.files[source], self.modes.get(source, "644"))
            elif verb == "md5sum":
                path = tokens[-1]
                if path not in self.files:
                    raise CameraError(f"md5sum: missing {path}")
                outputs.append(f"{hashlib.md5(self.files[path]).hexdigest()}  {path}")
            else:
                raise AssertionError(f"unhandled fake shell command: {command!r}")
        return "\n".join(outputs)


class InstallerTests(unittest.TestCase):
    def setUp(self):
        self.camera = FakeCamera()
        # Simulate the Wi-Fi agent persistence that must survive every flow.
        self.camera.add_file("/etc/ld.so.preload", "boot_agent\n/setting/wifi_agent/lib.so\n")
        self.camera.add_file("/setting/wifi_agent/agent.bin", b"wifi-agent")
        self._backup_dirs = set(Path(persist.ROOT / "tmp").glob("zvc-backup-*"))

    def tearDown(self):
        for path in Path(persist.ROOT / "tmp").glob("zvc-backup-*"):
            if path not in self._backup_dirs:
                import shutil
                shutil.rmtree(path, ignore_errors=True)

    def _install(self, payloads, **kwargs):
        with contextlib.redirect_stdout(io.StringIO()):
            return persist.install(self.camera, payloads, progress=QuietProgress(), **kwargs)

    def _preload_lines(self):
        return self.camera.files[PRELOAD].decode().splitlines()

    def _assert_wifi_agent_intact(self):
        self.assertIn("boot_agent", self.camera.files[PRELOAD].decode())
        self.assertEqual(self.camera.files["/setting/wifi_agent/agent.bin"], b"wifi-agent")

    def test_fresh_install_appends_preload_and_keeps_runtime_on_sd(self):
        payloads = make_payloads("v1")
        self.assertEqual(self._install(payloads), "installed")
        lines = self._preload_lines()
        self.assertEqual(lines[0], "boot_agent")
        self.assertEqual(lines.count(PRELOAD_LINE_TEXT), 1)
        self.assertEqual(self.camera.modes[f"{DEVICE_DIR}/zvc_boot.elf"], "755")
        for name, data in payloads.items():
            self.assertEqual(self.camera.files[f"{DEVICE_DIR}/{name}"], data)
        # zvc_fl4.ko / a7c_looks.bin 已改为 SD 部署，不能再写入 /setting/zvc；
        # 全新安装没有 legacy a7c_looks.bin，也不再自动生成 Default 包。
        self.assertNotIn(f"{DEVICE_DIR}/zvc_fl4.ko", self.camera.files)
        self.assertNotIn(f"{DEVICE_DIR}/a7c_looks.bin", self.camera.files)
        self.assertNotIn(f"{LUT_DATA_DIR}/packs/Default.bin", self.camera.files)
        self._assert_wifi_agent_intact()

    def test_legacy_flash_bundle_migrates_to_default_pack(self):
        payloads = make_payloads("v1")
        self.camera.add_dir(DEVICE_DIR)
        self.camera.add_file(f"{DEVICE_DIR}/a7c_looks.bin", b"legacy-bundle")
        self._install(payloads)
        self.assertEqual(self.camera.files[f"{LUT_DATA_DIR}/packs/Default.bin"],
                         b"legacy-bundle")
        self.assertEqual(self.camera.files[f"{LUT_DATA_DIR}/look.conf"],
                         f"{LUT_DATA_DIR}/packs/Default.bin\n".encode())
        self.assertNotIn(f"{DEVICE_DIR}/a7c_looks.bin", self.camera.files)

    def test_reinstall_unchanged_keeps_m2_state(self):
        payloads = make_payloads("v1")
        self._install(payloads)
        state = {
            f"{LUT_DATA_DIR}/packs/MyLook.bin": b"pack",
            f"{LUT_DATA_DIR}/import/new.bin": b"staged",
            f"{LUT_DATA_DIR}/look_adj.bin": b"adj",
            f"{LUT_DATA_DIR}/pack_sel.bin": b"sel",
            f"{LUT_DATA_DIR}/a7c.cfg": b"cfg",
            GUARD: b"guard",
        }
        for path, data in state.items():
            self.camera.add_file(path, data)
        self.assertEqual(self._install(payloads), "unchanged")
        for path, data in state.items():
            self.assertEqual(self.camera.files.get(path), data, path)
        self._assert_wifi_agent_intact()

    def test_upgrade_keeps_state_and_guard_prunes_leftovers(self):
        old = make_payloads("v1")
        self._install(old)
        keep = {
            f"{LUT_DATA_DIR}/packs/Alpha.bin": b"alpha",
            f"{LUT_DATA_DIR}/import/staged.bin": b"staged",
            f"{LUT_DATA_DIR}/last-sd-lut": b"Alpha",
            f"{LUT_DATA_DIR}/look_adj.bin": b"adj",
            f"{LUT_DATA_DIR}/pack_sel.bin": b"sel",
            f"{LUT_DATA_DIR}/a7c.cfg": b"cfg",
            GUARD: b"guard",
            DISABLED: b"",
        }
        for path, data in keep.items():
            self.camera.add_file(path, data)
        stale = {
            f"{DEVICE_DIR}/releases/v0.3/lut_view.bin": b"old",
            f"{DEVICE_DIR}/stage-dead/0": b"stage",
            f"{DEVICE_DIR}/preload-1234.bak": b"bak",
            f"{DEVICE_DIR}/look_adj.bin.tmp": b"tmp",
            f"{DEVICE_DIR}/zvc_fl4.ko": b"legacy-fl4-on-flash",
            f"{DEVICE_DIR}/a7c_looks.bin": b"legacy-bundle-on-flash",
        }
        for path, data in stale.items():
            self.camera.add_file(path, data)
        new = make_payloads("v2")
        self.assertEqual(self._install(new), "installed")
        for path, data in keep.items():
            self.assertEqual(self.camera.files.get(path), data, path)
        for path in stale:
            self.assertNotIn(path, self.camera.files)
        self.assertEqual(self._preload_lines().count(PRELOAD_LINE_TEXT), 1)
        self._assert_wifi_agent_intact()

    def test_seed_skips_when_pack_state_exists(self):
        payloads = make_payloads("v1")
        self.camera.add_dir(DEVICE_DIR)
        self.camera.add_file(f"{LUT_DATA_DIR}/packs/Custom.bin", b"custom")
        self.camera.add_file(f"{LUT_DATA_DIR}/last-sd-lut", b"Custom")
        self._install(payloads)
        self.assertFalse((f"{LUT_DATA_DIR}/packs/Default.bin") in self.camera.files)
        self.assertEqual(self.camera.files[f"{LUT_DATA_DIR}/last-sd-lut"], b"Custom")
        self.assertEqual(self.camera.files[f"{LUT_DATA_DIR}/look.conf"],
                         f"{LUT_DATA_DIR}/packs/Custom.bin\n".encode())

    def test_existing_look_conf_is_never_overwritten(self):
        payloads = make_payloads("v1")
        self.camera.add_dir(DEVICE_DIR)
        self.camera.add_file(f"{LUT_DATA_DIR}/packs/Custom.bin", b"custom")
        self.camera.add_file(f"{LUT_DATA_DIR}/last-sd-lut", b"Custom")
        self.camera.add_file(f"{LUT_DATA_DIR}/look.conf", b"B:/7CM/LUTS/Keep.bin\n")
        self._install(payloads)
        self.assertEqual(self.camera.files[f"{LUT_DATA_DIR}/look.conf"],
                         b"B:/7CM/LUTS/Keep.bin\n")

    def test_legacy_active_without_cache_leaves_look_conf_absent(self):
        payloads = make_payloads("v1")
        self.camera.add_dir(DEVICE_DIR)
        self.camera.add_file(f"{LUT_DATA_DIR}/packs/Other.bin", b"other")
        self.camera.add_file(f"{LUT_DATA_DIR}/last-sd-lut", b"Missing")
        self._install(payloads)
        self.assertNotIn(f"{LUT_DATA_DIR}/look.conf", self.camera.files)

    def test_failed_upgrade_rolls_back_payloads_and_preload(self):
        old = make_payloads("v1")
        self._install(old, skip_preload=True)
        # Remove the preload line to simulate a manual test install.
        self.camera.files[PRELOAD] = b"boot_agent\n"
        self.camera.add_file(f"{LUT_DATA_DIR}/packs/Keep.bin", b"keep")
        self.camera.fail_promote = PRELOAD
        new = make_payloads("v2")
        with self.assertRaises(CameraError) as ctx:
            self._install(new)
        self.assertTrue(getattr(ctx.exception, "rolled_back", False))
        for name, data in old.items():
            self.assertEqual(self.camera.files[f"{DEVICE_DIR}/{name}"], data, name)
        self.assertEqual(self.camera.files[PRELOAD], b"boot_agent\n")
        self.assertNotIn(DISABLED, self.camera.files)
        self.assertEqual(self.camera.files[f"{LUT_DATA_DIR}/packs/Keep.bin"], b"keep")
        self._assert_wifi_agent_intact()

    def test_downgrade_reinstall_restores_old_payloads(self):
        """Rollback drill: reinstall the previous release over the new one."""
        old = make_payloads("v1")
        new = make_payloads("v2")
        self._install(old)
        self._install(new, replace_bundle=True)
        for name, data in new.items():
            self.assertEqual(self.camera.files[f"{DEVICE_DIR}/{name}"], data)
        kept = {
            f"{LUT_DATA_DIR}/packs/Keep.bin": b"keep",
            f"{LUT_DATA_DIR}/a7c.cfg": b"cfg-v2",
            f"{LUT_DATA_DIR}/look_adj.bin": b"adj",
            f"{LUT_DATA_DIR}/pack_sel.bin": b"sel",
            GUARD: b"guard",
        }
        for path, data in kept.items():
            self.camera.add_file(path, data)
        self.assertEqual(self._install(old, replace_bundle=True), "installed")
        for name, data in old.items():
            self.assertEqual(self.camera.files[f"{DEVICE_DIR}/{name}"], data, name)
        for path, data in kept.items():
            self.assertEqual(self.camera.files.get(path), data, path)
        self._assert_wifi_agent_intact()

    def test_disable_and_remove_preload_preserve_wifi_agent(self):
        payloads = make_payloads("v1")
        self._install(payloads)
        persist.disable(self.camera, remove_preload=False)
        self.assertIn(DISABLED, self.camera.files)
        self.assertIn(PRELOAD_LINE_TEXT, self._preload_lines())
        persist.disable(self.camera, remove_preload=True)
        self.assertEqual(self._preload_lines(), ["boot_agent", "/setting/wifi_agent/lib.so"])
        backups = [n for n in self.camera.children(DEVICE_DIR) if n.startswith("preload-")]
        self.assertEqual(len(backups), 1)
        self._assert_wifi_agent_intact()

    def test_purge_dry_run_then_purge(self):
        payloads = make_payloads("v1")
        self._install(payloads)
        self.camera.add_file(f"{LUT_DATA_DIR}/packs/Alpha.bin", b"alpha")
        persist.disable(self.camera, purge=True, dry_run=True)
        self.assertIn(f"{DEVICE_DIR}/install.json", self.camera.files)
        self.assertIn(f"{LUT_DATA_DIR}/packs/Alpha.bin", self.camera.files)
        self.assertIn(PRELOAD_LINE_TEXT, self._preload_lines())
        persist.disable(self.camera, purge=True)
        self.assertNotIn(DEVICE_DIR, self.camera.dirs)
        self.assertNotIn(LUT_DATA_DIR, self.camera.dirs)
        self.assertFalse(any(p.startswith(DEVICE_DIR + "/") for p in self.camera.files))
        self.assertFalse(any(p.startswith(LUT_DATA_DIR + "/") for p in self.camera.files))
        self.assertEqual(self._preload_lines(), ["boot_agent", "/setting/wifi_agent/lib.so"])
        self._assert_wifi_agent_intact()


class QuietProgress:
    """Drop progress output so test results stay readable."""

    def __init__(self):
        self.labels = []

    def step(self, label=None, hint=None):
        pass

    def skip(self, label):
        pass

    def done(self):
        pass


if __name__ == "__main__":
    unittest.main(verbosity=2)
