"""The hedges a learned policy has to beat, for the seller of a call.

Black-Scholes delta, Leland (1985) and Whalley & Wilmott (1997), all with
zero rates and in the Black-Scholes model.
"""

from __future__ import annotations

import math
from dataclasses import dataclass

import torch


@dataclass(frozen=True)
class Call:
    strike: float
    expiry: float
    vol: float

    def __post_init__(self) -> None:
        if not (self.strike > 0 and self.expiry > 0 and self.vol > 0):
            raise ValueError("strike, expiry and vol must be positive")

    def payoff(self, spots: torch.Tensor) -> torch.Tensor:
        return torch.clamp(spots[:, -1] - self.strike, min=0.0)

    def _d1(self, time: torch.Tensor, spot: torch.Tensor) -> torch.Tensor:
        width = self.vol * torch.sqrt(self.expiry - time)
        return torch.log(spot / self.strike) / width + 0.5 * width

    def price(self, time: torch.Tensor, spot: torch.Tensor) -> torch.Tensor:
        d1 = self._d1(time, spot)
        d2 = d1 - self.vol * torch.sqrt(self.expiry - time)
        return spot * torch.special.ndtr(d1) - self.strike * torch.special.ndtr(d2)

    def delta(self, time: torch.Tensor, spot: torch.Tensor) -> torch.Tensor:
        return torch.special.ndtr(self._d1(time, spot))

    def gamma(self, time: torch.Tensor, spot: torch.Tensor) -> torch.Tensor:
        d1 = self._d1(time, spot)
        density = torch.exp(-0.5 * d1 * d1) / math.sqrt(2.0 * math.pi)
        return density / (spot * self.vol * torch.sqrt(self.expiry - time))


@dataclass(frozen=True)
class Delta:
    """Back to the Black-Scholes delta at every date."""

    call: Call

    def __call__(
        self, times: torch.Tensor, spots: torch.Tensor, held: torch.Tensor
    ) -> torch.Tensor:
        return self.call.delta(times[-1], spots[:, -1])


def leland_vol(vol: float, cost: float, dt: float) -> float:
    """Leland (1985), eq. 13, for a short option rebalanced every `dt`:

    sigma_hat^2 = sigma^2 [1 + sqrt(2 / pi) k / (sigma sqrt(dt))].

    His k is the cost of a round trip, so k = 2 c with c the one-way cost.
    """
    if not (vol > 0 and cost >= 0 and dt > 0):
        raise ValueError("vol and dt must be positive, cost non-negative")
    k = 2.0 * cost
    return vol * math.sqrt(1.0 + math.sqrt(2.0 / math.pi) * k / (vol * math.sqrt(dt)))


def leland(call: Call, cost: float, dt: float) -> Delta:
    """The delta at Leland's volatility, at every date."""
    return Delta(Call(call.strike, call.expiry, leland_vol(call.vol, cost, dt)))


@dataclass(frozen=True)
class WhalleyWilmott:
    """No trade inside a band around the delta; outside, trade to its edge.

    Half-width (3 c S Gamma^2 / (2 a))^(1/3): Whalley & Wilmott (1997),
    eq. 3.10 and section 4, with zero rates and no drift; `aversion` a is
    that of the exponential utility, per unit of currency. It is the leading
    order for a small cost and trading at any time: on discrete dates the
    band is only looked at on those dates.
    """

    call: Call
    cost: float
    aversion: float

    def __post_init__(self) -> None:
        if not (self.cost >= 0 and self.aversion > 0):
            raise ValueError("cost must be non-negative and aversion positive")

    def half_width(self, time: torch.Tensor, spot: torch.Tensor) -> torch.Tensor:
        # Gamma^(2/3) from its logarithm: far from the strike near expiry
        # Gamma^2 underflows, and the cube root of 0 has no finite derivative.
        call = self.call
        d1 = call._d1(time, spot)
        scale = math.sqrt(2.0 * math.pi) * spot * call.vol
        scale = scale * torch.sqrt(call.expiry - time)
        gamma_power = torch.exp(-d1 * d1 / 3.0) / scale ** (2.0 / 3.0)
        level = (1.5 * self.cost) ** (1.0 / 3.0) * self.aversion ** (-1.0 / 3.0)
        return level * spot ** (1.0 / 3.0) * gamma_power

    def __call__(
        self, times: torch.Tensor, spots: torch.Tensor, held: torch.Tensor
    ) -> torch.Tensor:
        delta = self.call.delta(times[-1], spots[:, -1])
        width = self.half_width(times[-1], spots[:, -1])
        return torch.minimum(torch.maximum(held, delta - width), delta + width)
