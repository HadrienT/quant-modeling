"""Lot M9, after its results: the network against Hodges and Neuberger's rule
with the aversion chosen on a finer grid than the powers of two of the test.

    python -m qmml.hodges_neuberger_aversions --trained DIR --out FILE

Not a run of the protocol: the test paths have been used, so the comparison is
also made on fresh ones. The aversions are chosen on the validation paths.
"""

from __future__ import annotations

import argparse
import json
import multiprocessing
from pathlib import Path

import torch

from .deep_hedging_study import draw, final_jobs
from .deep_hedging_test import COSTS, STEPS, TEST, VALIDATION
from .deep_hedging_test import compare, hedge, score, solved, terms

AVERSIONS = {
    0.0005: (2.5, 3.0, 3.5, 4.0, 5.0, 6.0),
    0.002: (2.0, 2.5, 3.0, 3.5, 4.0, 5.0),
    0.01: (1.5, 2.0, 2.5, 3.0, 3.5, 4.0),
}
FRESH = (200_000, 555001)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trained", type=Path, required=True)
    parser.add_argument("--config", default="band-2048-0.02")
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--processes", type=int, default=4)
    args = parser.parse_args()
    torch.multiprocessing.set_sharing_strategy("file_system")
    torch.set_num_threads(args.processes)
    jobs = [j for j in final_jobs(args.config) if j.measure == "cvar95" and j.cost]
    grid = [(c, a, 301, 201) for c in COSTS for a in AVERSIONS[c]]
    sets = {"test": TEST, "fresh": FRESH}
    work = [(j, args.trained, *s) for s in sets.values() for j in jobs]
    with multiprocessing.get_context("spawn").Pool(args.processes) as pool:
        bands = dict(zip(grid, pool.map(solved, grid, chunksize=1)))
        scores = [s for _, s in pool.map(score, work, chunksize=1)]
    validation = draw(STEPS, *VALIDATION)
    markets = {name: draw(STEPS, *s) for name, s in sets.items()}
    report: dict[str, dict[str, object]] = {}
    for cost in COSTS:
        values = {
            a: terms(hedge(validation, bands[(cost, a, 301, 201)], cost).pnl, "cvar95")[
                0
            ]
            for a in AVERSIONS[cost]
        }
        best = min(values, key=lambda a: values[a])
        entry: dict[str, object] = {"validation": values, "aversion": best}
        for i, (name, market) in enumerate(markets.items()):
            rule = terms(
                hedge(market, bands[(cost, best, 301, 201)], cost).pnl, "cvar95"
            )
            ours = scores[i * len(jobs) : (i + 1) * len(jobs)]
            networks = [s[:2] for j, s in zip(jobs, ours) if j.cost == cost]
            entry[name] = {"rule": rule[0], **compare(networks, rule)}
        report[f"{cost:g}"] = entry
    args.out.write_text(json.dumps(report, indent=1) + "\n")
    print(json.dumps(report, indent=1))


if __name__ == "__main__":
    main()
