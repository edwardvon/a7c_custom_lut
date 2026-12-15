"""Group-level data split: whole scenes go to train / dev / test.

M4 forbids splitting pixels at random.  Pixels from one scene share illumination,
texture and sensor noise, so a random pixel split leaks the answer into the
tuning set and makes every held-out number optimistic.  Here a group is one ARW
(one captured scene) and every pixel of a group lands in exactly one split:

    train  fit coef8 and the 405 grid
    dev    choose the grid regularizer / candidate, never fit on it
    test   reported once, never used for any decision

Use one ARW per scene.  If two ARWs are the same scene at different exposures,
fold them into one group before calling ``split_groups``.
"""
from __future__ import annotations

import numpy as np


def split_groups(groups, *, train_frac: float = 0.6, dev_frac: float = 0.2,
                 seed: int = 0, min_groups: int = 3) -> dict:
    """Assign whole groups to train/dev/test and return pixel index arrays.

    ``groups`` is a per-pixel label array (e.g. the source ARW).  At least
    ``min_groups`` distinct labels are required and the test split is never
    empty; the function raises ``SystemExit`` with an actionable message rather
    than silently falling back to a leaking pixel split.
    """
    labels = np.asarray(groups)
    uniq, inverse = np.unique(labels, return_inverse=True)
    n = len(uniq)
    if n < min_groups:
        raise SystemExit(
            f"need at least {min_groups} scene groups for a train/dev/test split, "
            f"got {n} ({[str(u) for u in uniq]}); pass more --arw or fold "
            "same-scene exposures into one group")

    order = np.random.default_rng(seed).permutation(n)
    n_train = max(1, int(round(n * train_frac)))
    n_dev = max(1, int(round(n * dev_frac)))
    if n_train + n_dev >= n:  # keep at least one test group
        n_train = max(1, n - 2)
        n_dev = 1
    parts = dict(train=order[:n_train], dev=order[n_train:n_train + n_dev],
                 test=order[n_train + n_dev:])

    out = {}
    for name, idx in parts.items():
        keep = np.zeros(n, bool)
        keep[idx] = True
        out[name] = np.flatnonzero(keep[inverse])
    out["groups"] = {name: [str(uniq[i]) for i in idx] for name, idx in parts.items()}
    return out
