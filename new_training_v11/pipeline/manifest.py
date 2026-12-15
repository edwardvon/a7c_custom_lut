"""Reproducible manifest: inputs, recipe, fitted parameters and acceptance metrics."""
from __future__ import annotations

import hashlib
import json
import subprocess
from pathlib import Path

import numpy as np

REPO = Path(__file__).resolve().parents[2]


def sha256_file(path) -> str:
    """Streaming SHA-256 of one input/output file."""
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def git_state(repo: Path = REPO) -> dict:
    """Commit id and dirty flag of the working tree the run was produced from."""
    try:
        commit = subprocess.run(
            ["git", "-C", str(repo), "rev-parse", "HEAD"],
            capture_output=True, text=True, check=True).stdout.strip()
        status = subprocess.run(
            ["git", "-C", str(repo), "status", "--porcelain"],
            capture_output=True, text=True, check=True).stdout.strip()
        return dict(commit=commit, dirty=bool(status))
    except (OSError, subprocess.CalledProcessError) as exc:  # git absent / not a repo
        return dict(commit=None, dirty=None, error=str(exc))


def _plain(value):
    if isinstance(value, np.ndarray):
        return value.tolist()
    if isinstance(value, np.integer):
        return int(value)
    if isinstance(value, np.floating):
        return float(value)
    if isinstance(value, dict):
        return {k: _plain(v) for k, v in value.items()}
    if isinstance(value, (list, tuple)):
        return [_plain(v) for v in value]
    return value


def build_manifest(*, style: str, pack, target: dict, recipe: dict, data: dict,
                   frames: list, fit: dict, metrics: dict, replay: dict,
                   provenance: dict | None = None) -> dict:
    fitted = dict(coef8=fit["coef8"], fit_rms=fit["fit_rms"], grid=fit["grid"],
                  grid_range=fit["grid_range"], best_lam=fit["best_lam"],
                  grid_model=fit["grid_model"], chosen=fit["chosen"],
                  tune=fit["tune"], alternatives=fit["alternatives"])
    if "base" in fit:
        fitted["base"] = fit["base"]
    if fit.get("polish"):
        fitted["polish"] = fit["polish"]
    if "integer_search" in fit:
        fitted["integer_search"] = fit["integer_search"]
    if fit.get("refine"):
        fitted["refine"] = fit["refine"]
    return _plain(dict(
        style=style,
        pack=dict(source=pack.source, hash=pack.hash(),
                  edit_version=pack.edit_version,
                  edit_arm64_sha256=pack.edit_sha),
        target=target,
        data=data,
        recipe=recipe,
        frames=frames,
        fit=fitted,
        metrics=metrics,
        replay=replay,
        provenance=provenance or {},
        export=dict(matrix_q10=fit.get("matrix_q10", pack.matrix_q10),
                    gamma96=fit.get("gamma96", pack.gamma96),
                    coef8=fit["coef8"], grid=fit["grid"]),
    ))


def write_manifest(path, data: dict) -> Path:
    out = Path(path).resolve()
    if REPO not in out.parents and out != REPO:
        raise SystemExit(f"manifest path must stay under {REPO}: {out}")
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(data, indent=2), encoding="utf-8")
    return out
