"""只读：用 look_schema 校验+重打包 looks/*.bin，确认新设备域校验与真实包一致。"""
import struct
import sys
from pathlib import Path

BASE = Path(r"e:\coding\sony\a7c_custom_lut")
sys.path.insert(0, str(BASE / "tools" / "look"))
import look_schema as L  # noqa: E402

V2 = L.BUNDLE_ENTRY_SIZE_V2


def parse_entry(entry, is_v2):
    rev, flags = struct.unpack_from("<II", entry, 96)
    con, hlt, shd, sat, fade, str10 = struct.unpack_from("<bbbbBB", entry, 104)
    mat = list(struct.unpack_from("<9h", entry, 112))
    gamma = list(struct.unpack_from("<96I", entry, 148))
    grid = list(struct.unpack_from("<405I", entry, 532))
    defaults = dict(contrast=con, highlights=hlt, shadows=shd, fade=fade,
                    saturation=sat, strength10=str10)
    rec = dict(
        schema=L.SCHEMA_V2 if is_v2 else L.SCHEMA,
        id=entry[:32].split(b"\0")[0].decode(),
        name=entry[32:96].split(b"\0")[0].decode(),
        revision=rev, matrix=mat, gamma96=gamma,
        grid_enabled=bool(flags & 1), grid_1620=grid, defaults=defaults,
    )
    if is_v2:
        stored = list(struct.unpack_from("<24h", entry, 2152))
        rec["coef24"] = L._rot_model(stored[:8]) + stored[8:]
    else:
        rec["coef"] = L._rot_model(list(struct.unpack_from("<8h", entry, 132)))
    return rec


def main():
    for path in sorted((BASE / "looks").glob("*.bin")):
        data = path.read_bytes()
        magic, version, count, esz = struct.unpack_from("<8sIII", data, 0)
        if magic != L.BUNDLE_MAGIC or version not in (1, 2):
            print(f"SKIP {path.name} (not ZVLOOK01)")
            continue
        is_v2 = version == 2
        recipes = [parse_entry(data[20 + i * esz:20 + (i + 1) * esz], is_v2)
                   for i in range(count)]
        try:
            repacked = L.pack_bundle(recipes)
            ok_roundtrip = repacked == data
            print(f"OK   {path.name} v{version} slots={count} roundtrip={ok_roundtrip}")
        except Exception as exc:  # noqa: BLE001
            print(f"FAIL {path.name} v{version} slots={count}: {exc}")


if __name__ == "__main__":
    main()
