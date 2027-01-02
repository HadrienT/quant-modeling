"""Mistakes planted on purpose in the C++, and whether the checks see them.

    PYTHONPATH=. python -m validation.local_vol.planted build   # once, in a throwaway worktree
    PYTHONPATH=. python -m validation.local_vol.planted         # every mistake, about two minutes

The checks are the file's own, shorter, each against a number that does not
come from the library. Their limits were fixed before the mistakes were run:
three standard errors plus LIMITS for a simulated price. The checks on four
dates (`four`, `gamma`) were added after a first run, in which mistakes 5, 7 and
8 were not seen.
"""

from __future__ import annotations

import os
from pathlib import Path
from typing import Dict, List

import numpy as np

from ..heston import plant

HERE = Path(__file__).resolve().parent
BUILD = Path(os.environ.get("QM_PLANTED_BUILD", "/tmp/qm_planted")) / "local_vol"
MODULE = "validation.local_vol.planted"
MISTAKES = {
    0: "none",
    1: "local vol: curvature of the smile counted for half",
    2: "local vol: strikes measured from the spot, not the forward",
    3: "local vol: column after an expiry read in the interval before",
    4: "local vol: grid cut at the lowest quoted strike, flat below",
    5: "equation: local vol not read anew when an expiry is crossed",
    6: "equation: grid point on the barrier counted as fully alive",
    7: "equation: no damped step after a barrier or exercise date",
    8: "equation: last exercise date before expiry forgotten",
    9: "simulation: second-order term with the wrong sign",
    10: "sensitivities: vol's factor lost in the adjoint",
}
#: Vol points for the grid, per 1,000 for the prices, per cent for the vega, per
#: 1 % of spot squared for the gamma.
LIMITS = {
    "grid": 0.01,
    "vanillas": 0.25,
    "products": 0.3,
    "average": 0.1,
    "vega": 1.0,
    "four": 0.05,
    "gamma": 0.5,
}


def check(_: str) -> List[Dict]:
    from . import run, site

    # the library calibrates and builds its grid, from quotes made with the
    # frozen surface: a mistake there reaches every price
    m = run.rebuilt(run.market())
    c, s, rows = run.curve(m), run.surface(m), []

    def add(name, what, value, exact, se=0.0):
        rows.append(plant.row(name, what, value, exact, 3 * se + LIMITS[name]))

    gap = run._grid_gap(m)
    add("grid", "nodes, worst", max(gap["nodes_worst"], gap["past_band_worst"]), 0.0)
    for t in (0.25, 1.0, 2.0):
        for k in (0.7, 1.0, 1.2):
            F, df = float(c.forward(t)) / m.spot, float(c.discount(t))
            vol = float(s.svi.implied_vol(np.log(k / F), t))
            exact = run.ch.black(F, k, vol * np.sqrt(t), df, k >= 1)
            r = run.library("call" if k >= 1 else "put", m, dates=(t,), strike=k)
            add("vanillas", f"{k:.0%} at {t:g} y", r["price"], 1000 * float(exact))
    for name in run.GRIDDED:
        r = run.library(name, m, greeks=True)
        own = run.own(name, m)
        add("products", name, r["price"], own)
        up, dn = (
            run.own(name, m, var=run._shifted(run.own_var(m), e))
            for e in (0.001, -0.001)
        )
        vega = (up - dn) / 0.2
        found = 1000 / m.spot * 0.01 * r["greeks"]["vega"]
        add("vega", name, 100 * found / vega, 100.0)
    # few dates: nothing smooths what one of them does wrong. The solver
    # alone, on the library's own grid
    few = dict(dates=run.QUARTERS)
    r = run.library("american", m, **few)
    exact = run.own("american", m, var=run.grid_var(m), grid=run.FINE, **few)
    add("four", "american, four dates", r["price"], exact)
    few = dict(dates=run.QUARTERS, barrier=0.995)
    r = run.library("touch", m, greeks=True, **few)
    e, on_grid = 0.005, run.grid_var(m)
    up, mid, dn = (run.held("touch", m, x, var=on_grid, **few) for x in (e, 0.0, -e))
    found = 0.1 * m.spot * r["greeks"]["gamma"]
    add("gamma", "touch, four dates", found, (up - 2 * mid + dn) / e**2 / 1e4)
    price, se = run.simulated(
        "asian", m, paths=2**17, steps=252, milstein_before_dates=True
    )
    add("average", "asian", price, run.own("asian", m), se)
    return rows


def everything() -> None:
    from . import run

    found = plant.campaign(MODULE, BUILD, MISTAKES, parallel=4)
    run.write("planted", {"limits": LIMITS, "mistakes": found})


if __name__ == "__main__":
    plant.main(MODULE, HERE / "planted.patch", BUILD, check, everything)
