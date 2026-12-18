"""Formal replay: fitted parameters -> on-camera entry bytes -> independent decode.

The fitted tables are only usable if they survive the camera container.  This
module does what the M4 pipeline's seal/encode/parse step does: it packs the
integers into the real 2156-byte ``ZVLOOK01`` entry (``tools/look/look_schema``),
decodes the bytes back with a decoder written here (not the packer), and
re-measures the images from the decoded values.  A candidate is only qualified
when every decoded field equals the fitted field and the decoded metrics match.

The 405 grid is packed as 405 u32 words, three signed-7 values at bits 16/8/0.
Fitted nodes are logical (``y*81 + u*9 + v``) but the camera entry stores them
in the firmware's physical order; ``pipeline/grid_perm.py`` carries the
405-entry av-cam table the deployed look path already applies.  Packing writes
``words[PERMUTATION[i]] = logical_i`` and decoding reverses it, so the entry
bytes match what the camera consumes while the round trip still returns the
fitted logical grid.
"""
from __future__ import annotations

import hashlib
import struct
import sys
import zlib
from pathlib import Path

import numpy as np

import edit_truth as ET
import grid405 as G

from . import metrics as M
from .grid_perm import PERMUTATION as GRID_PERMUTATION

REPO = Path(__file__).resolve().parents[2]
SCHEMA = "zve10-look/1"
SCHEMA_V2 = "zve10-look/2"
ENTRY_SIZE = 2156
ENTRY_SIZE_V2 = 2204
NUM_GRID = 405
GRID_LO, GRID_HI = -64, 63
GRID_MASK = 0x007F7F7F


def _schema():
    look_dir = str(REPO / "tools" / "look")
    if look_dir not in sys.path:
        sys.path.insert(0, look_dir)
    import look_schema  # noqa: PLC0415

    return look_schema


def pack_grid(grid) -> list[int]:
    """405x3 signed-7 corrections -> 405 packed u32 words (grid_1620)."""
    arr = np.asarray(grid, np.int64)
    if arr.shape != (NUM_GRID, 3):
        raise ValueError(f"grid shape {arr.shape} != (405, 3)")
    lo, hi = int(arr.min()), int(arr.max())
    if lo < GRID_LO or hi > GRID_HI:
        raise ValueError(f"grid range [{lo},{hi}] outside signed-7 [{GRID_LO},{GRID_HI}]")
    vals = ((arr[:, 0] & 0x7F) << 16) | ((arr[:, 1] & 0x7F) << 8) | (arr[:, 2] & 0x7F)
    words = np.zeros(NUM_GRID, np.int64)
    words[np.asarray(GRID_PERMUTATION)] = vals
    return [int(w) for w in words]


def unpack_grid(words) -> np.ndarray:
    """405 packed u32 words -> 405x3 signed-7 corrections."""
    w = np.asarray(words, np.int64)
    if w.shape != (NUM_GRID,):
        raise ValueError(f"grid_1620 has {w.size} words, expected {NUM_GRID}")
    w = w[np.asarray(GRID_PERMUTATION)]
    vals = np.stack(((w >> 16) & 0x7F, (w >> 8) & 0x7F, w & 0x7F), axis=1)
    return np.where(vals & 0x40, vals - 0x80, vals)


def _rot_coef(dev):
    """设备域 coef -> 模型域 coef（与 look_schema 写入端 R_{+1} 互逆）。

    设备结果 coef[i] = bundle[(i-1)%4]（两个半区独立，见 docs/30-色彩与训练/14 §6.9），
    因此 c[i] = d[(i-1)%4]。
    """
    d = list(dev)
    return [d[3], d[0], d[1], d[2], d[7], d[4], d[5], d[6]]


def build_recipe(*, matrix_q10, coef8=None, gamma96, grid, look_id: str,
                 name: str, revision: int = 1, defaults: dict | None = None,
                 coef24=None) -> dict:
    """Audit-ready recipe from the fitted integers.

    ``coef24`` (24 ints in base/delta1/delta2 order) switches the output to
    ``zve10-look/2`` and the ``coef`` field is dropped; otherwise the v1
    8-coef recipe is produced.  Fitting/render always stays on the model-domain
    ``coef8``; only the packed entry stores ``coef24``.
    """
    common = dict(
        id=look_id,
        name=name,
        revision=int(revision),
        matrix=[int(v) for v in np.asarray(matrix_q10).ravel()],
        gamma96=[int(v) for v in np.asarray(gamma96).ravel()],
        grid_enabled=True,
        grid_1620=pack_grid(grid),
        defaults=dict(defaults or {}),
    )
    if coef24 is not None:
        return dict(schema=SCHEMA_V2,
                    coef24=[int(v) for v in np.asarray(coef24).ravel()], **common)
    if coef8 is None:
        raise ValueError("coef8 is required for a zve10-look/1 recipe")
    return dict(schema=SCHEMA,
                coef=[int(v) for v in np.asarray(coef8).ravel()], **common)


def encode_entry(recipe: dict) -> tuple[bytes, dict]:
    """Validate the recipe and pack a 2156 B v1 or 2204 B v2 camera entry."""
    schema = _schema()
    canonical = schema.validate_recipe(recipe)
    entry = schema.pack_recipe_entry(canonical)
    if len(entry) not in (ENTRY_SIZE, ENTRY_SIZE_V2):
        raise ValueError(
            f"entry is {len(entry)} bytes, expected {ENTRY_SIZE} (v1) "
            f"or {ENTRY_SIZE_V2} (v2)")
    return entry, canonical


def _decode_common(entry: bytes) -> tuple[bytes, int, int, int, list[int]]:
    body, crc = entry[:-4], struct.unpack_from("<I", entry, len(entry) - 4)[0]
    if zlib.crc32(body) & 0xFFFFFFFF != crc:
        raise ValueError("entry CRC mismatch")
    revision, flags = struct.unpack_from("<II", body, 96)
    grid_words = list(struct.unpack_from("<405I", body, 532))
    if any(int(w) & ~GRID_MASK for w in grid_words):
        raise ValueError("grid_1620 has reserved bits set")
    return body, crc, revision, flags, grid_words


def decode_entry(entry: bytes) -> dict:
    """Independent decode of a v1 (2156 B) or v2 (2204 B) entry."""
    if len(entry) == ENTRY_SIZE:
        body, crc, revision, flags, grid_words = _decode_common(entry)
        return dict(
            version=1,
            id=body[0:32].split(b"\x00")[0].decode("utf-8", "replace"),
            name=body[32:96].split(b"\x00")[0].decode("utf-8", "replace"),
            revision=revision, grid_enabled=bool(flags & 1), crc32=crc,
            matrix=list(struct.unpack_from("<9h", body, 112)),
            # 与 look_schema.pack_recipe_entry 的 R_{+1} 互逆：设备域 -> 模型域。
            coef=_rot_coef(struct.unpack_from("<8h", body, 132)),
            gamma96=list(struct.unpack_from("<96I", body, 148)),
            grid=unpack_grid(grid_words),
        )
    if len(entry) == ENTRY_SIZE_V2:
        body, crc, revision, flags, grid_words = _decode_common(entry)
        if not flags & 2:
            raise ValueError("v2 entry is missing the coef24 flag (bit1)")
        stored = struct.unpack_from("<24h", body, ENTRY_SIZE - 4)
        base = _rot_coef(stored[0:8])
        delta1, delta2 = list(stored[8:16]), list(stored[16:24])
        return dict(
            version=2,
            id=body[0:32].split(b"\x00")[0].decode("utf-8", "replace"),
            name=body[32:96].split(b"\x00")[0].decode("utf-8", "replace"),
            revision=revision, grid_enabled=bool(flags & 1), crc32=crc,
            matrix=list(struct.unpack_from("<9h", body, 112)),
            # 参考态（Δ=0）模型域 coef 即 base；保持与 v1 解码字段同名，
            # 现有参考态渲染路径无需改动。
            coef=base,
            coef24=base + delta1 + delta2,
            gamma96=list(struct.unpack_from("<96I", body, 148)),
            grid=unpack_grid(grid_words),
        )
    raise ValueError(
        f"entry is {len(entry)} bytes, expected {ENTRY_SIZE} (v1) or {ENTRY_SIZE_V2} (v2)")


def _split_metrics(pre, post, target, splits):
    lum = M.luma_mask(target)
    out = {}
    for name, idx in (("all", None), ("train", splits["train"]),
                      ("dev", splits["dev"]), ("test", splits["test"])):
        if idx is None:
            mask = lum
        else:
            keep = np.zeros(len(target), bool)
            keep[idx] = True
            mask = keep & lum
        block = dict(pre=M.evaluate(pre, target, mask), post=M.evaluate(post, target, mask))
        block["qualify"] = M.qualify(block["post"], block["pre"])
        out[name] = block
    return out


def replay(*, matrix_q10, coef8, gamma96, grid, lin, target, splits, grid_model,
           look_id: str, name: str, expected: dict | None = None,
           coef24=None, reference_t=None) -> dict:
    """Encode the fitted params, decode them back, and re-measure every split.

    ``coef24`` (24 ints) switches to a ``zve10-look/2`` entry.  The reference
    state must rebuild the fitted model coef ``coef8`` from
    ``base + rot_model(reference_t)``, so ``reference_t`` is required in that mode.
    """
    recipe = build_recipe(matrix_q10=matrix_q10, coef8=coef8, gamma96=gamma96,
                          grid=grid, look_id=look_id, name=name, coef24=coef24)
    entry, canonical = encode_entry(recipe)
    decoded = decode_entry(entry)

    fitted = dict(matrix_q10=np.asarray(matrix_q10, np.int64).ravel(),
                  coef8=np.asarray(coef8, np.int64).ravel(),
                  gamma96=np.asarray(gamma96, np.int64).ravel(),
                  grid=np.asarray(grid, np.int64))
    equal = dict(
        matrix_q10=bool(np.array_equal(fitted["matrix_q10"], decoded["matrix"])),
        gamma96=bool(np.array_equal(fitted["gamma96"], decoded["gamma96"])),
        grid=bool(np.array_equal(fitted["grid"], decoded["grid"])),
    )

    if coef24 is not None:
        if reference_t is None:
            raise ValueError("reference_t is required for a zve10-look/2 replay")
        rot_model = _schema()._rot_model
        model_coef = np.asarray(
            [int(b) + int(r) for b, r in zip(decoded["coef24"][:8],
                                             rot_model(list(reference_t)))], np.int64)
        equal["coef8"] = bool(np.array_equal(fitted["coef8"], model_coef))
        equal["coef24"] = bool(np.array_equal(
            np.asarray(coef24, np.int64), np.asarray(decoded["coef24"], np.int64)))
    else:
        model_coef = np.asarray(decoded["coef"], np.int64)
        equal["coef8"] = bool(np.array_equal(fitted["coef8"], model_coef))

    pre = ET.student_prefix(lin, decoded["matrix"], decoded["gamma96"], model_coef)
    post = G.apply_grid(pre, decoded["grid"], grid_model)
    measured = _split_metrics(pre, post, target, splits)
    deltas = {}
    if expected:
        deltas = {k: abs(measured[k]["post"]["de00_mean"] - expected[k]["post"]["de00_mean"])
                  for k in ("all", "train", "dev", "test")}
    passed = all(equal.values()) and all(
        measured[k]["qualify"]["passed"] for k in ("train", "dev", "test"))
    if deltas:
        passed = passed and max(deltas.values()) < 1e-9

    schema_tag = "zve10-look/2 entry (2204 B)" if coef24 is not None \
        else "zve10-look/1 entry (2156 B)"
    decoded_out = dict(matrix_q10=decoded["matrix"],
                       gamma96=decoded["gamma96"], grid=decoded["grid"].tolist(),
                       grid_range=[int(decoded["grid"].min()), int(decoded["grid"].max())],
                       coef8=[int(v) for v in model_coef])
    if coef24 is not None:
        decoded_out["coef24"] = [int(v) for v in decoded["coef24"]]
    return dict(
        mode=f"{schema_tag} -> independent decode -> re-measure",
        entry=entry,
        entry_bytes=len(entry), crc32=decoded["crc32"],
        entry_sha256=hashlib.sha256(entry).hexdigest(),
        recipe_sha256=canonical["payload_sha256"],
        grid_permutation="logical->physical (405-entry av-cam table, pipeline/grid_perm.py)",
        decoded=decoded_out,
        equal=equal,
        metrics=measured,
        max_de00_delta=max(deltas.values()) if deltas else None,
        passed=bool(passed),
    )


def write_entry(path, entry: bytes) -> Path:
    out = Path(path).resolve()
    if REPO not in out.parents and out != REPO:
        raise SystemExit(f"entry path must stay under {REPO}: {out}")
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(entry)
    return out
