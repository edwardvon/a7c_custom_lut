# -*- coding: utf-8 -*-
"""把 RX1RM3 的 FL2/FL3 look 标签嫁接到 ILCE-7CM2 ST 基座，产出两个本地 DCP。

依据（masafumiiwasaki.com 博文实测）：同一机身各 look 的 DCP 只有
ProfileName(50936) / ProfileToneCurve(50940) / ProfileLookTable(50981,50982)
(+ 编码 51108) 不同，其余（ColorMatrix 等）完全一致。
跨机身时 ColorMatrix 不同，但我们的管线绕过 DCP 矩阵，只消费 look 表，
所以基座取 ILCE-7CM2 ST（与 v6 Fuji/Ricoh DCP 的近似方式一致）。

输出目录在仓库外（Adobe 数据不进 git，仅本地使用）：
  e:\\coding\\sony\\tools\\luts\\adobe-cameramatching-local\\
"""
from __future__ import annotations

import struct
import sys
from pathlib import Path

LR = Path(r"D:\Program Files\adobe\Adobe Lightroom Classic\Resources\CameraProfiles\Camera")
OUT = Path(r"e:\coding\sony\tools\luts\adobe-cameramatching-local")

# DCP 使用的 TIFF 字段类型字节数
TYPE_SIZE = {1: 1, 2: 1, 3: 2, 4: 4, 5: 8, 6: 1, 7: 1, 8: 2, 9: 4, 10: 8,
             11: 4, 12: 8}
SPLICE_TAGS = (50936, 50940, 50981, 50982, 51108)


def parse_tags(raw: bytes):
    from new_training_v11.pipeline.dcp import parse_dcp_tags
    endian, tags = parse_dcp_tags(raw)
    return endian, tags


def build_tiff(tags: dict[int, tuple[int, int, bytes]]) -> bytes:
    """单 IFD 小端 TIFF 重组（DCP 都是单 IFD 结构）。"""
    entries = []
    blobs = []
    for tag in sorted(tags):
        kind, count, data = tags[tag]
        size = TYPE_SIZE[kind] * count
        if size <= 4:
            packed = data[:4].ljust(4, b"\0")
            entries.append(struct.pack("<HHI4s", tag, kind, count, packed))
        else:
            entries.append(None)  # 占位，blob 偏移回填
            blobs.append([tag, kind, count, data, size])
    header = b"II" + struct.pack("<HI", 42, 8)
    ifd_size = 2 + 12 * len(tags) + 4
    data_off = 8 + ifd_size
    rows = []
    off = data_off
    for row in blobs:
        tag, kind, count, data, size = row
        if off % 2:
            off += 1
        rows.append(struct.pack("<HHII", tag, kind, count, off))
        row[4] = off  # 记录偏移
        off += size
    out = bytearray(header)
    out += struct.pack("<H", len(tags))
    it = iter(rows)
    for tag in sorted(tags):
        kind, count, data = tags[tag]
        if TYPE_SIZE[kind] * count <= 4:
            packed = data[:4].ljust(4, b"\0")
            out += struct.pack("<HHI4s", tag, kind, count, packed)
        else:
            out += next(it)
    out += struct.pack("<I", 0)
    pos = len(out)
    prev = None
    for tag, kind, count, data, off in blobs:
        pad = b"" if pos == off else b"\0" * (off - pos)
        out += pad + data
        pos = off + len(data)
    return bytes(out)


def main() -> None:
    OUT.mkdir(parents=True, exist_ok=True)
    base_raw = (LR / "Sony ILCE-7CM2" / "Sony ILCE-7CM2 Camera ST.dcp").read_bytes()
    _, base = parse_tags(base_raw)
    for look in ("FL2", "FL3"):
        src_raw = (LR / "Sony DSC-RX1RM3" / f"Sony DSC-RX1RM3 Camera {look}.dcp").read_bytes()
        _, src = parse_tags(src_raw)
        merged = dict(base)
        changed = {}
        for tag in SPLICE_TAGS:
            if tag in src:
                merged[tag] = src[tag]
                changed[tag] = (base.get(tag, (0, 0, b""))[2][:16],
                                src[tag][2][:16], src[tag][0], src[tag][1])
            elif tag in merged:
                del merged[tag]
        out = build_tiff(merged)
        dst = OUT / f"Sony_ILCE-7CM2_Camera_{look}_ported.dcp"
        dst.write_bytes(out)
        _, check = parse_tags(dst.read_bytes())
        n_diff = sum(1 for t in set(base) | set(merged)
                     if merged.get(t, (0, 0, b""))[2] != base.get(t, (0, 0, b""))[2])
        print(f"{look}: {len(base)} tags -> {len(merged)} tags, 与基座差 {n_diff} 个, "
              f"出参验证 parse OK, {dst.stat().st_size} B", flush=True)
        for tag, (old, new, kind, cnt) in sorted(changed.items()):
            print(f"  tag {tag} kind={kind} n={cnt}: {old.hex()[:16]}.. -> {new.hex()[:16]}..",
                  flush=True)
        expect = {50936, 50940, 50981, 50982, 51108} & set(changed)
        assert expect >= {50940, 50981, 50982}, f"{look}: 关键 look 标签缺失 {expect}"


if __name__ == "__main__":
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
    main()
