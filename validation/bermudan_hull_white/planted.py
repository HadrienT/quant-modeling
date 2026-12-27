"""Mistakes planted on purpose in the C++, and whether the checks see them.

    PYTHONPATH=. python -m validation.bermudan_hull_white.planted build   # once, in a throwaway worktree
    PYTHONPATH=. python -m validation.bermudan_hull_white.planted         # every mistake, about a minute

The checks are the file's own, each against a number that does not come from
the library, at the limits of the document's §6. The copy also reads the
lattice's number of points from QM_LATTICE_POINTS, at least 401 in the library:
`points` prices the same swaptions on coarser and finer lattices.
"""

from __future__ import annotations

import os
from pathlib import Path
from typing import Dict, List

from ..heston import plant

HERE = Path(__file__).resolve().parent
BUILD = Path(os.environ.get("QM_PLANTED_BUILD", "/tmp/qm_planted")) / "bermudan"
MODULE = "validation.bermudan_hull_white.planted"
MISTAKES = {
    0: "none",
    1: "drift of the rate under the pricing measure dropped",
    2: "variance of the rate with a decay of a in place of 2a",
    3: "convexity term of a bond forgotten",
    4: "exercising enters the swap half a year late",
    5: "lattice cut at three standard deviations, not eight",
    6: "cubic drawn across the exercise boundary",
    7: "exercise boundary not located between two points",
    8: "calibration stopped too early",
    9: "first exercise date dropped",
    10: "variance between two dates with a decay of a in place of 2a",
}
LIMITS = {"european": 0.01, "lattice": 0.01, "limit_cases": 0.01, "calibration": 0.1}


def check(what: str):
    from . import run

    if what == "points":
        c, a, s = run.curve(), *run.params()
        out = []
        for years in (5, 9, 29):
            t = run.Trade(years, 1)
            lib = run.library(t, run.forward(t, c), a, s)["bermudan"]
            out.append({"years": years + 1, "library": lib})
        return out

    m, c = run.market(), run.curve()
    a, s = run.ch.calibrate(c, m.vols)[:2]
    rows: List[Dict] = []

    def add(name, what, value, exact):
        rows.append(plant.row(name, what, value, exact, LIMITS[name]))

    f = run.fitted(m)
    for (e, n, _), v in zip(m.vols, f["model_vols"]):
        exact = 1e4 * run.ch.atm_vol(c, a, s, e, int(n))
        add("calibration", f"{e:g}y into {n:g}y", 1e4 * v, exact)
    for name, t in run.TRADES.items():
        for d in (-0.01, 0.0, 0.01):
            K = run.forward(t, c) + d
            lib, what = run.library(t, K, a, s), f"{name} {1e4 * d:+.0f} bp"
            own = 1e4 * run.europeans(t, K, a, s, c)[0]
            add("european", what, lib["european"], own)
            own = run.pde(t, K, run.ch.flat(a, s), c)
            add("lattice", what, lib["bermudan"], own)
    for r in run.section_limit_cases()["rows"]:
        add("limit_cases", r["what"], r["price"], r["exact"])
    return rows


def everything() -> None:
    from . import run

    found = plant.campaign(MODULE, BUILD, MISTAKES)
    run.write("planted", {"limits": LIMITS, "mistakes": found})
    rows = []
    for n in (51, 101, 201, 401, 801):
        prices = plant.run(MODULE, BUILD, "points", QM_LATTICE_POINTS=str(n))
        rows.append({"points": n, "prices": {r["years"]: r["library"] for r in prices}})
    run.write("lattice_points", {"rows": rows})


if __name__ == "__main__":
    plant.main(MODULE, HERE / "planted.patch", BUILD, check, everything)
