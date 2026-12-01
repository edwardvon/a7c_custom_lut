#!/usr/bin/env python3
"""Hot-import a ZVLOOK01 bundle over Wi-Fi or USB (M10 plan A).

Pushes the bundle and the freestanding load_looks loader to /tmp, then the
loader re-validates the bundle and commits it to the resident zvc_fl4 module
through the fd catalog channel (0x7E5C..0x7E5E). Three host channels:

* wifi    TCP 7777 RUN/PUSH agent            (--ip or CAM_IP)
* jiritsu USB JIRITSU CMD.new/OUT mailbox    (structured exit code)
* svc     USB service-mode terminal shell    (pmca_control.py exec)

--transport auto (default) picks Wi-Fi when an IP is known and jiritsu
otherwise. Both USB channels run in service mode; svc is the raw root shell
from Sony-PMCA-RE, jiritsu is the file mailbox with exit-status replies.

Nothing outside /tmp is written (L2/L3 only). The catalog is sealed after the
first commit per boot, so one import per cold boot; an identical bundle is
accepted as a no-op by the loader.
"""
import argparse
import hashlib
import base64
import gzip
import os
import re
import shlex
import socket
import struct
import subprocess
import sys
import zlib
from pathlib import Path
from types import SimpleNamespace

from camera_install import CameraError, JiritsuCamera, UnknownResult

ROOT = Path(__file__).resolve().parent.parent
MAGIC = b"ZVLOOK01"
ENTRY_SIZE = 2156
MAX_LOOKS = 18
REMOTE_BUNDLE = "/tmp/zvc_import.bin"
REMOTE_LOADER = "/tmp/zvc_import_load_looks"


class HotImportError(RuntimeError):
    """A local or device-side import failure with a user-facing message."""


def check_bundle(data):
    """Return (look_count, digest) after validating the ZVLOOK01 envelope."""
    if len(data) < 24:
        raise HotImportError("bundle is shorter than the 24-byte envelope")
    if data[:8] != MAGIC:
        raise HotImportError("bad magic: expected ZVLOOK01")
    version, count, entry_size = struct.unpack_from("<III", data, 8)
    if version != 1:
        raise HotImportError(f"unsupported bundle version {version}")
    if not 1 <= count <= MAX_LOOKS:
        raise HotImportError(f"look count {count} outside 1..{MAX_LOOKS}")
    if entry_size != ENTRY_SIZE:
        raise HotImportError(f"entry size {entry_size} != {ENTRY_SIZE}")
    expected = 20 + count * ENTRY_SIZE + 4
    if len(data) != expected:
        raise HotImportError(f"bundle is {len(data)} bytes, expected {expected}")
    digest, = struct.unpack_from("<I", data, len(data) - 4)
    if zlib.crc32(data[:-4]) & 0xFFFFFFFF != digest:
        raise HotImportError("bundle CRC32 mismatch")
    return count, digest


class WiFiShell:
    """Minimal client for the TCP 7777 RUN/PUSH protocol (same as cam.py)."""

    def __init__(self, host, port, timeout):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.settimeout(timeout)

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def _read_line(self):
        data = b""
        while not data.endswith(b"\n"):
            chunk = self.sock.recv(1)
            if not chunk:
                raise HotImportError("camera closed the connection")
            data += chunk
        return data.decode("ascii", "replace").strip()

    def _read_exact(self, size):
        data = b""
        while len(data) < size:
            chunk = self.sock.recv(size - len(data))
            if not chunk:
                raise HotImportError("camera closed the connection")
            data += chunk
        return data

    def run(self, command):
        payload = command.encode("ascii")
        self.sock.sendall(b"RUN %d\n" % len(payload) + payload)
        header = self._read_line()
        if not header.startswith("OUT "):
            raise HotImportError(f"camera rejected {command.split()[0]}: {header}")
        return self._read_exact(int(header[4:]))

    def push(self, remote, data):
        blob = remote.encode() + b"\0" + data
        self.sock.sendall(b"PUSH %d\n" % len(blob) + blob)
        reply = self._read_line()
        if not reply.startswith("OK"):
            raise HotImportError(f"push {remote} failed: {reply}")


class JiritsuShell:
    """Same command/push surface over the JIRITSU USB file mailbox."""

    def __init__(self, camera=None, jiritsu_root=None):
        if camera is None:
            camera = JiritsuCamera(SimpleNamespace(jiritsu_root=jiritsu_root, expect_version=None))
        self.camera = camera

    def close(self):
        pass

    def run(self, command):
        try:
            return self.camera.shell(command).encode("utf-8")
        except (CameraError, UnknownResult) as exc:
            raise HotImportError(str(exc)) from exc

    def push(self, remote, data):
        try:
            self.camera.write_stage(data, remote)
        except (CameraError, UnknownResult) as exc:
            raise HotImportError(f"push {remote} failed: {exc}") from exc


class SvcShell:
    """Same surface over the USB service-mode terminal (pmca_control.py exec).

    The terminal is a raw root shell with no pty: output is echoed with the
    prompt and pmca_control decorations, so `_clean` strips both. Uploads are
    gzip+base64 chunks written with printf, then decoded on the camera.
    """

    CHUNK = 96          # base64 chars per printf
    BATCH = 4           # printf calls per exec round-trip
    DECORATION = re.compile(r"^\[(switch|auth|term|mode)\].*$", re.MULTILINE)
    PROMPT = re.compile(r"(?:^|\n)[^\n]*# ?")

    def __init__(self, script=None, python=None, idle=2.0, exec_timeout=240):
        self.script = Path(script or ROOT.parent / "Sony-PMCA-RE-master" / "pmca_control.py")
        venv = self.script.parent / "venv" / "Scripts" / ("python.exe" if os.name == "nt" else "python")
        self.python = Path(python) if python else (venv if venv.is_file() else Path(sys.executable))
        self.idle = idle
        self.exec_timeout = exec_timeout

    def close(self):
        pass

    def _exec(self, command, idle=None):
        argv = [str(self.python), str(self.script), "exec", command, "--idle", f"{idle or self.idle:g}"]
        try:
            result = subprocess.run(
                argv, cwd=str(self.script.parent), capture_output=True, timeout=self.exec_timeout,
            )
        except (OSError, subprocess.SubprocessError) as exc:
            raise HotImportError(f"service shell failed: {exc}") from exc
        stdout, stderr = self._decode(result.stdout), self._decode(result.stderr)
        output = self._clean(stdout, command)
        if result.returncode != 0:
            tail = (stderr or stdout).strip().splitlines()[-1:] or ["unknown error"]
            raise HotImportError(f"service shell rejected {command.split()[0]}: {tail[0]}")
        return output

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
            if line.strip():
                kept.append(line)
        return "\n".join(kept)

    def run(self, command):
        return self._exec(command).encode("utf-8")

    def push(self, remote, data):
        blob = base64.b64encode(gzip.compress(data, mtime=0)).decode("ascii")
        temporary, compressed = remote + ".b64", remote + ".gz"
        quoted = shlex.quote
        self._exec(f": > {quoted(temporary)}")
        for start in range(0, len(blob), self.CHUNK * self.BATCH):
            parts = [
                f"printf %s {quoted(blob[i:i + self.CHUNK])} >> {quoted(temporary)}"
                for i in range(start, min(start + self.CHUNK * self.BATCH, len(blob)), self.CHUNK)
            ]
            self._exec("; ".join(parts), idle=1.0)
        self._exec(f"busybox base64 -d {quoted(temporary)} > {quoted(compressed)}")
        self._exec(f"busybox gunzip -c {quoted(compressed)} > {quoted(remote)}")
        self._exec(f"busybox rm -f {quoted(temporary)} {quoted(compressed)}")


def resolve_transport(args):
    if args.transport != "auto":
        return args.transport
    return "wifi" if (args.ip or os.environ.get("CAM_IP")) else "jiritsu"


def build_shell(args):
    transport = resolve_transport(args)
    if transport == "wifi":
        ip = args.ip or os.environ.get("CAM_IP", "")
        if not ip:
            raise HotImportError("Wi-Fi transport needs --ip or CAM_IP")
        return WiFiShell(ip, args.port, args.timeout)
    if transport == "svc":
        return SvcShell(script=args.pmca_script)
    return JiritsuShell(jiritsu_root=args.jiritsu_root)


def remote_digest(shell, paths):
    output = shell.run("busybox md5sum " + " ".join(paths)).decode("ascii", "replace")
    found = {}
    for line in output.splitlines():
        parts = line.split()
        if len(parts) == 2:
            found[parts[1]] = parts[0]
    return found


def run_import(shell, bundle, loader, count, keep=False):
    """Push, verify, commit, and clean up; return the number of committed looks."""
    pushed = False
    try:
        modules = shell.run("cat /proc/modules").decode("ascii", "replace")
        if "zvc_fl4 " not in modules:
            raise HotImportError("zvc_fl4 is not loaded on the camera (cold boot / install first)")

        pushed = True
        shell.push(REMOTE_BUNDLE, bundle)
        shell.push(REMOTE_LOADER, loader)
        expected = {
            REMOTE_BUNDLE: hashlib.md5(bundle).hexdigest(),
            REMOTE_LOADER: hashlib.md5(loader).hexdigest(),
        }
        found = remote_digest(shell, list(expected))
        for path, want in expected.items():
            if found.get(path) != want:
                raise HotImportError(f"{path} readback mismatch ({found.get(path)} != {want})")

        output = shell.run(
            f"chmod 755 {REMOTE_LOADER} && {REMOTE_LOADER} {REMOTE_BUNDLE}; echo rc=$?"
        ).decode("utf-8", "replace").strip()
        print(output)
        if "cold boot required" in output:
            raise HotImportError("catalog is sealed for this boot; reboot and retry")
        # Terminal shells echo the command, so accept only a standalone rc line
        # and the last loaded= token (the echo carries "rc=$?", not a number).
        rc = None
        for line in output.splitlines():
            match = re.fullmatch(r"rc=(\d+)", line.strip())
            if match:
                rc = int(match.group(1))
        if rc is None:
            raise HotImportError("loader gave no exit status")
        if rc != 0:
            raise HotImportError(f"loader exited {rc}")
        loaded = None
        for match in re.finditer(r"loaded=0x([0-9a-fA-F]+)", output):
            loaded = int(match.group(1), 16)
        if loaded is None:
            # The loader exits 0 silently when the catalog digest already matches.
            print("catalog already matches this bundle")
            return None
        if loaded != count:
            raise HotImportError(f"loader staged {loaded}/{count} looks; catalog not committed")
        return loaded
    finally:
        if pushed and not keep:
            try:
                shell.run(f"busybox rm -f {REMOTE_BUNDLE} {REMOTE_LOADER}")
                left = shell.run(
                    f"for f in {REMOTE_BUNDLE} {REMOTE_LOADER}; do [ -e $f ] && echo $f; done; echo done"
                ).decode("ascii", "replace")
                residue = [p for p in (REMOTE_BUNDLE, REMOTE_LOADER) if p in left]
                if residue:
                    print(f"warning: device residue {residue}", file=sys.stderr)
            except (HotImportError, OSError) as exc:
                print(f"warning: cleanup failed ({exc}); remove {REMOTE_BUNDLE} manually", file=sys.stderr)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bundle", type=Path, help="local ZVLOOK01 .bin to import")
    parser.add_argument(
        "--transport", choices=("auto", "wifi", "jiritsu", "svc"), default="auto",
        help=(
            "host channel: wifi = TCP 7777 agent, jiritsu = USB file mailbox, "
            "svc = USB service-mode terminal shell, auto = wifi if an IP is set else jiritsu"
        ),
    )
    parser.add_argument("--ip", default="", help="camera IP for Wi-Fi (or CAM_IP)")
    parser.add_argument("--port", type=int, default=7777)
    parser.add_argument("--timeout", type=float, default=30.0, help="socket timeout in seconds")
    parser.add_argument(
        "--jiritsu-root", type=Path, default=ROOT.parent,
        help="directory containing the a7c_jiritsu package (default: project parent)",
    )
    parser.add_argument(
        "--pmca-script", type=Path, default=ROOT.parent / "Sony-PMCA-RE-master" / "pmca_control.py",
        help="pmca_control.py used by --transport svc (default: project parent)",
    )
    parser.add_argument(
        "--loader", type=Path, default=ROOT / "src" / "fl4_kmod" / "build" / "load_looks.elf",
        help="freestanding loader pushed to the camera",
    )
    parser.add_argument("--keep", action="store_true", help="leave both /tmp files on the camera")
    args = parser.parse_args()

    try:
        bundle = args.bundle.read_bytes()
        loader = args.loader.read_bytes()
        count, digest = check_bundle(bundle)
    except (OSError, HotImportError) as exc:
        parser.error(str(exc))
    print(f"{args.bundle.name}: {len(bundle)} bytes, {count} looks, CRC32 {digest:08x}")

    try:
        shell = build_shell(args)
    except HotImportError as exc:
        parser.error(str(exc))
    try:
        loaded = run_import(shell, bundle, loader, count, args.keep)
        if loaded is not None:
            print(f"imported {loaded} looks into the running module")
    finally:
        shell.close()
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (HotImportError, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        sys.exit(1)
