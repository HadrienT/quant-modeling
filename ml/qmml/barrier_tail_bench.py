"""Lot M10b's one test: blueprint/wp/25-ml-m10b-protocol.md.

    python -m qmml.barrier_tail_bench --trained DIR --before DIR --config 124-0.02 --out FILE

DIR `trained` holds the networks of `barrier_tail_study train`, `before` those
of lot M10. `--rehearse` runs everything on the validation paths instead;
`--paths` is for a rehearsal only.
"""

from __future__ import annotations

import argparse
import json
import math
import multiprocessing
from functools import partial
from pathlib import Path

import torch

from . import barrier_study, barrier_tail_study
from .barrier_study import AVERSION, COSTS, EXACT_COSTS, STEPS, outcome, stopped
from .deep_hedging_bench import (
    ALLOWANCE,
    PREMIUM,
    RULES,
    Setting,
    exact,
    finer,
    network_outcome,
    rule,
    settings,
    validated,
)
from .deep_hedging_study import Job, draw
from .deep_hedging_test import T4, compare, holm_passed, terms, within

VALIDATION, TEST = (100_000, 1), (400_000, 20261231)
BEFORE = "124-0.02"
EXTREME = "cvar99.9"
MEASURES = ("mix", "cvar95", "cvar99", EXTREME)
OUTLIER = 0.1  # above the median validation risk of its five seeds
Scored = dict[str, tuple[float, torch.Tensor]]


def scored(pnl: torch.Tensor) -> Scored:
    return {m: terms(pnl, m) for m in MEASURES}


def two_groups(new: list, old: list) -> dict[str, float]:
    """`compare` when both sides are networks trained on different seeds."""
    n = len(old)
    mean = (sum(v for v, _ in old) / n, torch.stack([t for _, t in old]).mean(0))
    gap = compare(new, mean)
    spread = torch.tensor([v for v, _ in old]).std().item() / math.sqrt(n)
    error = math.hypot(gap["half_width"] / T4, spread)
    y = gap["mean"] / error / math.sqrt(4 + (gap["mean"] / error) ** 2)
    p = 0.5 + 0.75 * (y - y**3 / 3)
    return {"mean": gap["mean"], "half_width": T4 * error, "p_not_better": p}


def figures(pnl: torch.Tensor) -> dict[str, float]:
    pnl = pnl + PREMIUM
    found = {m: terms(pnl, m)[0] for m in MEASURES}
    return {**found, "worst": pnl.min().item(), "deviation": pnl.std().item()}


def failed(folder: Path, jobs: list[Job]) -> list[str]:
    """Trainings far above the median of their seeds on the validation paths."""
    risks: dict[tuple, dict[str, float]] = {}
    for j in jobs:
        value = json.loads((folder / f"{j.name}.json").read_text())["validation"]
        risks.setdefault((j.config, j.measure, j.cost), {})[j.name] = value
    out = []
    for group in risks.values():
        middle = torch.tensor(list(group.values())).median().item()
        out += [n for n, v in group.items() if v > middle + OUTLIER]
    return out


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trained", type=Path, required=True)
    parser.add_argument("--before", type=Path, required=True)
    parser.add_argument("--config", required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--rehearse", action="store_true")
    parser.add_argument("--paths", type=int, help="with --rehearse only")
    parser.add_argument("--processes", type=int, default=4)
    args = parser.parse_args()
    if args.paths and not args.rehearse:
        parser.error("the size of the test set is fixed by the protocol")
    torch.multiprocessing.set_sharing_strategy("file_system")
    torch.set_num_threads(args.processes)
    count, seed = VALIDATION if args.rehearse else TEST
    count = args.paths or count
    tuned_on = args.paths or VALIDATION[0]
    jobs = barrier_tail_study.final_jobs(args.config)
    old = [j for j in barrier_study.final_jobs(BEFORE) if j.measure == "cvar95"]
    aware = f"{args.config}-aware"

    with multiprocessing.get_context("spawn").Pool(args.processes) as pool:
        best: dict[tuple[str, str, float], tuple[Setting, float]] = {}
        for measure in ("mix", "cvar95"):
            tuning = partial(validated, tuned_on, measure=measure)
            work = [(n, c, s) for n in RULES for c in COSTS for s in settings(n)]
            values = dict(zip(work, pool.map(tuning, work, chunksize=1)))

            def lowest(name: str, cost: float) -> tuple:
                mine = [w for w in values if w[:2] == (name, cost)]
                return min(mine, key=lambda w: values[w])

            more = [
                ("Hodges-Neuberger", c, s)
                for c in COSTS
                for s in finer(lowest("Hodges-Neuberger", c)[2][0])
            ]
            values.update(zip(more, pool.map(tuning, more, chunksize=1)))
            for name in RULES:
                for cost in COSTS:
                    w = lowest(name, cost)
                    best[(measure, name, cost)] = (w[2], values[w])
        optima = dict(zip(EXACT_COSTS, pool.map(exact, EXACT_COSTS, chunksize=1)))
        after = partial(network_outcome, args.trained, count, seed)
        pnls = {j: o[0] for j, o in zip(jobs, pool.map(after, jobs, chunksize=1))}
        then = partial(network_outcome, args.before, count, seed)
        earlier = {j: o[0] for j, o in zip(old, pool.map(then, old, chunksize=1))}

    market = draw(STEPS, count, seed)
    report: dict[str, object] = {"paths": count, "seed": seed, "premium": PREMIUM}
    report["H1"] = {"outliers": failed(args.trained, jobs)}
    entropic = f"entropic{AVERSION:g}"
    h2 = {}
    for cost in EXACT_COSTS:
        found = terms(outcome(market, stopped(optima[cost]), cost)[0], entropic)
        nets = [
            terms(p, entropic)
            for j, p in pnls.items()
            if (j.measure, j.cost) == (entropic, cost)
        ]
        gap = compare(nets, found)
        h2[f"{cost:g}"] = {**gap, "optimum": found[0], "passed": within(gap, ALLOWANCE)}
    report["H2"] = h2

    tables: dict[str, dict] = {}
    p_values: dict[str, dict[float, float]] = {}
    for cost in COSTS:
        exact_mix = best[("mix", "Hodges-Neuberger", cost)][0]
        exact_95 = best[("cvar95", "Hodges-Neuberger", cost)][0]

        def rule_pnl(name: str, setting: Setting) -> torch.Tensor:
            return outcome(market, stopped(rule(name, cost, setting)), cost)[0]

        rows = {}
        for measure in ("mix", "cvar95"):
            for name in RULES:
                setting = best[(measure, name, cost)][0]
                key = f"{name}, tuned on {measure}"
                rows[key] = {"setting": setting, **figures(rule_pnl(name, setting))}
        by_mix = scored(rule_pnl("Hodges-Neuberger", exact_mix))
        by_95 = scored(rule_pnl("Hodges-Neuberger", exact_95))
        groups = {
            "network": [
                p
                for j, p in pnls.items()
                if (j.config, j.measure, j.cost) == (args.config, "mix", cost)
            ],
            "network, P&L seen": [
                p for j, p in pnls.items() if (j.config, j.cost) == (aware, cost)
            ],
            "M10's network": [
                p for j, p in earlier.items() if (j.config, j.cost) == (BEFORE, cost)
            ],
            "M10's network, P&L seen": [
                p
                for j, p in earlier.items()
                if (j.config, j.cost) == (f"{BEFORE}-aware", cost)
            ],
        }
        scores = {n: [scored(p) for p in ps] for n, ps in groups.items()}
        for name, ps in groups.items():
            each = [figures(p) for p in ps]
            rows[name] = {k: sum(e[k] for e in each) / len(each) for k in each[0]}
            rows[name]["per_seed"] = each

        def of(name: str, measure: str) -> list[tuple[float, torch.Tensor]]:
            return [s[measure] for s in scores[name]]

        blind, seeing = "network", "network, P&L seen"
        nothing = (0.0, torch.zeros(count, dtype=torch.float64))
        pairs = [
            (a[0] - b[0], a[1] - b[1])
            for a, b in zip(of(seeing, "mix"), of(blind, "mix"))
        ]
        gaps = {
            "H3": compare(of(blind, "mix"), by_mix["mix"]),
            "H4": two_groups(of(blind, EXTREME), of("M10's network", EXTREME)),
            "H4, P&L seen": two_groups(
                of(seeing, EXTREME), of("M10's network, P&L seen", EXTREME)
            ),
            "H6": compare(of(blind, EXTREME), by_mix[EXTREME]),
            "H7": compare(pairs, nothing),
        }
        for key, gap in gaps.items():
            p_values.setdefault(key, {})[cost] = gap["p_not_better"]
        h5 = compare(of(blind, "cvar95"), by_95["cvar95"])
        gaps["H5"] = {**h5, "passed": within(h5, ALLOWANCE)}
        tables[f"{cost:g}"] = {"rows": rows, **gaps}
    for key, p in p_values.items():
        for cost, passed in holm_passed(p).items():
            tables[f"{cost:g}"][key]["passed"] = passed
    report["costs"] = tables
    args.out.write_text(json.dumps(report, indent=1) + "\n")
    print(json.dumps(report, indent=1))


if __name__ == "__main__":
    main()
