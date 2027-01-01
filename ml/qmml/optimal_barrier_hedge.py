"""The optimal hedge of a short up-and-out call for exponential utility.

The dynamic programme of `optimal_hedge` (Hodges & Neuberger 1989), for an
option alive at date k with the spot S below the barrier B:

    Q_k(S, x) = 1/a log ( E[ exp(a [G_{k+1}(S', x) - x (S' - S)]) ; S' < B ]
                        + E[ exp(a [c S' |x|      - x (S' - S)]) ; S' >= B ] )
    G_k(S, x) = min_x' Q_k(S, x') + c S |x' - x|.

At the barrier the position is sold at the usual cost, as `UntilKnockOut`
does, and at expiry closing is free on both sides of the barrier. The two
parts are integrated apart: the integrand jumps at the barrier. The steps are
truncated at `TAIL` deviations, without which the moment of a short position
would be infinite.
"""

from __future__ import annotations

import math

import numpy as np
import torch

from .barrier import TAIL, UpAndOutCall, cubic
from .optimal_hedge import OptimalBand, _argmin
from .twin import DTYPE

POSITIONS = (-6.0, 1.5)


def _panels(start: np.ndarray, end: np.ndarray, nodes: int) -> tuple[np.ndarray, ...]:
    """Gauss-Legendre nodes of [start, end] on each row, and log weights
    including the normal density; an empty interval has weight zero."""
    x, w = np.polynomial.legendre.leggauss(nodes)
    half = 0.5 * np.maximum(end - start, 0.0)[:, None]
    z = start[:, None] + half * (x[None, :] + 1.0)
    with np.errstate(divide="ignore"):
        weights = np.log(half * w) - 0.5 * z * z - 0.5 * math.log(2.0 * math.pi)
    return z, weights


def knocked_out(
    option: UpAndOutCall,
    logs: np.ndarray,
    deviation: float,
    cost: float,
    aversion: float,
    xs: np.ndarray,
    nodes: int,
) -> np.ndarray:
    """log E[exp(a [c S' |x| - x (S' - S)]) ; S' >= B], by spot and position."""
    start = (math.log(option.barrier) - logs) / deviation + 0.5 * deviation
    start = np.clip(start, -TAIL, TAIL)
    z, log_weights = _panels(start, np.full(len(logs), TAIL), nodes)
    spots = np.exp(logs)
    total = np.full((len(logs), len(xs)), -np.inf)
    for j in range(nodes):
        ahead = np.exp(logs + deviation * z[:, j] - 0.5 * deviation**2)
        gain = xs * (ahead - spots)[:, None]
        sale = cost * ahead[:, None] * np.abs(xs)
        term = log_weights[:, j][:, None] + aversion * (sale - gain)
        total = np.logaddexp(total, term)
    return total


def solve_barrier(
    option: UpAndOutCall,
    spot: float,
    steps: int,
    cost: float,
    aversion: float,
    spot_points: int = 301,
    position_points: int = 301,
    nodes: int = 24,
    positions: tuple[float, float] = POSITIONS,
) -> OptimalBand:
    """Backward induction on log spots up to the barrier and on positions."""
    if steps < 1 or not (0 < spot < option.barrier and cost >= 0 and aversion > 0):
        raise ValueError("needs steps >= 1, 0 < spot < barrier, cost >= 0, a > 0")
    deviation = option.vol * math.sqrt(option.expiry / steps)
    reach = 6.0 * option.vol * math.sqrt(option.expiry)
    logs = np.linspace(math.log(spot) - reach, math.log(option.barrier), spot_points)
    h = logs[1] - logs[0]
    spots = np.exp(logs)
    xs = np.linspace(*positions, position_points)
    drift = 0.5 * deviation
    to_barrier = np.clip(
        (math.log(option.barrier) - logs) / deviation + drift, -TAIL, TAIL
    )
    to_strike = np.clip(
        (math.log(option.strike) - logs) / deviation + drift, -TAIL, TAIL
    )
    floor = np.full(spot_points, -TAIL)
    below = _panels(floor, to_barrier, nodes)
    # The payoff has a kink at the strike: the last step has a panel more.
    last = [
        np.concatenate(parts, axis=1)
        for parts in zip(
            _panels(floor, to_strike, nodes), _panels(to_strike, to_barrier, nodes)
        )
    ]

    def next_spot(z: np.ndarray) -> np.ndarray:
        return np.exp(logs + deviation * z - 0.5 * deviation**2)

    value = np.empty((spot_points, position_points))
    lows = np.empty((steps, spot_points))
    highs = np.empty((steps, spot_points))
    # The same at every date, but for the sale, which is free at expiry.
    sold = knocked_out(option, logs, deviation, cost, aversion, xs, nodes)
    sold_free = knocked_out(option, logs, deviation, 0.0, aversion, xs, nodes)
    for k in range(steps - 1, -1, -1):
        final = k == steps - 1
        exponent = sold_free if final else sold
        z, log_weights = last if final else below
        for j in range(z.shape[1]):
            ahead = next_spot(z[:, j])
            if final:
                owed = np.maximum(ahead - option.strike, 0.0)[:, None]
            else:
                owed = cubic(value, (np.log(ahead) - logs[0]) / h)
            gain = xs * (ahead - spots)[:, None]
            term = log_weights[:, j][:, None] + aversion * (owed - gain)
            exponent = np.logaddexp(exponent, term)
        q = exponent / aversion
        toll = cost * spots[:, None] * xs
        buy = np.minimum.accumulate((q + toll)[:, ::-1], axis=1)[:, ::-1] - toll
        sell = np.minimum.accumulate(q - toll, axis=1) + toll
        value = np.minimum(buy, sell)
        lows[k] = _argmin(q + toll, xs)
        highs[k] = np.maximum(_argmin(q - toll, xs), lows[k])
    start = np.array([(math.log(spot) - logs[0]) / h])
    price = cubic(value, start)[0]
    return OptimalBand(
        float(np.interp(0.0, xs, price)),
        option.expiry / steps,
        float(logs[0]),
        float(h),
        torch.as_tensor(lows, dtype=DTYPE),
        torch.as_tensor(highs, dtype=DTYPE),
    )
