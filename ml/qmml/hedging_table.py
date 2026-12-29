"""The classical hedges of a short call under costs: `python -m qmml.hedging_table`.

`--steps 256` lets every rule trade four times a day instead of once.

Each rule's free setting (the rebalancing interval, the aversion) is the one
with the lowest CVaR on the tuning paths; the figures are on other paths.
This is what the learned policy of lot M9 has to beat.
"""

from __future__ import annotations

import argparse

import torch

from . import paths, risk
from .classical_hedges import Call, Delta, WhalleyWilmott, leland
from .hedging import Hedge, Policy, replay

SPOT, STRIKE, VOL, EXPIRY = 100.0, 100.0, 0.2, 0.25
DAYS = 64  # trading days to expiry
PATHS = 100_000
TUNING_SEED, REPORT_SEED = 1, 2
ALPHA = 0.95
AVERSIONS = tuple(2.0**k for k in range(-4, 10))
CALL = Call(STRIKE, EXPIRY, VOL)


def rules(cost: float, steps: int) -> dict[str, dict[str, tuple[int, Policy]]]:
    """For each rule, its settings: a label, the stride and the policy."""
    dt = EXPIRY / steps
    strides = {}
    stride = 1
    while stride < steps:
        strides[f"{stride * DAYS / steps:g} d"] = stride
        stride *= 2
    return {
        "delta, every date": {"": (1, Delta(CALL))},
        "delta, best interval": {d: (s, Delta(CALL)) for d, s in strides.items()},
        "Leland, best interval": {
            d: (s, leland(CALL, cost, s * dt)) for d, s in strides.items()
        },
        "Whalley-Wilmott": {
            f"a = {a:g}": (1, WhalleyWilmott(CALL, cost, a)) for a in AVERSIONS
        },
    }


def run(market: paths.Paths, stride: int, policy: Policy, cost: float) -> Hedge:
    return replay(market.every(stride), CALL.payoff(market.spots), policy, cost)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--steps", type=int, default=DAYS)
    parser.add_argument("--paths", type=int, default=PATHS)
    parser.add_argument("--threads", type=int, default=4)
    args = parser.parse_args()
    steps, count = args.steps, args.paths
    torch.set_num_threads(args.threads)
    zero = torch.tensor(0.0, dtype=torch.float64)
    spot = torch.tensor(SPOT, dtype=torch.float64)
    price = CALL.price(zero, spot).item()
    tuning = paths.black_scholes(count, steps, TUNING_SEED, SPOT, VOL, EXPIRY)
    report = paths.black_scholes(count, steps, REPORT_SEED, SPOT, VOL, EXPIRY)
    print(
        f"Short call: spot {SPOT:g}, strike {STRIKE:g}, vol {VOL:g}, "
        f"{EXPIRY:g} y, {steps} dates, {count} paths. Black-Scholes {price:.4f}."
    )
    print(f"CVaR {ALPHA:.0%} of the P&L with the Black-Scholes premium received.\n")
    print("| Cost | Hedge | Setting | CVaR | Standard deviation | Mean cost |")
    print("|---|---|---|---|---|---|")
    for cost in (0.0005, 0.002, 0.01):
        for name, settings in rules(cost, steps).items():
            label = min(
                settings,
                key=lambda s: risk.cvar(
                    run(tuning, *settings[s], cost).pnl, ALPHA
                ).value,
            )
            hedge = run(report, *settings[label], cost)
            pnl = hedge.pnl + price
            tail = risk.cvar(pnl, ALPHA)
            print(
                f"| {cost:.2%} | {name} | {label} | {tail.value:.3f} ± {tail.error:.3f}"
                f" | {pnl.std().item():.3f} | {hedge.costs.mean().item():.3f} |"
            )


if __name__ == "__main__":
    main()
