"""Lot M9's experiments: blueprint/wp/25-ml-m9-protocol.md.

    python -m qmml.deep_hedging_study tune --out DIR
    python -m qmml.deep_hedging_study train --out DIR --config band-2048-0.005


Each training is a process of one thread; `--jobs` runs several at once.
Finished trainings are kept in DIR and not run again.
"""

from __future__ import annotations

import argparse
import itertools
import json
import multiprocessing
import time
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Any, Callable

import torch

from . import paths, risk
from .hedging import replay
from .hedging_table import CALL, EXPIRY, SPOT, STRIKE, VOL
from .learned_hedge import (
    BandPolicy,
    DirectPolicy,
    Measure,
    NetworkPolicy,
    TrainingSettings,
    batch_cvar,
    train,
)

VALIDATION = (100_000, 1)
HIDDEN = 32
POLICIES = {"band": BandPolicy, "direct": DirectPolicy}


@dataclass(frozen=True)
class Job:
    config: str  # output, batch and learning rate: "band-2048-0.005"
    measure: str  # "cvar95", "cvar50" or "entropic1"
    cost: float
    steps: int
    iterations: int
    seed: int

    @property
    def name(self) -> str:
        return (
            f"{self.config}_{self.measure}_c{self.cost:g}_n{self.steps}"
            f"_i{self.iterations}_s{self.seed}"
        )


def tuning_jobs() -> list[Job]:
    grid = itertools.product(("band", "direct"), (512, 2048), (0.005, 0.02))
    return [
        Job(f"{o}-{b}-{lr:g}", "cvar95", cost, 64, 2000, 0)
        for o, b, lr in grid
        for cost in (0.01, 0.0)
    ]


def final_jobs(config: str) -> list[Job]:
    cases = [("cvar95", c, 64) for c in (0.0, 0.0005, 0.002, 0.01)]
    cases += [("entropic1", c, 64) for c in (0.0, 0.002, 0.01)]
    cases += [("cvar50", 0.0, n) for n in (16, 32, 64, 128)]
    return [Job(config, m, c, n, 6000, s) for s in range(1, 6) for m, c, n in cases]


def measure_of(name: str) -> Measure:
    if name.startswith("cvar"):
        return batch_cvar(float(name[4:]) / 100)
    aversion = float(name.removeprefix("entropic"))
    return lambda pnl: risk.entropic(pnl, aversion)


def draw(steps: int, count: int, seed: int) -> paths.Paths:
    return paths.black_scholes(count, steps, seed, SPOT, VOL, EXPIRY)


def new_policy(config: str) -> NetworkPolicy:
    return POLICIES[config.split("-")[0]](STRIKE, EXPIRY, VOL * EXPIRY**0.5, HIDDEN)


def run(job: Job, out: Path, device: str = "cpu") -> dict[str, object]:
    torch.set_num_threads(1)
    _, batch, lr = job.config.split("-")
    settings = TrainingSettings(job.iterations, int(batch), float(lr), seed=job.seed)
    policy, measure = new_policy(job.config), measure_of(job.measure)
    start = time.perf_counter()
    losses = train(
        lambda count, seed: draw(job.steps, count, seed),
        CALL.payoff,
        policy,
        job.cost,
        measure,
        settings,
        device,
    )
    policy.to("cpu")
    # `train` ends by reading the losses back, so a GPU has finished here.
    seconds = time.perf_counter() - start
    market = draw(job.steps, *VALIDATION)
    with torch.no_grad():
        pnl = replay(market, CALL.payoff(market.spots), policy, job.cost).pnl
        value = measure(pnl).item()
    record = {
        **asdict(job),
        "device": device,
        "validation": value,
        "seconds": round(seconds, 1),
        "losses": [round(sum(b) / len(b), 4) for b in itertools.batched(losses, 100)],
    }
    torch.save(policy.state_dict(), out / f"{job.name}.pt")
    (out / f"{job.name}.json").write_text(json.dumps(record))
    return record


def _call(args: tuple[Any, ...]) -> dict[str, object]:
    return args[0](*args[1:])


def run_all(
    jobs: list[Job],
    out: Path,
    processes: int,
    devices: list[str],
    runner: Callable[[Job, Path, str], dict[str, object]] = run,
) -> None:
    out.mkdir(parents=True, exist_ok=True)
    todo = [j for j in jobs if not (out / f"{j.name}.json").exists()]
    work = [(runner, j, out, devices[i % len(devices)]) for i, j in enumerate(todo)]
    with multiprocessing.get_context("spawn").Pool(processes) as pool:
        for r in pool.imap_unordered(_call, work):
            print(
                f"{r['config']} {r['measure']} c={r['cost']:g} n={r['steps']} "
                f"seed {r['seed']}: {r['validation']:.4f} in {r['seconds']} s",
                flush=True,
            )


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
    run_all(jobs, args.out, args.jobs, args.devices)


if __name__ == "__main__":
    main()
