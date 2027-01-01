"""Lot M10's trainings: blueprint/wp/25-ml-m10-protocol.md.

    python -m qmml.barrier_study tune --out DIR
    python -m qmml.barrier_study train --out DIR --config 124-0.02

A configuration is the barrier whose model delta centres the band and the
learning rate. Finished trainings are kept in DIR.
"""

from __future__ import annotations

import argparse
import itertools
import json
import time
from dataclasses import asdict, replace
from pathlib import Path
from typing import Callable

import torch

from .barrier import UntilKnockOut, UpAndOutCall
from .deep_hedging_study import VALIDATION, Job, draw, measure_of, run_all
from .hedging import Policy, replay
from .hedging_table import EXPIRY, STRIKE, VOL
from .learned_barrier_hedge import BarrierBandPolicy
from .learned_hedge import TrainingSettings, batch_cvar, batch_mix, train
from .paths import Paths

OPTION = UpAndOutCall(STRIKE, 120.0, EXPIRY, VOL)
STEPS, BATCH, HIDDEN = 64, 2048, 32
TUNING_ITERATIONS, ITERATIONS = 2000, 6000
COSTS = (0.0005, 0.002, 0.01)
EXACT_COSTS = (0.0, 0.002, 0.01)
AVERSION = 0.3
WARMUP, CLIP = 100, 1.0
CHUNK = 20_000  # paths evaluated at once, to bound the memory


def tuning_jobs() -> list[Job]:
    grid = itertools.product(("120", "124", "128"), (0.005, 0.02))
    return [
        Job(f"{centre}-{lr:g}", "cvar95", cost, STEPS, TUNING_ITERATIONS, 0)
        for centre, lr in grid
        for cost in (0.01, 0.0005)
    ]


def final_jobs(config: str) -> list[Job]:
    cases = [(f"{config}-aware", "cvar95", c) for c in COSTS]
    cases += [(config, "cvar95", c) for c in COSTS]
    cases += [(config, f"entropic{AVERSION:g}", c) for c in EXACT_COSTS]
    return [
        Job(n, m, c, STEPS, ITERATIONS, s) for s in range(1, 6) for n, m, c in cases
    ]


def new_policy(config: str) -> BarrierBandPolicy:
    centre, _, *rest = config.split("-")
    return BarrierBandPolicy(OPTION, HIDDEN, "aware" in rest, float(centre))


def stopped(policy: Policy) -> Callable[[Paths], Policy]:
    """The plan of a policy that does not depend on the paths."""
    return lambda market: UntilKnockOut(policy, OPTION.barrier)


def outcome(
    market: Paths, plan: Callable[[Paths], Policy], cost: float
) -> tuple[torch.Tensor, torch.Tensor]:
    """P&L and costs paid on each path, without the premium."""
    parts = []
    with torch.no_grad():
        for spots in market.spots.split(CHUNK):
            some = Paths(market.times, spots)
            done = replay(some, OPTION.payoff(spots), plan(some), cost)
            parts.append((done.pnl, done.costs))
    pnl, costs = zip(*parts)
    return torch.cat(pnl), torch.cat(costs)


def run(
    job: Job, out: Path, device: str = "cpu", stable: bool = False
) -> dict[str, object]:
    """`stable` is lot M10b's training; its risk "mix" starts as the CVaR 95 %."""
    torch.set_num_threads(1)
    lr = float(job.config.split("-")[1])
    settings = TrainingSettings(job.iterations, BATCH, lr, seed=job.seed)
    if stable:
        settings = replace(settings, warmup=WARMUP, clip=CLIP)
    mixed = job.measure == "mix"
    measure = batch_mix(0.95, 0.99, 0.5) if mixed else measure_of(job.measure)
    first = batch_cvar(0.95) if mixed else measure
    policy = new_policy(job.config)
    start = time.perf_counter()
    losses = train(
        lambda count, seed: draw(job.steps, count, seed),
        OPTION.payoff,
        policy,
        job.cost,
        first,
        settings,
        device,
        measure if mixed else None,
    )
    policy.to("cpu")
    seconds = time.perf_counter() - start
    pnl, _ = outcome(draw(job.steps, *VALIDATION), policy.plan, job.cost)
    record = {
        **asdict(job),
        "device": device,
        "validation": measure(pnl).item(),
        "seconds": round(seconds, 1),
        "losses": [round(sum(b) / len(b), 4) for b in itertools.batched(losses, 100)],
    }
    torch.save(policy.state_dict(), out / f"{job.name}.pt")
    (out / f"{job.name}.json").write_text(json.dumps(record))
    return record


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stage", choices=["tune", "train"])
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--config")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--devices", nargs="+", default=["cpu"])
    parser.add_argument("--seeds", type=int, nargs="+", default=[1, 2, 3, 4, 5])
    args = parser.parse_args()
    if args.stage == "train" and not args.config:
        parser.error("train needs --config, the one the tuning chose")
    jobs = tuning_jobs() if args.stage == "tune" else final_jobs(args.config)
    if args.stage == "train":
        jobs = [j for j in jobs if j.seed in args.seeds]
    run_all(jobs, args.out, args.jobs, args.devices, run)


if __name__ == "__main__":
    main()
