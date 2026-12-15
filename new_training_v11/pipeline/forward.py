"""Frozen forward model: stage 1 matrix, stage 2 gamma, stage 3 coef8, stage 4 grid.

Units follow ``edit_truth``: input is white-balanced camera RGB at the 14-bit
front-end scale (0..16383); stage 3 output and the final image are display
sRGB encoded in 0..1.  Only ``coef8`` and the 405 grid are ever fitted; the
matrix and gamma stay at the values stored in the style pack.
"""
from __future__ import annotations

import numpy as np

import edit_truth as ET
import grid405 as G

from .params import Pack


class FrozenForward:
    def __init__(self, pack: Pack, grid_model: str = G.DEFAULT_GRID_MODEL):
        self.pack = pack
        self.grid_model = grid_model

    def stage2(self, lin14: np.ndarray) -> np.ndarray:
        """Stage 1 + 2: matrix_q10 then gamma96, output 0..1."""
        x = np.asarray(lin14, np.float64) / ET.FULL14
        return ET.apply_gamma96(ET.apply_matrix(x, self.pack.matrix_q10), self.pack.gamma96)

    def prefix(self, lin14: np.ndarray, coef8) -> np.ndarray:
        """Stage 1-3 (no grid), output display 0..1."""
        return ET.student_prefix(np.asarray(lin14, np.float64),
                                 self.pack.matrix_q10, self.pack.gamma96, coef8)

    def apply_grid(self, pre: np.ndarray, grid=None) -> np.ndarray:
        grid = self.pack.grid if grid is None else grid
        return G.apply_grid(pre, grid, self.grid_model)

    def __call__(self, lin14: np.ndarray, coef8, grid=None):
        pre = self.prefix(lin14, coef8)
        return pre, self.apply_grid(pre, grid)
