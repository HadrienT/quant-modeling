"""Learned hedges of an up-and-out call (WP 25, lot M10).

The band of `learned_hedge`, with the distance to the barrier as two more
inputs, and stopped at the barrier as every other hedge. `aware` adds the P&L
so far, without the premium: under the CVaR the best policy may depend on it,
while under exponential utility it does not (Hodges & Neuberger 1989).
`centre` puts the band around the model delta of the call with that barrier,
the contract's or one further away as desks do, plus a learned shift: close to
Imaki et al. (2021). Without it nothing gives the network the delta.
"""

from __future__ import annotations

import dataclasses
import math

import torch

from .barrier import UpAndOutCall, table
from .hedging import Policy
from .learned_hedge import BandPolicy
from .paths import Paths


class BarrierBandPolicy(BandPolicy):
    def __init__(
        self,
        option: UpAndOutCall,
        hidden_units: int,
        aware: bool = False,
        centre: float | None = None,
    ):
        self.extra_inputs = 3 if aware else 2
        scale = option.vol * math.sqrt(option.expiry)
        super().__init__(option.strike, option.expiry, scale, hidden_units)
        self.barrier, self.aware = option.barrier, aware
        self.centre = centre and dataclasses.replace(option, barrier=centre)

    def inputs(self, time: torch.Tensor, spot: torch.Tensor) -> torch.Tensor:
        away = torch.log(self.barrier / spot) / self.scale
        left = torch.sqrt(1.0 - time / self.expiry).expand_as(away)
        near = torch.tanh(0.5 * away / left)
        return torch.stack([*self.features(time, spot), away, near], dim=-1)

    def edges(self, inputs: torch.Tensor) -> tuple[torch.Tensor, torch.Tensor]:
        centre, width = self.net(inputs).unbind(-1)
        half = torch.nn.functional.softplus(width)
        return centre - half, centre + half

    def plan(self, market: Paths) -> Policy:
        """The policy on these paths, from their first date to their last."""
        spots = market.spots
        alive = (spots.cummax(1).values < self.barrier)[:, :-1]
        inputs = self.inputs(market.times[:-1], spots[:, :-1])
        middle = torch.zeros_like(inputs[..., 0])
        if self.centre:
            values = table(self.centre, spots.shape[1] - 1).to(spots.device)
            middle = values.every_delta(spots[:, :-1])
        if not self.aware:
            low, high = self.edges(inputs)
            low, high = low + middle, high + middle
            low, high = (low * alive).unbind(1), (high * alive).unbind(1)

            def follow(
                times: torch.Tensor, seen: torch.Tensor, held: torch.Tensor
            ) -> torch.Tensor:
                k = times.shape[0] - 1
                return torch.minimum(torch.maximum(held, low[k]), high[k])

            return follow
        return _Aware(self, inputs, alive, middle)


class _Aware:
    """Follows its own gains, without the trading costs: they are known from
    the trades but the policy cannot read the cost rate."""

    def __init__(
        self,
        policy: BarrierBandPolicy,
        inputs: torch.Tensor,
        alive: torch.Tensor,
        middle: torch.Tensor,
    ):
        self.middle = middle
        self.policy, self.inputs, self.alive = policy, inputs.unbind(1), alive
        self.gains = torch.zeros_like(inputs[:, 0, 0])

    def __call__(
        self, times: torch.Tensor, spots: torch.Tensor, held: torch.Tensor
    ) -> torch.Tensor:
        k = times.shape[0] - 1
        if k:
            self.gains = self.gains + held * (spots[:, -1] - spots[:, -2])
        unit = self.policy.strike * self.policy.scale
        state = torch.cat([self.inputs[k], (self.gains / unit)[:, None]], dim=1)
        low, high = self.policy.edges(state)
        middle = self.middle[:, k]
        target = torch.minimum(torch.maximum(held, low + middle), high + middle)
        return target * self.alive[:, k]
