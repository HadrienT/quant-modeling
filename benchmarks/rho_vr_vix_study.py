"""Issue #665: can history give Heston-Hull-White's variance-rate correlation?

rho_{v,r} is 0 by default (decided with #616). This study estimates it the way
rho_{S,r}'s historical default is estimated (heston_hull_white.py,
xva_equity._correlation): Pearson correlation of weekly changes (Friday
closes, xva_fx._weekly) with the 95 % Fisher-z interval (xva_fx._correlation).

The variance proxy is VIX^2 (FRED VIXCLS, stored by data-ingest's fred-macro
DAG): (VIX / 100)^2 is the 30-day variance swap rate, i.e. the risk-neutral
expectation of the integrated variance over 30 days, which under Heston is
an affine function of v_t, so weekly changes of VIX^2 are proportional to
weekly changes of v (up to the 30-day mean-reversion weight). The rates are
the short rate (DTB3, 3-month T-bill; DFF, effective fed funds) and the
5-year Treasury yield (DGS5, rho_{S,r}'s series).

For each pair it reports the estimate on the full history, on the last 1, 2,
3 and 5 years (the windows the API uses for rho_{S,r} are 2 and 3 years), and
the spread of rolling 2-year estimates stepped by a quarter since 2000: their
range, standard deviation and the fraction of windows whose 95 % interval
excludes 0. It also prints the same table for rho_{S,r} (SPY log returns
against DGS5) as the reference of what the project already adopts.

    .venv/bin/python benchmarks/rho_vr_vix_study.py [--as-of 2026-12-14]
        [--prices [--rhos -0.29 -0.16 0.22] [--seeds 8] [--paths 262144]]

--spy K also prices SPY's calls at strike K on the site's route (4 seeds by
default). --prices also prices BENCHOP-SLV problem 3 under Heston-Hull-White at
rho_{v,r} = 0 and at each of --rhos (the native module: run it with
SKBUILD_EDITABLE_SKIP=<build>/pypkg to skip the editable rebuild).

Read-only: it reads the data-ingest Postgres through api/app/db.py (PG*
variables of .env, PGHOST = the container's IP from the host).
"""

from __future__ import annotations

import argparse
import math
import os
import sys
from datetime import date, timedelta

import pandas as pd

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "api"))

from app import db  # noqa: E402
from market_settings import production_market  # noqa: E402

Z95 = 1.959964


def weekly(s: pd.Series) -> pd.Series:
    s = s.sort_index()
    s.index = pd.to_datetime(s.index)
    return s.resample("W-FRI").last().dropna()


def corr(a: pd.Series, b: pd.Series):
    j = pd.concat([a, b], axis=1, join="inner").dropna()
    n = len(j)
    if n < 52:
        return None
    r = float(j.iloc[:, 0].corr(j.iloc[:, 1]))
    z = math.atanh(r)
    h = Z95 / math.sqrt(n - 3)
    return r, math.tanh(z - h), math.tanh(z + h), n


def window(s: pd.Series, start, end) -> pd.Series:
    return s[(s.index > pd.Timestamp(start)) & (s.index <= pd.Timestamp(end))]


def study(name: str, x: pd.Series, y: pd.Series, as_of: date) -> None:
    print(f"\n== {name}")
    print(f"{'window':<12}{'rho':>8}{'95% low':>9}{'95% high':>9}{'weeks':>7}")
    for label, years in (("1y", 1), ("2y", 2), ("3y", 3), ("5y", 5), ("full", None)):
        start = (
            as_of - timedelta(days=round(365 * years)) if years else date(1900, 1, 1)
        )
        got = corr(window(x, start, as_of), window(y, start, as_of))
        if got:
            print(f"{label:<12}{got[0]:>8.3f}{got[1]:>9.3f}{got[2]:>9.3f}{got[3]:>7d}")
    # Rolling 2-year windows, quarterly steps, since 2000.
    rows = []
    end = pd.Timestamp("2002-01-01")
    while end <= pd.Timestamp(as_of):
        start = end - pd.Timedelta(days=730)
        got = corr(window(x, start, end), window(y, start, end))
        if got:
            rows.append((end.date(), *got))
        end += pd.DateOffset(months=3)
    r = pd.DataFrame(rows, columns=["end", "rho", "low", "high", "n"])
    sig = ((r.low > 0) | (r.high < 0)).mean()
    pos = (r.rho > 0).mean()
    print(
        f"rolling 2y (quarterly, {len(r)} windows since 2002): mean {r.rho.mean():.3f}, "
        f"sd {r.rho.std():.3f}, min {r.rho.min():.3f} ({r.end[r.rho.idxmin()]}), "
        f"max {r.rho.max():.3f} ({r.end[r.rho.idxmax()]}), "
        f"interval excludes 0 in {sig:.0%}, positive in {pos:.0%}"
    )
    last = r.tail(12)
    print("last 12 rolling 2y: " + ", ".join(f"{v:+.2f}" for v in last.rho))
    # Out of sample: does a trailing estimate forecast the next year's
    # realised correlation better than 0? Quarterly forecast dates since
    # 2002, each forecast scored on the 52 weeks after it.
    rows = []
    t = pd.Timestamp("2002-01-01")
    while t + pd.Timedelta(days=365) <= pd.Timestamp(as_of):
        realised = corr(
            window(x, t, t + pd.Timedelta(days=365)),
            window(y, t, t + pd.Timedelta(days=365)),
        )
        two = corr(
            window(x, t - pd.Timedelta(days=730), t),
            window(y, t - pd.Timedelta(days=730), t),
        )
        expanding = corr(
            window(x, pd.Timestamp("1900-01-01"), t),
            window(y, pd.Timestamp("1900-01-01"), t),
        )
        if realised and two and expanding:
            rows.append((realised[0], two[0], expanding[0]))
        t += pd.DateOffset(months=3)
    f = pd.DataFrame(rows, columns=["realised", "two", "expanding"])
    mse = {k: float(((f[k] - f.realised) ** 2).mean()) for k in ("two", "expanding")}
    mse["zero"] = float((f.realised**2).mean())
    print(
        f"next-year forecast RMSE over {len(f)} dates: 0 -> {math.sqrt(mse['zero']):.3f}, "
        f"trailing 2y -> {math.sqrt(mse['two']):.3f}, expanding -> {math.sqrt(mse['expanding']):.3f}"
    )


def vasicek_zcb(a: float, b: float, s: float, r0: float, t: float) -> float:
    big_b = (1 - math.exp(-a * t)) / a
    log_a = (b - s * s / (2 * a * a)) * (big_b - t) - s * s * big_b * big_b / (4 * a)
    return math.exp(log_a - big_b * r0)


def benchop_prices(rhos, seeds: int, paths: int) -> None:
    """BENCHOP-SLV problem 3 (von Sydow et al. 2019, Table A7; the setup of
    tests/testHestonHullWhite.cpp: QE, 16 steps a year, Sobol, spot control
    variate) priced at each rho_{v,r} on the same seeds: the price move
    against 0 is measured on paired seeds, so its standard error is the
    spread of the per-seed differences over sqrt(seeds), far below the
    price's own error."""
    import quantmodeling as qm

    times = [0.25 * i for i in range(1, 81)]
    dfs = [vasicek_zcb(0.08, 0.10, 0.09, 0.10, t) for t in times]
    heston = dict(v0=0.04, kappa=0.5, theta=0.04, xi=1.0, rho=-0.9)
    print(
        f"\n== BENCHOP-SLV 3 (xi = 1, rho_S,v = -0.9, rho_S,r = 0), {seeds} seeds x {paths} paths"
    )
    print(
        f"{'T':>4}{'S0':>6}{'rho_vr':>8}{'price':>11}{'MC se':>8}{'move':>9}{'move se':>9}{'move/se':>9}"
    )
    for years, expiry in ((1, "2027-12-14"), (5, "2031-12-15"), (10, "2036-12-11")):
        for spot in (75.0, 100.0, 125.0) if years == 10 else (100.0,):
            per = {}
            for rho_vr in (0.0, *rhos):
                per[rho_vr] = [
                    qm.price_script(
                        f"{expiry}\n    pays max(spot() - 100, 0)\n",
                        spot,
                        0.1,
                        0.0,
                        0.2,
                        "2026-12-14",
                        n_paths=paths,
                        seed=seed,
                        model="heston_hull_white",
                        steps_per_year=16,
                        heston=heston,
                        hull_white=dict(
                            mean_reversion=0.08,
                            sigma=0.09,
                            rho=0.0,
                            rho_variance=rho_vr,
                        ),
                        curve_times=times,
                        curve_dfs=dfs,
                        threads=4,
                        variance_scheme="qe",
                        control_variate=True,
                    )
                    for seed in range(1, seeds + 1)
                ]
            base = [r["npv"] for r in per[0.0]]
            for rho_vr, rs in per.items():
                npv = [r["npv"] for r in rs]
                mean = sum(npv) / seeds
                se = math.sqrt(sum(r["mc_std_error"] ** 2 for r in rs)) / seeds
                d = [x - y for x, y in zip(npv, base)]
                dm = sum(d) / seeds
                dse = (
                    math.sqrt(sum((x - dm) ** 2 for x in d) / (seeds - 1) / seeds)
                    if rho_vr
                    else 0.0
                )
                ratio = f"{dm / dse:9.1f}" if dse else f"{'':>9}"
                print(
                    f"{years:>4}{spot:>6.0f}{rho_vr:>8.2f}{mean:>11.4f}{se:>8.4f}"
                    f"{dm:>9.4f}{dse:>9.4f}{ratio}"
                )


def site_prices(
    ticker: str, strike: float, expiries, rhos, seeds: int, paths: int
) -> None:
    """The site's route (pricing_service.price_script, model
    heston_hull_white, the Pricing page's Hull-White defaults): Heston is
    refitted by H1-HW at each rho_{v,r}, then the ATM calls priced on the
    same seeds. Run with QM_AUDIT_SINK=spool and a scratch LOG_DIR; the
    surface switches are production's (market_settings.py)."""
    from app import pricing_service
    from app.schemas import ScriptRequest

    print(
        f"\n== {ticker} on the site's route, K = {strike:g}, {seeds} seeds x {paths} paths"
    )
    for expiry in expiries:
        per = {}
        for rho_vr in (0.0, *rhos):
            hw = dict(
                mean_reversion=0.03, sigma=0.01, currency="USD", curve="government"
            )
            if rho_vr:
                hw["rho_variance"] = rho_vr
            per[rho_vr] = [
                pricing_service.price_script(
                    ScriptRequest(
                        script=f"{expiry}\n    pays max(spot() - {strike:g}, 0)\n",
                        model="heston_hull_white",
                        ticker=ticker,
                        n_paths=paths,
                        seed=seed,
                        greeks_method="none",
                        hull_white=hw,
                    )
                )
                for seed in range(1, seeds + 1)
            ]
            fit = per[rho_vr][0].model_choice.calibration.heston_hull_white
            p = {q.name: q.value for q in fit.parameters}
            print(
                f"{expiry} rho_vr {rho_vr:+.2f}: xi {p['xi']:.3f} kappa {p['kappa']:.3f} "
                f"rho_S,r {p['rho_spot_rate']:.3f} IV RMSE {fit.iv_rmse:.4f}"
            )
        base = [r.npv for r in per[0.0]]
        for rho_vr, rs in per.items():
            npv = [r.npv for r in rs]
            mean = sum(npv) / seeds
            se = math.sqrt(sum(r.mc_std_error**2 for r in rs)) / seeds
            d = [x - y for x, y in zip(npv, base)]
            dm = sum(d) / seeds
            dse = (
                math.sqrt(sum((x - dm) ** 2 for x in d) / (seeds - 1) / seeds)
                if rho_vr
                else 0.0
            )
            print(
                f"{expiry} rho_vr {rho_vr:+.2f}: {mean:.4f} (se {se:.4f}) move {dm:+.4f} "
                f"(se {dse:.4f}) = {dm / mean * 1e4:+.1f} bp"
            )


def main() -> None:
    p = argparse.ArgumentParser()
    p.add_argument("--as-of", type=date.fromisoformat, default=date(2026, 12, 14))
    p.add_argument("--prices", action="store_true", help="also BENCHOP-SLV 3's prices")
    p.add_argument("--rhos", type=float, nargs="*", default=[-0.29, -0.16, 0.22])
    p.add_argument(
        "--spy",
        type=float,
        metavar="STRIKE",
        help="also SPY's ATM calls on the site's route at this strike",
    )
    p.add_argument(
        "--expiries", nargs="*", default=["2027-12-17", "2028-12-15", "2031-12-19"]
    )
    p.add_argument("--seeds", type=int, default=8)
    p.add_argument("--paths", type=int, default=1 << 18)
    args = p.parse_args()
    as_of = args.as_of
    vix = db.fred_series("VIXCLS")
    var = weekly((vix / 100.0) ** 2).diff().dropna()
    spy = db.price_history("SPY")
    spy = pd.Series([c for _, c in spy], index=[d for d, _ in spy])
    d_logs = weekly(spy).map(math.log).diff().dropna()
    rates = {
        k: weekly(db.fred_series(k)).diff().dropna() for k in ("DTB3", "DFF", "DGS5")
    }
    print(f"VIXCLS {vix.index.min().date()} .. {vix.index.max().date()}, as of {as_of}")
    for k, d in rates.items():
        study(f"rho_v,r: d(VIX^2) vs d{k}", var, d, as_of)
    study("rho_S,r (reference): dlog SPY vs dDGS5", d_logs, rates["DGS5"], as_of)
    study(
        "rho_S,v (sanity: Heston's leverage): dlog SPY vs d(VIX^2)", d_logs, var, as_of
    )
    if args.prices:
        benchop_prices(args.rhos, args.seeds, args.paths)
    if args.spy:
        production_market()
        site_prices(
            "SPY", args.spy, args.expiries, args.rhos[:2], args.seeds // 2, args.paths
        )


if __name__ == "__main__":
    main()
