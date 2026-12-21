#!/usr/bin/env python3
"""离线校验 ZVLOOK01（v1/v2）look 包与 prebuilt manifest（M4）。

规则来源：docs/30-色彩与训练/25-A7C-v2-look包数据规格.md。对每个包做：
  - 包头 magic/version/count/entry_size、总长度、整包 CRC32
  - 逐条 entry CRC32、字段解码（v1/v2），用 look_schema.validate_recipe 复验
  - 用 pack_recipe_entry 重新打包并与原条目逐字节对比（规范布局/填充/旋转）
  - 包内 look id 唯一性
  - 打印 catalog digest（与相机 MATCH/COMMIT 一致）
可选 --manifest 校验 prebuilt/manifest.json 的 bytes/sha256 与包格式。

用法：
  python tools/check_look_bundle.py
  python tools/check_look_bundle.py looks/*.bin prebuilt/sd/7CM/LUTSEL/a7c_looks.bin
  python tools/check_look_bundle.py --manifest prebuilt/manifest.json
"""
import argparse
import glob
import hashlib
import json
import struct
import sys
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools" / "look"))

import look_schema as ls  # noqa: E402

ENTRY_SIZES = {1: ls.BUNDLE_ENTRY_SIZE, 2: ls.BUNDLE_ENTRY_SIZE_V2}


def _text_field(raw: bytes, limit: int, label: str) -> str:
    head = raw.split(b"\x00", 1)[0]
    if len(head) == 0 or len(head) > limit:
        raise ValueError(f"{label} length must be 1..{limit} bytes")
    try:
        text = head.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ValueError(f"{label} is not valid UTF-8: {exc}")
    return text


def unpack_entry(entry: bytes, version: int) -> dict:
    size = ENTRY_SIZES[version]
    if len(entry) != size:
        raise ValueError(f"entry is {len(entry)} bytes, expected {size}")
    body, crc = entry[:-4], struct.unpack_from("<I", entry, size - 4)[0]
    if zlib.crc32(body) & 0xFFFFFFFF != crc:
        raise ValueError("entry CRC mismatch")
    look_id = _text_field(body[0:32], 31, "id")
    name = _text_field(body[32:96], 63, "name")
    revision, flags = struct.unpack_from("<II", body, 96)
    con, hlt, shd, sat, fade, str10 = struct.unpack_from("<bbbbBB", body, 104)
    grid_enabled = bool(flags & 1)
    is_v2 = bool(flags & 2)
    if is_v2 != (version == 2):
        raise ValueError(f"flags.is_v2={is_v2} does not match bundle version {version}")
    recipe = {
        "schema": ls.SCHEMA_V2 if version == 2 else ls.SCHEMA,
        "id": look_id,
        "name": name,
        "revision": revision,
        "matrix": list(struct.unpack_from("<9h", body, 112)),
        "gamma96": list(struct.unpack_from("<96I", body, 148)),
        "grid_enabled": grid_enabled,
        "grid_1620": list(struct.unpack_from("<405I", body, 532)) if grid_enabled else [],
        "defaults": {
            "contrast": con,
            "highlights": hlt,
            "shadows": shd,
            "saturation": sat,
            "fade": fade,
            "strength10": str10,
        },
    }
    if version == 2:
        base_dev = struct.unpack_from("<8h", body, 2152)
        delta1 = struct.unpack_from("<8h", body, 2168)
        delta2 = struct.unpack_from("<8h", body, 2184)
        # 条目存设备域 base；配方是模型域，解码时做 R_{-1}。
        recipe["coef24"] = ls._rot_model(list(base_dev)) + list(delta1) + list(delta2)
    else:
        recipe["coef"] = ls._rot_model(struct.unpack_from("<8h", body, 132))
    return recipe


def check_bundle(path: Path) -> dict:
    data = path.read_bytes()
    result = {"path": str(path), "bytes": len(data), "ok": False, "errors": []}
    try:
        if len(data) < 24:
            raise ValueError("bundle too short")
        magic, version, count, entry_size = struct.unpack_from("<8sIII", data, 0)
        if magic != ls.BUNDLE_MAGIC:
            raise ValueError(f"bad magic {magic!r}")
        if version not in ENTRY_SIZES:
            raise ValueError(f"unsupported version {version}")
        if entry_size != ENTRY_SIZES[version]:
            raise ValueError(
                f"entry_size {entry_size} != {ENTRY_SIZES[version]} for version {version}")
        if not 1 <= count <= ls.MAX_DYN_LOOKS:
            raise ValueError(f"count {count} out of 1..{ls.MAX_DYN_LOOKS}")
        expected_len = 20 + count * entry_size + 4
        if len(data) != expected_len:
            raise ValueError(f"length {len(data)} != {expected_len}")
        body = data[:-4]
        stored_crc = struct.unpack_from("<I", data, len(data) - 4)[0]
        if zlib.crc32(body) & 0xFFFFFFFF != stored_crc:
            raise ValueError("bundle CRC mismatch")
        result.update({
            "version": version,
            "count": count,
            "entry_size": entry_size,
            "digest": f"{ls.bundle_digest(data):08x}",
            "sha256": hashlib.sha256(data).hexdigest(),
            "entries": [],
        })
        if count > 18:
            result["warning"] = f"count {count} > 18 (设备 COMMIT 上限)"
        seen = {}
        for i in range(count):
            start = 20 + i * entry_size
            entry = data[start:start + entry_size]
            try:
                recipe = unpack_entry(entry, version)
                canonical = ls.validate_recipe(recipe)
                packed = ls.pack_recipe_entry(recipe)
                if packed != entry:
                    raise ValueError("entry bytes differ from canonical pack_recipe_entry output")
                look_id = canonical["id"]
                if look_id in seen:
                    raise ValueError(f"duplicate look id {look_id!r} (slots {seen[look_id]} and {i + 1})")
                seen[look_id] = i + 1
                result["entries"].append({
                    "slot": i + 1,
                    "id": look_id,
                    "name": canonical["name"],
                    "grid": bool(canonical.get("grid_enabled")),
                })
            except ValueError as exc:
                result["errors"].append(f"entry {i + 1}: {exc}")
    except ValueError as exc:
        result["errors"].append(str(exc))
    result["ok"] = not result["errors"]
    return result


def check_manifest(manifest_path: Path) -> dict:
    out = {"path": str(manifest_path), "ok": False, "errors": [], "files": {},
           "sd_files": {}}
    folder = manifest_path.parent
    try:
        manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
        files = manifest["files"]
        sd_files = manifest.get("sd_files") or {}
    except (OSError, ValueError, KeyError, TypeError) as exc:
        out["errors"].append(f"cannot read manifest: {exc}")
        return out
    for section, entries in (("files", files), ("sd_files", sd_files)):
        if not isinstance(entries, dict):
            out["errors"].append(f"{section} must be an object")
            continue
        for name, rec in entries.items():
            target = folder / name
            rec_out = {"ok": False}
            try:
                data = target.read_bytes()
                if len(data) != rec["bytes"]:
                    raise ValueError(f"bytes {len(data)} != {rec['bytes']}")
                digest = hashlib.sha256(data).hexdigest()
                if digest != rec["sha256"]:
                    raise ValueError(f"sha256 {digest} != {rec['sha256']}")
                rec_out.update({"ok": True, "bytes": len(data), "sha256": digest})
                if name.endswith(".bin") and name != "page7.bin" and name != "lut_view.bin":
                    bundle_result = check_bundle(target)
                    rec_out["bundle"] = {
                        "ok": bundle_result["ok"],
                        "digest": bundle_result.get("digest"),
                        "errors": bundle_result["errors"],
                    }
                    if not bundle_result["ok"]:
                        raise ValueError("bundle validation failed: " + "; ".join(bundle_result["errors"]))
            except (OSError, ValueError, KeyError) as exc:
                rec_out["error"] = str(exc)
                out["errors"].append(f"{name}: {exc}")
            out[section][name] = rec_out
    out["ok"] = not out["errors"]
    return out


def default_paths():
    paths = sorted(Path(p) for p in glob.glob(str(ROOT / "looks" / "*.bin")))
    prebuilt = ROOT / "prebuilt" / "sd" / "7CM" / "LUTSEL" / "a7c_looks.bin"
    if prebuilt.is_file():
        paths.append(prebuilt)
    return paths


def main():
    parser = argparse.ArgumentParser(description="Validate ZVLOOK01 bundles and prebuilt manifest")
    parser.add_argument("paths", nargs="*", type=Path, help="bundle files (default: looks/*.bin + prebuilt/sd/7CM/LUTSEL/a7c_looks.bin)")
    parser.add_argument("--manifest", type=Path, help="also verify prebuilt manifest.json")
    parser.add_argument("--verbose", action="store_true", help="list entries per bundle")
    args = parser.parse_args()

    paths = args.paths or default_paths()
    failed = False
    for path in paths:
        res = check_bundle(path)
        state = "OK" if res["ok"] else "FAIL"
        if res["ok"]:
            print(f"[{state}] {path}: v{res['version']} count={res['count']} digest={res['digest']} "
                  f"sha256={res['sha256'][:12]}")
            if res.get("warning"):
                print(f"       warning: {res['warning']}")
            if args.verbose:
                for entry in res["entries"]:
                    print(f"       {entry['slot']:2d} {entry['id']:<31} {entry['name']}")
        else:
            failed = True
            print(f"[{state}] {path}")
            for err in res["errors"]:
                print(f"       {err}")
    if args.manifest:
        res = check_manifest(args.manifest)
        if res["ok"]:
            print(f"[OK] manifest {args.manifest}: {len(res['files'])} payload files, "
                  f"{len(res['sd_files'])} SD files verified")
        else:
            failed = True
            print(f"[FAIL] manifest {args.manifest}")
            for err in res["errors"]:
                print(f"       {err}")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
