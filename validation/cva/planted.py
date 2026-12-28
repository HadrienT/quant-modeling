"""Mistakes planted on purpose in the C++, and whether the checks see them.

    PYTHONPATH=. python -m validation.cva.planted build   # once, in a throwaway worktree
    PYTHONPATH=. python -m validation.cva.planted         # every mistake, about 5 minutes

`planted.patch` adds ten mistakes to a copy of the library, one switched on at
a time by the environment variable QM_PLANTED. Nothing of it is ever merged:
`build` applies it in a git worktree of its own and installs the module in
BUILD, which only this file reads.

Each check compares the library with a number of the challenger. A mistake is
seen when a gap exceeds four standard errors plus a tolerance, both fixed
before the mistakes were run. The check "option before expiry" was added to
this list after a first run without it had missed mistake 9.
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from functools import lru_cache
from pathlib import Path
from typing import Dict, List

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
BUILD = Path(os.environ.get("QM_PLANTED_BUILD", "/tmp/qm_planted_cva"))
MISTAKES = {
    0: "none",
    1: "the other party's survival forgotten in the CVA and the DVA",
    2: "the path's discount factor replaced by today's",
    3: "convexity term forgotten in the bonds of a swap",
    4: "drift of the simulation's measure forgotten",
    5: "coupon in progress valued as if rates had followed today's curve",
    6: "swaption worth nothing after its expiry",
    7: "the two thresholds of the collateral agreement exchanged",
    8: "wrong-way risk: hazard level solved without each path's past survival",
    9: "swaption revalued with the time left as of today",
    10: "standard error computed as if dates were independent",
}
#: In percent of the challenger's number, on top of four standard errors.
TOLERANCE = 0.2
PATHS = 100_000


def build() -> None:
    with tempfile.TemporaryDirectory() as parent:
        tree = Path(parent) / "tree"
        git = ["git", "-C", str(ROOT)]
        subprocess.run([*git, "worktree", "add", "--detach", tree, "HEAD"], check=True)
        try:
            subprocess.run(
                ["git", "-C", tree, "apply", HERE / "planted.patch"], check=True
            )
            pip = [sys.executable, "-m", "pip", "install", "--no-deps", "--upgrade"]
            subprocess.run([*pip, "--target", BUILD, tree], check=True)
        finally:
            subprocess.run([*git, "worktree", "remove", "--force", tree], check=True)


def references() -> Dict[str, float]:
    """The challenger's numbers: the same for every mistake."""
    from . import challenger as ch
    from . import run

    out = {"option before expiry": 1.0}
    for name in ("single_swap", "bought_swaption", "balanced"):
        a = run.exact(run.sets()[name])
        out[f"{name} CVA"], out[f"{name} DVA"] = a.cva, a.dva
    trades = run.sets()["single_swap"]
    out["collateral CVA"] = run.simulated_csa(trades).cva
    t = ch.dates(10, lag=run.LAG)
    grid = run.with_lags(t)
    sim = ch.Simulation(run.model(), trades, grid)
    columns = [int(abs(grid - x).argmin()) for x in t]
    e = ch.collateralised(sim, sim.values(), 0.0, t, run.LAG, 0.0, 3e5)
    a = ch.adjustments(t, *sim.expected(e, columns), *run.credit())
    out["one-way threshold CVA"], out["one-way threshold DVA"] = a.cva, a.dva
    sim = ch.Simulation(run.model(), trades, ch.dates(10))
    out["wrong-way CVA"] = ch.wrong_way(sim, sim.values(), *run.credit(), 20 / run.N)
    return out


def checks() -> Dict[str, List[float]]:
    """The library's: value and standard error."""
    from . import run

    run.THREADS = 1
    out = {}

    def keep(name, r, dva=True):
        for k in ("cva", "dva")[: 1 + dva]:
            out[f"{name} {k.upper()}"] = [r[k]["value"], r[k]["error"]]

    for name in ("single_swap", "bought_swaption", "balanced"):
        trades = run.sets()[name]
        end = run.horizon(trades)
        r = run.library(run.as_library(trades), end, PATHS)
        keep(name, r)
        if name == "bought_swaption":
            # Until it expires, a paid option is worth its price on average.
            e, today = r["exposure"], r["trade_values_today"][0]
            before = [
                (v / today, x / today)
                for t, v, x in zip(
                    e["times"], e["discounted_ee"], e["discounted_ee_error"]
                )
                if t < 1.0
            ]
            worst = max(before, key=lambda b: abs(b[0] - 1) / b[1])
            out["option before expiry"] = list(worst)
    swap = run.as_library(run.sets()["single_swap"])
    keep("collateral", run.library(swap, 10.0, PATHS, run.CSA), False)
    one_way = {**run.CSA, "threshold_bank": 3e5}
    keep("one-way threshold", run.library(swap, 10.0, PATHS, one_way))
    keep("wrong-way", run.library(swap, 10.0, PATHS, wrong_way_b=20 / run.N), False)
    # The error announced for 2,000 paths, against the spread over 100 seeds.
    runs = [run.library(swap, 10.0, 2_000, None, seed)["cva"] for seed in range(100)]
    values = [r["value"] for r in runs]
    mean = sum(values) / len(values)
    spread = (sum((v - mean) ** 2 for v in values) / (len(values) - 1)) ** 0.5
    out["noise"] = [sum(r["error"] for r in runs) / len(runs) / spread, 0.0]
    return out


@lru_cache(None)
def _one(k: int) -> Dict:
    env = {**os.environ, "QM_PLANTED": str(k)}
    env["PYTHONPATH"] = f"{BUILD}:{env.get('PYTHONPATH', '.')}"
    out = subprocess.run(
        [sys.executable, "-m", "validation.cva.planted", "check"],
        cwd=ROOT,
        env=env,
        capture_output=True,
        text=True,
    )
    if out.returncode:
        return {"failed": out.stderr.strip().splitlines()[-1]}
    return json.loads(out.stdout.strip().splitlines()[-1])


def main() -> None:
    from . import run

    ours = references()
    with ThreadPoolExecutor(4) as pool:
        found = list(pool.map(_one, MISTAKES))
    rows = []
    for (k, label), got in zip(MISTAKES.items(), found):
        row = dict(number=k, label=label, seen=[], gaps={})
        for name, pair in got.items():
            if name == "failed":
                row["seen"].append(f"refused: {pair}")
                continue
            value, error = pair
            if name == "noise":
                # 100 seeds know a deviation to 7 %.
                row["gaps"][name] = 100 * (value - 1)
                if abs(value - 1) > 0.3:
                    row["seen"].append(name)
                continue
            gap = value - ours[name]
            row["gaps"][name] = 100 * gap / abs(ours[name])
            if abs(gap) > 4 * error + TOLERANCE / 100 * abs(ours[name]):
                row["seen"].append(name)
        rows.append(row)
        print(k, label, row["seen"], flush=True)
    run.write("planted", dict(rows=rows, checks=list(found[0])))


if __name__ == "__main__":
    {"build": build, "check": lambda: print(json.dumps(checks()))}.get(
        sys.argv[1] if len(sys.argv) > 1 else "", main
    )()
