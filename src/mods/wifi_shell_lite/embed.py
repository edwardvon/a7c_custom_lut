"""Build + compress the embedded wifi_shell backend into C sources.

Invoked by tools/build_ui_mod.py when present in a module directory:

    python embed.py --out-dir <dir>

Reads backend sources from ./backend/ (wifi_shell.c, wifi_core.c, wifi_shell.h),
compiles the standalone no-libc ARM ELF with the same command documented in
backend/wifi_shell.c, compresses it with the small LZ4-block-compatible codec
(decoded by wifi_embed.c), and writes embedded_backend.{c,h} into --out-dir.

The standalone backend build in ../a7c_wifi_agent is kept unchanged; this file
only packages its sources into the UI module.
"""
import argparse
import os
import re
import subprocess
import sys
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
BACKEND = HERE / "backend"


def zig_path():
    p = os.environ.get("ZVC_ZIG")
    if p:
        return Path(p)
    sys.path.insert(0, str(ROOT / "src" / "zvc_boot"))
    try:
        import build_preload
    finally:
        sys.path.pop(0)
    z = build_preload.zig_path()
    if z is None:
        raise SystemExit("error: no zig toolchain (set ZVC_ZIG)")
    return Path(z)


def lz4_compress(src: bytes) -> bytes:
    n = len(src)
    out = bytearray()
    table = {}
    anchor = 0
    i = 0
    while i + 4 <= n:
        key = src[i:i + 4]
        ref = table.get(key)
        table[key] = i
        if ref is None or i - ref <= 0 or i - ref > 65535:
            i += 1
            continue
        mlen = 4
        while i + mlen < n and src[ref + mlen] == src[i + mlen]:
            mlen += 1
        litlen = i - anchor
        mc = mlen - 4
        out.append(((15 if litlen >= 15 else litlen) << 4) |
                   (15 if mc >= 15 else mc))
        if litlen >= 15:
            x = litlen - 15
            while x >= 255:
                out.append(255)
                x -= 255
            out.append(x)
        out.extend(src[anchor:i])
        off = i - ref
        out.append(off & 0xFF)
        out.append((off >> 8) & 0xFF)
        if mc >= 15:
            x = mc - 15
            while x >= 255:
                out.append(255)
                x -= 255
            out.append(x)
        i += mlen
        anchor = i
    if anchor < n:
        litlen = n - anchor
        out.append((15 if litlen >= 15 else litlen) << 4)
        if litlen >= 15:
            x = litlen - 15
            while x >= 255:
                out.append(255)
                x -= 255
            out.append(x)
        out.extend(src[anchor:])
    return bytes(out)


def lz4_decompress(src: bytes) -> bytes:
    out = bytearray()
    i = 0
    n = len(src)
    while i < n:
        tok = src[i]
        i += 1
        ll = tok >> 4
        if ll == 15:
            while True:
                b = src[i]
                i += 1
                ll += b
                if b != 255:
                    break
        out.extend(src[i:i + ll])
        i += ll
        if i >= n:
            break
        off = src[i] | (src[i + 1] << 8)
        i += 2
        if off == 0 or off > len(out):
            raise ValueError("bad offset")
        ml = (tok & 15) + 4
        if (tok & 15) == 15:
            while True:
                b = src[i]
                i += 1
                ml += b
                if b != 255:
                    break
        for _ in range(ml):
            out.append(out[-off])
    return bytes(out)


def build_backend(out_bin: Path):
    zig = zig_path()
    env = dict(os.environ)
    cache = out_bin.parent / ".zigcache"
    cache.mkdir(parents=True, exist_ok=True)
    env["ZIG_GLOBAL_CACHE_DIR"] = str(cache / "global")
    env["ZIG_LOCAL_CACHE_DIR"] = str(cache / "local")
    cmd = [
        str(zig), "cc",
        "-target", "arm-linux-gnueabihf.2.11",
        "-mcpu=cortex_a5",
        "-fno-vectorize", "-fno-slp-vectorize",
        "-Oz", "-nostdlib", "-ffreestanding", "-fno-builtin",
        "-fno-stack-protector", "-fno-asynchronous-unwind-tables",
        "-fno-unwind-tables", "-fomit-frame-pointer",
        "-ffunction-sections", "-fdata-sections",
        "-fno-pic", "-no-pie", "-static",
        "-Wl,-e,_start", "-Wl,--build-id=none", "-Wl,--strip-all",
        "-Wl,--gc-sections",
        "-o", str(out_bin),
        str(BACKEND / "wifi_shell.c"),
        str(BACKEND / "wifi_core.c"),
    ]
    proc = subprocess.run(cmd, cwd=str(out_bin.parent), env=env,
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if proc.returncode != 0 or not out_bin.exists():
        raise SystemExit("error: backend build failed (%d):\n%s" % (
            proc.returncode, proc.stdout.decode("utf-8", "replace")[-4000:]))


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-dir", required=True)
    args = ap.parse_args(argv)
    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    raw_bin = out_dir / "wifi_shell.bin"
    build_backend(raw_bin)
    raw = raw_bin.read_bytes()
    raw_bin.unlink()
    ver_m = re.search(r'#define\s+WS_VERSION\s+"([^"]+)"',
                      (BACKEND / "wifi_shell.h").read_text(encoding="utf-8"))
    version = ver_m.group(1) if ver_m else "0"
    crc = zlib.crc32(raw) & 0xFFFFFFFF
    comp = lz4_compress(raw)
    if lz4_decompress(comp) != raw:
        raise SystemExit("error: lz4 self-check failed")
    ident = "%s-%d-%08x" % (version, len(raw), crc)
    hdr = (
        "#pragma once\n"
        "#include <stdint.h>\n"
        "#define WIFI_EMBED_VERSION \"%s\"\n"
        "#define WIFI_EMBED_RAW_SIZE %du\n"
        "#define WIFI_EMBED_RAW_CRC32 0x%08xu\n"
        "#define WIFI_EMBED_ID \"%s\"\n"
        "extern const uint8_t g_wifi_embed_blob[];\n"
        "extern const uint32_t g_wifi_embed_blob_len;\n"
    ) % (version, len(raw), crc, ident)
    lines = ['#include "embedded_backend.h"\n',
            "const uint8_t g_wifi_embed_blob[] = {\n"]
    for i in range(0, len(comp), 20):
        lines.append("  " + ",".join("0x%02x" % b for b in comp[i:i + 20]) + ",\n")
    lines.append("};\n")
    lines.append("const uint32_t g_wifi_embed_blob_len = %du;\n" % len(comp))
    (out_dir / "embedded_backend.h").write_text(hdr, encoding="utf-8")
    (out_dir / "embedded_backend.c").write_text("".join(lines), encoding="utf-8")
    print("[embed] backend %s: raw %d B -> lz4 %d B (crc %08x)" % (
        version, len(raw), len(comp), crc))


if __name__ == "__main__":
    main()
