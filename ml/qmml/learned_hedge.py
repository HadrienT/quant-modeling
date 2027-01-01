"""A hedge learned by a network (WP 25, lot M9; Buehler et al. 2018).

The network gives a band, from the spot and the time left; the policy keeps
its position inside the band and otherwise trades to the nearest edge. The
band comes from the theory of proportional costs (Whalley & Wilmott 1997) and
its use as the last layer of a network from Imaki et al. (2021), who centre
theirs on the Black-Scholes delta. Here nothing gives the network the delta:
finding it without costs is a test.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from typing import Callable

import torch

from . import risk
from .hedging import Policy, replay
from .paths import Paths
from .twin import TwinNetwork

Payoff = Callable[[torch.Tensor], torch.Tensor]
Measure = Callable[[torch.Tensor], torch.Tensor]


class NetworkPolicy(torch.nn.Module):
    """One network for all dates, the time being an input (Buehler et al. 2018,
    remark 4.5).

    `scale` is the standard deviation of the log spot at expiry; it only puts
    the inputs at the size of one.
    """

    extra_inputs = 0
    outputs = 1

    def __init__(self, strike: float, expiry: float, scale: float, hidden_units: int):
        super().__init__()
        self.strike, self.expiry, self.scale = strike, expiry, scale
        self.net = TwinNetwork(
            3 + self.extra_inputs, self.outputs, hidden_units, hidden_layers=2
        )

    def start(self, seed: int) -> None:
        """Draw the initial weights."""
        self.net.initialise(torch.Generator().manual_seed(seed))

    def features(self, time: torch.Tensor, spot: torch.Tensor) -> list[torch.Tensor]:
        x = torch.log(spot / self.strike) / self.scale
        left = torch.sqrt(1.0 - time / self.expiry).expand_as(x)
        # The third input is bounded: it grows without limit near expiry.
        return [x, left, torch.tanh(0.5 * x / left)]

    def plan(self, market: Paths) -> Policy:
        """The policy to replay on these paths."""
        return self


class DirectPolicy(NetworkPolicy):
    """The position itself, from the state and the position held: the
    semi-recurrent form of Buehler et al. (2018, section 4.2), with the sigmoid
    output of Abi Jaber & Gerard (2025, section 3.2) for a call."""

    extra_inputs = 1

    def forward(
        self, times: torch.Tensor, spots: torch.Tensor, held: torch.Tensor
    ) -> torch.Tensor:
        inputs = torch.stack([*self.features(times[-1], spots[:, -1]), held], dim=-1)
        return torch.sigmoid(self.net(inputs)[:, 0])


class BandPolicy(NetworkPolicy):
    """A band; inside it nothing is traded, outside the trade stops at its
    nearest edge."""

    outputs = 2

    def start(self, seed: int) -> None:
        self.net.initialise(torch.Generator().manual_seed(seed))
        with torch.no_grad():  # a narrow band
            self.net.linears[-1].bias[1] = -4.0

    def band(
        self, time: torch.Tensor, spot: torch.Tensor
    ) -> tuple[torch.Tensor, torch.Tensor]:
        """Its lower and upper edges, for any shape `time` broadcasts to."""
        inputs = torch.stack(self.features(time, spot), dim=-1)
        centre, width = self.net(inputs).unbind(-1)
        half = torch.nn.functional.softplus(width)
        return centre - half, centre + half

    def plan(self, market: Paths) -> Policy:
        """The same policy with the band computed for all dates at once: it
        does not depend on the position held."""
        low, high = self.band(market.times[:-1], market.spots[:, :-1])
        low, high = low.unbind(1), high.unbind(1)

        def follow(
            times: torch.Tensor, spots: torch.Tensor, held: torch.Tensor
        ) -> torch.Tensor:
            k = times.shape[0] - 1
            return torch.minimum(torch.maximum(held, low[k]), high[k])

        return follow

    def forward(
        self, times: torch.Tensor, spots: torch.Tensor, held: torch.Tensor
    ) -> torch.Tensor:
        low, high = self.band(times[-1], spots[:, -1])
        return torch.minimum(torch.maximum(held, low), high)


def batch_mix(low: float, high: float, weight: float) -> Measure:
    """(1 - weight) CVaR(low) + weight CVaR(high): a spectral measure of risk,
    hence coherent (Acerbi & Simonetti 2002), that counts the far tail more."""
    first, second = batch_cvar(low), batch_cvar(high)

    def measure(pnl: torch.Tensor) -> torch.Tensor:
        return (1.0 - weight) * first(pnl) + weight * second(pnl)

    return measure


def batch_cvar(alpha: float) -> Measure:
    """Rockafellar & Uryasev's objective at the VaR of the batch, where it is
    lowest: the threshold needs no training."""

    def measure(pnl: torch.Tensor) -> torch.Tensor:
        rank = max(math.ceil(alpha * pnl.shape[0] - 1e-9), 1)
        w = torch.kthvalue(-pnl.detach(), rank).values
        return risk.objective(pnl, w, alpha)

    return measure


@dataclass(frozen=True)
class TrainingSettings:
    iterations: int = 2000
    batch_paths: int = 2048
    lr: float = 5e-3
    final_lr: float = 1e-4
    seed: int = 0
    warmup: int = 0  # iterations over which the rate rises from 0 to `lr`
    clip: float = math.inf  # largest norm of the gradient of one iteration


def train(
    draw: Callable[[int, int], Paths],
    payoff: Payoff,
    policy: NetworkPolicy,
    cost: float,
    measure: Measure,
    settings: TrainingSettings = TrainingSettings(),
    device: str = "cpu",
    late: Measure | None = None,
) -> list[float]:
    """Minimise the risk of the P&L; returns the loss at every iteration.

    `draw(paths, seed)` gives new paths at each iteration: there is no
    training set to overfit. Adam, with the learning rate falling along a
    cosine from `lr` to `final_lr`. The first steps of Adam have a direction
    but no measured scale: `warmup` keeps them small (Liu et al. 2020). `clip`
    bounds a batch with an extreme gradient (Pascanu et al. 2013). With `late`,
    the risk moves linearly from `measure` to it over the second third of the
    iterations: an objective made of few paths is met once the hedge is formed.
    The draws and the initial weights come
    from the CPU's generator on every device: a GPU sees the same paths.
    """
    policy.start(settings.seed)
    policy.to(device)
    optimiser = torch.optim.Adam(policy.parameters(), lr=settings.lr)
    cosine = torch.optim.lr_scheduler.CosineAnnealingLR(
        optimiser, settings.iterations, settings.final_lr
    )
    losses = []
    for i in range(settings.iterations):
        seed = 1_000_003 * (settings.seed + 1) + i
        market = draw(settings.batch_paths, seed).to(device)
        pnl = replay(market, payoff(market.spots), policy.plan(market), cost).pnl
        share = min(max(3.0 * (i + 1) / settings.iterations - 1.0, 0.0), 1.0)
        if late is None or share == 0.0:
            loss = measure(pnl)
        else:
            loss = (1.0 - share) * measure(pnl) + share * late(pnl)
        optimiser.zero_grad()
        loss.backward()
        if math.isfinite(settings.clip):
            torch.nn.utils.clip_grad_norm_(policy.parameters(), settings.clip)
        rate = optimiser.param_groups[0]["lr"]
        if i < settings.warmup:
            optimiser.param_groups[0]["lr"] = rate * (i + 1) / (settings.warmup + 1)
        optimiser.step()
        optimiser.param_groups[0]["lr"] = rate
        cosine.step()
        losses.append(loss.detach())
    return torch.stack(losses).tolist()
