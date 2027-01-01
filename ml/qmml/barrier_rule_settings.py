"""Lot M10, after its results: were the rules the network beat well tuned?

    python -m qmml.barrier_rule_settings --out FILE

Whalley-Wilmott and the dynamic programme on finer settings and grids than the
test's, scored on the validation paths where the settings are chosen. An upper
bound of what a finer tuning could have taken from the network's lead.
"""

from __future__ import annotations

import argparse
import json
import multiprocessing
from functools import partial
from pathlib import Path

import torch

from . import risk
from .barrier_study import COSTS, OPTION, STEPS, outcome, stopped
from .deep_hedging_bench import PREMIUM, VALIDATION, validated
from .deep_hedging_study import draw
from .hedging_table import SPOT
from .optimal_barrier_hedge import solve_barrier

SHIFTS = {
    0.0005: (124.0, 125.0, 126.0, 127.0, 128.0),
    0.002: (126.0, 127.0, 128.0, 130.0),
    0.01: (126.0, 127.0, 128.0, 130.0),
}
AVERSIONS = {
    0.0005: (32.0, 64.0, 90.5, 128.0, 256.0),
    0.002: (16.0, 22.6, 32.0, 45.3),
    0.01: (2.0, 2.8, 4.0, 5.7),
}
EXACT = {
    0.0005: (1.2, 2.0**0.5, 1.7),
    0.002: (1.5, 2.0**0.75, 1.9),
    0.01: (1.8, 2.0, 2.2),
}


def fine(args: tuple[float, float]) -> float:
    torch.set_num_threads(1)
    cost, aversion = args
    policy = solve_barrier(OPTION, SPOT, STEPS, cost, aversion, 601, 751, 32)
    pnl, _ = outcome(draw(STEPS, *VALIDATION), stopped(policy), cost)
    return risk.cvar(pnl, 0.95).value


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--processes", type=int, default=4)
    args = parser.parse_args()
    band = [
        ("Whalley-Wilmott", c, (b, a))
        for c in COSTS
        for b in SHIFTS[c]
        for a in AVERSIONS[c]
    ]
    exact = [(c, a) for c in COSTS for a in EXACT[c]]
    with multiprocessing.get_context("spawn").Pool(args.processes) as pool:
        bands = zip(band, pool.map(partial(validated, VALIDATION[0]), band))
        bands = [(w[1], w[2], v - PREMIUM) for w, v in bands]
        optima = [
            (c, a, v - PREMIUM) for (c, a), v in zip(exact, pool.map(fine, exact, 1))
        ]
    report = {}
    for cost in COSTS:
        ww = min((r for r in bands if r[0] == cost), key=lambda r: r[2])
        hn = min((r for r in optima if r[0] == cost), key=lambda r: r[2])
        report[f"{cost:g}"] = {
            "Whalley-Wilmott": {"setting": ww[1], "cvar95": ww[2]},
            "Hodges-Neuberger": {"aversion": hn[1], "cvar95": hn[2]},
        }
    args.out.write_text(json.dumps(report, indent=1) + "\n")
    print(json.dumps(report, indent=1))


if __name__ == "__main__":
    main()
