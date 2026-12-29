#!/usr/bin/env python3
"""Does the vega of an autocallable hold when the quoted calls stop near the money? (WP 40,
section 14, #929.)

Made-up surfaces: a smile per expiry, sloped and bent, drawn at random with some noise, whose calls
are quoted to a moneyness ln(K/F)/sqrt(T) of 0.05 to 0.35 only. Each note is explained on that surface
and on the clean one, quoted everywhere, and the two sums of vegas are compared.

    python scripts/autocall_fit_stability.py --cases 100

`--check` tries the ladder's check of these vegas instead (scripts/pnl_autocall_ladder_real.py), on
twelve notes partway through their life per surface: how many it refuses when each value it reads is
on a grid of its own, as it was first written, and on one grid, as `qm.note_vol_shift` does.
"""

import argparse
import math
from multiprocessing import Pool

import numpy as np
import pnl_autocall_ladder_real as ladder
import quantmodeling as qm

PILLARS = [1 / 12, 0.25, 0.5, 1.0, 2.0]
NODES = [-1.0, -0.6, -0.35, -0.15, 0.0, 0.15, 0.35]
RANGE = [-1.5, 0.8]
EXPIRIES = (0.06, 0.14, 0.22, 0.31, 0.47, 0.72, 0.97, 1.45, 1.95, 2.45)
SPOT, DAY = 2000.0, 1.0 / 365.0
NOTE = {
    "key": "n",
    "initial": SPOT,
    "coupon": 0.05,
    "observations": [0.5, 1.0, 1.5, 2.0],
    "notional": -100.0,
}


def surface(smile, calls_to, short_calls_to, noise, longest, seed) -> dict:
    atm, skew, bend = smile
    rng = np.random.default_rng(seed)
    slices = []
    for t in (t for t in EXPIRIES if t <= longest):
        strikes = np.arange(500.0, 4000.0, 5.0 if t < 0.5 else 25.0)
        x = np.log(strikes / SPOT) / math.sqrt(t)
        at = np.minimum(x, 0.2)  # nearly flat above
        vols = atm + 0.01 * min(t, 2.0) + skew * at + bend * at * at
        vols = vols + 0.02 * (x - at) + rng.normal(0.0, noise, len(x))
        kept = (x > -1.2) & (x < (short_calls_to if t < 0.5 else calls_to))
        slices.append(
            {"expiry": t, "forward": SPOT, "strikes": strikes[kept], "vols": vols[kept]}
        )
    curve = {"times": [0.06, 1.0, 2.45], "rates": [0.01] * 3, "dividends": [0.015] * 3}
    vols = qm.smile_node_curve(slices, PILLARS, NODES, RANGE)
    return {"spot": SPOT, "curve": curve, "vols": vols}


def vega(market: dict) -> float:
    curve = market["curve"] | {"times": [t - DAY for t in market["curve"]["times"]]}
    close = market | {"spot": 1.0005 * SPOT, "curve": curve}
    return float(np.sum(qm.explain_notes([NOTE], market, close, DAY)["n"]["vega"]))


def drawn(seed: int) -> tuple[tuple, dict]:
    """A smile, and its surface as quoted."""
    rng = np.random.default_rng(seed)
    smile = rng.uniform(0.09, 0.3), -rng.uniform(0.1, 0.25), rng.uniform(0.0, 0.15)
    calls_to, noise = rng.uniform(0.05, 0.35), rng.choice([0.0005, 0.001, 0.003])
    longest, short_calls_to = rng.choice([1.1, 1.6, 2.5]), rng.uniform(0.1, 0.35)
    return smile, surface(smile, calls_to, short_calls_to, noise, longest, seed)


def case(seed: int):
    """(error of the fit in bp, vega, vega on the clean surface); None: refused."""
    smile, quoted = drawn(seed)
    try:
        error = 1e4 * qm.value_notes([], quoted)["fit_error"]
        return error, vega(quoted), vega(surface(smile, 0.35, 0.35, 0.0, 2.5, seed))
    except qm.InvalidInput:
        return None


def check(seed: int):
    """Per note: (error of the fit in bp, distance to the recall level, then for each of the two
    ways: the vegas do not add up, the values are not on a line); None: refused."""
    rng, by = np.random.default_rng(seed), ladder.SHIFT
    market = drawn(seed)[1]
    notes = {}
    for k in range(12):
        past = int(rng.integers(4))
        first = rng.uniform(0.02, 0.5)
        notes[f"n{k}"] = NOTE | {
            "key": f"n{k}",
            "initial": SPOT * rng.uniform(0.85, 1.2),
            "past": past,
            "observations": [first + 0.5 * i for i in range(4 - past)],
        }
    asked = list(notes.values())

    def values(shift: float) -> dict:
        vols = [[v + shift for v in row] for row in market["vols"]["vols"]]
        moved = market | {"vols": market["vols"] | {"vols": vols}}
        return qm.value_notes(asked, moved)["values"]

    try:
        error = 1e4 * qm.value_notes([], market)["fit_error"]
        curve = market["curve"] | {"times": [t - DAY for t in market["curve"]["times"]]}
        explained = qm.explain_notes(asked, market, market | {"curve": curve}, DAY)
        low, here, high = values(-by), values(0.0), values(by)
        shifts = qm.note_vol_shift(asked, market, by)
    except qm.InvalidInput:
        return None
    out = []
    for k, n in notes.items():
        total = np.sum(explained[k]["vega"])
        row = [error, abs(math.log(SPOT / n["initial"]))]
        for vega_, bend in (
            ((high[k] - low[k]) / (2 * by), high[k] - 2 * here[k] + low[k]),
            (shifts[k]["vega"], shifts[k]["bend"]),
        ):
            slack = max(ladder.VEGA_LIMIT * abs(vega_), ladder.VEGA_FLOOR)
            row += [abs(total - vega_) > slack, abs(bend) > ladder.BEND_LIMIT]
        out.append(row)
    return out


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--cases", type=int, default=100)
    ap.add_argument("--first", type=int, default=1000, help="the first seed")
    ap.add_argument("--workers", type=int, default=4)
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    seeds = range(a.first, a.first + a.cases)
    with Pool(a.workers) as pool:
        out = pool.map(check if a.check else case, seeds, chunksize=2)
    if a.check:
        rows = np.array([x for r in out if r is not None for x in r])
        fine, near = rows[:, 0] <= 100, rows[:, 1] <= 0.03
        print(f"{a.cases} surfaces, {sum(r is None for r in out)} refused")
        print(f"{fine.sum()} notes of {len(rows)} on a fit within 100 bp")
        for name, at in (("a grid each", 2), ("one grid", 4)):
            vega_off, bent = rows[fine, at] > 0, rows[fine, at + 1] > 0
            either = vega_off | bent
            print(
                f"{name}: {either.sum()} refused ({vega_off.sum()} by the vega, "
                f"{bent.sum()} by the bend); within 3 % of the recall level, "
                f"{either[near[fine]].sum()} of {near[fine].sum()}"
            )
        return
    error, got, clean = np.array([r for r in out if r is not None]).T
    gap = np.abs(got - clean)
    off = gap > 0.2 * np.abs(clean)
    print(f"{a.cases} surfaces, {sum(r is None for r in out)} refused")
    print(f"fit: {np.median(error):.0f} bp (median), {np.max(error):.0f} (worst)")
    print(f"vega off by more than 20 %: {100 * np.mean(off):.0f} %")
    print(f"the same, fit within 100 bp: {100 * np.mean(off[error <= 100]):.0f} %")
    print(f"gap of vega: {np.median(gap):.2f} (median), {np.max(gap):.1f} (worst)")
    print(f"vega on the clean surface: {np.median(clean):.0f} (median)")


if __name__ == "__main__":
    main()
