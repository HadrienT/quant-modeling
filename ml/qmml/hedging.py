"""P&L of the seller of an option who hedges with the underlying, at a cost.

    PnL = -Z + sum_k delta_k (S_{k+1} - S_k) - c sum_k S_k |delta_k - delta_{k-1}|

for k = 0 .. n - 1, delta_{-1} = 0 (WP 25 section 5.1; Buehler et al. 2018,
eq. 2.1, without the premium). As in their experiments, closing the hedge at
expiry is free unless `cost_at_expiry` is set. Rates are zero.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from typing import Protocol

import torch

from .paths import Paths


class Policy(Protocol):
    """The position to hold from now to the next date.

    A policy receives the dates and spots up to now, never the later ones,
    and the position it holds: under costs, the best trade depends on it.
    """

    def __call__(
        self, times: torch.Tensor, spots: torch.Tensor, held: torch.Tensor
    ) -> torch.Tensor: ...


@dataclass(frozen=True)
class Hedge:
    """One row per path. `positions` is (paths, n), `costs` is paid (>= 0)."""

    pnl: torch.Tensor
    costs: torch.Tensor
    positions: torch.Tensor


def replay(
    paths: Paths,
    payoff: torch.Tensor,
    policy: Policy,
    cost: float,
    cost_at_expiry: bool = False,
) -> Hedge:
    """Hedge a short position in `payoff` along each path.

    `cost` is a fraction of the amount traded, one way. The result stays
    differentiable with respect to what the policy depends on.
    """
    spots = paths.spots
    count, dates = spots.shape
    if payoff.shape != (count,):
        raise ValueError("payoff needs one value per path")
    if not (math.isfinite(cost) and cost >= 0):
        raise ValueError("cost must be a non-negative fraction")
    held = torch.zeros(count, dtype=spots.dtype, device=spots.device)
    gains = torch.zeros_like(held)
    costs = torch.zeros_like(held)
    positions = []
    for k in range(dates - 1):
        target = policy(paths.times[: k + 1], spots[:, : k + 1], held)
        if target.shape != (count,):
            raise ValueError("a policy returns one position per path")
        costs = costs + cost * spots[:, k] * (target - held).abs()
        gains = gains + target * (spots[:, k + 1] - spots[:, k])
        held = target
        positions.append(target)
    if cost_at_expiry:
        costs = costs + cost * spots[:, -1] * held.abs()
    return Hedge(gains - payoff - costs, costs, torch.stack(positions, dim=1))
