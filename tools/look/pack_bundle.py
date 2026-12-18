#!/usr/bin/env python3
"""Pack 1..18 selected .zvelook files in command-line order into ZVLOOK01.

Also upgrades an existing v1 (2156 B) bundle to the v2 (2204 B) container with
``--upgrade-v1-bundle``; ``base = coef - REFERENCE_T`` and Δ1 = Δ2 = 0, i.e. the
upstream ZV-E10 form, so the device rebuilds the v1 coef byte-identically.
"""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import sys
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parent))
from look_schema import (BUNDLE_ENTRY_SIZE, BUNDLE_ENTRY_SIZE_V2, BUNDLE_MAGIC,
                         SCHEMA_V2, bundle_digest, pack_bundle,
                         unpack_recipe_entry, validate_recipe)

MAX_LOOKS = 18
# 上游 ZV-E10 的参考向量（tools/zve10_look_schema.py REFERENCE_T，R_{+1} 不变）。
# 设备侧 effective = 条目 coef24[:8] + REFERENCE_T。
DEFAULT_REFERENCE_T = [-32, -32, -32, -32, 128, 128, 128, 128]


def pack_files(paths, destination):
    if not 1 <= len(paths) <= MAX_LOOKS:
        raise ValueError(f"select 1..{MAX_LOOKS} .zvelook files")
    if destination.suffix.lower() != ".bin":
        raise ValueError("output must have a .bin extension")
    recipes = []
    for path in paths:
        if path.suffix.lower() != ".zvelook":
            raise ValueError(f"expected a .zvelook file: {path}")
        try:
            source = json.loads(path.read_text(encoding="utf-8-sig"))
            if not isinstance(source, dict):
                raise ValueError("expected a JSON object")
            recipe = validate_recipe(source)
            if "payload_sha256" in source and source["payload_sha256"] != recipe["payload_sha256"]:
                raise ValueError("payload_sha256 differs from this recipe")
        except (OSError, ValueError) as exc:
            raise ValueError(f"{path}: {exc}") from exc
        recipes.append(recipe)
    bundle = pack_bundle(recipes)

    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=destination.parent, delete=False) as stream:
        temporary = Path(stream.name)
        stream.write(bundle)
    try:
        temporary.replace(destination)
    finally:
        temporary.unlink(missing_ok=True)
    return bundle, recipes


def parse_v1_bundle(data):
    """Validate a v1 ZVLOOK01 bundle and return its raw 2156-byte entries."""
    if len(data) < 20 + 4:
        raise ValueError("truncated bundle")
    magic, version, count, stride = struct.unpack_from("<8sIII", data, 0)
    if magic != BUNDLE_MAGIC:
        raise ValueError("bad bundle magic")
    if version != 1 or stride != BUNDLE_ENTRY_SIZE:
        raise ValueError(
            f"not a zve10-look/1 bundle (version {version}, entry {stride})")
    if not 1 <= count <= MAX_LOOKS:
        raise ValueError(f"bundle has {count} entries, expected 1..{MAX_LOOKS}")
    end = 20 + count * stride
    if len(data) != end + 4:
        raise ValueError(f"bundle is {len(data)} bytes, expected {end + 4}")
    if zlib.crc32(data[:end]) & 0xFFFFFFFF != struct.unpack_from("<I", data, end)[0]:
        raise ValueError("bundle CRC mismatch")
    return [data[20 + i * stride: 20 + (i + 1) * stride] for i in range(count)]


def upgrade_v1_bundle(data, reference_t=None):
    """Upgrade a v1 bundle to v2: ``base = coef - reference_t``, Δ1 = Δ2 = 0.

    ``reference_t`` defaults to the upstream ZV-E10 vector, matching what the
    device adds back; it must be invariant under ``R_{+1}`` so the model-domain
    subtraction equals the device-domain one.  Pass ``[0] * 8`` only for a
    purely structural round trip that never reaches a camera.
    """
    reference_t = list(reference_t) if reference_t is not None else list(DEFAULT_REFERENCE_T)
    if len(reference_t) != 8 or not all(type(t) is int for t in reference_t):
        raise ValueError("reference_t must be 8 integers")
    recipes = []
    for entry in parse_v1_bundle(data):
        rec = unpack_recipe_entry(entry)
        base = [c - t for c, t in zip(rec["coef"], reference_t)]
        recipes.append({
            "schema": SCHEMA_V2,
            "id": rec["id"],
            "name": rec["name"],
            "revision": rec["revision"],
            "matrix": rec["matrix"],
            "coef24": base + [0] * 16,
            "gamma96": rec["gamma96"],
            "grid_enabled": rec["grid_enabled"],
            "grid_1620": rec["grid_1620"],
            "defaults": rec["defaults"],
        })
    return pack_bundle(recipes), recipes


def _write_atomic(destination, data):
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=destination.parent, delete=False) as stream:
        temporary = Path(stream.name)
        stream.write(data)
    try:
        temporary.replace(destination)
    finally:
        temporary.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("looks", nargs="*", type=Path)
    parser.add_argument("-o", "--output", type=Path, default=None)
    parser.add_argument("--upgrade-v1-bundle", type=Path, metavar="BIN",
                        help="upgrade a 2156 B v1 bundle to the 2204 B v2 container")
    parser.add_argument("--reference-t", default=None, metavar="R0,..,R7",
                        help="8 comma-separated ints; default = upstream ZV-E10 REFERENCE_T")
    args = parser.parse_args()
    try:
        if args.upgrade_v1_bundle:
            if args.looks:
                parser.error("--upgrade-v1-bundle takes no positional .zvelook files")
            reference_t = None
            if args.reference_t is not None:
                reference_t = [int(value) for value in args.reference_t.split(",")]
            bundle, recipes = upgrade_v1_bundle(
                args.upgrade_v1_bundle.read_bytes(), reference_t)
            output = args.output or Path("a7c_looks_v2.bin")
            _write_atomic(output, bundle)
            stride = BUNDLE_ENTRY_SIZE_V2
        else:
            if not args.looks:
                parser.error("select 1..18 .zvelook files (or --upgrade-v1-bundle)")
            output = args.output or Path("a7c_looks.bin")
            bundle, recipes = pack_files(args.looks, output)
            stride = (BUNDLE_ENTRY_SIZE_V2 if recipes[0]["schema"] == SCHEMA_V2
                      else BUNDLE_ENTRY_SIZE)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    for slot, recipe in enumerate(recipes, 1):
        crc, = struct.unpack_from("<I", bundle, 20 + slot * stride - 4)
        print(f"{slot:2d} {recipe['id']}  {recipe['name']}  CRC32 {crc:08x}")
    crc, = struct.unpack_from("<I", bundle, len(bundle) - 4)
    print(f"{output}: {len(bundle)} bytes, CRC32 {crc:08x}, "
          f"MD5 {hashlib.md5(bundle).hexdigest()}")
    print(f"catalog digest {bundle_digest(bundle):08x} "
          "(what the camera uses for refresh dedupe)")


if __name__ == "__main__":
    main()
