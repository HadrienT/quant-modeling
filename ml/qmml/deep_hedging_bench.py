"""Lot M10's table: hedges of a short up-and-out call under costs.

    python -m qmml.deep_hedging_bench --trained DIR --config 124-0.02 --out FILE

The one run on the test paths and its verdicts, as
blueprint/wp/25-ml-m10-protocol.md sets them. `--rehearse` runs everything on
the validation paths instead; `--paths` is for a rehearsal only.
"""

from __future__ import annotations

import argparse
import json
import multiprocessing
from functools import partial
from pathlib import Path

import torch

from . import risk
from .barrier import EveryOther, TableBand, table
from .barrier_study import AVERSION, COSTS, EXACT_COSTS, OPTION, STEPS
from .barrier_study import final_jobs, new_policy, outcome, stopped
from .classical_hedges import leland_vol
from .deep_hedging_study import Job, draw
from .deep_hedging_test import compare, holm_passed, terms, within
from .hedging import Policy
from .hedging_table import EXPIRY, SPOT, VOL
from .optimal_barrier_hedge import solve_barrier
from .optimal_hedge import OptimalBand

VALIDATION, TEST = (100_000, 1), (200_000, 20261230)
SHIFTS = (120.0, 121.0, 122.0, 124.0, 126.0, 128.0, 132.0, 136.0, 140.0, 150.0)
STRIDES = (1, 2, 4, 8, 16)
BAND_AVERSIONS = tuple(2.0**k for k in range(-4, 7))
EXACT_AVERSIONS = tuple(2.0 ** (k / 2) for k in range(-6, 7))
ALLOWANCE = 0.03  # H1: about 1 % of the premium
QUANTILES = (0.001, 0.01, 0.05, 0.25, 0.5, 0.75, 0.95, 0.99)
BINS = torch.linspace(-16.0, 8.0, 97, dtype=torch.float64)
VALUES = table(OPTION, STEPS)
PREMIUM = VALUES.read(
    VALUES.prices,
    torch.tensor(0.0, dtype=torch.float64),
    torch.tensor([SPOT], dtype=torch.float64),
).item()
Setting = tuple[float, float]


def shifted(barrier: float, vol: float = VOL):
    moved = type(OPTION)(OPTION.strike, barrier, OPTION.expiry, vol)
    return table(moved, STEPS)


def rule(name: str, cost: float, setting: Setting) -> Policy:
    x, y = setting
    if name == "delta":
        return EveryOther(TableBand(shifted(x)), int(y))
    if name == "Leland":
        vol = leland_vol(VOL, cost, y * EXPIRY / STEPS)
        return EveryOther(TableBand(shifted(x, vol)), int(y))
    if name == "Whalley-Wilmott":
        return TableBand(shifted(x), cost, y)
    return solve_barrier(OPTION, SPOT, STEPS, cost, x)


def settings(name: str) -> list[Setting]:
    if name == "Hodges-Neuberger":
        return [(a, 0.0) for a in EXACT_AVERSIONS]
    seconds = BAND_AVERSIONS if name == "Whalley-Wilmott" else STRIDES
    return [(b, float(y)) for b in SHIFTS for y in seconds]


RULES = ("delta", "Leland", "Whalley-Wilmott", "Hodges-Neuberger")


def validated(
    count: int, args: tuple[str, float, Setting], measure: str = "cvar95"
) -> float:
    """The risk of a rule on the validation paths."""
    torch.set_num_threads(1)
    name, cost, setting = args
    market = draw(STEPS, count, VALIDATION[1])
    pnl, _ = outcome(market, stopped(rule(name, cost, setting)), cost)
    return terms(pnl, measure)[0]


def finer(aversion: float) -> list[Setting]:
    return [(aversion * 2.0 ** (k / 4), 0.0) for k in (-1, 1)]


Score = tuple[torch.Tensor, torch.Tensor]


def trained(job: Job, folder: Path):
    policy = new_policy(job.config)
    policy.load_state_dict(torch.load(folder / f"{job.name}.pt", weights_only=True))
    return policy


def network_outcome(folder: Path, count: int, seed: int, job: Job) -> Score:
    torch.set_num_threads(1)
    return outcome(draw(STEPS, count, seed), trained(job, folder).plan, job.cost)


def exact(cost: float) -> OptimalBand:
    return solve_barrier(OPTION, SPOT, STEPS, cost, AVERSION, 601, 601)


def describe(pnl: torch.Tensor, costs: torch.Tensor) -> dict[str, object]:
    """The P&L with the model premium received."""
    pnl = pnl + PREMIUM
    tail = risk.cvar(pnl, 0.95)
    q = torch.quantile(pnl, torch.tensor(QUANTILES, dtype=pnl.dtype))
    inside = pnl.clamp(BINS[0], BINS[-1])
    return {
        "cvar95": tail.value,
        "error": tail.error,
        "cvar99": risk.cvar(pnl, 0.99).value,
        "mean": pnl.mean().item(),
        "deviation": pnl.std().item(),
        "cost_paid": costs.mean().item(),
        "worst": pnl.min().item(),
        "quantiles": dict(zip(map(str, QUANTILES), q.tolist())),
        "histogram": torch.histogram(inside, BINS).hist.int().tolist(),
    }


def average(rows: list[dict[str, object]]) -> dict[str, object]:
    """Of the seeds' descriptions, figure by figure."""
    n = len(rows)
    out: dict[str, object] = {}
    for key, first in rows[0].items():
        column = [r[key] for r in rows]
        if isinstance(first, dict):
            out[key] = {k: sum(c[k] for c in column) / n for k in first}
        elif isinstance(first, list):
            out[key] = [sum(c[i] for c in column) / n for i in range(len(first))]
        else:
            out[key] = sum(column) / n
    return out


def profile(networks: list, band: OptimalBand) -> dict[str, object]:
    """Edges of the bands near the barrier, next to the model delta. The
    networks are those that do not see the P&L; mean over the seeds."""
    spots = torch.linspace(100.0, 119.9, 200, dtype=torch.float64)
    found: dict[str, object] = {"spots": spots.tolist()}
    for k in (32, 56, 60, 62):
        time = torch.tensor(k * EXPIRY / STEPS, dtype=torch.float64)
        edges = []
        for policy in networks:
            with torch.no_grad():
                low, high = policy.edges(policy.inputs(time, spots))
            if policy.centre:
                values = table(policy.centre, STEPS)
                middle = values.read(values.deltas, time, spots)
                low, high = low + middle, high + middle
            edges.append(torch.stack([low, high]))
        low, high = torch.stack(edges).mean(0)
        best = band.band(k, spots)
        found[str(k)] = {
            "delta": VALUES.read(VALUES.deltas, time, spots).tolist(),
            "network": [low.tolist(), high.tolist()],
            "dynamic programme": [e.tolist() for e in best],
        }
    return found


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trained", type=Path, required=True)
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
    tuning = partial(validated, args.paths or VALIDATION[0])
    jobs = final_jobs(args.config)
    aware = f"{args.config}-aware"

    with multiprocessing.get_context("spawn").Pool(args.processes) as pool:
        work = [(n, c, s) for n in RULES for c in COSTS for s in settings(n)]
        values = dict(zip(work, pool.map(tuning, work, chunksize=1)))

        def best(name: str, cost: float) -> tuple[str, float, Setting]:
            mine = [w for w in values if w[:2] == (name, cost)]
            return min(mine, key=lambda w: values[w])

        more = [
            ("Hodges-Neuberger", c, s)
            for c in COSTS
            for s in finer(best("Hodges-Neuberger", c)[2][0])
        ]
        values.update(zip(more, pool.map(tuning, more, chunksize=1)))
        optima = dict(zip(EXACT_COSTS, pool.map(exact, EXACT_COSTS, chunksize=1)))
        run = partial(network_outcome, args.trained, count, seed)
        outcomes = dict(zip(jobs, pool.map(run, jobs, chunksize=1)))

    market = draw(STEPS, count, seed)

    def networks(config: str, measure: str, cost: float) -> list[Score]:
        return [
            o
            for j, o in outcomes.items()
            if (j.config, j.measure, j.cost) == (config, measure, cost)
        ]

    report: dict[str, object] = {"paths": count, "seed": seed, "premium": PREMIUM}
    measure = f"entropic{AVERSION:g}"
    h1 = {}
    for cost in EXACT_COSTS:
        found = terms(outcome(market, stopped(optima[cost]), cost)[0], measure)
        learned = [terms(p, measure) for p, _ in networks(args.config, measure, cost)]
        gap = compare(learned, found)
        h1[f"{cost:g}"] = {**gap, "optimum": found[0], "passed": within(gap, ALLOWANCE)}
    report["H1"] = h1

    tables: dict[str, dict[str, object]] = {}
    p_values: dict[str, dict[float, float]] = {"H2": {}, "H3": {}, "H4": {}}
    for cost in COSTS:
        rows: dict[str, object] = {}
        scores = {}
        chosen = {name: best(name, cost) for name in RULES}
        candidates = {n: (w[2], rule(*w)) for n, w in chosen.items()}
        candidates["delta, every date"] = (
            (OPTION.barrier, 1.0),
            rule("delta", cost, (OPTION.barrier, 1.0)),
        )
        for name, (setting, policy) in candidates.items():
            pnl, costs = outcome(market, stopped(policy), cost)
            scores[name] = terms(pnl, "cvar95")
            rows[name] = {"setting": setting, **describe(pnl, costs)}
        for name in chosen:
            rows[name]["validation"] = values[chosen[name]] - PREMIUM
        seeds = {
            n: networks(c, "cvar95", cost)
            for n, c in (("network", args.config), ("network, P&L seen", aware))
        }
        for name, runs in seeds.items():
            each = [describe(*r) for r in runs]
            rows[name] = {**average(each), "per_seed": [e["cvar95"] for e in each]}
        blind, seeing = (
            [terms(pnl, "cvar95") for pnl, _ in runs] for runs in seeds.values()
        )
        classical = min(RULES[:3], key=lambda n: values[chosen[n]])
        # Same training seed, same training paths: the last pair is by seed.
        pairs = [(a[0] - b[0], a[1] - b[1]) for a, b in zip(seeing, blind)]
        nothing = (0.0, torch.zeros(count, dtype=torch.float64))
        gaps = {
            "H2": compare(blind, scores[classical]),
            "H3": compare(blind, scores["Hodges-Neuberger"]),
            "H4": compare(pairs, nothing),
        }
        for key, gap in gaps.items():
            p_values[key][cost] = gap["p_not_better"]
        tables[f"{cost:g}"] = {"rows": rows, "best_classical": classical, **gaps}
    for key, p in p_values.items():
        for cost, passed in holm_passed(p).items():
            tables[f"{cost:g}"][key]["passed"] = passed
    report["costs"] = tables
    report["bins"] = BINS.tolist()
    exact_nets = [
        trained(j, args.trained)
        for j in jobs
        if (j.measure, j.cost) == (measure, 0.002)
    ]
    report["profile"] = profile(exact_nets, optima[0.002])
    cvar_nets = [
        trained(j, args.trained)
        for j in jobs
        if (j.config, j.measure, j.cost) == (args.config, "cvar95", 0.002)
    ]
    tuned = rule(*best("Hodges-Neuberger", 0.002))
    report["profile_cvar"] = profile(cvar_nets, tuned)
    args.out.write_text(json.dumps(report) + "\n")
    summary = {
        "H1": h1,
        **{
            c: {
                "cvar95": {n: round(r["cvar95"], 4) for n, r in t["rows"].items()},
                "settings": {n: t["rows"][n]["setting"] for n in RULES},
                **{h: t[h] for h in p_values},
            }
            for c, t in tables.items()
        },
    }
    print(json.dumps(summary, indent=1))


if __name__ == "__main__":
    main()
