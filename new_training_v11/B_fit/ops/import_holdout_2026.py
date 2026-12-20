#!/usr/bin/env python3
"""把 F1 选定的 17 个 A7C 自然场景 ARW 从 G:\\photo\\2026 复制进项目留出集。

只读源盘，只写项目内 baseline/holdout_2026/ 与 manifest JSON。
"""
import hashlib
import json
import shutil
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
CAND = REPO / "tmp" / "holdout_candidates.json"
DEST = REPO / "baseline" / "holdout_2026"
MANIFEST = DEST / "holdout_2026.json"

# (1-based 候选索引, 场景标签)
SELECTED = [
    (1, "flowers-pink-green"),
    (5, "sunset-clouds"),
    (9, "cat-green-bg"),
    (10, "highiso-green-foliage"),
    (27, "mountain-sunset-warm"),
    (28, "architecture-sky"),
    (35, "cat-neutral-gray"),
    (37, "lotus-green-water"),
    (53, "cafe-stilllife-warm-brown"),
    (64, "orange-sunset-city"),
    (85, "supermarket-colorful-shelves"),
    (91, "riverside-sunset-clouds"),
    (95, "night-street-mixed-light"),
    (100, "warm-lightbox-film"),
    (103, "blue-sky-pylon"),
    (109, "indoor-camera-stilllife"),
    (118, "indoor-desk-mixed-light"),
]


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    cands = json.loads(CAND.read_text(encoding="utf-8"))
    DEST.mkdir(parents=True, exist_ok=True)
    records = []
    total = 0
    for idx, label in SELECTED:
        rec = cands[idx - 1]
        src = Path(rec["path"])
        if not src.exists():
            raise SystemExit(f"missing source {src}")
        dst = DEST / src.name
        if not dst.exists() or dst.stat().st_size != src.stat().st_size:
            shutil.copy2(src, dst)
        h_src, h_dst = sha256(src), sha256(dst)
        if h_src != h_dst:
            raise SystemExit(f"sha256 mismatch {src} -> {dst}")
        total += dst.stat().st_size
        records.append(dict(
            file=dst.name, candidate_index=idx, label=label,
            source=str(src), rel=rec["rel"], date=rec["dir"],
            iso=rec.get("iso"), exposure_time=rec.get("exposure_time"),
            fnumber=rec.get("fnumber"), focal_length=rec.get("focal_length"),
            lens_model=rec.get("lens_model"),
            datetime_original=rec.get("datetime_original"),
            size_mb=rec["size_mb"], sha256=h_dst))
        print(f"{idx:3d} {dst.name:12s} {label:30s} {rec['dir']} ISO{rec.get('iso')}")

    manifest = dict(
        name="holdout_2026",
        description="A7C (ILCE-7C) 独立自然场景留出集（F1）："
                    "从 G:\\photo\\2026 只读筛选，排除训练回收会话日期 "
                    "2026-12-02/03/04；不参与切分/拟合，只做 protect 评测",
        camera="ILCE-7C", count=len(records),
        total_mb=round(total / (1024 * 1024), 1),
        source_root=r"G:\photo\2026",
        frames=records)
    MANIFEST.write_text(json.dumps(manifest, ensure_ascii=False, indent=2),
                        encoding="utf-8")
    print(f"wrote {MANIFEST} ({len(records)} frames, {total / 1048576:.1f} MB)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
