"""The one run of lot M9 on its test paths, and its verdicts:

    python -m qmml.deep_hedging_test --trained DIR --out results.json

Protocol: blueprint/wp/25-ml-m9-protocol.md. DIR holds the networks of
`qmml.deep_hedging_study train`. `--rehearse` runs everything on the
validation paths instead, to check the code without touching the test.
"""

from __future__ import annotations

import argparse
import json
import math
import multiprocessing
from pathlib import Path
from typing import Iterable

import torch

from . import paths, risk
from .deep_hedging_study import Job, draw, final_jobs, new_policy
from .hedging import Hedge, Policy, replay
from .hedging_table import CALL, SPOT, rules
from .optimal_hedge import OptimalBand, solve

VALIDATION = (100_000, 1)
TEST = (200_000, 20261229)
HODGES_NEUBERGER_AVERSIONS = tuple(2.0**k for k in range(-2, 7))
T4 = 2.7764451052  # Student, 4 degrees of freedom, 97.5 %
EXACT_COSTS = (0.0, 0.002, 0.01)
COSTS = (0.0005, 0.002, 0.01)
STEPS = 64
PREMIUM = CALL.price(
    torch.tensor(0.0, dtype=torch.float64), torch.tensor(SPOT, dtype=torch.float64)
).item()


def hedge(market: paths.Paths, policy: Policy, cost: float, stride: int = 1) -> Hedge:
    with torch.no_grad():
        return replay(market.every(stride), CALL.payoff(market.spots), policy, cost)


def terms(pnl: torch.Tensor, measure: str) -> tuple[float, torch.Tensor]:
    """A risk and each path's part in it: the part's spread, paired between two
    hedges, is the Monte-Carlo error of their difference."""
    if measure == "mix":
        (a, x), (b, y) = terms(pnl, "cvar95"), terms(pnl, "cvar99")
        return 0.5 * (a + b), 0.5 * (x + y)
    if measure.startswith("cvar"):
        alpha = float(measure[4:]) / 100
        tail = risk.cvar(pnl, alpha)
        return tail.value, tail.var + torch.clamp(-pnl - tail.var, min=0) / (1 - alpha)
    aversion = float(measure.removeprefix("entropic"))
    value = risk.entropic(pnl, aversion).item()
    return value, torch.exp(-aversion * (pnl + value)) / aversion


def compare(
    networks: list[tuple[float, torch.Tensor]], other: tuple[float, torch.Tensor]
) -> dict[str, float]:
    """Network minus the other rule: mean, half-width at 95 %, and p-value of
    'not better' (one-sided Student test with 4 degrees of freedom)."""
    gaps = torch.tensor([value - other[0] for value, _ in networks])
    mean_terms = torch.stack([t for _, t in networks]).mean(0) - other[1]
    noise = mean_terms.std().item() / math.sqrt(mean_terms.shape[0])
    spread = gaps.std().item() / math.sqrt(len(networks))
    error = math.hypot(noise, spread)
    mean = gaps.mean().item()
    t = mean / error
    # Closed form of the Student distribution with 4 degrees of freedom.
    y = t / math.sqrt(4 + t * t)
    p = 0.5 + 0.75 * (y - y**3 / 3)
    return {
        "mean": mean,
        "half_width": T4 * error,
        "p_not_better": p,
        "monte_carlo_error": noise,
        "seed_error": spread,
        "worst_seed": gaps.max().item(),
        "best_seed": gaps.min().item(),
    }


def within(gap: dict[str, float], allowance: float) -> bool:
    """The upper end of the interval of the difference is at most `allowance`."""
    return gap["mean"] + gap["half_width"] <= allowance


def holm_passed(
    p_values: dict[float, float], level: float = 0.025
) -> dict[float, bool]:
    """Holm: the k-th smallest p-value against level / (n - k), k from 0, and
    everything fails from the first failure on. One-sided at 2.5 %: the upper
    end of a 95 % interval below 0."""
    passed, going = {}, True
    for rank, key in enumerate(sorted(p_values, key=lambda k: p_values[k])):
        going = going and p_values[key] <= level / (len(p_values) - rank)
        passed[key] = going
    return passed


def best_classical(names: Iterable[str]) -> str:
    """The lowest validation CVaR, the last field of the names `tuned_rules`
    gives, among the rules that are not the dynamic programme."""
    classical = [n for n in names if not n.startswith("Hodges")]
    return min(classical, key=lambda n: float(n.split("|")[2]))


def solved(args: tuple[float, float, int, int]) -> OptimalBand:
    cost, aversion, spots, positions = args
    return solve(CALL, SPOT, STEPS, cost, aversion, spots, positions)


def tuned_rules(
    cost: float, validation: paths.Paths, bands: dict[float, OptimalBand]
) -> dict[str, tuple[int, Policy]]:
    """Each rule at its best setting on the validation paths."""
    chosen = {}
    candidates = rules(cost, STEPS)
    candidates["Hodges-Neuberger"] = {
        f"a = {a:g}": (1, band) for a, band in bands.items()
    }
    for name, settings in candidates.items():
        values = {
            label: risk.cvar(hedge(validation, policy, cost, stride).pnl, 0.95).value
            for label, (stride, policy) in settings.items()
        }
        best = min(values, key=lambda label: values[label])
        chosen[f"{name}|{best}|{values[best]:.4f}"] = settings[best]
    return chosen


def trained(job: Job, folder: Path) -> Policy:
    policy = new_policy(job.config)
    policy.load_state_dict(torch.load(folder / f"{job.name}.pt", weights_only=True))
    return policy


Score = tuple[float, torch.Tensor, float]


def score(args: tuple[Job, Path, int, int]) -> tuple[str, Score]:
    """A network's risk, each path's part and its mean gap to the delta."""
    job, folder, count, seed = args
    torch.set_num_threads(1)
    market = draw(job.steps, count, seed)
    done = hedge(market, trained(job, folder), job.cost)
    delta = CALL.delta(market.times[:-1], market.spots[:, :-1])
    gap = (done.positions - delta).abs().mean().item()
    value, parts = terms(done.pnl, job.measure)
    return job.name, (value, parts, gap)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--trained", type=Path, required=True)
    parser.add_argument("--config", required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--rehearse", action="store_true")
    parser.add_argument("--paths", type=int, help="with --rehearse only")
    parser.add_argument("--threads", type=int, default=4)
    args = parser.parse_args()
    torch.multiprocessing.set_sharing_strategy("file_system")
    torch.set_num_threads(args.threads)
    if args.paths and not args.rehearse:
        parser.error("the size of the test set is fixed by the protocol")
    count, seed = VALIDATION if args.rehearse else TEST
    count = args.paths or count
    tuning_count = args.paths or VALIDATION[0]
    jobs = final_jobs(args.config)

    with multiprocessing.get_context("spawn").Pool(args.threads) as pool:
        work = [(j, args.trained, count, seed) for j in jobs]
        scores_of = dict(pool.imap_unordered(score, work))
        fine = [(c, 1.0, 601, 401) for c in EXACT_COSTS]
        coarse = [(c, a, 301, 201) for c in COSTS for a in HODGES_NEUBERGER_AVERSIONS]
        bands = dict(zip(fine + coarse, pool.map(solved, fine + coarse, chunksize=1)))

    def networks(
        measure: str, cost: float, steps: int = STEPS
    ) -> list[tuple[float, torch.Tensor]]:
        return [
            scores_of[j.name][:2]
            for j in jobs
            if (j.measure, j.cost, j.steps) == (measure, cost, steps)
        ]

    validation, market = draw(STEPS, tuning_count, VALIDATION[1]), draw(
        STEPS, count, seed
    )
    report: dict[str, object] = {"paths": count, "seed": seed, "premium": PREMIUM}

    exact = {}
    for cost in EXACT_COSTS:
        optimum = bands[(cost, 1.0, 601, 401)]
        found = terms(hedge(market, optimum, cost).pnl, "entropic1")
        gap = compare(networks("entropic1", cost), found)
        gap["optimal_price"] = optimum.price
        gap["passed"] = within(gap, 0.02)
        exact[f"{cost:g}"] = gap
    report["H1"] = exact

    position_gaps = [
        scores_of[j.name][2] for j in jobs if j.measure == "cvar50" and j.steps == STEPS
    ]
    excess = {}
    for steps in (16, 32, 64, 128):
        values = [v for v, _ in networks("cvar50", 0.0, steps)]
        excess[steps] = sum(values) / len(values) - PREMIUM
    x = torch.tensor([math.log(n) for n in excess], dtype=torch.float64)
    y = torch.tensor([math.log(v) for v in excess.values()], dtype=torch.float64)
    slope = ((x - x.mean()) * (y - y.mean())).sum() / (x - x.mean()).square().sum()
    mean_gap = sum(position_gaps) / len(position_gaps)
    report["H2"] = {
        "gap_to_delta": mean_gap,
        "gap_per_seed": position_gaps,
        "price_minus_black_scholes": excess,
        "slope": slope.item(),
        "passed": mean_gap <= 0.02 and -0.6 <= slope.item() <= -0.4,
    }

    learned = {c: networks("cvar95", c) for c in (0.0, *COSTS)}
    steps_up = {}
    for low, high in zip((0.0, *COSTS), COSTS):
        n = len(learned[high])
        mean_low = (
            sum(v for v, _ in learned[low]) / n,
            torch.stack([t for _, t in learned[low]]).mean(0),
        )
        step = compare(learned[high], mean_low)
        spread = torch.tensor([v for v, _ in learned[low]]).std().item() / n**0.5
        error = math.hypot(step["monte_carlo_error"], step["seed_error"], spread)
        steps_up[f"{low:g} to {high:g}"] = {
            "rise": step["mean"],
            "error": error,
            "passed": step["mean"] > 2 * error,
        }
    report["H3"] = steps_up

    main_table, holm = {}, {}
    for cost in COSTS:
        chosen = tuned_rules(
            cost,
            validation,
            {a: bands[(cost, a, 301, 201)] for a in HODGES_NEUBERGER_AVERSIONS},
        )
        scores = {
            name: terms(hedge(market, policy, cost, stride).pnl, "cvar95")
            for name, (stride, policy) in chosen.items()
        }
        best = best_classical(scores)
        every_day = terms(
            hedge(market, rules(cost, STEPS)["delta, every date"][""][1], cost).pnl,
            "cvar95",
        )
        values = [v for v, _ in learned[cost]]
        entry = {
            "network": sum(values) / len(values),
            "network_per_seed": values,
            "rules": {n: v for n, (v, _) in scores.items()},
            "best_classical": best,
            "against_best_classical": compare(learned[cost], scores[best]),
            "against_delta": compare(learned[cost], every_day),
            "against_hodges_neuberger": compare(
                learned[cost], next(s for n, s in scores.items() if n[:6] == "Hodges")
            ),
        }
        holm[cost] = entry["against_best_classical"]["p_not_better"]
        main_table[f"{cost:g}"] = entry
    for cost, passed in holm_passed(holm).items():
        main_table[f"{cost:g}"]["H4_passed"] = passed
    for entry in main_table.values():
        entry["H5_passed"] = within(entry["against_delta"], 0.0)
    report["H4_H5"] = main_table

    args.out.write_text(json.dumps(report, indent=1))
    print(json.dumps(report, indent=1))


if __name__ == "__main__":
    main()
