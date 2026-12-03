#!/usr/bin/env python3
"""Pack 1..18 selected .zvelook files in command-line order into ZVLOOK01."""
import argparse
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from look_schema import BUNDLE_ENTRY_SIZE, pack_bundle, validate_recipe

MAX_LOOKS = 18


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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("looks", nargs="+", type=Path)
    parser.add_argument("-o", "--output", type=Path, default=Path("a7c_looks.bin"))
    args = parser.parse_args()
    try:
        bundle, recipes = pack_files(args.looks, args.output)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    for slot, recipe in enumerate(recipes, 1):
        crc, = struct.unpack_from("<I", bundle, 20 + slot * BUNDLE_ENTRY_SIZE - 4)
        print(f"{slot:2d} {recipe['id']}  {recipe['name']}  CRC32 {crc:08x}")
    crc, = struct.unpack_from("<I", bundle, len(bundle) - 4)
    print(f"{args.output}: {len(bundle)} bytes, CRC32 {crc:08x}, "
          f"MD5 {hashlib.md5(bundle).hexdigest()}")


if __name__ == "__main__":
    main()
