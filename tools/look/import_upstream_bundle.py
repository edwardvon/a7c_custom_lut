# -*- coding: utf-8 -*-
"""把上游 ZV-E10 look 包转成 A7C 可直接用的包（补一次 R_{+1}）。

背景：A7C 机身的 8 条 coef lane 与蓝图/上游的参数顺序差一次 R_{+1}
（docs/30-色彩与训练/14 §6.9 设备雅可比实测：d0→m1、d1→m2、d2→m3、d3→m0 …）。
上游打包器原样写 coef，所以搬过来必须自己补这一转；2026-12-13 实机确认
未旋转的上游包不可用、旋转后可用，且 base / Δ1 / Δ2 三块都要转。

规则（T = 上游 REFERENCE_T，对 R_{+1} 不变）：
  v2 原文：base' = R(base)、Δ1' = R(Δ1)、Δ2' = R(Δ2)，
          设备有效值 = base' + T = R(base + T)，delta 逐块保持对齐。
  v1 附加：只认 2156 B 的入口（SD 导入）用，只保留参考态
          coef@132 = R(base + T)，丢弃 Δ，flags 清 bit1。

用法：
  python tools/look/import_upstream_bundle.py <包或目录> [...]
        [--out DIR] [--no-v1] [--force]
输出文件名：<原名>-a7crot-<digest8>.bin / <原名>-a7crot-v1-<digest8>.bin
"""
from __future__ import annotations

import argparse
import struct
import sys
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))

import look_schema as L  # noqa: E402

E1 = L.BUNDLE_ENTRY_SIZE
E2 = L.BUNDLE_ENTRY_SIZE_V2
REFERENCE_T = [-32, -32, -32, -32, 128, 128, 128, 128]


def rot_dev(c):
    """模型域 -> 设备域（写条目用）。"""
    return [c[1], c[2], c[3], c[0], c[5], c[6], c[7], c[4]]


def rot_model(d):
    """设备域 -> 模型域（读回用）。"""
    return [d[3], d[0], d[1], d[2], d[7], d[4], d[5], d[6]]


def _crc(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def _bundle(entries, version: int, es: int) -> bytes:
    blob = struct.pack("<8sIII", L.BUNDLE_MAGIC, version, len(entries), es) + b"".join(entries)
    return blob + struct.pack("<I", _crc(blob))


def decode_entry(entry: bytes) -> dict:
    """把条目解码成 look_schema 的 recipe（v1 的 coef 还原到模型域）。"""
    es = len(entry)
    body = entry[:-4]
    ident, name, revision, flags = struct.unpack_from("<32s64sII", body, 0)
    contrast, highlights, shadows, saturation, fade, strength10 = struct.unpack_from(
        "<bbbbBB", body, 104)
    recipe = {
        "schema": L.SCHEMA_V2 if es == E2 else L.SCHEMA,
        "id": ident.split(b"\0")[0].decode("utf-8"),
        "name": name.split(b"\0")[0].decode("utf-8"),
        "revision": revision,
        "matrix": list(struct.unpack_from("<9h", body, 112)),
        "gamma96": list(struct.unpack_from("<96I", body, 148)),
        "grid_enabled": bool(flags & 1),
        "grid_1620": list(struct.unpack_from("<405I", body, 532)),
        "defaults": dict(contrast=contrast, highlights=highlights, shadows=shadows,
                         saturation=saturation, fade=fade, strength10=strength10),
    }
    if es == E2:
        stored = list(struct.unpack_from("<24h", body, 2152))
        # 与 pack_recipe_entry 同口径：base 回模型域，Δ 保持设备域原样
        recipe["coef24"] = rot_model(stored[:8]) + stored[8:16] + stored[16:24]
    else:
        recipe["coef"] = rot_model(list(struct.unpack_from("<8h", body, 132)))
    return recipe


def _check_domain(base, tag):
    effective = [b + t for b, t in zip(base, REFERENCE_T)]
    if not all(-256 <= v <= 255 for v in effective[:4]):
        raise ValueError(f"{tag}: 前 4 项有效值越界 {effective[:4]}")
    if not all(0 <= v <= 255 for v in effective[4:]):
        raise ValueError(f"{tag}: 后 4 项有效值越界 {effective[4:]}")
    return effective


def convert_bundle(data: bytes, *, emit_v1: bool = True):
    """输入上游 v2 包，返回 (v2 包, v1 包或 None)。"""
    magic, version, count, es = struct.unpack_from("<8sIII", data, 0)
    if magic != L.BUNDLE_MAGIC:
        raise ValueError(f"magic 不是 {L.BUNDLE_MAGIC!r}")
    if version != 2 or es != E2:
        raise ValueError(f"只接受上游 v2 包，收到 version={version} entry_size={es}")
    if len(data) != 20 + count * es + 4:
        raise ValueError(f"长度 {len(data)} 与 count={count} 不符")
    if _crc(data[:-4]) != struct.unpack_from("<I", data, len(data) - 4)[0]:
        raise ValueError("包尾 CRC 不符")

    v2_entries, v1_entries = [], []
    for i in range(count):
        entry = data[20 + i * es: 20 + (i + 1) * es]
        body = bytearray(entry[:-4])
        if _crc(body) != struct.unpack_from("<I", entry, es - 4)[0]:
            raise ValueError(f"第 {i + 1} 槽 entry CRC 不符")
        stored = list(struct.unpack_from("<24h", body, 2152))
        base, d1, d2 = (rot_dev(stored[:8]), rot_dev(stored[8:16]), rot_dev(stored[16:24]))
        _check_domain(base, f"第 {i + 1} 槽")

        struct.pack_into("<24h", body, 2152, *(base + d1 + d2))
        v2_entry = bytes(body) + struct.pack("<I", _crc(bytes(body)))
        L.validate_recipe(decode_entry(v2_entry))
        v2_entries.append(v2_entry)

        if emit_v1:
            b1 = bytearray(body[:E1 - 4])
            struct.pack_into("<I", b1, 100, struct.unpack_from("<I", b1, 100)[0] & ~2)
            struct.pack_into("<8h", b1, 132, *[b + t for b, t in zip(base, REFERENCE_T)])
            v1_entry = bytes(b1) + struct.pack("<I", _crc(bytes(b1)))
            L.validate_recipe(decode_entry(v1_entry))
            v1_entries.append(v1_entry)

    v2_bundle = _bundle(v2_entries, 2, E2)
    v1_bundle = _bundle(v1_entries, 1, E1) if emit_v1 else None
    return v2_bundle, v1_bundle


def main(argv=None) -> int:
    p = argparse.ArgumentParser(description="上游 ZV-E10 v2 look 包转 A7C（补 R_{+1}）")
    p.add_argument("inputs", nargs="+", type=Path, help="包文件或包含 *.bin 的目录")
    p.add_argument("--out", type=Path, default=ROOT / "tmp" / "upstream_import")
    p.add_argument("--no-v1", action="store_true", help="不产出 2156 B 的参考态版本")
    p.add_argument("--force", action="store_true", help="允许覆盖已存在的输出")
    a = p.parse_args(argv)

    files = []
    for src in a.inputs:
        if src.is_dir():
            files.extend(sorted(src.glob("*.bin")))
        elif src.is_file():
            files.append(src)
        else:
            print(f"跳过不存在的路径：{src}")
    if not files:
        raise SystemExit("没有可处理的包")

    a.out.mkdir(parents=True, exist_ok=True)
    failed = 0
    for src in files:
        try:
            v2, v1 = convert_bundle(src.read_bytes(), emit_v1=not a.no_v1)
        except ValueError as exc:
            print(f"✗ {src.name}: {exc}")
            failed += 1
            continue
        for suffix, blob in (("", v2), ("-v1", v1)):
            if blob is None:
                continue
            dst = a.out / f"{src.stem}-a7crot{suffix}-{L.bundle_digest(blob):08x}.bin"
            if dst.exists() and not a.force:
                print(f"✗ {dst.name}: 已存在（--force 可覆盖）")
                failed += 1
                continue
            dst.write_bytes(blob)
            slots = struct.unpack_from("<I", blob, 12)[0]
            print(f"✓ {dst.name}  {len(blob)} B  {slots} 槽  digest {L.bundle_digest(blob):08x}")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
