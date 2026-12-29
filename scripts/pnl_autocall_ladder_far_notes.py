#!/usr/bin/env python3
"""Why a few notes of the first ladder run carry nearly all its spread (WP 40, section 14, #929).

Reads the pickle that `pnl_autocall_ladder_real.py --keep` left on the server, picks the ten notes
furthest from the median under the vega and the skew hedges, and ten typical ones, and values each
again on every day its options were traded. For each day: the vega to a move of every vol together,
got two ways (sum of the nodes' vegas, which sized the hedge; two valuations with every vol 10 bp
up and down). They are the same number when the fit of the local vol does not jump, but for the grid: each valuation has its own,
so a few good days read as wrong (`autocall_fit_stability.py --check`). The first run's module has no other way.

Run it under the module of the first run, then under the corrected one, from the corrected checkout:

    PYTHONPATH=<module> python scripts/pnl_autocall_ladder_far_notes.py <pickle> --workers 20

Prints dates, vegas of the made-up notes and errors of fit: no quote, price or vol of a contract.
Database read only, four connections at most.
"""

import argparse
import math
import multiprocessing
import pickle
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import numpy as np

import pnl_autocall_ladder_real as ladder
import quantmodeling as qm

for name in ("Note", "Pair", "Account", "Listed", "Contract"):
    globals()[name] = getattr(ladder, name)  # the pickle knows them as __main__'s

RUN, DAYS = {}, {}


def traded(note, pairs) -> list[int]:
    end = note.last if note.last is not None else len(pairs) - 1
    out, month = [], None
    for i in range(note.first, end + 1):
        d = pairs[i].a.date
        if (d.year, d.month) != month or i - 1 in note.observed:
            out.append(i)
            month = (d.year, d.month)
    return out


def shifted(m: dict, request: dict) -> tuple[float, float]:
    """The vega to a move of every vol together, and the bend."""

    def value(by: float) -> float:
        rows = [[v + by for v in row] for row in m["vols"]["vols"]]
        moved = m | {"vols": m["vols"] | {"vols": rows}}
        return qm.value_notes([request], moved)["values"][request["key"]]

    low, here, high = value(-ladder.SHIFT), value(0.0), value(ladder.SHIFT)
    return (high - low) / (2 * ladder.SHIFT), abs(high - 2 * here + low)


def look(task):
    k, i = task
    note, p = RUN["notes"][k], RUN["pairs"][i]
    try:
        full = ladder.join(DAYS[p.a.date], DAYS[p.b.date], p.one_session)
        request = note.request(i, RUN["pairs"])
        error = qm.value_notes([], full.open)["fit_error"]
        vega = float(
            np.sum(
                qm.explain_notes([request], full.open, full.close, p.elapsed)[note.key][
                    "vega"
                ]
            )
        )
        together, bend = shifted(full.open, request)
    except Exception as e:  # noqa: BLE001 -- said, and counted
        return k, i, None, type(e).__name__
    ends = [
        max(math.log(s / x.forward) / math.sqrt(x.ttm) for s in x.strikes)
        for e, x in full.a.expiries.items()
        if e in full.b.expiries and x.ttm >= 0.5
    ]
    return k, i, (vega, together, bend, 1e4 * error, min(ends, default=math.nan)), ""


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("pickle")
    ap.add_argument("--workers", type=int, default=20)
    args = ap.parse_args()
    RUN.update(pickle.loads(Path(args.pickle).read_bytes()))
    notes, accounts, pairs = RUN["notes"], RUN["accounts"], RUN["pairs"]
    over = np.array([k for k, n in enumerate(notes) if n.last is not None])
    picked = {}
    for h in ("vega", "skew"):
        cash = np.array([accounts[k][h].cash - accounts[k][h].costs for k in over])
        far = np.abs(cash - np.median(cash))
        order = np.argsort(-far)
        square = far[order] ** 2
        print(
            f"{h}: share of the squared distances to the median carried by the 1, 3, 5, 10 furthest "
            f"notes of {len(over)}: "
            + ", ".join(
                f"{100 * square[:n].sum() / square.sum():.1f} %" for n in (1, 3, 5, 10)
            )
        )
        for k in order[:10]:
            picked.setdefault(int(over[k]), f"far ({h})")
        for k in order[-60:-50]:
            picked.setdefault(int(over[k]), "typical")
    tasks = [(k, i) for k in picked for i in traded(notes[k], pairs)]
    years = sorted({d.date.year for _, i in tasks for d in (pairs[i].a, pairs[i].b)})
    with ProcessPoolExecutor(4) as pool:
        for _, days in pool.map(ladder._load, years):
            DAYS.update(days)
    context = multiprocessing.get_context("fork")
    with ProcessPoolExecutor(args.workers, mp_context=context) as pool:
        rows = list(pool.map(look, tasks))
    print(
        "\n| Note | Kind | Issued | Days traded | Vega wrong by over 20 % | Worst ratio | Fit over 100 bp | Refused | Lowest last call |"
    )
    print("|---|---|---|---|---|---|---|---|---|")
    total = {}
    for k, kind in sorted(picked.items(), key=lambda t: (t[1] == "typical", t[0])):
        mine = [r for r in rows if r[0] == k]
        got = np.array([r[2] for r in mine if r[2]]).reshape(-1, 5)
        wrong = np.abs(got[:, 0] - got[:, 1]) > np.maximum(0.2 * np.abs(got[:, 1]), 2.0)
        # against the largest of the note's own life, so that a vega near zero does not count
        scale = max(np.median(np.abs(got[:, 1])), 1.0) if len(got) else math.nan
        ratio = np.max(np.abs(got[:, 0])) / scale if len(got) else math.nan
        print(
            f"| {k} | {kind} | {pairs[notes[k].first].a.date:%Y-%m} | {len(mine)} | {wrong.sum()} | {ratio:.1f} | "
            f"{(got[:, 3] > 100).sum()} | {len(mine) - len(got)} | {np.min(got[:, 4]) if len(got) else math.nan:.2f} |"
        )
        t = total.setdefault("typical" if kind == "typical" else "far", [0, 0, 0])
        t[0] += len(mine)
        t[1] += int(wrong.sum())
        t[2] += len(mine) - len(got)
    for kind, (n, wrong, refused) in total.items():
        print(f"\n{kind}: {n} days traded, vega wrong on {wrong}, refused on {refused}")
    print(
        "\nThe days of a wrong vega: note, day, sum of the nodes', to all vols together, bend, fit (bp), lowest last call"
    )
    for k, i, r, _ in rows:
        if r and abs(r[0] - r[1]) > max(0.2 * abs(r[1]), 2.0):
            print(
                f"{k} {pairs[i].a.date} {r[0]:.0f} {r[1]:.0f} {r[2]:.3f} {r[3]:.0f} {r[4]:.2f}"
            )


if __name__ == "__main__":
    main()
