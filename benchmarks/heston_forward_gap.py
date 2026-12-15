#!/usr/bin/env python3
"""The forwards Heston is fitted on against the ones Hull-White prices on
(issue 635, item 2). Read-only: the data-ingest database, nothing written.

calibrate_heston (stochastic_vol.heston_targets, heston_hull_white.py) fits
each slice at F = S e^{(r - q) T} with the flat (rate, dividend) of the
snapshot -- under QM_OPTION_DATA=chain_iv the market carry fitted at the
horizon (market_snapshot.local_vol_market), under legacy the typed rate and
the trailing yield. model='hull_white' and 'heston_hull_white' then price on
the government curve: forward S e^{-q T} / P_gov(0, T). For each slice the
script prints the three forwards (the calibration's, the market's own at T
from the option chain, the government curve's), the log gaps in basis points
and what the gap is worth at the money in implied-vol points, |dC / vega| =
N(d1) |dF| / (F phi(d1) sqrt(T)).

What the gap does NOT move: the fitted parameters. heston_targets builds
each strike as F e^k from the slice's log-moneyness k, and Heston's (and
H1-HW's) implied vol is a function of (k, T) alone, the price homogeneous of
degree one in (F, K): the fit at another forward level returns the same
parameters (checked 2026-12-15: rates 4.9 % and 3.9 % on the same (k, T,
vol) targets, theta equal to 3e-6 relative, the optimizer's tolerance, with
and without H1-HW). What it moves is the pricing: the hybrid models put the
fitted smile around the government forward, the market's options sit around
the chain's own forward ("F market"), so a strike is priced at the wrong
moneyness by the column "gov-mkt".

    PGHOST=127.0.0.1 PGPORT=5433 QM_OPTION_DATA=chain_iv \\
        python benchmarks/heston_forward_gap.py SPY [--date 2026-12-14] [--horizon 1]
"""

from __future__ import annotations

import argparse
import math
import os
import sys
from datetime import date
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "api"))
os.environ.setdefault("QM_AUDIT_SINK", "spool")


def main() -> int:
    from app import chain_iv, db, market_snapshot, rates
    from app.stochastic_vol import heston_targets

    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("ticker")
    parser.add_argument("--date", type=date.fromisoformat, default=None)
    parser.add_argument("--horizon", type=float, default=None)
    args = parser.parse_args()

    snap = args.date or db.latest_options_snapshot_date(args.ticker)
    market = market_snapshot.local_vol_market(args.ticker, None, snap, args.horizon)
    curve = rates.currency_discount_curve("USD")
    print(
        f"{args.ticker} {market.valuation_date} spot {market.spot:.2f} "
        f"option data {market.option_data}, flat rate {market.rate:.4%} "
        f"dividend {market.dividend:.4%}; USD government curve of {curve.as_of}"
    )

    def p_gov(t: float) -> float:
        ts, dfs = curve.times, curve.dfs
        if t <= ts[0]:
            return dfs[0] ** (t / ts[0])
        for i in range(1, len(ts)):
            if t <= ts[i]:  # log-linear in t between pillars
                w = (t - ts[i - 1]) / (ts[i] - ts[i - 1])
                return math.exp((1 - w) * math.log(dfs[i - 1]) + w * math.log(dfs[i]))
        return dfs[-1] ** (t / ts[-1])

    market_curve = None
    if market.option_data == "chain_iv":
        expiries = db.options_chain_iv_expiries(args.ticker, market.valuation_date)
        market_curve = chain_iv.CarryCurve.of(expiries, market.spot)

    _, ttms, vols = heston_targets(market)
    atm = {}
    for t, v in zip(ttms, vols):
        atm.setdefault(t, []).append(v)
    print(
        f"{'T':>7} {'F calib':>10} {'F market':>10} {'F gov':>10} "
        f"{'gov-calib bp':>13} {'mkt-calib bp':>13} {'gov-mkt bp':>11} {'vol pts':>8}"
    )
    worst = 0.0
    for t in sorted(atm):
        f_cal = market.spot * math.exp((market.rate - market.dividend) * t)
        f_mkt = market_curve.forward(t) if market_curve else float("nan")
        f_gov = market.spot * math.exp(-market.dividend * t) / p_gov(t)
        sigma = sorted(atm[t])[len(atm[t]) // 2]  # a mid quote's vol
        sd = sigma * math.sqrt(t)
        d1 = 0.5 * sd
        nd1 = 0.5 * math.erfc(-d1 / math.sqrt(2))
        phi = math.exp(-0.5 * d1 * d1) / math.sqrt(2 * math.pi)
        # against the market's own forward when the chain gives one
        f_ref = f_mkt if market_curve else f_cal
        vol_pts = 100 * nd1 * abs(f_gov - f_ref) / (f_ref * phi * math.sqrt(t))
        worst = max(worst, vol_pts)
        print(
            f"{t:7.3f} {f_cal:10.2f} {f_mkt:10.2f} {f_gov:10.2f} "
            f"{1e4 * math.log(f_gov / f_cal):13.1f} "
            f"{1e4 * math.log(f_mkt / f_cal):13.1f} "
            f"{1e4 * math.log(f_gov / f_mkt):11.1f} {vol_pts:8.2f}"
        )
    print(
        f"worst at-the-money effect of the government forward against the market's: {worst:.2f} vol points"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
