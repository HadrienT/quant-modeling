"""Production's USD market on past days, rebuilt from DTCC's public files, and
Hull-White fitted on each.

The parsing is data-ingest's (QM_DATA_INGEST, by default the neighbouring
checkout) and the medians are the API's own (api/app/swaption_market.py), so
that a day here is what the site would have used. The files are read into a
cache (QM_DTCC_CACHE). No trade, no median rate and no median vol leaves this
module: only the fitted parameters, the size of the misfits and model prices.
"""

from __future__ import annotations

import os
import pickle
import sys
from datetime import date, timedelta
from pathlib import Path
from typing import Dict, List, Optional

import numpy as np
import quantmodeling as qm

from api.app import swaption_market as sm
from api.app.db import SwapRate, SwaptionTrade

from .. import common as co

INGEST = Path(os.environ.get("QM_DATA_INGEST", co.ROOT.parent / "data-ingest"))
CACHE = Path(os.environ.get("QM_DTCC_CACHE", "/tmp/dtcc"))
WINDOW = 10
USD = "NA/Swap OIS USD"
#: Columns of data-ingest's rows (rates.dtcc_swaptions, rates.dtcc_swap_rates).
SEEN_AS_NEW = lambda x: (  # noqa: E731
    x[3] == "NEWT"
    and x[4] == "TRAD"
    and not x[18]
    and (x[19] or 0) > 0
    and (x[17] or 0) > 0
    and x[14] is not None
    and x[11]
    and x[13]
)


def fetch(d: date) -> None:
    path = CACHE / f"{d}.pkl"
    if path.exists():
        return
    sys.path.insert(0, str(INGEST / "src"))
    from data_ingest.sources import _dtcc_common, dtcc_swap_rates, dtcc_swaptions

    rows = _dtcc_common.fetch_day(d)
    if rows is None:
        return
    options = [r for r in dtcc_swaptions.parse_swaptions(rows, d) if r[9] == USD]
    rates = dtcc_swap_rates.parse_swap_rates(rows, d, {USD: "USD"})
    CACHE.mkdir(parents=True, exist_ok=True)
    path.write_bytes(pickle.dumps((rates, options)))


def market(d: date) -> Optional[Dict]:
    """What the API would have read on the evening of `d`: its swap curve and
    the medians of the ten days before. None when no curve was made that day."""
    days = [d - timedelta(days=i) for i in range(WINDOW, -1, -1)]
    paths = [(x, CACHE / f"{x}.pkl") for x in days]
    stored = {x: pickle.loads(p.read_bytes()) for x, p in paths if p.exists()}
    curves = {
        x: [SwapRate(r[3], r[4], r[7]) for r in rates]
        for x, (rates, _) in stored.items()
        if len(rates) >= 5
    }
    if d not in curves:
        return None
    trades = {}
    for x, (_, rows) in sorted(stored.items()):
        for r in filter(SEEN_AS_NEW, rows):
            traded = r[5].date() if r[5] else x
            terms = (r[8], r[11], r[13], r[14], r[17], r[19], r[21])
            trades[r[0]] = SwaptionTrade(x, traded, *terms)
    grid = sm.atm_normal_vols(list(trades.values()), curves)
    return {
        "ois": [(float(r.tenor_years), r.rate) for r in curves[d]],
        "vols": [(p.expiry, float(p.tenor), p.normal_vol) for p in grid.points],
        "trades": [p.trades for p in grid.points],
    }


def vols_of(c: Dict):
    return np.array(c["market_vols"]), np.array(c["model_vols"])


def fit(ois, vols) -> Dict:
    curve = qm.bootstrap_ois_curve([], ois)
    T, P = curve["times"], curve["discount_factors"]
    c = qm.calibrate_hull_white(T, P, T, P, vols, 1, 1, None)
    a, s = c["mean_reversion"], c["sigma"]

    def bermudan(years, payer):
        dates = [1.0 + i for i in range(years)]
        r = qm.price_swaption(
            *(T, P, T, P, 1.0, float(years), None, payer, 1, 1, 1e4),
            hull_white=(a, s),
            bermudan_exercises=dates,
        )
        return r["hull_white_bermudan"]

    errors = 1e4 * (np.array(c["model_vols"]) - np.array(c["market_vols"]))
    return {
        "a": a,
        "sigma_bp": 1e4 * s,
        "rmse": c["rmse_bp"],
        "worst": float(np.abs(errors).max()),
        "ratio_of_worst": float(
            (vols_of(c)[0] / vols_of(c)[1])[np.abs(errors).argmax()]
        ),
        "worst_at": int(np.abs(errors).argmax()),
        "payer": bermudan(5, True),
        "receiver": bermudan(9, False),
    }


def day(d: date) -> Optional[Dict]:
    m = market(d)
    if m is None or len(m["vols"]) < 4:
        return None
    full = fit(m["ois"], m["vols"])
    i = full.pop("worst_at")
    rest = [v for j, v in enumerate(m["vols"]) if j != i]
    without = fit(m["ois"], rest)
    without.pop("worst_at")
    row = {"date": d.isoformat(), "vols": len(m["vols"]), **full}
    return {**row, "trades_of_worst": m["trades"][i], "without_worst": without}


def weekdays(first: date, last: date) -> List[date]:
    n = (last - first).days + 1
    days = [first + timedelta(days=i) for i in range(n)]
    return [d for d in days if d.weekday() < 5]
