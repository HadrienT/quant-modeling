"""Hedges of a short call that read the day's implied vol (WP 25, M11).

Forwards are in units of the strike. Everything is measured in units of
`size` = sigma_0 sqrt(T), the deviation of the forward over the life of the
option seen on the day of the sale, so that a quiet and a stressed year weigh
the same. The P&L counts the premium, at the implied vol of that day.

Four rules and the network, all bands (a delta is a band of width zero):

- `delta`: Black-Scholes at the implied vol;
- `leland`: the same at Leland's (1985) vol;
- `whalley_wilmott`: Whalley & Wilmott's (1997) band, one aversion;
- `FittedRule`: their band around Hull & White's (2017, eq. 5) minimum
  variance delta, four coefficients trained like the network;
- `VolBand`: the network, a correction to the Black-Scholes delta and a width.
"""

from __future__ import annotations

import math
from typing import Callable

import torch

from .hedging import Hedge, replay
from .learned_hedge import Measure, TrainingSettings
from .stochastic_vol import VolPaths
from .twin import DTYPE, TwinNetwork

Band = tuple[torch.Tensor, torch.Tensor]
BandRule = Callable[[torch.Tensor, torch.Tensor, torch.Tensor], Band]
NORMAL = math.sqrt(2.0 * math.pi)


def d1(left: torch.Tensor, f: torch.Tensor, vol: torch.Tensor) -> torch.Tensor:
    width = vol * torch.sqrt(left)
    return torch.log(f) / width + 0.5 * width


def premium(market: VolPaths) -> torch.Tensor:
    f, vol, left = market.spots[:, 0], market.vols[:, 0], market.times[-1]
    d = d1(left, f, vol)
    cdf = torch.special.ndtr
    return f * cdf(d) - cdf(d - vol * torch.sqrt(left))


def size(market: VolPaths) -> torch.Tensor:
    return market.vols[:, 0] * torch.sqrt(market.times[-1])


def delta(left, f, vol) -> Band:
    d = torch.special.ndtr(d1(left, f, vol))
    return d, d


def leland(cost: float, dt: float) -> BandRule:
    def rule(left, f, vol) -> Band:
        k = 2.0 * cost  # his round trip, see `classical_hedges.leland_vol`
        more = torch.sqrt(1.0 + math.sqrt(2.0 / math.pi) * k / (vol * math.sqrt(dt)))
        return delta(left, f, vol * more)

    return rule


def _ww_width(left, f, vol, cost: float) -> torch.Tensor:
    """(3 c F Gamma^2 / 2)^(1/3), through the logarithm of gamma."""
    d = d1(left, f, vol)
    gamma = torch.exp(-d * d / 3.0) / (NORMAL * f * vol * torch.sqrt(left)) ** (2 / 3)
    return (1.5 * cost * f) ** (1 / 3) * gamma


class FittedRule(torch.nn.Module):
    """delta + phi(d1) (a + b delta + c delta^2), and the band e^g times
    Whalley & Wilmott's of aversion 1 / `size`."""

    def __init__(self, cost: float):
        super().__init__()
        self.cost = cost
        self.weights = torch.nn.Parameter(torch.zeros(4, dtype=DTYPE))

    def start(self, seed: int) -> None:
        with torch.no_grad():
            self.weights.zero_()

    def forward(self, left, f, vol, unit) -> Band:
        a, b, c, g = self.weights
        d = d1(left, f, vol)
        centre = torch.special.ndtr(d)
        slope = torch.exp(-0.5 * d * d) / NORMAL
        centre = centre + slope * (a + b * centre + c * centre * centre)
        half = torch.exp(g) * _ww_width(left, f, vol, self.cost) * unit ** (1 / 3)
        return centre - half, centre + half


def whalley_wilmott(cost: float, log_width: float) -> FittedRule:
    """`log_width` = -log(aversion) / 3, the aversion being per unit of size."""
    rule = FittedRule(cost)
    with torch.no_grad():
        rule.weights[3] = log_width
    return rule


class VolBand(torch.nn.Module):
    """Centre: the Black-Scholes delta plus a learned correction (Imaki et al.
    2021); edges: a learned half-width. Inputs: the log moneyness over the
    deviation left at the day's vol over the whole life, the root of the share
    of time left, the two combined near expiry, and the log vol."""

    def __init__(self, cost: float, life: float, hidden: int = 32, residual=True):
        super().__init__()
        self.cost, self.life, self.residual = cost, life, residual
        self.net = TwinNetwork(4, 2, hidden, hidden_layers=2)

    def start(self, seed: int) -> None:
        self.net.initialise(torch.Generator().manual_seed(seed))
        with torch.no_grad():
            self.net.linears[-1].bias[1] = -4.0

    def forward(self, left, f, vol, unit) -> Band:
        share = torch.sqrt(left / self.life).expand_as(f)
        x = torch.log(f) / (vol * math.sqrt(self.life))
        inputs = [x, share, torch.tanh(0.5 * x / share), torch.log(vol / 0.2)]
        centre, width = self.net(torch.stack(inputs, -1)).unbind(-1)
        if self.residual:
            centre = centre + delta(left, f, vol)[0]
        half = torch.nn.functional.softplus(width)
        return centre - half, centre + half


def edges(rule, market: VolPaths) -> Band:
    left = market.times[-1] - market.times[:-1]
    f, vol = market.spots[:, :-1], market.vols
    if isinstance(rule, torch.nn.Module):
        return rule(left, f, vol, size(market)[:, None])
    return rule(left, f, vol)


def follow(rule, market: VolPaths, cost: float) -> Hedge:
    """The book of a seller who moves to the nearest edge of the rule's band."""
    low, high = (edge.unbind(1) for edge in edges(rule, market))

    def policy(times, spots, held):
        k = times.shape[0] - 1
        return torch.minimum(torch.maximum(held, low[k]), high[k])

    payoff = torch.clamp(market.spots[:, -1] - 1.0, min=0.0)
    return replay(market, payoff, policy, cost)


def scaled_pnl(rule, market: VolPaths, cost: float) -> torch.Tensor:
    """P&L of the seller over `size`, premium received at the implied vol."""
    return (follow(rule, market, cost).pnl + premium(market)) / size(market)


def fit(
    rule,
    market: VolPaths,
    cost: float,
    measure: Measure,
    settings: TrainingSettings,
    late: Measure | None = None,
) -> list[float]:
    """`learned_hedge.train` on a bank of paths, in batches drawn from it."""
    rule.start(settings.seed)
    optimiser = torch.optim.Adam(rule.parameters(), lr=settings.lr)
    n, losses = settings.iterations, []
    draw = torch.Generator().manual_seed(1_000_003 * (settings.seed + 1))
    count = market.spots.shape[0]
    for i in range(n):
        rows = torch.randint(count, (settings.batch_paths,), generator=draw)
        pnl = scaled_pnl(rule, market.take(rows), cost)
        share = min(max(3.0 * (i + 1) / n - 1.0, 0.0), 1.0) if late else 0.0
        loss = (1.0 - share) * measure(pnl)
        if share > 0.0:
            loss = loss + share * late(pnl)
        optimiser.zero_grad()
        loss.backward()
        torch.nn.utils.clip_grad_norm_(rule.parameters(), settings.clip)
        wave = 0.5 * (1.0 + math.cos(math.pi * i / n))
        rate = settings.final_lr + (settings.lr - settings.final_lr) * wave
        rate *= min(1.0, (i + 1) / (settings.warmup + 1))
        optimiser.param_groups[0]["lr"] = rate
        optimiser.step()
        losses.append(loss.item())
    return losses
