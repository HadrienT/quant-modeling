"""Lot M10, after its results: the extreme losses, seed by seed.

    python -m qmml.barrier_tails --trained DIR --config 124-0.02 --out FILE

On the test paths again, after the fact: the figures of the test for each
training seed, which `deep_hedging_bench` averages. And on fresh paths, what
the worst path in a thousand is made of: gains while long, gains while short,
payoff paid.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path
from typing import Callable

import torch

from . import risk
from .barrier_study import CHUNK, COSTS, OPTION, STEPS, final_jobs, stopped
from .deep_hedging_bench import PREMIUM, TEST, rule, trained
from .deep_hedging_study import draw
from .hedging import Policy, replay
from .paths import Paths

FRESH = (200_000, 777001)
WORST = 0.001


def tail(
    market: Paths, plan: Callable[[Paths], Policy], cost: float
) -> dict[str, float]:
    parts = []
    for spots in market.spots.split(CHUNK):
        some = Paths(market.times, spots)
        payoff = OPTION.payoff(spots)
        with torch.no_grad():
            done = replay(some, payoff, plan(some), cost)
        gains = done.positions * spots.diff(dim=1)
        parts.append(
            (
                done.pnl + PREMIUM,
                (gains * (done.positions > 0)).sum(1),
                (gains * (done.positions < 0)).sum(1),
                payoff,
                done.positions.min(1).values,
            )
        )
    pnl, long, short, payoff, lowest = (torch.cat(x) for x in zip(*parts))
    worst = pnl <= torch.quantile(pnl, WORST)
    return {
        "cvar95": risk.cvar(pnl, 0.95).value,
        "cvar99": risk.cvar(pnl, 0.99).value,
        "worst": pnl.min().item(),
        "lowest_position": lowest.min().item(),
        "worst_paths_gains_long": long[worst].mean().item(),
        "worst_paths_gains_short": short[worst].mean().item(),
        "worst_paths_payoff": payoff[worst].mean().item(),
        "worst_path_gain_short": short[pnl.argmin()].item(),
        "worst_path_payoff": payoff[pnl.argmin()].item(),
    }


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trained", type=Path, required=True)
    parser.add_argument("--config", required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--threads", type=int, default=2)
    args = parser.parse_args()
    torch.set_num_threads(args.threads)
    test = json.loads((args.out.parent / "test.json").read_text())
    jobs = [j for j in final_jobs(args.config) if j.measure == "cvar95"]
    report: dict[str, dict[str, object]] = {}
    for name, draws in (("test", TEST), ("fresh", FRESH)):
        market = draw(STEPS, *draws)
        for cost in COSTS:
            aversion = test["costs"][f"{cost:g}"]["rows"]["Hodges-Neuberger"]
            exact = rule("Hodges-Neuberger", cost, tuple(aversion["setting"]))
            rows = {"Hodges-Neuberger": tail(market, stopped(exact), cost)}
            for j in jobs:
                if j.cost == cost:
                    kind = "aware" if "aware" in j.config else "network"
                    plan = trained(j, args.trained).plan
                    rows[f"{kind}, seed {j.seed}"] = tail(market, plan, cost)
            report.setdefault(name, {})[f"{cost:g}"] = rows
    args.out.write_text(json.dumps(report, indent=1) + "\n")


if __name__ == "__main__":
    main()
