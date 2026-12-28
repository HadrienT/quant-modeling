"""Mistakes planted on purpose in the C++, and whether the checks see them.

    PYTHONPATH=. python -m validation.autocall_slv.planted build   # once, in a throwaway worktree
    PYTHONPATH=. python -m validation.autocall_slv.planted         # every mistake, about 40 minutes

`planted.patch` adds ten mistakes to a copy of the library, one switched on at
a time by the environment variable QM_PLANTED. Nothing of it is ever merged:
`build` applies it in a git worktree of its own and installs the module in
BUILD, which only this file reads.

`resume` in place of `build` keeps the mistakes already in planted.json.

The checks are the file's own. Each compares the library with a number that
does not come from it, except "slv", whose challenger is given the module's own
leverage: it tests the pricing and not the calibration. The tolerances were
fixed on the size of the noise and of the grids before the mistakes were run. A mistake is seen when at
least one check is outside.
"""

from __future__ import annotations

import json
import math
import os
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Dict, List

from .. import common as co

HERE = Path(__file__).resolve().parent
BUILD = Path(os.environ.get("QM_PLANTED_BUILD", "/tmp/qm_planted"))
MISTAKES = {
    0: "none",
    1: "leverage read at the first date's column at every step",
    2: "sign of the step's spot-variance correction",
    3: "variance's atom at zero forgotten in the martingale correction",
    4: "spot-variance correlation not scaled by the leverage",
    5: "factor 2 lost in the variance of the variance",
    6: "knock-out conditioned on the step's whole vol, not the part left once the variance is known",
    7: "first step's carry used at every step",
    8: "calibration: E[sqrt(v)]^2 in place of E[v]",
    9: "calibration: local vol read at S0 e^x, not at the forward",
    10: "calibration: E[v] in place of E[v given S]",
}
#: Tolerances, per 1,000 of notional, on top of three standard errors.
TOLERANCE = {
    "forward": 0.0,
    "heston": 0.15,
    "slv": 0.15,
    "vanillas": 1.0,
    "end_to_end": 0.5,
    "coarse": 0.5,
}
PATHS = 2**18


def build() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        tree = Path(tmp) / "tree"
        git = ["git", "-C", str(co.ROOT)]
        subprocess.run(
            [*git, "worktree", "add", "--detach", str(tree), "HEAD"], check=True
        )
        try:
            subprocess.run(
                ["git", "-C", str(tree), "apply", str(HERE / "planted.patch")],
                check=True,
            )
            pip = [sys.executable, "-m", "pip", "install", str(tree)]
            flags = [
                "--no-build-isolation",
                "--no-deps",
                "--upgrade",
                "--target",
                str(BUILD),
            ]
            subprocess.run([*pip, *flags], check=True)
        finally:
            subprocess.run(
                [*git, "worktree", "remove", "--force", str(tree)], check=True
            )


def _row(check: str, what: str, value: float, exact: float, se: float) -> Dict:
    limit = 3 * se + TOLERANCE[check]
    gap = value - exact
    return {
        "check": check,
        "what": what,
        "gap": gap,
        "limit": limit,
        "seen": bool(abs(gap) > limit),
    }


def coarse() -> List[Dict]:
    """Heston again, with 12 steps a year in place of 504: the scheme draws
    the variance from its exact mean and variance, so it stays right, while a
    mistake inside the step grows with the step. Added after the first seven
    mistakes were run, because three of them passed every other check."""
    from . import run

    m, rows = run.market(), []
    one = co.Leverage([1.0, 1e4], [0.0, 5.0], [1.0] * 4, 0.0)
    for name in run.NOTES:
        r = run.mc(m, name, "slv", one, paths=PATHS, steps=12)
        exact = run.saved("heston")[name]["pde"]
        rows.append(_row("coarse", name, r["price"], exact, r["se"]))
    return rows


def check() -> List[Dict]:
    """The checks, on the module this process imported."""
    from . import run

    m, L = run.market(), run.production_leverage()
    c = run.curve(m)
    rows = coarse()

    # what no model may change: the forward and the discount factor
    for day, t in zip(co.ATHENA.dates[::2], co.ATHENA.times()[::2]):
        script = f"{day.isoformat()}\n    pays {1000 / m.spot!r} * spot()\n"
        r = co.price(m, script, "slv", L, paths=PATHS // 4)
        exact = 1000 * float(c.forward(t) * c.discount(t)) / m.spot
        rows.append(
            _row("forward", f"S at {t:.0f} y", r["npv"], exact, r["mc_std_error"])
        )

    # no leverage: Heston, against the challenger's PDE
    one = co.Leverage([1.0, 1e4], [0.0, 5.0], [1.0] * 4, 0.0)
    for name in run.NOTES:
        r = run.mc(m, name, "slv", one, paths=PATHS // 2)
        exact = run.pde(m, one, run.note(name))
        rows.append(_row("heston", name, r["price"], exact, r["se"]))

    # the module's own leverage: Monte Carlo against the challenger's PDE
    particles = json.loads((run.OUT / "end_to_end.json").read_text())
    for name in run.NOTES:
        r = run.mc(m, name, "slv", L, paths=PATHS, seeds=2)
        rows.append(
            _row("slv", name, r["price"], run.pde(m, L, run.note(name)), r["se"])
        )
        p = particles[name]
        rows.append(
            _row(
                "end_to_end", name, r["price"], p["price"], math.hypot(r["se"], p["se"])
            )
        )

    # the vanillas the notes are made of, against the surface
    for day, t, kind, level in (
        (co.ATHENA.dates[2], co.ATHENA.times()[2], "digital", 1.0),
        (co.ATHENA.dates[2], co.ATHENA.times()[2], "put", 1.0),
        (co.ATHENA.dates[2], co.ATHENA.times()[2], "put", 0.6),
        (co.ATHENA.dates[2], co.ATHENA.times()[2], "digital", 0.6),
    ):
        r = co.price(
            m, run._repricing_script(kind, day, level), "slv", L, paths=PATHS // 2
        )
        exact = run.surface_price(kind, level, t)["price"]
        what = f"{kind} {level:.0%} at {t:.0f} y"
        rows.append(_row("vanillas", what, r["npv"], exact, r["mc_std_error"]))
    return rows


def main(resume: bool) -> None:
    from . import run

    path = run.OUT / "planted.json"
    done = json.loads(path.read_text())["mistakes"] if resume and path.exists() else []
    for n, label in MISTAKES.items():
        if any(m["mistake"] == n for m in done):
            continue
        env = {
            **os.environ,
            "QM_PLANTED": str(n),
            "PYTHONPATH": f"{BUILD}{os.pathsep}{co.ROOT}",
        }
        cmd = [sys.executable, "-m", "validation.autocall_slv.planted", "check"]
        r = subprocess.run(
            cmd, env=env, cwd=co.ROOT, check=True, stdout=subprocess.PIPE, text=True
        )
        rows = json.loads(r.stdout.splitlines()[-1])
        seen = sorted({x["check"] for x in rows if x["seen"]})
        done.append({"mistake": n, "label": label, "seen_by": seen, "rows": rows})
        print(n, label, seen, flush=True)
        run.write("planted", {"tolerance": TOLERANCE, "mistakes": done})


if __name__ == "__main__":
    what = sys.argv[1] if len(sys.argv) > 1 else ""
    if what == "build":
        build()
    elif what == "check":
        rows = check()
        assert (
            str(BUILD) in sys.modules["quantmodeling"].__file__
        ), "not the planted module"
        print(json.dumps(rows))
    else:
        main(resume=what == "resume")
