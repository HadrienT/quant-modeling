"""The optimal hedge of a short call for exponential utility, on given dates.

Hodges & Neuberger (1989): with exponential utility the optimal position does
not depend on the wealth, so the problem has two state variables, the spot and
the position held, and dynamic programming solves it. Here in certainty
equivalents rather than utilities, with zero rates and the lognormal steps of
`paths.black_scholes`, so that it is the optimum of the very problem `replay`
simulates (closing at expiry is free):

    Q_k(S, x) = 1/a log E exp(a [G_{k+1}(S', x) - x (S' - S)])
    G_k(S, x) = min_x' Q_k(S, x') + c S |x' - x|,    G_n = payoff.

`price` is the seller's indifference price, G_0(S_0, 0). Q_k is convex in x,
so the minimum keeps x inside a band and otherwise trades to its edge.

Two limits. With lognormal steps the exponential moment is infinite for any
x < 1: this is the optimum for steps truncated at the last quadrature node, as
any finite sample is. And `price` is about 0.002 too high on the call of the
study (a second solver without interpolation, 2026-12-30): the value is convex
in the spot and interpolated linearly. The policies of the two solvers have the
same risk to 0.00002, so a comparison uses the policy's risk, not `price`.
"""

from __future__ import annotations

import math
from dataclasses import dataclass

import numpy as np
import torch

from .classical_hedges import Call
from .twin import DTYPE


@dataclass(frozen=True)
class OptimalBand:
    """A `Policy`: the band of each date, linear in the log spot."""

    price: float
    step: float  # time between two dates
    first_log: float
    log_step: float
    low: torch.Tensor  # (dates, spots)
    high: torch.Tensor

    def band(self, k: int, spot: torch.Tensor) -> tuple[torch.Tensor, torch.Tensor]:
        place = (torch.log(spot) - self.first_log) / self.log_step
        place = place.clamp(0.0, self.low.shape[1] - 1.000001)
        left = place.long()
        weight = place - left
        low, high = (
            torch.lerp(edge[k][left], edge[k][left + 1], weight)
            for edge in (self.low, self.high)
        )
        return low, high

    def __call__(
        self, times: torch.Tensor, spots: torch.Tensor, held: torch.Tensor
    ) -> torch.Tensor:
        low, high = self.band(round(times[-1].item() / self.step), spots[:, -1])
        return torch.minimum(torch.maximum(held, low), high)


def solve(
    call: Call,
    spot: float,
    steps: int,
    cost: float,
    aversion: float,
    spot_points: int = 601,
    position_points: int = 401,
    nodes: int = 24,
) -> OptimalBand:
    """Backward induction on a grid of log spots and positions in [0, 1].

    A short call has its payoff's slope in [0, 1] and the spot is a
    martingale: no position outside [0, 1] can be worth its cost.
    """
    if steps < 1 or not (spot > 0 and cost >= 0 and aversion > 0):
        raise ValueError("steps, spot and aversion must be positive, cost >= 0")
    dt = call.expiry / steps
    deviation = call.vol * math.sqrt(dt)
    reach = 6.0 * call.vol * math.sqrt(call.expiry)
    logs = np.linspace(math.log(spot) - reach, math.log(spot) + reach, spot_points)
    spots = np.exp(logs)
    h = logs[1] - logs[0]
    xs = np.linspace(0.0, 1.0, position_points)
    z, weights = np.polynomial.hermite_e.hermegauss(nodes)
    log_weights = np.log(weights / weights.sum())
    # Next spots: outside the grid the value is continued linearly in the spot,
    # exact far from the strike, where the option is worth 0 or S - K.
    following = logs[:, None] - 0.5 * deviation**2 + deviation * z[None, :]
    place = (following - logs[0]) / h
    left = np.clip(np.floor(place).astype(int), 0, spot_points - 2)
    next_spots = np.exp(following)
    share = (next_spots - spots[left]) / (spots[left + 1] - spots[left])
    moves = next_spots - spots[:, None]

    value = np.repeat(np.maximum(spots - call.strike, 0.0)[:, None], len(xs), axis=1)
    lows = np.empty((steps, spot_points))
    highs = np.empty((steps, spot_points))
    for k in range(steps - 1, -1, -1):
        exponent = None
        for j in range(nodes):
            if k == steps - 1:  # the payoff itself: no error at the strike
                ahead = np.maximum(next_spots[:, j] - call.strike, 0.0)[:, None]
            else:
                i, w = left[:, j], share[:, j][:, None]
                ahead = (1.0 - w) * value[i] + w * value[i + 1]
            term = log_weights[j] + aversion * (ahead - moves[:, j][:, None] * xs)
            exponent = term if exponent is None else np.logaddexp(exponent, term)
        q = exponent / aversion
        # Buy below `low`, where a share saves more than its cost; sell above
        # `high`. The envelopes give G on the grid without a search.
        toll = cost * spots[:, None] * xs
        buy = np.minimum.accumulate((q + toll)[:, ::-1], axis=1)[:, ::-1] - toll
        sell = np.minimum.accumulate(q - toll, axis=1) + toll
        value = np.minimum(buy, sell)
        lows[k] = _argmin(q + toll, xs)
        highs[k] = np.maximum(_argmin(q - toll, xs), lows[k])
    middle = spot_points // 2
    return OptimalBand(
        float(value[middle, 0]),
        dt,
        float(logs[0]),
        float(h),
        torch.as_tensor(lows, dtype=DTYPE),
        torch.as_tensor(highs, dtype=DTYPE),
    )


def _argmin(values: np.ndarray, xs: np.ndarray) -> np.ndarray:
    """Per row, the minimiser of a convex function known on the grid `xs`."""
    j = np.clip(values.argmin(axis=1), 1, len(xs) - 2)
    rows = np.arange(len(values))
    a, b, c = values[rows, j - 1], values[rows, j], values[rows, j + 1]
    curvature = a - 2.0 * b + c
    shift = np.where(curvature > 0, 0.5 * (a - c) / np.maximum(curvature, 1e-300), 0.0)
    return np.clip(xs[j] + np.clip(shift, -1, 1) * (xs[1] - xs[0]), xs[0], xs[-1])
