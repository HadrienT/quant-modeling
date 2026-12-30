"""An up-and-out call seen on the hedging dates only, and its hedges (WP 25,
lot M10).

The model price has no closed form on discrete dates. It is computed by
quadrature from one date to the next, and the hedges read their delta in the
resulting table. Zero rates, Black-Scholes.
"""

from __future__ import annotations

import functools
import math
from dataclasses import dataclass

import numpy as np
import torch

from .hedging import Policy
from .twin import DTYPE

TAIL = 8.0  # standard deviations of one step kept by the quadratures


@dataclass(frozen=True)
class UpAndOutCall:
    """Worth (S_T - K)^+ unless the spot is at the barrier or above it on one
    of the dates after the first, expiry included."""

    strike: float
    barrier: float
    expiry: float
    vol: float

    def __post_init__(self) -> None:
        if not (0 < self.strike < self.barrier and self.expiry > 0 and self.vol > 0):
            raise ValueError("needs 0 < strike < barrier, expiry > 0 and vol > 0")

    def payoff(self, spots: torch.Tensor) -> torch.Tensor:
        alive = spots[:, 1:].amax(1) < self.barrier
        return torch.clamp(spots[:, -1] - self.strike, min=0.0) * alive


@dataclass(frozen=True)
class UntilKnockOut:
    """Any policy, stopped at the barrier: nothing is left to hedge, and the
    position is sold on that date, at the usual cost."""

    policy: Policy
    barrier: float

    def __call__(
        self, times: torch.Tensor, spots: torch.Tensor, held: torch.Tensor
    ) -> torch.Tensor:
        alive = spots.amax(1) < self.barrier
        return torch.where(alive, self.policy(times, spots, held), 0.0)


def cubic(values: np.ndarray, place: np.ndarray) -> np.ndarray:
    """Local cubic interpolation along the first axis of `values`, known at
    0, 1, 2, ...; constant below 0 and cubic up to the last point."""
    place = np.maximum(place, 0.0)
    left = np.clip(np.floor(place).astype(int), 1, values.shape[0] - 3)
    u = place - left
    if values.ndim == 2:
        u = u[:, None]
    return (
        -u * (u - 1) * (u - 2) / 6 * values[left - 1]
        + (u + 1) * (u - 1) * (u - 2) / 2 * values[left]
        - (u + 1) * u * (u - 2) / 2 * values[left + 1]
        + (u + 1) * u * (u - 1) / 6 * values[left + 2]
    )


def alive_nodes(
    logs: np.ndarray, barrier: float, deviation: float, nodes: int
) -> tuple[np.ndarray, np.ndarray]:
    """For each log spot, normal draws that stay below the barrier at the next
    date, and their weights: the integrand is smooth there, so Gauss-Legendre
    converges fast although the value jumps at the barrier."""
    ends = (math.log(barrier) - logs) / deviation + 0.5 * deviation
    ends = np.clip(ends, -TAIL, TAIL)
    x, w = np.polynomial.legendre.leggauss(nodes)
    half = 0.5 * (ends + TAIL)[:, None]
    z = -TAIL + half * (x[None, :] + 1.0)
    return z, half * w * np.exp(-0.5 * z * z) / math.sqrt(2.0 * math.pi)


@dataclass(frozen=True)
class Table:
    """Price, delta and gamma on (dates, log spots), linear between them."""

    step: float
    first_log: float
    log_step: float
    prices: torch.Tensor
    deltas: torch.Tensor
    gammas: torch.Tensor

    def to(self, device: str | torch.device) -> Table:
        moved = (x.to(device) for x in (self.prices, self.deltas, self.gammas))
        return Table(self.step, self.first_log, self.log_step, *moved)

    def every_delta(self, spots: torch.Tensor) -> torch.Tensor:
        """The deltas along paths, one column per date but the last."""
        place = (torch.log(spots) - self.first_log) / self.log_step
        place = place.clamp(0.0, self.deltas.shape[1] - 1.000001)
        left = place.long()
        dates = torch.arange(spots.shape[1], device=spots.device)
        return torch.lerp(
            self.deltas[dates, left], self.deltas[dates, left + 1], place - left
        )

    def read(
        self, values: torch.Tensor, time: torch.Tensor, spot: torch.Tensor
    ) -> torch.Tensor:
        place = (torch.log(spot) - self.first_log) / self.log_step
        place = place.clamp(0.0, values.shape[1] - 1.000001)
        left = place.long()
        row = values[round(time.item() / self.step)]
        return torch.lerp(row[left], row[left + 1], place - left)


@functools.lru_cache(maxsize=256)
def table(
    option: UpAndOutCall, steps: int, spot_points: int = 1201, nodes: int = 64
) -> Table:
    """The model's values at each date but the last, for an option alive."""
    dt = option.expiry / steps
    deviation = option.vol * math.sqrt(dt)
    width = 8.0 * option.vol * math.sqrt(option.expiry)
    logs = np.linspace(
        math.log(option.strike) - width, math.log(option.barrier), spot_points
    )
    h = logs[1] - logs[0]
    spots = np.exp(logs)
    z, weights = alive_nodes(logs, option.barrier, deviation, nodes)
    following = logs[:, None] - 0.5 * deviation**2 + deviation * z
    place = (following - logs[0]) / h
    prices = np.empty((steps, spot_points))
    # The payoff has a kink at the strike: on the last step, split there.
    prices[-1] = _last_step(option, spots, deviation)
    for k in range(steps - 2, -1, -1):
        values = cubic(prices[k + 1], place.ravel()).reshape(place.shape)
        prices[k] = (weights * values).sum(1)
    slope = np.gradient(prices, h, axis=1, edge_order=2)
    bend = np.gradient(slope, h, axis=1, edge_order=2)
    return Table(
        dt,
        float(logs[0]),
        float(h),
        torch.as_tensor(prices, dtype=DTYPE),
        torch.as_tensor(slope / spots, dtype=DTYPE),
        torch.as_tensor((bend - slope) / spots**2, dtype=DTYPE),
    )


def _last_step(option: UpAndOutCall, spots: np.ndarray, deviation: float) -> np.ndarray:
    """One date before expiry: a call spread less a digital, in closed form."""

    def above(level: float) -> tuple[np.ndarray, np.ndarray]:
        d1 = np.log(spots / level) / deviation + 0.5 * deviation
        both = torch.special.ndtr(torch.as_tensor(np.stack([d1, d1 - deviation])))
        return both[0].numpy(), both[1].numpy()

    (share_k, cash_k), (share_b, cash_b) = above(option.strike), above(option.barrier)
    return spots * (share_k - share_b) - option.strike * (cash_k - cash_b)


@dataclass(frozen=True)
class TableBand:
    """The table's delta, with a band of half-width
    (3 c S Gamma^2 / (2 a))^(1/3) around it: Whalley & Wilmott (1997),
    eq. 3.10, whatever the sign of gamma. `cost` 0: the delta itself."""

    values: Table
    cost: float = 0.0
    aversion: float = 1.0

    def __call__(
        self, times: torch.Tensor, spots: torch.Tensor, held: torch.Tensor
    ) -> torch.Tensor:
        time, spot = times[-1], spots[:, -1]
        delta = self.values.read(self.values.deltas, time, spot)
        if self.cost == 0.0:
            return delta
        gamma = self.values.read(self.values.gammas, time, spot)
        width = 1.5 * self.cost / self.aversion * spot * gamma * gamma
        width = width ** (1.0 / 3.0)
        return torch.minimum(torch.maximum(held, delta - width), delta + width)


@dataclass(frozen=True)
class EveryOther:
    """A policy that only trades on one date out of `stride`; the barrier is
    still watched on every date."""

    policy: Policy
    stride: int

    def __call__(
        self, times: torch.Tensor, spots: torch.Tensor, held: torch.Tensor
    ) -> torch.Tensor:
        if (times.shape[0] - 1) % self.stride:
            return held
        return self.policy(times, spots, held)
