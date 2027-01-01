"""Lot M10b's trainings: blueprint/wp/25-ml-m10b-protocol.md.

    python -m qmml.barrier_tail_study tune --out DIR
    python -m qmml.barrier_tail_study starts --out FILE
    python -m qmml.barrier_tail_study train --out DIR --config 124-0.02

`starts` counts the trainings that stop trading in their first iterations, with
and without the stable start. Finished trainings are kept in DIR.
"""

from __future__ import annotations

import argparse
import json
import multiprocessing
from functools import partial
from pathlib import Path

import torch

from .barrier_study import (
    AVERSION,
    BATCH,
    CLIP,
    COSTS,
    EXACT_COSTS,
    ITERATIONS,
    OPTION,
    STEPS,
    WARMUP,
    new_policy,
    run,
)
from .deep_hedging_study import Job, draw, measure_of, run_all
from .hedging import replay
from .learned_hedge import TrainingSettings, train

TUNING_ITERATIONS = 3000
SEEDS = (101, 102, 103, 104, 105)
START_SEEDS = range(2000, 2150)
START_ITERATIONS = 150
CHECKED = (4_000, 1)  # validation paths on which a training trades or not
LR = 0.02


def tuning_jobs() -> list[Job]:
    return [
        Job(f"{centre}-{LR:g}", "mix", cost, STEPS, TUNING_ITERATIONS, 0)
        for centre in ("124", "128", "132")
        for cost in (0.01, 0.0005)
    ]


def final_jobs(config: str) -> list[Job]:
    cases = [(f"{config}-aware", "mix", c) for c in COSTS]
    cases += [(config, "mix", c) for c in COSTS]
    cases += [(config, f"entropic{AVERSION:g}", c) for c in EXACT_COSTS]
    return [Job(n, m, c, STEPS, ITERATIONS, s) for s in SEEDS for n, m, c in cases]


class _Enough(Exception):
    pass


def trades(args: tuple[int, bool]) -> bool:
    """Whether a training still trades after `START_ITERATIONS` iterations of
    its full schedule: entropic risk at 1 %, as the one that failed in M10."""
    seed, stable = args
    torch.set_num_threads(1)
    policy = new_policy(f"124-{LR:g}")
    settings = TrainingSettings(ITERATIONS, BATCH, LR, seed=seed)
    if stable:
        settings = TrainingSettings(
            ITERATIONS, BATCH, LR, seed=seed, warmup=WARMUP, clip=CLIP
        )
    drawn = 0

    def some(count: int, path_seed: int):
        nonlocal drawn
        if drawn == START_ITERATIONS:
            raise _Enough
        drawn += 1
        return draw(STEPS, count, path_seed)

    measure = measure_of(f"entropic{AVERSION:g}")
    try:
        train(some, OPTION.payoff, policy, 0.01, measure, settings)
    except _Enough:
        pass
    market = draw(STEPS, *CHECKED)
    with torch.no_grad():
        done = replay(market, OPTION.payoff(market.spots), policy.plan(market), 0.01)
    return bool((done.positions != 0).any())


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stage", choices=["tune", "starts", "train"])
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--config")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--devices", nargs="+", default=["cpu"])
    args = parser.parse_args()
    if args.stage == "train" and not args.config:
        parser.error("train needs --config, the one the tuning chose")
    if args.stage == "starts":
        work = [(s, stable) for s in START_SEEDS for stable in (False, True)]
        with multiprocessing.get_context("spawn").Pool(args.jobs) as pool:
            found = dict(zip(work, pool.map(trades, work, chunksize=1)))
        stopped = {
            name: [s for s in START_SEEDS if not found[(s, stable)]]
            for name, stable in (("as in M10", False), ("stable", True))
        }
        report = {"seeds": len(START_SEEDS), "stopped trading": stopped}
        args.out.write_text(json.dumps(report, indent=1) + "\n")
        return
    jobs = tuning_jobs() if args.stage == "tune" else final_jobs(args.config)
    run_all(jobs, args.out, args.jobs, args.devices, partial(run, stable=True))


if __name__ == "__main__":
    main()
