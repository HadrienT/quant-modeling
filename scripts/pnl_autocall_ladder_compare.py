#!/usr/bin/env python3
"""The ladder's runs compared on the notes they share (WP 40, section 15, #929): same day of issue, over in every run.

    python scripts/pnl_autocall_ladder_compare.py first=<pickle> second=<pickle> ...

Reads the pickles of `pnl_autocall_ladder_real.py --keep`; no database. Prints aggregates only."""

import pickle
import sys
from pathlib import Path

import numpy as np

import pnl_autocall_ladder_real as ladder

for name in ("Note", "Pair", "Account", "Listed", "Contract"):
    globals()[name] = getattr(ladder, name)  # the pickles know them as __main__'s

runs = {}
for given in sys.argv[1:]:
    label, path = given.split("=", 1)
    run = pickle.loads(Path(path).read_bytes())
    runs[label] = {
        run["pairs"][n.first].a.date: (n, a)
        for n, a in zip(run["notes"], run["accounts"])
        if n.last is not None
    }
    print(
        f"{label}: {len(run['notes'])} notes, {len(runs[label])} over, {run['unissued']} not issued"
    )
common = sorted(set.intersection(*(set(r) for r in runs.values())))
print(f"\nIn every run: {len(common)} notes over\n")


def figures(run: dict, days: list, hedge: str) -> np.ndarray:
    return np.array([run[d][1][hedge].cash - run[d][1][hedge].costs for d in days])


def table(title: str, sets: dict) -> None:
    print(f"{title}: final cash after costs, % of the notional\n")
    print(
        "| Hedge | Run | Notes | sd | typical | mean | worst | worst tenth | sd / spot's |"
    )
    print("|---|---|---|---|---|---|---|---|---|")
    for h in ladder.HEDGES:
        for label, days in sets.items():
            x, spot = figures(runs[label], days, h), figures(
                runs[label], days, ladder.AGAINST
            )
            low = np.sort(x)
            ratio = ""
            if h in ladder.COMPARED and len(x) >= 2 * ladder.BLOCK:
                lo, hi = ladder.ratio_interval(x, spot)
                ratio = f"{np.std(x) / np.std(spot):.2f} ({lo:.2f} to {hi:.2f})"
            print(
                f"| {h} | {label} | {len(x)} | {np.std(x):.2f} | {np.median(np.abs(x - np.median(x))):.2f} | "
                f"{np.mean(x):+.2f} | {low[0]:+.2f} | {np.mean(low[: max(1, len(x) // 10)]):+.2f} | {ratio} |"
            )
    print()


table("The notes in every run", {label: common for label in runs})
first = next(iter(runs))
new = {
    k: sorted(set(r) - set(runs[first]))
    for k, r in runs.items()
    if set(r) - set(runs[first])
}
if new:
    table(f"The notes the run '{first}' did not have", new)
