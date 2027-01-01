"""Conditional value at risk of a P&L, with its Monte-Carlo error."""

from __future__ import annotations

import math
from dataclasses import dataclass

import torch


@dataclass(frozen=True)
class Cvar:
    value: float  # mean loss in the worst 1 - alpha of the paths
    error: float  # one standard error
    var: float  # the loss that starts this tail


def objective(pnl: torch.Tensor, w: torch.Tensor, alpha: float) -> torch.Tensor:
    """Rockafellar & Uryasev (2000): w + E[(-X - w)^+] / (1 - alpha).

    Its minimum over w is the CVaR, reached at the VaR. Convex in w and
    differentiable almost everywhere in the P&L: what a policy is trained on.
    """
    if not 0.0 <= alpha < 1.0:
        raise ValueError("alpha must be in [0, 1)")
    return w + torch.clamp(-pnl - w, min=0.0).mean() / (1.0 - alpha)


def entropic(pnl: torch.Tensor, aversion: float) -> torch.Tensor:
    """1/a log E exp(-a X): the certainty equivalent of exponential utility
    (Buehler et al. 2018, eq. 3.4). Differentiable."""
    if not aversion > 0:
        raise ValueError("aversion must be positive")
    total = torch.logsumexp(-aversion * pnl, 0) - math.log(pnl.shape[0])
    return total / aversion


def cvar(pnl: torch.Tensor, alpha: float) -> Cvar:
    """Empirical CVaR at level alpha (0.95: the worst 5 %).

    The minimum of the objective is reached at an order statistic of the
    losses. The objective is flat to first order there, so the noise of the
    VaR does not enter the error: it is that of a mean at fixed w.
    """
    if not 0.0 <= alpha < 1.0:
        raise ValueError("alpha must be in [0, 1)")
    if pnl.ndim != 1 or pnl.shape[0] < 2 or not bool(torch.isfinite(pnl).all()):
        raise ValueError("pnl must be a finite vector of at least two paths")
    losses = (-pnl.detach()).sort().values
    n = losses.shape[0]
    w = losses[max(math.ceil(alpha * n - 1e-9), 1) - 1]
    terms = w + torch.clamp(losses - w, min=0.0) / (1.0 - alpha)
    return Cvar(terms.mean().item(), terms.std().item() / math.sqrt(n), w.item())
