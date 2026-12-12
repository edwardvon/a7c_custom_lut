#!/usr/bin/env python3
"""Hot-import a ZVLOOK01 bundle over Wi-Fi or USB (M10 plan A).

Pushes the bundle and the freestanding load_looks loader to /tmp, then the
loader re-validates the bundle and commits it to the resident zvc_fl4 module
through the fd catalog channel (0x7E5C..0x7E5E). Three host channels:

* wifi    TCP 7777 RUN/PUSH agent            (--ip or CAM_IP)
* svc     USB service-mode terminal shell    (pmca_control.py exec)
* jiritsu USB JIRITSU CMD.new/OUT mailbox    (structured exit code, local dev only)

--transport auto (default) picks Wi-Fi when an IP is known and the USB
service-mode terminal otherwise.

Nothing outside /tmp is written (L2/L3 only). The catalog is sealed after the
first commit per boot, so one import per cold boot; an identical bundle is
accepted as a no-op by the loader.
"""
import hashlib
import os
import re
import socket
import struct
import sys
import zlib
from pathlib import Path
from types import SimpleNamespace

from camera_install import (
    CameraError, JiritsuCamera, LOADER_NOISE, SvcShell, UnknownResult,
)

ROOT = Path(__file__).resolve().parent.parent
MAGIC = b"ZVLOOK01"
# version -> 条目尺寸：v1 为 2156 B，v2 在尾部追加 24 项 coef24（2204 B）
ENTRY_SIZES = {1: 2156, 2: 2204}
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
    if version not in ENTRY_SIZES:
        raise HotImportError(f"unsupported bundle version {version}")
    if entry_size != ENTRY_SIZES[version]:
        raise HotImportError(
            f"entry size {entry_size} != {ENTRY_SIZES[version]} for version {version}")
    if not 1 <= count <= MAX_LOOKS:
        raise HotImportError(f"look count {count} outside 1..{MAX_LOOKS}")
    expected = 20 + count * entry_size + 4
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


def resolve_transport(args):
    if args.transport != "auto":
        return args.transport
    return "wifi" if (args.ip or os.environ.get("CAM_IP")) else "svc"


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


def import_bundle(args):
    """Read, push, verify, commit and clean up; return the committed look count."""
    bundle = args.bundle.read_bytes()
    loader = args.loader.read_bytes()
    count, digest = check_bundle(bundle)
    print(f"{args.bundle.name}: {len(bundle)} bytes, {count} looks, CRC32 {digest:08x}")
    shell = build_shell(args)
    try:
        loaded = run_import(shell, bundle, loader, count, args.keep)
        if loaded is not None:
            print(f"imported {loaded} looks into the running module")
    finally:
        shell.close()
    return loaded
