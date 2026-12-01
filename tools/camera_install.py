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
import socket
import sys
import time
from secrets import token_hex

ROOT = Path(__file__).resolve().parent.parent
DEVICE_DIR = "/setting/zvc"
PRELOAD = "/etc/ld.so.preload"
LOCK = f"{DEVICE_DIR}/.maintenance-lock"
PRELOAD_LINE = b"/setting/zvc/libzvc_preload.so"
DISABLED = f"{DEVICE_DIR}/a7c.disable"
BUNDLE = "a7c_looks.bin"
# Release payloads, in the same order as PAYLOADS in src/zvc_boot/build_boot.py.
# boot hashes their concatenation to pick ZVC_RELEASE_DIR.
COMPANIONS = ("zvc_fl4.ko", "style_menu.bin", "lut_view.bin")
FLAT = (BUNDLE, "zvc_boot.elf", "libzvc_preload.so")
FILES = (*COMPANIONS, *FLAT)
RELEASES = f"{DEVICE_DIR}/releases"
CONFIG = f"{DEVICE_DIR}/zvc.cfg"
MANIFEST = f"{DEVICE_DIR}/install.json"
MANIFEST_SCHEMA = "zvc-install/1"
GUARD = f"{DEVICE_DIR}/a7c_boot.guard"
GUARD_TMP = f"{DEVICE_DIR}/a7c_boot.guard.new"
CMD_PATH = "/tmp/jiritsu/CMD.new"
OUT_PATH = "/tmp/jiritsu/OUT"
POLL_INTERVAL = 0.5
SHELL_TIMEOUT = 120
# Emitted by ld.so on stderr while a preload line points at a removed library.
LOADER_NOISE = re.compile(
    r"^ERROR: ld\.so: object '.*' from /etc/ld\.so\.preload cannot be preloaded: ignored\.$"
)
quote = shlex.quote


def md5(data):
    return hashlib.md5(data).hexdigest()


def release_of(payloads):
    """generation name: the same digest boot bakes into ZVC_RELEASE_DIR."""
    return hashlib.sha256(b"".join(payloads[n] for n in COMPANIONS)).hexdigest()[:24]


def device_path(name, release):
    if name in COMPANIONS:
        return f"{RELEASES}/{release}/{name}"
    return f"{DEVICE_DIR}/{name}"


def read_payloads(directory):
    manifest = json.loads((directory / "manifest.json").read_text(encoding="utf-8"))
    entries = manifest["files"]
    if set(entries) != set(FILES):
        raise ValueError("manifest must contain exactly the release files")
    payloads = {}
    for name in FILES:
        data = (directory / name).read_bytes()
        actual = {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        if entries[name] != actual:
            raise ValueError(f"payload SHA-256 or length mismatch: {name}")
        payloads[name] = data
    if manifest["generation"] != release_of(payloads):
        raise ValueError("manifest generation does not match the payloads")
    return payloads


def parser(description):
    p = argparse.ArgumentParser(description=description)
    p.add_argument(
        "--jiritsu-root", type=Path, default=ROOT.parent,
        help="Directory containing the a7c_jiritsu package (default: project parent)",
    )
    p.add_argument(
        "--expect-version", default=None,
        help="Optional substring that /version.txt must contain",
    )
    p.add_argument(
        "--transport", choices=("auto", "wifi", "jiritsu"), default="auto",
        help="camera channel: wifi = TCP 7777 agent, jiritsu = USB file mailbox, "
             "auto = wifi if an IP is configured else jiritsu",
    )
    p.add_argument("--ip", default="", help="camera IP for Wi-Fi (or environment variable CAM_IP)")
    p.add_argument("--port", type=int, default=7777, help="Wi-Fi agent TCP port (default: 7777)")
    p.add_argument("--timeout", type=float, default=60.0, help="Wi-Fi socket timeout in seconds")
    return p


def camera_for(args):
    """Pick the transport named by --transport (auto: Wi-Fi when an IP is known)."""
    transport = getattr(args, "transport", "auto")
    if transport == "auto":
        transport = "wifi" if (getattr(args, "ip", "") or os.environ.get("CAM_IP")) else "jiritsu"
    if transport == "wifi":
        ip = getattr(args, "ip", "") or os.environ.get("CAM_IP", "")
        if not ip:
            raise ValueError("Wi-Fi transport needs --ip or CAM_IP; no files were written")
        return WiFiCamera(args, ip)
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
    except Exception as exc:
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
        f"if [ -d {quote(path)} ]; then busybox ls -A {quote(path)}; else echo __absent__; fi"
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


def write_manifest(camera, release, digests):
    """Atomically publish the list of files this install left on the camera."""
    manifest = {
        "schema": MANIFEST_SCHEMA,
        "generation": release,
        "created": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
        "device_dir": DEVICE_DIR,
        "release_dir": f"{RELEASES}/{release}",
        "files": {path: {"md5": digest} for path, digest in sorted(digests.items())},
        "preload": {"path": PRELOAD, "line": PRELOAD_LINE.decode("ascii")},
    }
    raw = (json.dumps(manifest, indent=2) + "\n").encode("utf-8")
    stage = f"{DEVICE_DIR}/.install-{token_hex(4)}.json"
    camera.write_stage(raw, stage)
    camera.shell(f"busybox chmod 644 {quote(stage)}")
    camera.promote(stage, MANIFEST, md5(raw))
    camera.shell("sync")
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


def purge_for_install(camera, replace_bundle=False, skip_preload=False):
    """Remove the resident generation before anything new is written.

    User state survives: zvc.cfg, the disable flag, the look bundle (unless
    --replace-bundle) and the maintenance lock. Everything else, including older
    releases, backups, staging leftovers and the boot fuse, is deleted.
    """
    kept = {posixpath.basename(p) for p in (CONFIG, DISABLED, MANIFEST, LOCK)}
    if not replace_bundle:
        kept.add(BUNDLE)
    removed = []
    # Drop the preload line first: once libzvc_preload.so is gone, every shell
    # command prints ld.so errors for the dangling line.
    if not skip_preload and remove_preload_entry(camera):
        removed.append(PRELOAD)
    for entry in device_entries(camera) or ():
        if entry in kept:
            continue
        path = f"{DEVICE_DIR}/{entry}"
        remove_tree(camera, path)
        removed.append(path)
    camera.shell("sync")
    return removed


def installed_matches(camera, payloads, replace_bundle=False, skip_preload=False):
    """True when the manifest and the device already describe exactly this release."""
    manifest = read_manifest(camera)
    release = release_of(payloads)
    if manifest is None or manifest.get("schema") != MANIFEST_SCHEMA:
        return False
    if manifest.get("generation") != release or manifest.get("device_dir") != DEVICE_DIR:
        return False
    if manifest.get("release_dir") != f"{RELEASES}/{release}":
        return False
    paths = {name: device_path(name, release) for name in FILES}
    files = manifest.get("files")
    if not isinstance(files, dict) or set(files) != set(paths.values()):
        return False
    entries = device_entries(camera)
    if entries is None:
        return False
    allowed = set(FLAT) | {posixpath.basename(p) for p in (CONFIG, DISABLED, MANIFEST, LOCK, GUARD, GUARD_TMP)}
    allowed.add(posixpath.basename(RELEASES))
    if any(e not in allowed and not e.startswith(("backup-", "stage-")) for e in entries):
        return False
    if list_dir(camera, RELEASES) != [release]:
        return False
    if not skip_preload and not preload_has_line(camera):
        return False
    for name, path in paths.items():
        recorded = files.get(path)
        recorded = recorded.get("md5") if isinstance(recorded, dict) else None
        try:
            actual = camera.digest(path)
        except CameraError:
            return False
        if actual is None or actual != recorded:
            return False
        if name != BUNDLE or replace_bundle:
            if actual != md5(payloads[name]):
                return False
    return True


def cleanup(camera, dry_run=False):
    """Remove every file this installer may have left behind.

    The manifest is used as a checklist; missing or damaged manifests fall back
    to deleting every entry under /setting/zvc. Paths recorded outside the
    device directory are ignored.
    """
    entries = device_entries(camera)
    manifest = read_manifest(camera) if entries is not None else None
    removed = []
    for entry in entries or ():
        path = f"{DEVICE_DIR}/{entry}"
        if not dry_run:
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
                remove_tree(camera, path)
            removed.append(path)
    preload = preload_has_line(camera) if dry_run else remove_preload_entry(camera)
    if entries is not None and not dry_run:
        remove_tree(camera, DEVICE_DIR)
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
        self.digest(PRELOAD)

    def shell(self, command):
        raise NotImplementedError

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
            raise CameraError(f"cannot verify a regular file: {path}")
        return checksum

    def verify(self, path, checksum):
        if self.digest(path) != checksum:
            raise CameraError(f"readback mismatch: {path}")

    def read(self, path, checksum):
        data = base64.b64decode("".join(self.shell(f"busybox base64 {quote(path)}").split()), validate=True)
        if md5(data) != checksum:
            raise CameraError(f"readback mismatch: {path}")
        return data

    def write_stage(self, data, path):
        temporary = path + ".b64"
        encoded = base64.b64encode(gzip.compress(data, mtime=0)).decode("ascii")
        self.shell(f": > {quote(temporary)}")
        for start in range(0, len(encoded), 120):
            self.shell(f"printf %s {quote(encoded[start:start + 120])} >> {quote(temporary)}")
        self.shell(f"busybox base64 -d {quote(temporary)} > {quote(path + '.gz')}")
        self.shell(f"busybox gunzip -c {quote(path + '.gz')} > {quote(path)}")
        self.verify(path, md5(data))
        self.shell(f"busybox rm -f {quote(temporary)} {quote(path + '.gz')}")

    def copy_verified(self, source, destination, checksum):
        self.shell(f"busybox cp -p {quote(source)} {quote(destination)}")
        self.verify(destination, checksum)

    def promote(self, source, destination, checksum):
        self.shell(f"busybox mv {quote(source)} {quote(destination)}")
        self.verify(destination, checksum)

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

    def write_stage(self, data, path):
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
