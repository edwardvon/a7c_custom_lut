"""M4-style training pipeline: frozen forward model, swappable targets, fitted parameters.

Layout
    params.py    style-pack loading, hash, ``Pack`` container
    forward.py   frozen stage-1..4 forward (matrix_q10, gamma96, coef8, 405 grid)
    targets.py   what to fit: Edit teacher (regression) or an external .cube
    fit.py       fit coef8, then the integer 405 grid with a tune check
    metrics.py   ΔE76 / RMSE / neutral / skin summaries
    manifest.py  reproducible record of inputs, recipe and exported parameters

``new_training`` stays a flat script directory; this package inserts its parent
into ``sys.path`` so ``import edit_truth`` / ``import grid405`` keep working.
"""
from __future__ import annotations

import sys
from pathlib import Path

_NEW_TRAINING = Path(__file__).resolve().parents[1]
if str(_NEW_TRAINING) not in sys.path:
    sys.path.insert(0, str(_NEW_TRAINING))
