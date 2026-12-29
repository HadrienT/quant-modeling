"""The classical hedges of a short call under costs: `python -m qmml.hedging_table`.

Each rule's free setting (the rebalancing interval, the aversion) is the one
with the lowest CVaR on the tuning paths; the figures are on other paths.
This is what the learned policy of lot M9 has to beat.
"""

from __future__ import annotations

import torch

from . import paths, risk
from .classical_hedges import Call, Delta, WhalleyWilmott, leland
from .hedging import Hedge, Policy, replay

SPOT, STRIKE, VOL, EXPIRY = 100.0, 100.0, 0.2, 0.25
STEPS = 64  # about one date per trading day
PATHS = 100_000
TUNING_SEED, REPORT_SEED = 1, 2
ALPHA = 0.95
STRIDES = (1, 2, 4, 8, 16, 32)
AVERSIONS = tuple(2.0**k for k in range(-4, 10))
CALL = Call(STRIKE, EXPIRY, VOL)


def rules(cost: float) -> dict[str, dict[str, tuple[int, Policy]]]:
    """For each rule, its settings: a label, the stride and the policy."""
    dt = EXPIRY / STEPS
    return {
        "delta, every date": {"": (1, Delta(CALL))},
        "delta, best interval": {f"{s} d": (s, Delta(CALL)) for s in STRIDES},
        "Leland, best interval": {
            f"{s} d": (s, leland(CALL, cost, s * dt)) for s in STRIDES
        },
        "Whalley-Wilmott": {
            f"a = {a:g}": (1, WhalleyWilmott(CALL, cost, a)) for a in AVERSIONS
        },
    }


def run(market: paths.Paths, stride: int, policy: Policy, cost: float) -> Hedge:
    return replay(market.every(stride), CALL.payoff(market.spots), policy, cost)


def main() -> None:
    torch.set_num_threads(4)
    zero = torch.tensor(0.0, dtype=torch.float64)
    spot = torch.tensor(SPOT, dtype=torch.float64)
    price = CALL.price(zero, spot).item()
    tuning = paths.black_scholes(PATHS, STEPS, TUNING_SEED, SPOT, VOL, EXPIRY)
    report = paths.black_scholes(PATHS, STEPS, REPORT_SEED, SPOT, VOL, EXPIRY)
    print(
        f"Short call: spot {SPOT:g}, strike {STRIKE:g}, vol {VOL:g}, "
        f"{EXPIRY:g} y, {STEPS} dates, {PATHS} paths. Black-Scholes {price:.4f}."
    )
    print(f"CVaR {ALPHA:.0%} of the P&L with the Black-Scholes premium received.\n")
    print("| Cost | Hedge | Setting | CVaR | Standard deviation | Mean cost |")
    print("|---|---|---|---|---|---|")
    for cost in (0.0005, 0.002, 0.01):
        for name, settings in rules(cost).items():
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
