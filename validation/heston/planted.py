"""Mistakes planted on purpose in the C++, and whether the checks see them.

    PYTHONPATH=. python -m validation.heston.planted build   # once, in a throwaway worktree
    PYTHONPATH=. python -m validation.heston.planted         # every mistake, about three minutes

The checks are the file's own, shorter, each against a number that does not
come from the library. Their limits, per 1,000, were fixed before the mistakes
were run: three standard errors plus LIMITS for a simulated price.
"""

from __future__ import annotations

import os
from pathlib import Path
from typing import Dict, List

import numpy as np

from .. import common as co
from . import plant

HERE = Path(__file__).resolve().parent
BUILD = Path(os.environ.get("QM_PLANTED_BUILD", "/tmp/qm_planted")) / "heston"
MODULE = "validation.heston.planted"
MISTAKES = {
    0: "none",
    1: "formula: today's variance used as the long-run one",
    2: "formula: first term of the series not halved",
    3: "formula: series cut too close to the centre",
    4: "formula: number of terms never increased",
    5: "calibration: every error divided by the first quote's vega",
    6: "calibration: first screening of the starting points cut to two iterations",
    7: "simulation: variance's atom at zero forgotten in the martingale correction",
    8: "simulation: factor 2 lost in the variance of the variance",
    9: "simulation: first step's carry used at every step",
    10: "simulation: spot's own noise not reduced by the correlation",
}
LIMITS = {
    "formula": 0.001,
    "random": 1.0,
    "recovery": 0.001,
    "fit": 0.01,
    "forward": 0.0,
    "exotics": 0.3,
    "coarse": 0.5,
}


def check(_: str) -> List[Dict]:
    from . import run

    ch, m = run.ch, run.market()
    # the challenger's own parameters: a mistake in the fit stays out of the rest
    fitted, m = m.heston, m.with_heston(**run.saved("calibration")["own"])
    c, rows = run.curve(m), []

    def add(name, what, value, exact, se=0.0):
        rows.append(plant.row(name, what, value, exact, 3 * se + LIMITS[name]))

    unit = 1000 / m.spot
    for t in (1 / 12, 0.25, 1.0, 2.0):
        for K in (0.7, 1.0, 1.2):
            try:
                lib = run.closed_form(m, "call", K * m.spot, t)["price"]
            except run.qm.InvalidInput:  # refused: seen
                lib = float("nan")
            own = ch.european(c, m.heston, K * m.spot, t, True)[0]
            add("formula", f"call {K:.0%} at {t:.2g} y", unit * lib, unit * own)
    found = [run._random_job((i, False)) for i in range(200)]
    worst = max(x.get("error_bp", float("inf")) for x in found)
    add("random", "200 random sets, worst", worst, 0.0)

    # the fit: known parameters found again, and the market's own least error
    T, k, V = run._targets(m)
    F, by = m.spot * np.exp((m.rate - m.dividend) * T), run._by_expiry(T, k)
    h = dict(v0=0.04, kappa=2.0, theta=0.06, xi=1.0, rho=-0.6)
    made = ch.model_vols(by, h)
    got = run.qm.calibrate_heston(k * F, T, made, m.spot, m.rate, m.dividend)
    add("recovery", "known parameters", max(abs(got[p] / h[p] - 1) for p in h), 0.0)
    rmse = [
        100 * float(np.sqrt(np.mean((ch.model_vols(by, x) - V) ** 2)))
        for x in (fitted, m.heston)
    ]
    add("fit", "error on the market, vol points", max(rmse[0] - rmse[1], 0), 0.0)

    # the simulation
    for t in (365, 730):
        day = co.VALUATION.replace(year=co.VALUATION.year + t // 365).isoformat()
        r = co.price(m, f"{day}\n    pays spot()\n", "heston", paths=2**16, steps=64)
        exact = float(c.forward(t / 365) * c.discount(t / 365))
        se = unit * r["mc_std_error"]
        add("forward", f"S at {t // 365} y", unit * r["npv"], unit * exact, se)
    year = co.VALUATION.replace(year=co.VALUATION.year + 1).isoformat()
    for K in (0.7, 1.0):
        text = f"{year}\n    pays max({K * m.spot!r} - spot(), 0)\n"
        r = co.price(m, text, "heston", paths=2**17, steps=12)
        own = ch.european(c, m.heston, K * m.spot, 1.0, False)[0]
        what = f"put {K:.0%} at 1 y, 12 steps"
        add("coarse", what, unit * r["npv"], unit * own, unit * r["mc_std_error"])
    for name in run.PRODUCTS:
        try:
            price, se = run.mc(name, m, 2**17, 1)
        except run.qm.InvalidInput:  # the put's closed form is refused
            price, se = float("nan"), 0.0
        add("exotics", name, price, run.own(name, m), se)
    return rows


def everything() -> None:
    from . import run

    found = plant.campaign(MODULE, BUILD, MISTAKES, parallel=2)
    run.write("planted", {"limits": LIMITS, "mistakes": found})


if __name__ == "__main__":
    plant.main(MODULE, HERE / "planted.patch", BUILD, check, everything)
