#!/usr/bin/env python3
"""Does the vega of an autocallable hold when the quoted calls stop near the money? (WP 40,
section 14, #929.)

Made-up surfaces: a smile per expiry, sloped and bent, drawn at random with some noise, whose calls
are quoted to a moneyness ln(K/F)/sqrt(T) of 0.05 to 0.35 only. Each note is explained on that surface
and on the clean one, quoted everywhere, and the two sums of vegas are compared.

    python scripts/autocall_fit_stability.py --cases 100
"""

import argparse
import math
from multiprocessing import Pool

import numpy as np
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


def case(seed: int):
    """(error of the fit in bp, vega, vega on the clean surface); None: refused."""
    rng = np.random.default_rng(seed)
    smile = rng.uniform(0.09, 0.3), -rng.uniform(0.1, 0.25), rng.uniform(0.0, 0.15)
    calls_to, noise = rng.uniform(0.05, 0.35), rng.choice([0.0005, 0.001, 0.003])
    longest, short_calls_to = rng.choice([1.1, 1.6, 2.5]), rng.uniform(0.1, 0.35)
    quoted = surface(smile, calls_to, short_calls_to, noise, longest, seed)
    try:
        error = 1e4 * qm.value_notes([], quoted)["fit_error"]
        return error, vega(quoted), vega(surface(smile, 0.35, 0.35, 0.0, 2.5, seed))
    except qm.InvalidInput:
        return None


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--cases", type=int, default=100)
    ap.add_argument("--first", type=int, default=1000, help="the first seed")
    ap.add_argument("--workers", type=int, default=4)
    a = ap.parse_args()
    with Pool(a.workers) as pool:
        out = pool.map(case, range(a.first, a.first + a.cases), chunksize=2)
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
