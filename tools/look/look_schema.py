"""Gen-4 look recipe schema (zve10-look/1), validator and binary packer.

Shared with the ZV-E10 project and the .a7look / camera-look/2 contracts:
- strict field & range validation (3x3 matrix, 8 coefs, 96-pt monotonic 10-bit
  Gamma, optional 5x9x9 grid)
- SHA-256 recipe identity and CRC32 binary sealing (ZVLOOK01)
"""
import hashlib
import json
import struct
import zlib

SCHEMA = "zve10-look/1"
BUNDLE_MAGIC = b"ZVLOOK01"
NUM_GAMMA = 96
NUM_GRID = 405
GRID_MASK = 0x007F7F7F
MAX_DYN_LOOKS = 24
BUNDLE_ENTRY_SIZE = 2156


def validate_recipe(obj: dict) -> dict:
    if obj.get("schema") != SCHEMA:
        raise ValueError(f"unsupported schema: {obj.get('schema')!r}")
    look_id = obj.get("id")
    name = obj.get("name")
    if not isinstance(look_id, str) or not isinstance(name, str) or "\0" in look_id + name:
        raise ValueError("id and name must be strings without embedded NULs")
    look_id, name = look_id.strip(), name.strip()
    if any(ord(char) < 32 or ord(char) == 127 for char in look_id + name):
        raise ValueError("id and name must not contain ASCII control characters")
    if not look_id or len(look_id.encode("utf-8")) > 31:
        raise ValueError("id must be 1..31 UTF-8 bytes")
    if not name or len(name.encode("utf-8")) > 63:
        raise ValueError("name must be 1..63 UTF-8 bytes")
    rev = obj.get("revision", 1)
    if type(rev) is not int or not 1 <= rev <= 0xFFFFFFFF:
        raise ValueError("revision must be a positive uint32")

    mat = obj.get("matrix")
    if not isinstance(mat, list) or len(mat) != 9 or not all(
            type(x) is int and -4096 <= x <= 4096 for x in mat):
        raise ValueError("matrix must be 9 int16 in [-4096, 4096]")

    coef = obj.get("coef")
    if not isinstance(coef, list) or len(coef) != 8 or not all(
            type(x) is int and lo <= x <= hi
            for x, (lo, hi) in zip(coef, [(-256, 255)] * 4 + [(0, 255)] * 4)):
        raise ValueError("coef must contain four signed 9-bit and four unsigned 8-bit values")

    gamma = obj.get("gamma96")
    if not isinstance(gamma, list) or len(gamma) != NUM_GAMMA:
        raise ValueError("gamma96 must have 96 points")
    for i, v in enumerate(gamma):
        if type(v) is not int or not (0 <= v <= 1023):
            raise ValueError(f"gamma96[{i}]={v} out of [0, 1023]")
        if i > 0 and v < gamma[i - 1]:
            raise ValueError(f"gamma96 not monotonic at {i}: {v} < {gamma[i - 1]}")

    grid_enabled = obj.get("grid_enabled", False)
    if type(grid_enabled) is not bool:
        raise ValueError("grid_enabled must be a boolean")
    grid = obj.get("grid_1620", [])
    if grid_enabled:
        if not isinstance(grid, list) or len(grid) != NUM_GRID or not all(
                type(x) is int and x >= 0 and not x & ~GRID_MASK for x in grid):
            raise ValueError("grid_1620 must be 405 packed signed-7 triples with zero reserved bits")

    d = obj.get("defaults", {})
    if not isinstance(d, dict):
        raise ValueError("defaults must be an object")
    con, hlt, shd, fade, sat, str10 = (
        d.get(key, default) for key, default in (
            ("contrast", 0), ("highlights", 0), ("shadows", 0),
            ("fade", 0), ("saturation", 0), ("strength10", 10),
        )
    )
    if any(type(value) is not int for value in (con, hlt, shd, fade, sat, str10)):
        raise ValueError("adjustment defaults must be integers")
    if not (-9 <= con <= 9 and -9 <= hlt <= 9 and -9 <= shd <= 9 and -9 <= sat <= 9
            and 0 <= fade <= 9 and 1 <= str10 <= 10):
        raise ValueError("defaults out of Gen-4 ZV-1M2 range")

    canonical = {
        "schema": SCHEMA,
        "id": look_id,
        "name": name,
        "revision": rev,
        "matrix": mat,
        "coef": coef,
        "gamma96": gamma,
        "grid_enabled": grid_enabled,
        "grid_1620": grid if grid_enabled else [],
        "defaults": {
            "contrast": con,
            "highlights": hlt,
            "shadows": shd,
            "fade": fade,
            "saturation": sat,
            "strength10": str10,
        },
    }
    payload_bytes = json.dumps(canonical, sort_keys=True, separators=(",", ":")).encode("utf-8")
    canonical["payload_sha256"] = hashlib.sha256(payload_bytes).hexdigest()
    return canonical


def format_zvelook(rec: dict) -> str:
    """Format a validated recipe cleanly (~13 lines, single-line arrays)."""
    lines = ["{"]
    items = list(rec.items())
    for idx, (k, v) in enumerate(items):
        comma = "," if idx < len(items) - 1 else ""
        lines.append(f'  {json.dumps(k, ensure_ascii=False)}: {json.dumps(v, ensure_ascii=False)}{comma}')
    lines.append("}")
    return "\n".join(lines) + "\n"


def pack_recipe_entry(recipe: dict) -> bytes:
    """Pack a validated recipe into the fixed 2156-byte camera runtime entry."""
    r = validate_recipe(recipe)
    id_b = r["id"].encode("utf-8")[:31].ljust(32, b"\x00")
    name_b = r["name"].encode("utf-8")[:63].ljust(64, b"\x00")
    d = r["defaults"]
    flags = 1 if r["grid_enabled"] else 0
    hdr = struct.pack(
        "<32s64sIIbbbbBB2x",
        id_b, name_b, r["revision"], flags,
        d["contrast"], d["highlights"], d["shadows"], d["saturation"],
        d["fade"], d["strength10"],
    )
    mat_b = struct.pack("<9h2x", *r["matrix"])
    coef_b = struct.pack("<8h", *r["coef"])
    gam_b = struct.pack("<96I", *r["gamma96"])
    grid_vals = r["grid_1620"] if r["grid_enabled"] else [0] * NUM_GRID
    grid_b = struct.pack("<405I", *grid_vals)
    body = hdr + mat_b + coef_b + gam_b + grid_b
    crc = zlib.crc32(body) & 0xFFFFFFFF
    return body + struct.pack("<I", crc)


def pack_bundle(recipes: list[dict]) -> bytes:
    if not 1 <= len(recipes) <= MAX_DYN_LOOKS:
        raise ValueError(f"bundle requires 1..{MAX_DYN_LOOKS} recipes")
    validated = [validate_recipe(recipe) for recipe in recipes]
    if len({r["id"] for r in validated}) != len(validated):
        raise ValueError("duplicate look ID")
    entries = [pack_recipe_entry(r) for r in validated]
    hdr = struct.pack("<8sIII", BUNDLE_MAGIC, 1, len(entries), BUNDLE_ENTRY_SIZE)
    body = hdr + b"".join(entries)
    return body + struct.pack("<I", zlib.crc32(body) & 0xFFFFFFFF)
