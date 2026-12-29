"""Spot paths on which a hedge is replayed (WP 25, part C).

The paths are exogenous: hedging does not move the market. They are drawn
under the pricing measure with zero rates and dividends, so that the spot is
a martingale and no drift is ever estimated (WP 25 section 5.2).
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from typing import Any, Mapping

import torch

from .twin import DTYPE


@dataclass(frozen=True)
class Paths:
    """`times` is (n + 1,), from 0 to the expiry; `spots` is (paths, n + 1)."""

    times: torch.Tensor
    spots: torch.Tensor

    def __post_init__(self) -> None:
        if self.times.ndim != 1 or self.spots.ndim != 2:
            raise ValueError("times must be a vector and spots a matrix")
        if self.spots.shape[1] != self.times.shape[0] or self.times.shape[0] < 2:
            raise ValueError("spots needs one column per time, and at least two")
        if self.spots.shape[0] < 1:
            raise ValueError("no path")
        if self.times[0] != 0 or not bool((self.times.diff() > 0).all()):
            raise ValueError("times must start at 0 and increase")
        if not bool((torch.isfinite(self.spots) & (self.spots > 0)).all()):
            raise ValueError("spots must be positive and finite")

    def to(self, device: str) -> Paths:
        return Paths(self.times.to(device), self.spots.to(device))

    def every(self, stride: int) -> Paths:
        """The same paths seen on one date out of `stride`: compares hedging
        frequencies without changing the draws."""
        steps = self.times.shape[0] - 1
        if stride < 1 or steps % stride != 0:
            raise ValueError(f"stride {stride} does not divide {steps} steps")
        return Paths(self.times[::stride], self.spots[:, ::stride])


def black_scholes(
    paths: int, steps: int, seed: int, spot: float, vol: float, expiry: float
) -> Paths:
    """Exact geometric Brownian paths on a regular grid, zero rates."""
    if paths < 1 or steps < 1 or not (spot > 0 and vol > 0 and expiry > 0):
        raise ValueError("paths, steps, spot, vol and expiry must be positive")
    generator = torch.Generator().manual_seed(seed)
    dt = expiry / steps
    normals = torch.randn(paths, steps, generator=generator, dtype=DTYPE)
    log_returns = -0.5 * vol * vol * dt + vol * math.sqrt(dt) * normals
    start = torch.zeros(paths, 1, dtype=DTYPE)
    spots = spot * torch.exp(torch.cat([start, log_returns.cumsum(1)], dim=1))
    return Paths(torch.linspace(0.0, expiry, steps + 1, dtype=DTYPE), spots)


def from_engine(simulated: Mapping[str, Any]) -> Paths:
    """The result of a `quantmodeling.simulate_*_paths` function.

    The caller simulates with zero rate and dividend: this function cannot
    tell a drift from the draws.
    """
    return Paths(
        torch.as_tensor(simulated["time_grid"], dtype=DTYPE),
        torch.as_tensor(simulated["paths"], dtype=DTYPE),
    )
