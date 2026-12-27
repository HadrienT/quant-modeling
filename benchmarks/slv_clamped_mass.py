"""How often the stored SLV calibrations would be refused for a leverage held
at its floor or cap (issue #881, api/app/stochastic_vol.py's MAX_CLAMPED_MASS).

Reads the calibrations the API stored, one JSON file each, and prints one line
per ticker: how many market dates, the median and the largest share of the
probability mass at the bounds, how many dates are past each limit. Reads
files only: no database, no calibration, standard library alone, so that it
also runs inside the production container:

    python benchmarks/slv_clamped_mass.py api/data
    docker exec -i <api container> python - /app/data < benchmarks/slv_clamped_mass.py

Only the leverages of the forward PDE count (the particles' before 2026-12-15
measured the mass otherwise). A market date calibrated several times (another
rate, a later method) keeps its newest file.
"""

from __future__ import annotations

import json
import sys
from pathlib import Path
from statistics import median
from typing import Dict, List, Tuple

LIMITS = (0.001, 0.005, 0.01, 0.02)


def read(root: Path) -> Dict[str, List[Tuple[str, float, float]]]:
    """ticker -> (market date, mass at the bounds, vol of vol), oldest first."""
    newest: Dict[Tuple[str, str], Tuple[float, float, float]] = {}
    for path in (root / "calibrations" / "stochastic-vol").glob("*.json"):
        d = json.loads(path.read_text())
        if d.get("leverage_method") != "fokker_planck_pde":
            continue
        key, at = (d["ticker"], d["snapshot"]), path.stat().st_mtime
        if key not in newest or at > newest[key][0]:
            newest[key] = (at, d["leverage_clamped_mass"], d["heston"]["xi"])
    out: Dict[str, List[Tuple[str, float, float]]] = {}
    for (ticker, day), (_, mass, xi) in sorted(newest.items()):
        out.setdefault(ticker, []).append((day, mass, xi))
    return out


def main() -> None:
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    tickers = read(Path(sys.argv[1]))
    print(
        f"{'ticker':8}{'dates':>6}{'median':>9}{'largest':>9}{'xi there':>9}"
        + "".join(f"{'>' + format(x, '.1%'):>7}" for x in LIMITS)
    )
    every = [row for rows in tickers.values() for row in rows]
    for ticker, rows in [*tickers.items(), ("all", every)]:
        if not rows:
            continue
        worst = max(rows, key=lambda r: r[1])
        print(
            f"{ticker:8}{len(rows):6}{median(r[1] for r in rows):9.2%}{worst[1]:9.2%}"
            f"{worst[2]:9.2f}"
            + "".join(f"{sum(r[1] > x for r in rows):7}" for x in LIMITS)
        )


if __name__ == "__main__":
    main()
