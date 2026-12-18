"""Shared file and camera checks for the A7C Custom LUT maintenance tools."""
import argparse
import base64
from contextlib import contextmanager
import gzip
import hashlib
import json
import os
from pathlib import Path
import posixpath
import re
import shlex
import shutil
import socket
import subprocess
import sys
import time
import traceback
import zlib
from secrets import token_hex

ROOT = Path(__file__).resolve().parent.parent
DEVICE_DIR = "/setting/zvc"
# LUT 数据（包库缓存/暂存/选择状态/配置）独立于插件载荷目录。
LUT_DATA_DIR = "/setting/a7c"
LUT_CONFIG = f"{LUT_DATA_DIR}/a7c.cfg"
PRELOAD = "/etc/ld.so.preload"
LOCK = f"{DEVICE_DIR}/.maintenance-lock"
PRELOAD_LINE = b"/setting/zvc/libzvc_preload.so"
DISABLED = f"{DEVICE_DIR}/a7c.disable"
BUNDLE = "a7c_looks.bin"  # 旧单包回退名；新部署在 SD B:/7CM/LUTSEL/a7c_looks.bin
# Companion payloads boot loads and verifies (byte count + CRC32) on start.
COMPANIONS = ("page7.bin", "lut_view.bin")
# boot_manifest.json keys these payloads by role, not by file name.
# zvc_fl4.ko 与 a7c_looks.bin 均不再写入 /setting/zvc：LUTSEL.7CM 只从 SD
# B:/7CM/LUTSEL/ 加载（旧 /setting/zvc 同名文件安装时作为非清单残留清理）；
# boot 只对 page7/view/preload 做门禁匹配。
BOOT_KEYS = {"P7": "page7.bin", "VIEW": "lut_view.bin",
             "PRELOAD": "libzvc_preload.so"}
FLAT = ("zvc_boot.elf", "libzvc_preload.so")
FILES = (*COMPANIONS, *FLAT)
CONFIG = f"{DEVICE_DIR}/zvc.cfg"
MANIFEST = f"{DEVICE_DIR}/install.json"
MANIFEST_SCHEMA = "zvc-install/2"
GUARD = f"{DEVICE_DIR}/a7c_boot.guard"
GUARD_TMP = f"{DEVICE_DIR}/a7c_boot.guard.new"
# M2/M3 LUT state names (now under /setting/a7c per pack_store.h; legacy
# copies may remain under /setting/zvc): pack directory, staging directory,
# active pack name, per-recipe tuning and per-pack selection memory.
# install/prune must preserve all of it and migrate_lut_data copies it over.
STATE = ("packs", "import", "last-sd-lut", "look_adj.bin", "pack_sel.bin")
# Atomic-replace temp files; harmless leftovers that prune may remove.
STATE_TMP = ("last-sd-lut.tmp", "look_adj.tmp", "pack_sel.tmp", "look_adj.bin.tmp",
             "pack_sel.bin.tmp")
# Files a manual boot-loader run leaves outside /setting/zvc. /tmp is a
# persistent vfat, so cleanup must remove these too.
RUNTIME_RESIDUE = ("/tmp/zvc_boot.log", "/tmp/zvc.boot.lock")
CMD_PATH = "/tmp/jiritsu/CMD.new"
OUT_PATH = "/tmp/jiritsu/OUT"
POLL_INTERVAL = 0.5
SHELL_TIMEOUT = 120
# Emitted by ld.so on stderr while a preload line points at a removed library.
LOADER_NOISE = re.compile(
    r"^ERROR: ld\.so: object '.*' from /etc/ld\.so\.preload cannot be preloaded: ignored\.$"
)
quote = shlex.quote

LOG_START = time.monotonic()
LOG_PATH = None
_LOG_STREAM = None


def open_log(path):
    """Mirror this run's milestones and device command timing into a local file."""
    global LOG_PATH, _LOG_STREAM
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    _LOG_STREAM = path.open("w", encoding="utf-8")
    LOG_PATH = path
    log(f"日志文件：{path}")
    return path


def close_log():
    global _LOG_STREAM
    if _LOG_STREAM is not None:
        _LOG_STREAM.close()
        _LOG_STREAM = None


def _stamp():
    return f"[{time.strftime('%H:%M:%S')} +{time.monotonic() - LOG_START:6.1f}s]"


def log(message, *, error=False):
    """One timestamped console line, also written to the log file."""
    line = f"{_stamp()} {message}"
    print(line, file=sys.stderr if error else sys.stdout, flush=True)
    if _LOG_STREAM is not None:
        _LOG_STREAM.write(line + "\n")
        _LOG_STREAM.flush()


def trace(message):
    """Log-file-only detail: per-command timing, retries, tracebacks."""
    if _LOG_STREAM is not None:
        _LOG_STREAM.write(f"{_stamp()} {message}\n")
        _LOG_STREAM.flush()


class Progress:
    """Numbered steps with per-step timing.

    A step line is printed *before* the work starts, and its duration is
    printed when the next step begins, so a stalled install always shows which
    step is currently running.
    """

    def __init__(self, labels):
        self.labels = list(labels)
        self.index = 0
        self.current = None
        self.started = 0.0

    def _close(self):
        if self.current is not None:
            log(f"        完成：{self.current}（{time.monotonic() - self.started:.1f} s）")
            self.current = None

    def step(self, label=None, hint=None):
        self._close()
        self.index += 1
        text = label or (self.labels[self.index - 1] if self.index <= len(self.labels) else "")
        log(f"[{self.index}/{len(self.labels)}] {text}")
        if hint:
            log(f"        {hint}")
        self.current = text
        self.started = time.monotonic()

    def skip(self, label):
        self._close()
        self.index += 1
        log(f"[{self.index}/{len(self.labels)}] 跳过：{label}")

    def done(self):
        self._close()


def md5(data):
    return hashlib.md5(data).hexdigest()


def result_banner(title, lines):
    """Print an unmissable completion block: what happened and what to do next."""
    width = 64
    print()
    print("=" * width)
    print(f" {title}")
    print("-" * width)
    for line in lines:
        print(f"  {line}")
    print("=" * width)
    print(flush=True)


def _progress(label, done, total, started):
    width = 24
    ratio = done / total if total else 1.0
    filled = int(width * ratio)
    elapsed = max(time.monotonic() - started, 0.001)
    remaining = (total - done) / (done / elapsed) if done else 0
    sys.stdout.write(
        f"\r  {label} [{'#' * filled}{'-' * (width - filled)}] {int(100 * ratio):3d}% "
        f"{done / 1024:6.1f}/{total / 1024:6.1f} KB  ETA {int(remaining):4d}s"
    )
    sys.stdout.flush()


def device_path(name):
    return f"{DEVICE_DIR}/{name}"


def read_payloads(directory, allow_boot_mismatch=False):
    manifest = json.loads((directory / "manifest.json").read_text(encoding="utf-8"))
    entries = manifest["files"]
    if set(entries) != set(FILES):
        raise ValueError("manifest must contain exactly the install files")
    payloads = {}
    for name in FILES:
        data = (directory / name).read_bytes()
        actual = {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        if entries[name] != actual:
            raise ValueError(
                f"payload SHA-256 or length mismatch: {name}; "
                "rebuild with python tools/build_all.py --prebuilt")
        payloads[name] = data
    if allow_boot_mismatch:
        return payloads
    boot = json.loads((ROOT / "src" / "zvc_boot" / "build" / "boot_manifest.json")
                      .read_text(encoding="utf-8"))
    for key, name in BOOT_KEYS.items():
        data = payloads[name]
        recorded = boot.get("payloads", {}).get(key)
        expected = {"bytes": len(data),
                    "crc32": f"{zlib.crc32(data) & 0xFFFFFFFF:08x}"}
        if recorded != expected:
            raise ValueError(
                f"zvc_boot.elf is stale for {name}; rebuild with tools/build_all.py")
    return payloads


def check_space(camera, required):
    """Refuse to start when /setting cannot hold a staged copy plus backups."""
    needed = 2 * required + 64 * 1024
    # Some firmware builds have neither the busybox df applet nor df(1): keep
    # the command's exit status at 0 so the Wi-Fi shell does not raise, then
    # skip the guard below when no number could be parsed.
    output = camera.shell("(busybox df -k /setting || df -k /setting) 2>/dev/null || true")
    available = None
    for line in reversed(output.splitlines()):
        fields = line.split()
        if len(fields) >= 4 and fields[3].isdigit():
            available = int(fields[3]) * 1024
            break
    if available is None:
        # Some firmware builds cannot report /setting in df(1); skip the guard.
        return
    if available < needed:
        raise CameraError(
            f"/setting has {available} bytes free but the install needs about {needed} "
            "(payload copy + backups); nothing was written")


@contextmanager
def cli_errors(p, hint=""):
    """Map camera/tool failures to parser.exit(1) with an optional next-step hint."""
    try:
        yield
    except UnknownResult as exc:
        trace("".join(traceback.format_exception(type(exc), exc, exc.__traceback__)))
        tail = f" {hint}" if hint else ""
        p.exit(1, f"Camera state uncertain: {exc}.{tail}\n")
    except (CameraError, OSError, ValueError, KeyError) as exc:
        trace("".join(traceback.format_exception(type(exc), exc, exc.__traceback__)))
        p.exit(1, f"{exc}\n")


def add_transport_args(p):
    """Add the service-mode / Wi-Fi / JIRITSU selector used by device commands."""
    p.add_argument(
        "--transport", choices=("auto", "wifi", "svc", "jiritsu"), default="auto",
        help="camera channel: wifi = TCP 7777 agent, svc = USB service-mode terminal, "
             "jiritsu = USB file mailbox (local dev only), auto = wifi if an IP is set else svc",
    )
    p.add_argument(
        "--pmca-script", type=Path, default=None,
        help="pmca_control.py path for --transport svc (default: ../Sony-PMCA-RE-master/pmca_control.py)",
    )
    p.add_argument(
        "--jiritsu-root", type=Path, default=ROOT.parent,
        help="a7c_jiritsu package directory, only for --transport jiritsu",
    )
    p.add_argument(
        "--expect-version", default=None,
        help="Optional substring that /version.txt must contain",
    )
    p.add_argument("--ip", default="", help="camera IP for Wi-Fi (or environment variable CAM_IP)")
    p.add_argument("--port", type=int, default=7777, help="Wi-Fi agent TCP port (default: 7777)")
    p.add_argument("--timeout", type=float, default=60.0, help="Wi-Fi socket timeout in seconds")
    return p


def parser(description):
    p = argparse.ArgumentParser(description=description)
    add_transport_args(p)
    return p


def camera_for(args):
    """Pick the transport named by --transport (auto: Wi-Fi when an IP is known, else USB svc)."""
    transport = getattr(args, "transport", "auto")
    if transport == "auto":
        transport = "wifi" if (getattr(args, "ip", "") or os.environ.get("CAM_IP")) else "svc"
    if transport == "wifi":
        ip = getattr(args, "ip", "") or os.environ.get("CAM_IP", "")
        if not ip:
            raise ValueError("Wi-Fi transport needs --ip or CAM_IP; no files were written")
        return WiFiCamera(args, ip)
    if transport == "svc":
        return SvcCamera(args)
    return JiritsuCamera(args)


class CameraError(RuntimeError):
    """The camera rejected or failed a command and reported its status."""


class UnknownResult(RuntimeError):
    """The command may have run, but a definitive response was unavailable."""


@contextmanager
def maintenance_lock(camera):
    camera.shell(f"busybox mkdir {LOCK}")
    try:
        yield
    except UnknownResult:
        # Hold the lock until the owner has checked the uncertain write.
        raise
    except BaseException as exc:
        # Covers Ctrl+C too: the installer has already rolled back by now, so
        # the lock must not be left behind to block the next run.
        try:
            camera.shell(f"busybox rmdir {LOCK}")
        except (CameraError, UnknownResult) as unlock_exc:
            print(f"Warning: failed to release {LOCK} after error ({exc}): {unlock_exc}", file=sys.stderr)
        raise
    else:
        camera.shell(f"busybox rmdir {LOCK}")


def list_dir(camera, path):
    """Entries of a device directory, or None when it does not exist."""
    listing = camera.shell(
        f"if [ -d {quote(path)} ]; then busybox ls -1A {quote(path)}; else echo __absent__; fi"
    )
    if listing.strip() == "__absent__":
        return None
    return [line.strip() for line in listing.splitlines() if line.strip()]


def device_entries(camera):
    return list_dir(camera, DEVICE_DIR)


def within_device(path):
    """True when a recorded path stays inside /setting/zvc (no ``..`` escapes)."""
    return posixpath.normpath(path).startswith(DEVICE_DIR + "/")


def read_manifest(camera):
    """The recorded install manifest, or None when absent or unreadable."""
    try:
        checksum = camera.digest(MANIFEST)
    except CameraError:
        return None
    if checksum is None:
        return None
    try:
        manifest = json.loads(camera.read(MANIFEST, checksum).decode("utf-8"))
    except (CameraError, ValueError):
        return None
    return manifest if isinstance(manifest, dict) else None


def write_manifest(camera, digests):
    """Atomically publish the list of files this install left on the camera."""
    manifest = {
        "schema": MANIFEST_SCHEMA,
        "created": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "device_dir": DEVICE_DIR,
        "files": {path: {"md5": digest} for path, digest in sorted(digests.items())},
        "preload": {"path": PRELOAD, "line": PRELOAD_LINE.decode("ascii")},
    }
    raw = (json.dumps(manifest, indent=2) + "\n").encode("utf-8")
    stage = f"{DEVICE_DIR}/.install-{token_hex(4)}.json"
    camera.write_stage(raw, stage)
    expected = md5(raw)
    # chmod + mv + readback + sync in one terminal round trip.
    output = camera.shell(
        f"busybox chmod 644 {quote(stage)}; busybox mv {quote(stage)} {quote(MANIFEST)}; "
        f"busybox md5sum {quote(MANIFEST)}; sync"
    )
    if not any(line.split()[:1] == [expected] for line in output.splitlines()):
        raise CameraError(f"readback mismatch: {MANIFEST}")
    return manifest


def preload_has_line(camera):
    checksum = camera.digest(PRELOAD)
    if checksum is None:
        return False
    return any(line.strip() == PRELOAD_LINE for line in camera.read(PRELOAD, checksum).splitlines())


def remove_preload_entry(camera, backup=None):
    """Drop just our line from /etc/ld.so.preload; True when the file changed."""
    checksum = camera.digest(PRELOAD)
    if checksum is None:
        return False
    raw = camera.read(PRELOAD, checksum)
    kept = b"".join(line for line in raw.splitlines(keepends=True) if line.strip() != PRELOAD_LINE)
    if kept == raw:
        return False
    if backup:
        camera.copy_verified(PRELOAD, backup, checksum)
        print(f"Preload backup: {backup}", flush=True)
    stage = f"/etc/.zvc-{token_hex(4)}"
    camera.write_stage(kept, stage)
    camera.shell(f"busybox chmod 644 {quote(stage)}")
    camera.verify(PRELOAD, checksum)
    camera.promote(stage, PRELOAD, md5(kept))
    camera.shell("sync")
    return True


def remove_tree(camera, path):
    camera.shell(f"busybox rm -rf {quote(path)}")
    if camera.shell(f"if [ -e {quote(path)} ]; then echo present; else echo absent; fi") != "absent":
        raise CameraError(f"failed to remove {path}")


def remove_paths(camera, paths):
    """Delete several paths in one round trip, then confirm they are gone."""
    if not paths:
        return
    camera.shell("busybox rm -rf " + " ".join(quote(path) for path in paths))
    check = "; ".join(
        f'if [ -e {quote(path)} ]; then echo "present {path}"; fi' for path in paths
    )
    output = camera.shell(check)
    if output.strip():
        raise CameraError(f"failed to remove {output.splitlines()[0].split(' ', 1)[-1]}")


def prune_after_install(camera):
    """Delete legacy release dirs and leftovers once the new install is verified.

    Only called after promotion, so a failed install never loses the previous
    files. User state (legacy zvc.cfg, a7c.disable, install.json, the look
    bundle, boot guard and legacy STATE names under /setting/zvc) and the
    live flat files survive;
    the legacy releases/ tree, backup/staging leftovers, temp files and the
    boot fuse are removed.
    """
    keep = {posixpath.basename(p) for p in (CONFIG, DISABLED, MANIFEST, LOCK, GUARD, GUARD_TMP)}
    keep |= set(FILES) | set(STATE)
    stale = [
        f"{DEVICE_DIR}/{entry}"
        for entry in device_entries(camera) or ()
        if entry not in keep
    ]
    if stale:
        remove_paths(camera, stale)
        camera.shell("sync")
    return stale


def remove_leftovers(camera):
    """Delete backup/staging leftovers from earlier runs; returns removed paths."""
    paths = [
        f"{DEVICE_DIR}/{entry}"
        for entry in device_entries(camera) or ()
        if entry.startswith(("backup-", "stage-", ".install-", "preload-"))
    ]
    remove_paths(camera, paths)
    if paths:
        camera.shell("sync")
    return paths


def installed_matches(camera, payloads, replace_bundle=False, skip_preload=False,
                      snapshot=None, entries=None):
    """True when the manifest and the device already describe this install."""
    paths = {name: device_path(name) for name in FILES}
    if snapshot is None:
        snapshot = camera.pull_files([MANIFEST, PRELOAD, *paths.values()])
    raw = snapshot.get(MANIFEST)
    if raw is None:
        return False
    try:
        manifest = json.loads(raw.decode("utf-8"))
    except ValueError:
        return False
    if not isinstance(manifest, dict) or manifest.get("schema") != MANIFEST_SCHEMA:
        return False
    if manifest.get("device_dir") != DEVICE_DIR:
        return False
    files = manifest.get("files")
    if not isinstance(files, dict) or set(files) != set(paths.values()):
        return False
    if entries is None:
        entries = device_entries(camera)
    if entries is None:
        return False
    allowed = set(FILES) | set(STATE) | set(STATE_TMP) | {
        posixpath.basename(p) for p in (CONFIG, DISABLED, MANIFEST, LOCK, GUARD, GUARD_TMP)}
    if any(e not in allowed and not e.startswith(("backup-", "stage-", ".install-", "preload-"))
           for e in entries):
        return False
    preload = snapshot.get(PRELOAD) or b""
    if not skip_preload and PRELOAD_LINE not in {line.strip() for line in preload.splitlines()}:
        return False
    for name, path in paths.items():
        recorded = files.get(path)
        recorded = recorded.get("md5") if isinstance(recorded, dict) else None
        data = snapshot.get(path)
        if data is None or md5(data) != recorded:
            return False
        if name != BUNDLE or replace_bundle:
            if md5(data) != md5(payloads[name]):
                return False
    return True


def cleanup(camera, dry_run=False):
    """Remove every file this installer may have left behind.

    The manifest is used as a checklist; missing or damaged manifests fall back
    to deleting every entry under /setting/zvc and /setting/a7c. Paths recorded
    outside the device directory are ignored.
    """
    entries = device_entries(camera)
    manifest = read_manifest(camera) if entries is not None else None
    removed = []
    for entry in entries or ():
        path = f"{DEVICE_DIR}/{entry}"
        if not dry_run:
            print(f"Removing {path}", flush=True)
            remove_tree(camera, path)
        removed.append(path)
    lut_entries = list_dir(camera, LUT_DATA_DIR)
    for entry in lut_entries or ():
        path = f"{LUT_DATA_DIR}/{entry}"
        if not dry_run:
            print(f"Removing {path}", flush=True)
            remove_tree(camera, path)
        removed.append(path)
    recorded = manifest.get("files") if isinstance(manifest, dict) else None
    if isinstance(recorded, dict):
        for path in recorded:
            if not isinstance(path, str) or not within_device(path):
                continue
            path = posixpath.normpath(path)
            if path == DEVICE_DIR:
                continue
            if any(path == seen or path.startswith(seen + "/") for seen in removed):
                continue
            state = camera.shell(f"if [ -e {quote(path)} ]; then echo present; else echo absent; fi")
            if state != "present":
                continue
            if not dry_run:
                print(f"Removing {path}", flush=True)
                remove_tree(camera, path)
            removed.append(path)
    if not dry_run:
        print(f"Removing zvc line from {PRELOAD} (if present)", flush=True)
        preload = remove_preload_entry(camera)
    else:
        preload = preload_has_line(camera)
    if entries is not None and not dry_run:
        remove_tree(camera, DEVICE_DIR)
    if lut_entries is not None and not dry_run:
        remove_tree(camera, LUT_DATA_DIR)
    for path in RUNTIME_RESIDUE:
        if camera.digest(path) is None:
            continue
        if not dry_run:
            camera.remove(path)
        removed.append(path)
    if not dry_run:
        camera.shell("sync")
    return {"manifest": manifest, "removed": removed, "preload": preload, "dry_run": dry_run}


class Camera:
    def __init__(self, args):
        self.args = args

    def check(self):
        expect = getattr(self.args, "expect_version", None)
        if expect:
            first = self.shell("cat /version.txt")
            second = self.shell("cat /version.txt")
            if first != second or expect not in first:
                raise CameraError("unexpected camera version; no files were written")
        if self.shell("if [ -d /setting ] && [ -w /setting ]; then echo yes; else echo no; fi") != "yes":
            raise CameraError("a writable /setting directory is required")

    def shell(self, command):
        raise NotImplementedError

    def cat(self, path):
        """Read a text file. JIRITSU overrides this with a direct file read."""
        return self.shell(f"cat {quote(path)}")

    @staticmethod
    def _reply(command, output):
        text = output.decode("utf-8", "replace")
        marker = text.rfind("[exit=")
        match = re.search(r"\[exit=(\d+)\]", text[marker:]) if marker >= 0 else None
        if match is None:
            raise UnknownResult(f"malformed reply for {command.split()[0]}")
        lines = [line for line in text[:marker].splitlines() if not LOADER_NOISE.match(line)]
        body = "\n".join(lines).strip()
        status = int(match.group(1))
        if status:
            raise CameraError(f"{command.split()[0]} failed: {body}")
        return body

    def digest(self, path):
        p = quote(path)
        result = self.shell(
            f'(set -- {p}; if [ -L "$1" ]; then echo invalid; elif [ -f "$1" ]; then busybox md5sum "$1"; '
            'elif [ -e "$1" ]; then echo invalid; else echo absent; fi)'
        )
        if result == "absent":
            return None
        checksum = result.split()[0] if result else ""
        if not re.fullmatch(r"[0-9a-f]{32}", checksum):
            raise CameraError(f"cannot verify a regular file: {path} (device said: {result!r})")
        return checksum

    def verify(self, path, checksum):
        if self.digest(path) != checksum:
            raise CameraError(f"readback mismatch: {path}")

    def digests(self, paths):
        """{path: md5 or None} for several paths; transports may batch the round trips."""
        return {path: self.digest(path) for path in paths}

    def read(self, path, checksum):
        data = base64.b64decode("".join(self.shell(f"busybox base64 {quote(path)}").split()), validate=True)
        if md5(data) != checksum:
            raise CameraError(f"readback mismatch: {path}")
        return data

    def pull_files(self, paths):
        """{path: bytes or None} for several paths; transports may batch the reads."""
        checksums = self.digests(list(paths))
        result = {}
        for path in paths:
            checksum = checksums.get(path)
            result[path] = self.read(path, checksum) if checksum is not None else None
        return result

    def write_stage(self, data, path, label=None):
        temporary = path + ".b64"
        encoded = base64.b64encode(gzip.compress(data, mtime=0)).decode("ascii")
        self.shell(f": > {quote(temporary)}")
        for start in range(0, len(encoded), 120):
            self.shell(f"printf %s {quote(encoded[start:start + 120])} >> {quote(temporary)}")
        self.shell(f"busybox base64 -d {quote(temporary)} > {quote(path + '.gz')}")
        self.shell(f"busybox gunzip -c {quote(path + '.gz')} > {quote(path)}")
        self.verify(path, md5(data))
        self.shell(f"busybox rm -f {quote(temporary)} {quote(path + '.gz')}")

    def write_stages(self, items):
        """Write several (path, data, label, mode) staging files.

        Transports that can upload in bulk override this; the base version writes
        them one by one and applies the requested mode.
        """
        for path, data, label, mode in items:
            self.write_stage(data, path, label=label)
            self.shell(f"busybox chmod {mode} {quote(path)}")

    def copy_verified(self, source, destination, checksum):
        self.shell(f"busybox cp -p {quote(source)} {quote(destination)}")
        self.verify(destination, checksum)

    def promote(self, source, destination, checksum):
        self.shell(f"busybox mv {quote(source)} {quote(destination)}")
        self.verify(destination, checksum)

    def promote_many(self, items):
        """Rename several staged files into place; items are (source, destination, md5)."""
        for source, destination, checksum in items:
            self.promote(source, destination, checksum)

    def remove(self, path):
        self.shell(f"busybox rm -f {quote(path)}")
        self.verify(path, None)


class JiritsuCamera(Camera):
    """Transport across the A7C JIRITSU file mailbox (CMD.new -> OUT)."""

    def __init__(self, args):
        super().__init__(args)
        self.client = None

    def _connect(self):
        if self.client is not None:
            return self.client
        root = Path(getattr(self.args, "jiritsu_root", ROOT.parent))
        sys.path.insert(0, str(root))
        try:
            from a7c_jiritsu import usb, JiritsuClient
        except ImportError as exc:
            raise CameraError(f"cannot import a7c_jiritsu from {root}: {exc}") from exc
        try:
            self.client = JiritsuClient(usb.connect())
        except Exception as exc:
            raise UnknownResult(f"camera connection failed: {exc}") from exc
        return self.client

    def shell(self, command):
        if not command.isascii() or len(command) > 200:
            raise ValueError("command exceeds the ASCII command limit")
        client = self._connect()
        try:
            try:
                client.delete_path(OUT_PATH)
            except Exception:
                pass  # A missing OUT mail file is expected on the first run.
            client.write(CMD_PATH, command.encode() + b"\n")
            deadline = time.monotonic() + SHELL_TIMEOUT
            while time.monotonic() < deadline:
                time.sleep(POLL_INTERVAL)
                _, out = client.filectl(2, OUT_PATH)
                if out and b"[exit=" in out:
                    return self._reply(command, out)
            raise UnknownResult(f"timed out waiting for {command.split()[0]}")
        except (CameraError, UnknownResult):
            raise
        except Exception as exc:
            raise UnknownResult(f"no structured reply for {command.split()[0]}") from exc

    def cat(self, path):
        """Direct FileControl read: works without the mailbox agent, unlike shell()."""
        try:
            _, out = self._connect().filectl(2, path)
        except Exception as exc:
            raise UnknownResult(f"cannot read {path}: {exc}") from exc
        return bytes(out or b"").decode("utf-8", "replace").strip()


class WiFiCamera(Camera):
    """Transport across the A7C Wi-Fi agent (TCP 7777 RUN/PUSH protocol).

    RUN does not report an exit status, so each command is followed by an
    ``echo "[exit=$?]"`` marker inside the same ``sh -c`` invocation.
    """

    STAGE_DIR = "/tmp"

    def __init__(self, args, ip):
        super().__init__(args)
        self.ip = ip
        self.port = int(getattr(args, "port", 7777))
        self.timeout = float(getattr(args, "timeout", 60.0))
        self.sock = None

    def _connect(self):
        if self.sock is None:
            try:
                self.sock = socket.create_connection((self.ip, self.port), timeout=self.timeout)
                self.sock.settimeout(self.timeout)
            except OSError as exc:
                raise UnknownResult(f"camera connection failed: {exc}") from exc
        return self.sock

    @staticmethod
    def _read_line(sock):
        data = b""
        while not data.endswith(b"\n"):
            chunk = sock.recv(1)
            if not chunk:
                raise EOFError("camera closed the connection")
            data += chunk
        return data.decode("ascii", "replace").strip()

    @staticmethod
    def _read_exact(sock, size):
        data = b""
        while len(data) < size:
            chunk = sock.recv(size - len(data))
            if not chunk:
                raise EOFError("camera closed the connection")
            data += chunk
        return data

    def shell(self, command):
        if not command.isascii():
            raise ValueError("command must be ASCII")
        sock = self._connect()
        payload = f'{command}; echo "[exit=$?]"'.encode("ascii")
        try:
            sock.sendall(b"RUN %d\n" % len(payload) + payload)
            header = self._read_line(sock)
            if not header.startswith("OUT "):
                raise CameraError(f"{command.split()[0]} rejected: {header}")
            output = self._read_exact(sock, int(header[4:]))
        except (CameraError, UnknownResult):
            raise
        except (OSError, EOFError, ValueError) as exc:
            raise UnknownResult(f"no structured reply for {command.split()[0]}") from exc
        return self._reply(command, output)

    def write_stage(self, data, path, label=None):
        temporary = f"{self.STAGE_DIR}/.zvc-stage-{token_hex(4)}"
        self._push(temporary, data)
        try:
            self.verify(temporary, md5(data))
            self.shell(f"busybox cp {quote(temporary)} {quote(path)}")
            self.verify(path, md5(data))
        finally:
            try:
                self.shell(f"busybox rm -f {quote(temporary)}")
            except (CameraError, UnknownResult) as exc:
                print(f"Warning: failed to remove {temporary}: {exc}", file=sys.stderr)

    def _push(self, remote, data):
        sock = self._connect()
        blob = remote.encode("ascii") + b"\0" + data
        try:
            sock.sendall(b"PUSH %d\n" % len(blob) + blob)
            reply = self._read_line(sock)
        except (OSError, EOFError) as exc:
            raise UnknownResult(f"push {remote} failed: {exc}") from exc
        if not reply.startswith("OK"):
            raise CameraError(f"push {remote} failed: {reply}")


class SvcShell:
    """USB service-mode terminal shell (pmca_control.py exec).

    The terminal is a raw root shell with no pty: output is echoed with the
    prompt and pmca_control decorations, so `_clean` strips both. The default
    upload path is gzip+base64 chunks written with printf; ``push_batch`` is the
    faster FileControl path used when the whole stage fits in one session.
    """

    # 每次 exec 都是一次 MSC→服务态→认证→终端→StopSenser 往返（实测 ~10 s）。
    # 实测设备终端单行输入上限约 1024 字节（超出会被截断且不报错），
    # 因此单行只能放 ~900 个 base64 字符；多行一次性写入同样会被截断。
    CHUNK = 864         # base64 chars per printf，单行总量必须 < 1024
    BATCH = 1           # 每次 exec 只发一条 printf
    DECORATION = re.compile(r"^\[(switch|auth|term|mode)\].*$", re.MULTILINE)
    PROMPT = re.compile(r"(?:^|\n)[^\n]*# ?")
    # pmca_control 在终端前后会打印 USB 枚举等噪声（如 "Using drivers ..."），
    # 用标记把命令的真实输出夹出来，避免噪声混进版本号、yes/no 判断。
    MARK_BEGIN = "__ZVC_BEGIN__"
    MARK_END = "__ZVC_END__"
    # 设备终端单行输入上限实测约 1024 字节，超出会被静默截断（命令不执行也不报错）。
    LINE_LIMIT = 1000
    # 每次命令都是独立的 MSC→服务态→认证会话；上一会话刚 StopSenser 时相机
    # 可能还在重枚举，pmca_control 会报这三类错误。等几秒重试即可恢复。
    ENUM_WINDOW = re.compile(r"既没有服务态设备|重置后设备丢失|相机没有切到服务态")
    ATTEMPTS = 3
    RETRY_DELAY = 5.0

    def _pmca(self, argv, label, timeout=None):
        """Run pmca_control.py, retrying only while the camera re-enumerates."""
        for attempt in range(1, self.ATTEMPTS + 1):
            try:
                result = subprocess.run(
                    argv, cwd=str(self.script.parent), capture_output=True,
                    timeout=timeout or self.exec_timeout,
                )
            except (OSError, subprocess.SubprocessError) as exc:
                raise CameraError(f"{label}: {exc}") from exc
            stdout, stderr = self._decode(result.stdout), self._decode(result.stderr)
            if result.returncode == 0:
                return stdout, stderr
            tail = (stderr or stdout).strip().splitlines()[-1:] or ["unknown error"]
            if attempt < self.ATTEMPTS and self.ENUM_WINDOW.search(stdout + stderr):
                log(f"[retry {attempt}/{self.ATTEMPTS - 1}] USB 枚举窗口：{tail[0]}；"
                    f"{self.RETRY_DELAY:g} s 后重试")
                time.sleep(self.RETRY_DELAY)
                continue
            raise CameraError(f"{label}: {tail[0]}")

    def __init__(self, script=None, python=None, idle=2.0, exec_timeout=240):
        self.script = Path(script or ROOT.parent / "Sony-PMCA-RE-master" / "pmca_control.py")
        venv = self.script.parent / "venv" / "Scripts" / ("python.exe" if os.name == "nt" else "python")
        self.python = Path(python) if python else (venv if venv.is_file() else Path(sys.executable))
        self.idle = idle
        self.exec_timeout = exec_timeout

    def close(self):
        pass

    def _exec(self, command, idle=None):
        wrapped = f"echo {self.MARK_BEGIN}; {command}; echo {self.MARK_END}"
        if len(wrapped) >= self.LINE_LIMIT:
            raise CameraError(
                f"service shell command is {len(wrapped)} bytes; "
                f"the device truncates lines over ~{self.LINE_LIMIT}, shorten it"
            )
        argv = [str(self.python), str(self.script), "exec", wrapped, "--idle", f"{idle or self.idle:g}"]
        started = time.monotonic()
        try:
            stdout, _ = self._pmca(argv, f"service shell rejected {command.split()[0]}")
        except (CameraError, UnknownResult):
            trace(f"svc FAILED after {time.monotonic() - started:5.1f}s: {command[:200]}")
            raise
        trace(f"svc {time.monotonic() - started:5.1f}s: {command[:120]}")
        text = self.DECORATION.sub("", stdout).replace("\r", "")
        return self._clean(self._between(text), wrapped)

    @classmethod
    def _between(cls, text):
        """取最后一个 BEGIN 标记之后、END 标记之前的内容，丢掉 pmca 噪声与终端提示。"""
        start = text.rfind(cls.MARK_BEGIN)
        if start < 0:
            return text
        tail = text[start + len(cls.MARK_BEGIN):]
        if not tail.startswith("\n"):
            return ""  # 命中的是命令回显，说明命令没有真正执行
        end = tail.find(cls.MARK_END)
        return tail[1:] if end < 0 else tail[1:end]

    @staticmethod
    def _decode(data):
        if isinstance(data, str):
            return data
        try:
            return data.decode("utf-8")
        except UnicodeDecodeError:
            return data.decode("gbk", "replace")

    def _clean(self, text, command):
        text = self.DECORATION.sub("", text)
        text = text.replace("\r", "")
        text = self.PROMPT.sub("", text)
        echo = command.strip()
        kept, seen = [], False
        for line in text.splitlines():
            if not seen and line.strip() == echo:
                seen = True  # the tty echoes the command; drop that one line
                continue
            # /etc/ld.so.preload 里残留的失效行会让每个子进程打印一条 ld.so 错误，
            # 例如 busybox md5sum 之前；不过滤会污染 digest/base64 的输出。
            if LOADER_NOISE.match(line.strip()):
                continue
            if line.strip():
                kept.append(line)
        return "\n".join(kept)

    def run(self, command):
        return self._exec(command).encode("utf-8")

    def push(self, remote, data, label=None):
        blob = base64.b64encode(gzip.compress(data, mtime=0)).decode("ascii")
        temporary, compressed = remote + ".b64", remote + ".gz"
        quoted = shlex.quote
        total = len(blob)
        started = time.monotonic()
        first = True
        for start in range(0, total, self.CHUNK * self.BATCH):
            parts = []
            for i in range(start, min(start + self.CHUNK * self.BATCH, total), self.CHUNK):
                redirect = ">" if first else ">>"  # 第一片顺带清空旧临时文件
                first = False
                parts.append(f"printf %s {quoted(blob[i:i + self.CHUNK])} {redirect} {quoted(temporary)}")
            self._exec("; ".join(parts), idle=1.0)
            _progress(label or Path(remote).name,
                      min(start + self.CHUNK * self.BATCH, total), total, started)
        if total:
            print(flush=True)
        # 解码、解压、清理合并成一条命令，少一次 service mode 往返。
        self._exec(
            f"busybox base64 -d {quoted(temporary)} > {quoted(compressed)}; "
            f"busybox gunzip -c {quoted(compressed)} > {quoted(remote)}; "
            f"busybox rm -f {quoted(temporary)} {quoted(compressed)}"
        )

    def run_lines(self, commands, budget=800):
        """Run several shell statements in as few terminal round trips as possible."""
        pending = ""
        for command in commands:
            candidate = f"{pending}; {command}" if pending else command
            if len(candidate) > budget:
                self._exec(pending)
                pending = command
            else:
                pending = candidate
        if pending:
            self._exec(pending)

    def md5sums(self, paths):
        """{path: md5} for the paths busybox md5sum can read, in one round trip."""
        output = self._exec("busybox md5sum " + " ".join(quote(path) for path in paths))
        result = {}
        for line in output.splitlines():
            fields = line.split()
            if len(fields) == 2 and re.fullmatch(r"[0-9a-f]{32}", fields[0]):
                result[fields[1]] = fields[0]
        return result

    def push_batch(self, pairs, labels=None, timeout=None):
        """Write (local, remote) files over one FileControl session.

        FileControl WRITE only accepts /tmp paths, so the caller still has to
        copy each file into /setting or /etc. Stopping the senser inside the
        write session drops the camera off USB until it is replugged, hence
        ``--no-stop`` plus a separate ``stop`` process.
        """
        argv = [str(self.python), str(self.script), "push", "--no-stop", *pairs]
        stdout, _ = self._pmca(argv, "service push rejected", timeout=timeout)
        total = len(pairs) // 2
        done = 0
        for line in stdout.splitlines():
            match = re.match(r"\[push\] .* -> .* \((\d+) B, [\d.]+s\)$", line)
            if not match:
                continue
            label = labels[done] if labels and done < len(labels) else line
            done += 1
            bar = "#" * (20 * done // total) if total else ""
            print(f"  [{bar:<20}] {done}/{total} {label} ({int(match.group(1))} B)", flush=True)
        self.stop()

    def pull_batch(self, pairs, timeout=None):
        """Read (remote, local) files over one FileControl session.

        Missing or unreadable files are reported as MISSING by pmca_control and
        left out of the local staging directory.
        """
        argv = [str(self.python), str(self.script), "pull", "--no-stop", *pairs]
        stdout, _ = self._pmca(argv, "service pull rejected", timeout=timeout)
        total = len(pairs) // 2
        done = missing = 0
        for line in stdout.splitlines():
            if line.startswith("[pull] MISSING "):
                missing += 1
            elif line.startswith("[pull] ") and " -> " in line:
                done += 1
        extra = f"，{missing} 个不存在或不可读" if missing else ""
        print(f"  已读取 {done}/{total} 个文件{extra}", flush=True)
        self.stop()

    def stop(self):
        """Return the camera to mass storage mode from a fresh process."""
        argv = [str(self.python), str(self.script), "stop"]
        try:
            result = subprocess.run(
                argv, cwd=str(self.script.parent), capture_output=True, timeout=self.exec_timeout,
            )
        except (OSError, subprocess.SubprocessError) as exc:
            print(f"[!] 相机未回到相册模式（{exc}）", file=sys.stderr)
            return
        if result.returncode != 0:
            text = (self._decode(result.stderr) or self._decode(result.stdout)).strip()
            tail = text.splitlines()[-1:] or ["unknown error"]
            print(f"[!] 相机未回到相册模式（{tail[0]}）", file=sys.stderr)


class SvcCamera(Camera):
    """Transport across the USB service-mode terminal (pmca_control.py exec)."""

    def __init__(self, args):
        super().__init__(args)
        self.terminal = SvcShell(script=getattr(args, "pmca_script", None))

    def shell(self, command):
        if not command.isascii():
            raise ValueError("command must be ASCII")
        return self.terminal._exec(command)

    def write_stage(self, data, path, label=None):
        """One gzip+base64 push instead of 120-byte printf chunks over the terminal."""
        self.terminal.push(path, data, label=label)
        self.verify(path, md5(data))

    def digests(self, paths):
        """All digest() checks in as few terminal round trips as the line limit allows."""
        result = {}
        batch, size = [], 0
        for path in paths:
            piece = len(quote(path)) + 1
            if batch and size + piece > 700:
                result.update(self._digests(batch))
                batch, size = [], 0
            batch.append(path)
            size += piece
        if batch:
            result.update(self._digests(batch))
        return result

    def _digests(self, paths):
        loop = " ".join(quote(path) for path in paths)
        output = self.terminal._exec(
            f'for p in {loop}; do if [ -L "$p" ]; then echo "invalid $p"; '
            'elif [ -f "$p" ]; then busybox md5sum "$p"; '
            'elif [ -e "$p" ]; then echo "invalid $p"; else echo "absent $p"; fi; done'
        )
        result = {}
        for line in output.splitlines():
            line = line.strip()
            if line.startswith("absent "):
                result[line[7:]] = None
            elif line.startswith("invalid "):
                raise CameraError(f"cannot verify a regular file: {line[8:]}")
            else:
                fields = line.split()
                if len(fields) == 2 and re.fullmatch(r"[0-9a-f]{32}", fields[0]):
                    result[fields[1]] = fields[0]
        return result

    def pull_files(self, paths):
        """Read several device files over one FileControl session."""
        if not paths:
            return {}
        tx = token_hex(4)
        host = ROOT / "tmp" / f"pull-{tx}"
        host.mkdir(parents=True, exist_ok=True)
        local_for = {}
        pairs = []
        try:
            for index, path in enumerate(paths):
                local = host / str(index)
                local_for[path] = local
                pairs.extend((path, str(local)))
            print(f"读取相机现有文件（一次 FileControl 会话，{len(paths)} 个）...", flush=True)
            started = time.monotonic()
            self.terminal.pull_batch(pairs)
            trace(f"FileControl 拉取 {len(paths)} 个文件 {time.monotonic() - started:5.1f}s")
            return {
                path: local_for[path].read_bytes() if local_for[path].is_file() else None
                for path in paths
            }
        finally:
            shutil.rmtree(host, ignore_errors=True)

    def promote_many(self, items):
        """Rename every staged file in one round trip, then verify them in one more."""
        if not items:
            return
        started = time.monotonic()
        self.terminal.run_lines(
            [f"busybox mv {quote(source)} {quote(destination)}" for source, destination, _ in items]
        )
        trace(f"落位 {len(items)} 个文件 {time.monotonic() - started:5.1f}s")
        actual = self.digests([destination for _, destination, _ in items])
        for _, destination, checksum in items:
            if actual.get(destination) != checksum:
                raise CameraError(f"readback mismatch: {destination}")

    def write_stages(self, items):
        """Upload all staging files in one FileControl session, then copy them in.

        Falls back to the gzip+base64 terminal upload when the fast path fails,
        so the slow channel stays available as the error path.
        """
        if not items:
            return
        try:
            self._write_stages_fast(items)
        except (CameraError, UnknownResult) as exc:
            log(f"[!] 批量上传失败（{exc}），改用 base64 终端分片上传。", error=True)
            super().write_stages(items)

    def _write_stages_fast(self, items):
        """FileControl writes land in /tmp only; one terminal round trip copies them on."""
        tx = token_hex(4)
        remote = [f"/tmp/zvc-{tx}-{index}" for index in range(len(items))]
        host = ROOT / "tmp" / f"svc-{tx}"
        host.mkdir(parents=True, exist_ok=True)
        pairs = []
        try:
            for index, (_, data, _, _) in enumerate(items):
                local = host / str(index)
                local.write_bytes(data)
                pairs.extend((str(local), remote[index]))
            print(f"批量上传 {len(items)} 个文件（一次 FileControl 会话，先切服务态并认证）",
                  flush=True)
            started = time.monotonic()
            self.terminal.push_batch(pairs, labels=[label for _, _, label, _ in items])
            trace(f"FileControl 上传 {len(items)} 个文件 {time.monotonic() - started:5.1f}s")
            commands = [
                f"busybox cp {quote(source)} {quote(dest)}; busybox chmod {mode} {quote(dest)}"
                for (dest, _, _, mode), source in zip(items, remote)
            ]
            commands.append("busybox rm -f " + " ".join(quote(path) for path in remote))
            self.terminal.run_lines(commands)
            actual = self.terminal.md5sums([dest for dest, _, _, _ in items])
            for dest, data, _, _ in items:
                if actual.get(dest) != md5(data):
                    raise CameraError(f"readback mismatch after fast upload: {dest}")
        except (CameraError, UnknownResult):
            # The slow fallback rewrites everything; drop the /tmp copies first.
            try:
                self.terminal.run_lines(
                    ["busybox rm -f " + " ".join(quote(path) for path in remote)]
                )
            except (CameraError, UnknownResult):
                pass
            raise
        finally:
            shutil.rmtree(host, ignore_errors=True)
