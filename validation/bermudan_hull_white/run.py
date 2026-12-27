"""Every number of docs/validation/bermudan-hull-white.md.

    PYTHONPATH=. OPENBLAS_NUM_THREADS=1 python -m validation.bermudan_hull_white.run          # all, about ten minutes on 4 cores
    PYTHONPATH=. OPENBLAS_NUM_THREADS=1 python -m validation.bermudan_hull_white.run rivals   # one section

One JSON file per section in results/; `python -m validation.render` writes
them into the document. Prices are in basis points of the swap's notional.
"""

from __future__ import annotations

import json
import math
import subprocess
import sys
import time
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass
from datetime import date
from functools import lru_cache
from pathlib import Path
from typing import Dict, List, Sequence, Tuple

import numpy as np
import quantmodeling as qm
from scipy.optimize import least_squares

from .. import common as co
from . import challenger as ch

OUT = Path(__file__).resolve().parent / "results"
QUOTES = co.ROOT / "web/src/shared/test/rates.fixtures.json"
CORES = 4
BP = 1e4


# --------------------------------------------------------------------------
# The market and the trades


@dataclass(frozen=True)
class Market:
    ois: Tuple[Tuple[float, float], ...]
    vols: Tuple[Tuple[float, float, float], ...]


@dataclass(frozen=True)
class Trade:
    """Every year from `start`, the right to enter what is left of a swap of
    `years` years from `start`. `strike`: over the forward rate."""

    years: int
    side: int
    start: float = 1.0
    strike: float = 0.0

    def dates(self) -> List[float]:
        return [self.start + i for i in range(self.years)]


TRADES = {"payer": Trade(5, 1), "receiver": Trade(9, -1)}


@lru_cache(None)
def market() -> Market:
    q = json.loads(QUOTES.read_text())["quotes"]["usd-sofr"]
    return Market(
        tuple((x["tenor"], x["rate"]) for x in q["curves"]["ois"]),
        tuple((x["expiry"], x["tenor"], x["normal_vol"]) for x in q["swaption_vols"]),
    )


def moved(m: Market, h: float) -> Market:
    return Market(tuple((t, r + h) for t, r in m.ois), m.vols)


@lru_cache(None)
def library_curve(ois) -> Tuple[List[float], List[float]]:
    c = qm.bootstrap_ois_curve([], list(ois))
    return c["times"], c["discount_factors"]


@lru_cache(None)
def fitted(m: Market) -> Dict:
    T, P = library_curve(m.ois)
    return qm.calibrate_hull_white(T, P, T, P, list(m.vols), 1, 1, None)


def params() -> Tuple[float, float]:
    c = fitted(market())
    return c["mean_reversion"], c["sigma"]


@lru_cache(None)
def curve(ois=None, accrual=1.0) -> ch.Curve:
    return ch.bootstrap(ois or market().ois, accrual)


def forward(t: Trade, c: ch.Curve) -> float:
    return ch.forward_annuity(c, t.start, t.years)[0]


def swap(t: Trade, rate: float, accrual=1.0) -> ch.Swap:
    return ch.Swap.yearly(t.start, t.years, rate, t.side, accrual)


def library(t: Trade, rate: float, a: float, s: float, ois=None, dates=None) -> Dict:
    """{european, bermudan}, in bp, as api/app/rates_derivatives.py asks."""
    T, P = library_curve(ois or market().ois)
    r = qm.price_swaption(
        *(T, P, T, P, t.start, float(t.years), rate, t.side > 0, 1, 1, BP),
        hull_white=(a, s),
        bermudan_exercises=dates or t.dates(),
    )
    return {"european": r["hull_white"], "bermudan": r["hull_white_bermudan"]}


def pde(t: Trade, rate: float, m: ch.Steps, c: ch.Curve, n=1200, steps=100, **kw):
    return BP * ch.Pde(c, m, n, steps).bermudan(swap(t, rate), t.dates(), **kw)


def europeans(t: Trade, rate: float, a: float, s: float, c: ch.Curve) -> List[float]:
    """The right to exercise on one date only, for each date."""
    w = swap(t, rate)
    return [ch.european(c, a, ch.y_of(a, s, T), w, T) for T in t.dates()]


def run_all(f, jobs: Sequence) -> List:
    with ProcessPoolExecutor(CORES) as pool:
        return list(pool.map(f, jobs))


def saved(name: str) -> Dict:
    return json.loads((OUT / f"{name}.json").read_text())


# --------------------------------------------------------------------------
# The market and the fit


def section_inputs() -> Dict:
    m, c = market(), curve()
    f = fitted(m)
    out: Dict = {
        "swap_quotes": len(m.ois),
        "vol_quotes": len(m.vols),
        "vol_expiry_max": max(v[0] for v in m.vols),
        "a": f["mean_reversion"],
        "sigma_bp": BP * f["sigma"],
        "sigma": f["sigma"],
        "half_life": math.log(2) / f["mean_reversion"],
        "trades": {},
    }
    a, s = params()
    for name, t in TRADES.items():
        K = forward(t, c)
        p = library(t, K, a, s)
        best = max(europeans(t, K, a, s, c))
        out["trades"][name] = {
            "strike": K,
            "bermudan": p["bermudan"],
            "european": p["european"],
            "best_european": BP * best,
            "right_to_choose": p["bermudan"] - BP * best,
        }
    return out


def section_curve() -> Dict:
    c, (T, P) = curve(), library_curve(market().ois)
    gaps = [ch.forward_annuity(c, 0.0, int(n))[0] - r for n, r in market().ois]
    return {
        "max_df_gap": float(np.abs(c.dfs - np.array(P)).max()),
        "max_par_gap_bp": BP * float(np.abs(gaps).max()),
    }


def section_calibration() -> Dict:
    """The library's least squares against scipy's on the challenger's own
    prices; then vols made by known parameters."""
    m, c, f = market(), curve(), fitted(market())
    a, s, errors = ch.calibrate(c, m.vols)
    T, P = library_curve(m.ois)
    back = []
    for a0, s0 in ((0.002, 0.008), (0.03, 0.01), (0.1, 0.014), (0.4, 0.02)):
        made = [(e, n, ch.atm_vol(c, a0, s0, e, int(n))) for e, n, _ in m.vols]
        r = qm.calibrate_hull_white(T, P, T, P, made, 1, 1, None)
        gap = (abs(r["mean_reversion"] - a0), BP * abs(r["sigma"] - s0))
        back.append({"a": a0, "sigma": s0, "a_gap": gap[0], "sigma_gap_bp": gap[1]})
    rows = []
    for (e, n, v), mv in zip(m.vols, f["model_vols"]):
        F, A = ch.forward_annuity(c, e, int(n))
        value = [
            BP * A * ch.bachelier(1, F, F, x * math.sqrt(e)) for x in (v, mv)
        ]  # both at the money
        rows.append(
            {
                "expiry": e,
                "tenor": n,
                "error_bp": BP * (mv - v),
                "price_error": value[1] - value[0],
            }
        )
    own = np.array([r["error_bp"] for r in rows])
    return {
        "own": {"a": a, "sigma": s},
        "max_vol_gap_bp": float(np.abs(errors - own).max()),
        "recovered": back,
        "max_recovered_sigma_bp": max(r["sigma_gap_bp"] for r in back),
        "max_recovered_a": max(r["a_gap"] for r in back),
        "rows": rows,
        "rmse": float(np.sqrt((own**2).mean())),
        "worst": float(np.abs(own).max()),
    }


def _bad_quote_job(i):
    m = market()
    vols = [(e, n, 2 * v if j == i else v) for j, (e, n, v) in enumerate(m.vols)]
    f = fitted(Market(m.ois, tuple(vols)))
    a, s = f["mean_reversion"], f["sigma"]
    row = {"expiry": m.vols[i][0], "tenor": m.vols[i][1], "a": a, "sigma_bp": BP * s}
    row["converged"] = bool(f["converged"])
    row["worst"] = f["worst_bp"]
    for name, t in TRADES.items():
        K = forward(t, curve())
        row[name] = (
            library(t, K, a, s)["bermudan"] - library(t, K, *params())["bermudan"]
        )
    return row


def section_bad_quote() -> Dict:
    """One vol read at twice its value, each in turn: what a straddle counted
    as one option does."""
    return {"rows": run_all(_bad_quote_job, range(len(market().vols)))}


def section_history() -> Dict:
    """The site's calibration on every day of the last three months that DTCC
    still publishes."""
    from . import history

    days = history.weekdays(date(2026, 9, 16), date(2026, 12, 24))
    run_all(history.fetch, days)
    rows = [r for r in run_all(history.day, days[8:]) if r]
    out: Dict = {"rows": rows, "days": len(rows)}
    for key in ("a", "sigma_bp", "rmse", "worst", "payer", "receiver"):
        x = np.array([r[key] for r in rows])
        out[key] = {"min": x.min(), "median": float(np.median(x)), "max": x.max()}
    bad = [r for r in rows if r["worst"] > 40]
    out["bad_days"] = len(bad)
    for key in ("payer", "receiver"):
        cut = [r[key] - r["without_worst"][key] for r in bad]
        out[key]["effect_of_worst"] = {
            "median": float(np.median(cut)),
            "min": min(cut),
            "max": max(cut),
        }
        step = np.abs(np.diff([r[key] for r in rows]))
        smooth = np.abs(np.diff([r["without_worst"][key] for r in rows]))
        out[key]["day_move"] = {
            "median": float(np.median(step)),
            "max": step.max(),
            "median_without": float(np.median(smooth)),
        }
    out["days_within_10"] = sum(r["worst"] <= 10 for r in rows)
    out["days_within_10_without"] = sum(r["without_worst"]["worst"] <= 10 for r in rows)
    out["trades_of_bad"] = float(np.median([r["trades_of_worst"] for r in bad]))
    out["ratio_of_bad"] = float(np.median([r["ratio_of_worst"] for r in bad]))
    # the aggregate only: a day's ratio and error would give the quote back
    for r in rows:
        del r["ratio_of_worst"], r["without_worst"]["ratio_of_worst"]
    out["worst_rmse_without"] = max(r["without_worst"]["rmse"] for r in rows)
    return json.loads(json.dumps(out, default=float))


# --------------------------------------------------------------------------
# One model, two methods


def section_european() -> Dict:
    a, s = params()
    c, rows = curve(), []
    for name, t in TRADES.items():
        for d in (-0.02, -0.01, 0.0, 0.01, 0.02):
            K = forward(t, c) + d
            own = BP * europeans(t, K, a, s, c)[0]
            lib = library(t, K, a, s)["european"]
            rows.append({"trade": name, "strike": BP * d, "library": lib, "own": own})
    return {"rows": rows, "max_gap": max(abs(r["library"] - r["own"]) for r in rows)}


def _pde_job(job):
    t, rate, (a, s), ois, n, steps = job
    return pde(t, rate, ch.flat(a, s), curve(ois), n, steps)


def section_lattice() -> Dict:
    """The library's lattice against the finite differences, by strike; then
    the finite differences against themselves on a grid twice as fine."""
    a, s = params()
    rows, jobs = [], []
    for name, t in TRADES.items():
        for d in (-0.02, -0.01, -0.005, 0.0, 0.005, 0.01, 0.02):
            K = forward(t, curve()) + d
            lib = library(t, K, a, s)["bermudan"]
            rows.append({"trade": name, "strike": BP * d, "library": lib})
            jobs.append((t, K, (a, s), market().ois, 1200, 100))
    for r, x in zip(rows, run_all(_pde_job, jobs)):
        r["pde"], r["gap"] = x, r["library"] - x
    fine = [(t, forward(t, curve()), (a, s), market().ois) for t in TRADES.values()]
    fine = run_all(
        _pde_job, [(*j, n, k) for j in fine for n, k in ((1200, 100), (2400, 200))]
    )
    moves = [abs(fine[1] - fine[0]), abs(fine[3] - fine[2])]
    return {
        "rows": rows,
        "max_gap": max(abs(r["gap"]) for r in rows),
        "mean_gap": float(np.mean([r["gap"] for r in rows])),
        "pde_grid_move": max(moves),
    }


def section_limit_cases() -> Dict:
    """Prices known without a method."""
    a, s = params()
    c = curve()
    rows = []

    def add(what, value, exact):
        rows.append({"what": what, "price": value, "exact": exact})

    for name, t in TRADES.items():
        K = forward(t, c)
        w = swap(t, K)
        one = library(t, K, a, s, dates=[t.start + 2])["bermudan"]
        y = ch.y_of(a, s, t.start + 2)
        add(
            f"{name}, one date: the European",
            one,
            BP * ch.european(c, a, y, w, t.start + 2),
        )
        # so far in the money that waiting only loses coupons
        deep = K - t.side * 0.10
        times, amounts = swap(t, deep).flows(t.start)
        add(
            f"{name}, strike 1,000 bp in the money: the swap",
            library(t, deep, a, s)["bermudan"],
            BP * float(amounts @ c.df(times)),
        )
        # no vol: the best of the forward swaps
        near = K - t.side * 0.01
        flows = [swap(t, near).flows(T) for T in t.dates()]
        best = max(0.0, *(float(m @ c.df(x)) for x, m in flows))
        tiny = library(t, near, a, 1e-6)["bermudan"]
        add(
            f"{name}, strike 100 bp in the money, no vol: the best forward swap",
            tiny,
            BP * best,
        )
    return {"rows": rows, "max_gap": max(abs(r["price"] - r["exact"]) for r in rows)}


def section_long() -> Dict:
    """Longer swaps, the first exercise in one year."""
    a, s = params()
    trades = [Trade(n - 1, side) for n in (6, 10, 15, 20, 30) for side in (1, -1)]
    rates = [forward(t, curve()) for t in trades]
    jobs = [(t, K, (a, s), market().ois, 2000, 100) for t, K in zip(trades, rates)]
    rows = []
    for t, K, x in zip(trades, rates, run_all(_pde_job, jobs)):
        lib = library(t, K, a, s)["bermudan"]
        rows.append(
            {
                "years": t.years + 1,
                "side": t.side,
                "library": lib,
                "pde": x,
                "gap": lib - x,
            }
        )
    return {"rows": rows, "max_gap": max(abs(r["gap"]) for r in rows)}


def section_script() -> Dict:
    """The other way the site prices a Bermudan: the library's script, by
    Monte Carlo and regression, on calendar dates."""
    from api.app import pricing_service as ps
    from api.app import product_templates
    from api.app import rates_derivatives as rd
    from api.app.schemas import ScriptedProductRequest

    m, (T, P), (a, s) = market(), library_curve(market().ois), params()
    f = fitted(m)
    snap = date(2026, 9, 30)
    frozen = rd.SofrHullWhite(
        as_of=snap,
        window_start=date(2026, 9, 20),
        swap_quotes=m.ois,
        times=tuple(T),
        dfs=tuple(P),
        vols=tuple((*v, 3) for v in m.vols),
        trades_used=0,
        mean_reversion=a,
        sigma=s,
        rmse_bp=f["rmse_bp"],
        worst_bp=f["worst_bp"],
        converged=True,
        seconds=0.0,
    )
    real, rd.sofr_hull_white = rd.sofr_hull_white, lambda today=None: frozen
    try:
        text = product_templates.render("bermudan-swaption", {}, snap)
        periods = ps._swap_periods(text, snap, "ACT/365F")
        dates = [periods[0][0], *(p[1] for p in periods)]
        out: Dict = {"seeds": 16, "paths": 50_000}
        for name, side in (("payer", 1), ("receiver", -1)):
            K = qm.hull_white_swap_on_dates(T, P, a, s, periods, 0.0)["forward"]
            w = ch.Swap.on_dates(dates, [p[2] for p in periods], K, side)
            exact = BP * ch.Pde(curve(), ch.flat(a, s)).bermudan(w, dates[:-1])
            runs = []
            for seed in range(1, out["seeds"] + 1):
                req = ScriptedProductRequest(
                    product="bermudan-swaption",
                    valuation_date=snap,
                    terms={"side": side, "strike": K, "notional": 1e4},
                    seed=seed,
                )
                assert req.n_paths == out["paths"]
                r = ps.price_scripted_product(req)
                runs.append((r.npv, r.mc_std_error))
            x = np.array(runs)
            sd = float(x[:, 0].std(ddof=1))
            out[name] = {
                "pde": exact,
                "mean": float(x[:, 0].mean()),
                "bias": float(x[:, 0].mean()) - exact,
                "bias_se": sd / math.sqrt(len(x)),
                "sd_one_run": sd,
                "se_reported": float(x[:, 1].mean()),
            }
        return out
    finally:
        rd.sofr_hull_white = real


# --------------------------------------------------------------------------
# What the contract says and the model does not


def section_conventions() -> Dict:
    """Three simplifications, each measured with the challenger, the fit
    (a, sigma) made again when the curve or the annuity changes."""
    (a, s), c, m = params(), curve(), market()
    out: Dict = {}
    for name, t in TRADES.items():
        K = forward(t, c)
        base = pde(t, K, ch.flat(a, s), c)
        week = pde(t, K, ch.flat(a, s), c, notice=7 / 365)
        # SOFR swaps pay actual / 360
        act = 365.25 / 360
        c2 = curve(m.ois, act)
        K2 = ch.forward_annuity(c2, t.start, t.years, act)[0]
        w = ch.Swap.yearly(t.start, t.years, K2, t.side, act)
        day_count = BP * ch.Pde(c2, ch.flat(a, s)).bermudan(w, t.dates())
        # at a strike fixed at today's forward read the other way
        w = ch.Swap.yearly(t.start, t.years, K, t.side, act)
        fixed = BP * ch.Pde(c2, ch.flat(a, s)).bermudan(w, t.dates())
        out[name] = {
            "base": base,
            "notice_week": week - base,
            "day_count_at_the_money": day_count - base,
            "day_count_same_strike": fixed - base,
            "forward_move_bp": BP * (K2 - K),
        }
    return out


# --------------------------------------------------------------------------
# Greeks


def _greeks_job(name):
    from api.app import rates_derivatives as rd
    from api.app.rates_derivatives_schemas import SwaptionPricingRequest

    t, m, (a, s) = TRADES[name], market(), params()
    K, h = forward(t, curve()), 1e-4
    q = json.loads(QUOTES.read_text())["quotes"]["usd-sofr"]
    terms = {
        "expiry": t.start,
        "tenor": t.years,
        "strike": K,
        "payer": t.side > 0,
        "notional": 1e4,
        "exercise": "bermudan",
    }
    r = rd.price_swaption(
        SwaptionPricingRequest(
            curves=q["curves"], swaption_vols=q["swaption_vols"], swaption=terms
        )
    )
    site = r.swaption.risk

    def own(m: Market, a, s):
        return pde(t, K, ch.flat(a, s), curve(m.ois), 2400, 100)

    def refit(m: Market):
        a, s, _ = ch.calibrate(curve(m.ois), m.vols)
        return a, s

    up, mid, down = own(moved(m, h), a, s), own(m, a, s), own(moved(m, -h), a, s)
    vega = (own(m, a, s + h) - own(m, a, s - h)) / 2
    out = {
        "npv": r.npv,
        "site": {"dv01": site.dv01, "gamma": site.gamma_bp, "vega": site.vega},
        "own": {"dv01": (up - down) / 2, "gamma": up - 2 * mid + down, "vega": vega},
        # the vols of the quotes held, the model fitted again
        "dv01_refitted": (
            own(moved(m, h), *refit(moved(m, h)))
            - own(moved(m, -h), *refit(moved(m, -h)))
        )
        / 2,
    }
    by_quote = []
    for i, (e, n, v) in enumerate(m.vols):
        both = []
        for d in (h, -h):
            vols = [(*q[:2], q[2] + d * (j == i)) for j, q in enumerate(m.vols)]
            both.append(own(m, *refit(Market(m.ois, tuple(vols)))))
        by_quote.append({"expiry": e, "tenor": n, "vega": (both[0] - both[1]) / 2})
    out["vega_by_quote"] = by_quote
    out["vega_all_quotes"] = sum(r["vega"] for r in by_quote)
    # the vols following the rates, as under a lognormal short rate
    eu, dates = europeans(t, K, a, s, curve()), t.dates()
    terms = (t.start, t.years, K, t.side)
    model = ch.ShiftedLognormal(curve(), a, 0.0)
    _, sig, _ = model.fit(terms, dates, eu, s / 0.047)
    sigma = lambda x: sig[
        min(int(np.searchsorted(dates, x - 1e-9)), len(sig) - 1)
    ]  # noqa: E731
    top = 6.0 * s / 0.047 * math.sqrt(float(ch.g(2 * a, dates[-1])) + 0.5)
    lognormal = [
        ch.ShiftedLognormal(curve(moved(m, d).ois), a, 0.0).prices(
            sigma, terms, dates, top
        )[1]
        for d in (10 * h, -10 * h)
    ]
    out["dv01_lognormal"] = BP * (lognormal[0] - lognormal[1]) / 20
    return out


def section_greeks() -> Dict:
    return dict(zip(TRADES, run_all(_greeks_job, list(TRADES))))


# --------------------------------------------------------------------------
# Rivals


#: A second factor and its correlation, chosen by hand, never fitted here.
TWO_FACTORS = (
    ((0.02, 0.5), (0.01, 0.01), -0.7),
    ((0.01, 0.2), (0.012, 0.008), -0.5),
    ((0.0, 0.3), (0.01, 0.01), -0.8),
)
REVERSIONS = (-0.02, 0.001, 0.02, 0.10, 0.15)


def _fit_two_factor(_=None) -> Dict:
    """Two factors with constant volatilities fitted to the same quotes."""
    c, m = curve(), market()

    def errors(p):
        a1, a2, s1, s2, rho = p
        two = ch.TwoFactor(c, (a1, a2), (s1, s2), rho)
        out = []
        for e, n, v in m.vols:
            F, A = ch.forward_annuity(c, e, int(n))
            y = two._added(0.0, e)
            p = two.european(ch.Swap.yearly(e, int(n), F, 1), e, y)
            out.append(BP * (ch.normal_vol(p, 1, F, F, e, A) - v))
        return np.array(out)

    f = least_squares(
        errors,
        [0.02, 0.4, 0.011, 0.008, -0.5],
        bounds=([0, 0.05, 1e-3, 1e-3, -0.98], [0.2, 2.0, 0.1, 0.1, 0.9]),
        x_scale=[0.02, 0.2, 0.005, 0.005, 0.3],
        diff_step=1e-3,
        max_nfev=40,
    )
    e = f.fun
    return {
        "a": list(f.x[:2]),
        "s": list(f.x[2:4]),
        "rho": float(f.x[4]),
        "rmse": float(np.sqrt((e**2).mean())),
        "worst": float(np.abs(e).max()),
    }


def _rival_job(job) -> Dict:
    name, kind, spec = job
    t, c, (a, s) = TRADES[name], curve(), params()
    K, dates = forward(t, c), t.dates()
    w, eu = swap(t, K), europeans(t, K, a, s, c)
    if kind == "reversion":
        value = pde(t, K, ch.coterminal_y(c, spec, w, dates, eu), c)
    elif kind == "two":
        value = BP * ch.TwoFactor(c, *spec).fit(w, dates, eu).bermudan(w)
    else:
        x, _, gap = ch.ShiftedLognormal(c, a, spec).fit(
            (t.start, t.years, K, t.side), dates, eu, s / (0.047 + spec)
        )
        assert gap < 0.05, gap
        value = BP * x
    return {"trade": name, "kind": kind, "spec": spec, "price": value}


def section_rivals() -> Dict:
    """Each rival gives the model's own Europeans back, one per exercise date:
    what is left is how it links them."""
    two = _fit_two_factor()
    fit = ((two["a"][0], two["a"][1]), tuple(two["s"]), two["rho"])
    specs = [("reversion", x) for x in REVERSIONS]
    specs += [("two", x) for x in (fit, *TWO_FACTORS)]
    specs += [("lognormal", x) for x in (0.0, 0.03)]
    jobs = [(name, *x) for name in TRADES for x in specs]
    found = run_all(_rival_job, jobs)
    rows = [{"kind": k, "spec": x, "fitted": k == "two" and x == fit} for k, x in specs]
    for r in found:
        i = next(i for i, x in enumerate(specs) if x == (r["kind"], r["spec"]))
        rows[i][r["trade"]] = r["price"]
    base = {}
    for name, t in TRADES.items():
        base[name] = pde(t, forward(t, curve()), ch.flat(*params()), curve())
    return {"two_factor_fit": two, "rows": rows, "base": base}


def section_market_europeans() -> Dict:
    """The model against the quote that matters most: the European of the
    first date, when it is quoted."""
    m, c = market(), curve()
    a, s = params()
    out = {}
    for e, n, v in m.vols:
        if e == 1.0:
            F, A = ch.forward_annuity(c, e, int(n))
            quoted = BP * A * ch.bachelier(1, F, F, v)
            model = BP * europeans(Trade(int(n), 1), F, a, s, c)[0]
            out[f"{int(n)}y"] = {
                "quoted": quoted,
                "model": model,
                "gap": model - quoted,
            }
    return out


def _smile_job(job) -> Dict:
    """Away from the money: the model against a lognormal short rate whose
    at-the-money Europeans are the model's own."""
    name, d = job
    t, c, (a, s) = TRADES[name], curve(), params()
    F, dates = forward(t, c), t.dates()
    eu = europeans(t, F, a, s, c)
    model = ch.ShiftedLognormal(c, a, 0.0)
    _, sig, _ = model.fit((t.start, t.years, F, t.side), dates, eu, s / 0.047)

    def sigma(x):
        return sig[min(int(np.searchsorted(dates, x - 1e-9)), len(sig) - 1)]

    top = 6.0 * s / 0.047 * math.sqrt(float(ch.g(2 * a, dates[-1])) + 0.5)
    value = model.prices(sigma, (t.start, t.years, F + d, t.side), dates, top)[1]
    normal = pde(t, F + d, ch.flat(a, s), c)
    return {
        "trade": name,
        "strike": BP * d,
        "price": normal,
        "lognormal": BP * value,
        "gap": BP * value - normal,
    }


def section_smile() -> Dict:
    jobs = [(n, d) for n in TRADES for d in (-0.02, -0.01, 0.0, 0.01, 0.02)]
    return {"rows": run_all(_smile_job, jobs)}


# --------------------------------------------------------------------------
# Stress


def section_stress() -> Dict:
    """Far markets: the library against the finite differences."""
    a, s = params()
    m, t = market(), TRADES["payer"]
    steep = tuple((x, r + 0.0001 * (x - 10) * 5) for x, r in m.ois)
    cases = [
        ("rates + 200 bp", moved(m, 0.02).ois, a, s, t),
        ("rates − 400 bp", moved(m, -0.04).ois, a, s, t),
        ("rates − 600 bp (negative)", moved(m, -0.06).ois, a, s, t),
        ("curve steeper by 5 bp a year", steep, a, s, t),
        ("vol divided by 4", m.ois, a, s / 4, t),
        ("vol doubled", m.ois, a, 2 * s, t),
        ("vol times 4", m.ois, a, 4 * s, t),
        ("no mean reversion", m.ois, 1e-4, s, t),
        ("mean reversion 1", m.ois, 1.0, s, t),
        ("first exercise in one week", m.ois, a, s, Trade(5, 1, 7 / 365)),
        ("strike 300 bp out of the money", m.ois, a, s, Trade(5, 1, strike=0.03)),
        ("strike 300 bp in the money", m.ois, a, s, Trade(5, 1, strike=-0.03)),
        ("receiver, vol doubled", m.ois, a, 2 * s, TRADES["receiver"]),
    ]
    rates = [forward(x, curve(ois)) + x.strike for _, ois, _, _, x in cases]
    jobs = [
        (x, K, (a1, s1), ois, 2000, 100) for (_, ois, a1, s1, x), K in zip(cases, rates)
    ]
    rows = []
    for (what, ois, a1, s1, x), K, own in zip(cases, rates, run_all(_pde_job, jobs)):
        lib = library(x, K, a1, s1, ois)["bermudan"]
        rows.append({"case": what, "library": lib, "pde": own, "gap": lib - own})
    return {"rows": rows, "max_gap": max(abs(r["gap"]) for r in rows)}


# --------------------------------------------------------------------------
# Reserve and the recorded price


def section_reserve() -> Dict:
    """The model risk AVA (Regulation (EU) 2016/101, Article 11): the 90 %
    adverse point of the rivals that give the same Europeans back, equal
    weights, for the holder and for the seller of the right."""
    d = saved("rivals")
    out: Dict = {"alternatives": len(d["rows"])}
    for name in TRADES:
        fair, x = d["base"][name], np.sort([r[name] for r in d["rows"]])
        n = math.ceil(0.9 * len(x))
        out[name] = {
            "fair": fair,
            "low": float(x[0]),
            "high": float(x[-1]),
            "holder_reserve": max(fair - float(x[len(x) - n]), 0.0),
            "seller_reserve": max(float(x[n - 1]) - fair, 0.0),
        }
    return out


def pinned_price(name: str) -> float:
    """The site's price: api/tests/test_validation_heston_bermudan.py compares it
    with the recorded one."""
    t = TRADES[name]
    return library(t, forward(t, curve()), *params())["bermudan"]


def section_pinned() -> Dict:
    return {name: pinned_price(name) for name in TRADES}


SECTIONS = {
    k[len("section_") :]: v
    for k, v in list(globals().items())
    if k.startswith("section_")
}


def write(name: str, result: Dict, seconds: float = 0.0) -> None:
    # the last commit that changed the library
    git = ["git", "log", "-1", "--abbrev=10", "--format=%h", "--"]
    paths = ["src", "include", "bindings", "api/app/rates_derivatives.py"]
    head = subprocess.run([*git, *paths], cwd=co.ROOT, capture_output=True, text=True)
    result["run"] = {"commit": head.stdout.strip(), "seconds": round(seconds)}
    OUT.mkdir(exist_ok=True)
    (OUT / f"{name}.json").write_text(json.dumps(result, indent=1) + "\n")


def main(names: List[str]) -> None:
    for name in names or list(SECTIONS):
        start = time.time()
        result = SECTIONS[name]()
        write(name, result, time.time() - start)
        print(f"{name}: {time.time() - start:.0f} s", flush=True)


if __name__ == "__main__":
    main(sys.argv[1:])
