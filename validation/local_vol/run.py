"""Every number of docs/validation/local-vol.md.

    PYTHONPATH=. OPENBLAS_NUM_THREADS=1 python -m validation.local_vol.run           # all
    PYTHONPATH=. OPENBLAS_NUM_THREADS=1 python -m validation.local_vol.run greeks    # one section

One JSON file per section in results/; `python -m validation.render` writes
them into the document. Prices are per 1,000 of the spot (of the payout for the
one-touch).
"""

from __future__ import annotations

import json
import math
import subprocess
import sys
import time
from concurrent.futures import ProcessPoolExecutor
from dataclasses import replace
from functools import lru_cache
from pathlib import Path
from typing import Callable, Dict, List, Optional, Sequence

import numpy as np
import quantmodeling as qm

from api.app import market_snapshot as ms
from api.app import pde_library

from .. import common as co
from .. import jumps
from ..autocall_slv import run as slv
from ..common import Market
from ..heston import run as heston
from . import challenger as ch
from . import site

OUT = Path(__file__).resolve().parent / "results"
#: The market of the autocalls' file: SPY with the strikes the site's grid has
#: now, down to 29 % of the spot.
MARKET = co.ROOT / "validation/autocall_slv/market.txt"
CORES = 4
PRODUCTS = tuple(site.PRODUCTS)
GRIDDED = tuple(n for n in PRODUCTS if site.ENGINE[n] == "pde")
BARRIER = {"up_out": 1.3, "down_in": 0.7, "touch": 0.8}
#: The grid of the site for a European, and for a product with dates.
EUROPEAN = (pde_library.SPACE_STEPS, pde_library.TIME_STEPS)
SEEDS = 12


@lru_cache(None)
def market() -> Market:
    return co.read_market(MARKET)


def curve(m: Market) -> ch.Curve:
    return slv.curve(m)


def surface(m: Market, linear=False) -> ch.Surface:
    return ch.Surface.of(m.slices, linear)


def cuts(m: Market) -> List[float]:
    """Where the local variance, or the forward, jumps in time."""
    return [s[0] for s in m.slices]


def own_var(m: Market, linear=False, flat_outside=False) -> ch.LocalVariance:
    return surface(m, linear).local_variance(flat_outside)


def grid_var(m: Market) -> ch.LocalVariance:
    """The library's own grid, read as its documentation says."""
    f, c = slv.grid_local_var(m), curve(m)
    return lambda x, t: f(float(c.forward(t)) * np.exp(x), t)


def run_all(f, jobs: Sequence) -> List:
    with ProcessPoolExecutor(CORES) as pool:
        return list(pool.map(f, jobs))


def saved(name: str) -> Dict:
    return json.loads((OUT / f"{name}.json").read_text())


# --------------------------------------------------------------------------
# The five products


def call(k: float):
    return lambda y: np.maximum(y - k, 0.0)


def put(k: float):
    return lambda y: np.maximum(k - y, 0.0)


def one(y):
    return np.ones_like(y)


def own(
    name: str,
    m: Market,
    var: Optional[ch.LocalVariance] = None,
    dates: Optional[Sequence[float]] = None,
    struck: float = 1.0,
    barrier: Optional[float] = None,
    strike: float = 1.0,
    grid=None,
) -> float:
    """The challenger's price per 1,000. `struck`: the spot the levels were
    struck on, over today's; the price stays in units of today's spot."""
    var, c, t = var or own_var(m), curve(m), tuple(dates or site.times(name))
    k, more = strike * struck, {} if grid is None else {"grid": grid}
    b = None if name not in BARRIER else struck * (barrier or BARRIER[name])
    at = cuts(m)

    def worth(p: ch.Product) -> float:
        return 1000 * ch.value(p, c, var, at, **more)

    if name == "american":
        return worth(ch.Product(t, put(k), exercise=put(k)))
    if name == "up_out":
        return worth(ch.Product(t, call(k), upper=b))
    if name == "down_in":
        plain = worth(ch.Product(t[-1:], put(k)))
        return plain - worth(ch.Product(t, put(k), lower=b))
    if name == "touch":
        return 1000 * float(c.discount(t[-1])) - worth(ch.Product(t, one, lower=b))
    return 1000 * ch.asian(t, k, c, var, at, **more)


def _shifted(var: ch.LocalVariance, e: float) -> ch.LocalVariance:
    return lambda x, t: (np.sqrt(var(x, t)) + e) ** 2


def _own_job(job) -> float:
    args, kw = job
    kw = dict(kw)
    how = kw.pop("how", "own")
    m = args[1]
    shift = kw.pop("shift", 0.0)
    base = {
        "own": own_var(m),
        "flat": own_var(m, flat_outside=True),
        "linear": own_var(m, linear=True),
        # what the library does with slices of plain SVI
        "svi": own_var(m, linear=True, flat_outside=True),
        "grid": grid_var(m) if how == "grid" else None,
    }[how]
    return own(*args, var=_shifted(base, shift) if shift else base, **kw)


def owns(jobs: Sequence) -> List[float]:
    return run_all(_own_job, jobs)


def library(
    name: str,
    m: Market,
    dates=None,
    barrier=None,
    strike=1.0,
    struck=1.0,
    greeks=False,
    cells=None,
) -> Dict:
    """The library's finite differences, called as api/app/pde_library.py
    calls them: for what the site's route cannot reach (a stressed market,
    another date). Prices per 1,000."""
    t = list(dates or site.times(name))
    x = qm.PdeLocalVolInput()
    x.spot, x.rate, x.dividend = m.spot, m.rate, m.dividend
    for k, v in m.curve().items():
        setattr(x, k, v)
    x.K_grid, x.T_grid, x.sigma_loc_flat = m.K_grid, m.T_grid, m.sigma_loc
    x.maturity, x.strike, x.notional = t[-1], strike * struck * m.spot, 1.0
    x.is_call = name in ("up_out", "call")
    if name == "american":
        x.exercise, x.exercise_dates = "bermudan", t[:-1]
    if name in BARRIER:
        level = struck * (barrier or BARRIER[name]) * m.spot
        if name == "up_out":
            x.upper_barrier = level
        else:
            x.lower_barrier, x.knock_in = level, True
        x.monitoring_dates = t
    if name == "touch":
        x.fixed_payout, x.cash = True, m.spot
    dated = name == "american" or name in BARRIER
    x.space_steps = cells or (pde_library.DATED_SPACE_STEPS if dated else EUROPEAN[0])
    x.time_steps = EUROPEAN[1]
    if dated:
        x.time_steps = max(x.time_steps, pde_library.STEPS_PER_DATE * len(t))
    x.compute_greeks = greeks
    r = qm.price_pde_local_vol(x)
    unit = 1000 / m.spot
    out = {
        "price": unit * r["npv"],
        "announced": unit * abs(r.get("discretisation_bias") or 0.0),
    }
    if greeks:
        out["greeks"] = r["greeks"]
    return out


def _library_job(job) -> Dict:
    args, kw = job
    return library(*args, **kw)


def simulated(name: str, m: Market, model="local_vol", paths=2**16, seed=1, **kw):
    """The library's simulation of the site's script: (price, error)."""
    script = site.script(name)
    if model in ("bates", "rough_bergomi"):  # they refuse knockOutAbove()
        script = site.flagged(script)
    r = co.price(m, script, model, paths=paths, seed=seed, **kw)
    unit = site.unit(m, name)
    return unit * r["npv"], unit * r["mc_std_error"]


def _simulated_job(job):
    args, kw = job
    return simulated(*args, **kw)


def pooled(name: str, m: Market, seeds=8, **kw) -> Dict:
    x = np.array(
        run_all(
            _simulated_job, [((name, m), {**kw, "seed": s + 1}) for s in range(seeds)]
        )
    )
    return {
        "price": float(x[:, 0].mean()),
        "se": float(x[:, 0].std(ddof=1) / math.sqrt(seeds)),
    }


# --------------------------------------------------------------------------
# The market


def rebuilt(m: Market, model: str = "essvi", noise=None) -> Market:
    """The site's calibration on quotes made from the surface: 25 strikes per
    expiry across its band."""
    c, s, quotes = curve(m), surface(m), []
    for i, row in enumerate(m.slices):
        t, lo, hi = row[0], row[6], row[7]
        F, df = float(c.forward(t)), float(c.discount(t))
        k = np.linspace(lo, hi, 25)
        vols = s.svi.implied_vol(k, t)
        if noise is not None:
            vols = vols + noise[i]
        for x, v in zip(k, vols):
            q = qm.RawOptionQuote()
            q.strike, q.ttm, q.is_call = F * math.exp(x), t, bool(x >= 0)
            price = float(ch.black(F, q.strike, v * math.sqrt(t), df, q.is_call))
            q.bid = q.ask = q.last = price
            q.volume = q.open_interest = 1000
            q.implied_vol, q.has_iv = float(v), True
            q.forward, q.discount = F, df
            quotes.append(q)
    clean = qm.CleaningParams()
    clean.ingestion_cleaned = True
    r = qm.calibrate_vol_surface(
        quotes,
        m.spot,
        m.rate,
        m.dividend,
        ms.K_MIN,
        ms.K_MAX,
        ms.N_STRIKES,
        ms.N_MATURITIES,
        cleaning_params=clean,
        surface_model=model,
        **m.curve(),
    )
    keys = ("ttm", "a", "b", "rho", "m", "sigma", "k_lo", "k_hi")
    return replace(
        m,
        K_grid=list(r["K_grid"]),
        T_grid=list(r["T_grid"]),
        sigma_loc=list(r["sigma_loc_flat"]),
        slices=tuple(
            tuple(float(x[k]) for k in keys)
            for x in r["slices"]
            if x.get("in_surface", True)
        ),
    )


def section_inputs() -> Dict:
    m = market()
    s, c = surface(m), curve(m)
    lowest_g, lowest_growth = np.inf, np.inf
    for t in np.linspace(0.02, 2.0, 200):
        k = np.linspace(*s.band(t), 400)
        w, w1, w2, wt = s.svi._terms(k, t)
        g = (1 - k * w1 / (2 * w)) ** 2 - w1**2 / 4 * (1 / w + 0.25) + w2 / 2
        lowest_g = min(lowest_g, float(g.min()))
        lowest_growth = min(lowest_growth, float(wt.min()))
    names = site.chosen()
    return {
        "spot": m.spot,
        "expiries": len(m.slices),
        "first": m.slices[0][0],
        "last": m.slices[-1][0],
        "strikes": len(m.K_grid),
        "columns": len(m.T_grid),
        "k_low": m.K_grid[0] / m.spot,
        "k_high": m.K_grid[-1] / m.spot,
        "lowest_density": lowest_g,
        "lowest_growth": lowest_growth,
        "vols": {
            f"{k:g}": float(
                s.svi.implied_vol(math.log(k * m.spot / float(c.forward(1))), 1)
            )
            for k in (0.7, 0.8, 0.9, 1.0, 1.1, 1.2)
        },
        "chosen": names,
        "chosen_count": {k: len(v) for k, v in names.items()},
        "closes": len(site.times("up_out")),
        "forward": float(c.forward(1.0)),
        "discount": float(c.discount(1.0)),
        "cells": pde_library.DATED_SPACE_STEPS,
        "steps_per_date": pde_library.STEPS_PER_DATE,
    }


# --------------------------------------------------------------------------
# From the quotes to the local vol


def _past(m: Market, j: int) -> float:
    """The time column j of the grid is computed at: a column a billionth past
    an expiry belongs to the interval that starts there."""
    t = m.T_grid[j]
    return t * (1 + 1e-7) if j and t - m.T_grid[j - 1] < 1e-6 else t


def _grid_gap(m: Market) -> Dict:
    """The library's grid against the formula: at its nodes, and between."""
    s, c = surface(m), curve(m)
    var, on_grid = own_var(m), grid_var(m)
    K, T = np.array(m.K_grid), m.T_grid
    sig = np.array(m.sigma_loc).reshape(len(K), len(T))
    nodes, outside = [], []
    for j, t in enumerate(T):
        at = _past(m, j)
        x = np.log(K / float(c.forward(t)))
        lo, hi = s.band(at)
        e = 100 * (sig[:, j] - np.sqrt(var(x, at)))
        inside = (x >= lo) & (x <= hi)
        nodes += list(e[inside])
        outside += list(e[~inside])
    between = []
    for t in np.linspace(0.03, 1.95, 150):
        x = np.linspace(-0.45, 0.25, 281)
        between += list(100 * (np.sqrt(on_grid(x, t)) - np.sqrt(var(x, t))))
    worst = lambda e: float(np.abs(e).max())
    return {
        "nodes": len(nodes),
        "nodes_worst": worst(nodes),
        "past_band": len(outside),
        "past_band_worst": worst(outside),
        "between_worst": worst(between),
        "between_median": float(np.median(np.abs(between))),
        "between_99": float(np.quantile(np.abs(between), 0.99)),
    }


def section_surface() -> Dict:
    m = market()
    r = rebuilt(m)
    a, b, gaps = surface(m).svi, surface(r).svi, []
    for row in m.slices:
        k = np.linspace(row[6], row[7], 50)
        gaps.append(
            1e4 * np.abs(a.implied_vol(k, row[0]) - b.implied_vol(k, row[0])).max()
        )
    return {
        "frozen": _grid_gap(m),
        "rebuilt": _grid_gap(r),
        "slices_kept": len(r.slices),
        "quotes_worst_bp": float(max(gaps)),
    }


EXPIRIES = (1 / 12, 0.25, 0.5, 1.0, 1.5, 2.0)
STRIKES = (0.6, 0.7, 0.8, 0.9, 1.0, 1.1, 1.2)


def section_vanillas() -> Dict:
    """What the model is for: the options of the surface, given back."""
    m, rows, jobs = market(), [], []
    for t in EXPIRIES:
        for k in STRIKES:
            jobs.append((("call" if k >= 1 else "put", m), dict(dates=(t,), strike=k)))
    found = run_all(_library_job, jobs)
    s, c = surface(m), curve(m)
    for ((kind, _), kw), r in zip(jobs, found):
        t, k = kw["dates"][0], kw["strike"]
        F, df = float(c.forward(t)) / m.spot, float(c.discount(t))
        x = math.log(k / F)
        vol = float(s.svi.implied_vol(x, t))
        exact = 1000 * float(ch.black(F, k, vol * math.sqrt(t), df, k >= 1))
        got = ch.implied_vol(r["price"] / 1000, F, k, t, df, k >= 1)
        lo, hi = s.band(t)
        rows.append(
            {
                "t": t,
                "strike": k,
                "vol": vol,
                "exact": exact,
                "gap": r["price"] - exact,
                "gap_bp": 1e4 * (got - vol) if exact > 0.01 else None,
                "quoted": lo <= x <= hi,
            }
        )
    quoted = [r for r in rows if r["quoted"] and r["gap_bp"] is not None]
    return {
        "rows": rows,
        "worst_bp": max(abs(r["gap_bp"]) for r in quoted),
        "worst": max(abs(r["gap"]) for r in rows),
        "quoted": len(quoted),
    }


# --------------------------------------------------------------------------
# The products


def section_challenger() -> Dict:
    """The challenger on cases whose answer is known."""
    flat = ch.Curve.flat(100.0, 0.05, 0.01)
    var = lambda x, t: np.full(np.shape(x), 0.04)
    days, out = tuple((np.arange(12) + 1) / 12), {}
    for name, p, kw in (
        ("up_out", ch.Product(days, call(1.0), upper=1.3), dict(upper=1.3)),
        ("down_out", ch.Product(days, put(1.0), lower=0.7), dict(lower=0.7)),
        ("no_touch", ch.Product(days, one, lower=0.8), dict(lower=0.8)),
    ):
        level = list(kw.values())[0]
        exact = ch.chained(days, 0.2, flat, p.payoff, [1.0, level], **kw)
        out[name] = {
            "exact": 1000 * exact,
            "gap": 1000 * (ch.value(p, flat, var) - exact),
        }
    # a surface given back by the formula with no flat wing
    m, s, c, worst = market(), surface(market()), curve(market()), 0.0
    for t in (0.25, 1.0, 1.9):
        for k in (0.7, 1.0, 1.2):
            F, df = float(c.forward(t)) / m.spot, float(c.discount(t))
            vol = float(s.svi.implied_vol(math.log(k / F), t))
            p = ch.Product((t,), call(k) if k >= 1 else put(k))
            v = ch.value(p, c, own_var(m), cuts(m))
            got = ch.implied_vol(v, F, k, t, df, k >= 1)
            worst = max(worst, 1e4 * abs(got - vol))
    out["surface_bp"] = worst
    return out


def _check_paths(seed: int) -> Dict:
    """The five products by the challenger's simulation, the American for its
    European part only: a simulation does not exercise."""
    m = market()
    t = site.times("up_out")
    d = curve(m).discount
    # the average's dates among the closes, the last date shared
    when = [int(np.argmin(np.abs(np.array(t) - x))) for x in site.times("asian")]
    assert max(abs(t[i] - x) for i, x in zip(when, site.times("asian"))) < 1e-9
    pays = {
        "european": lambda y: np.maximum(1 - y[:, -1], 0),
        "up_out": lambda y: np.where(
            y.max(1) < BARRIER["up_out"], np.maximum(y[:, -1] - 1, 0), 0
        ),
        "down_in": lambda y: np.where(
            y.min(1) <= BARRIER["down_in"], np.maximum(1 - y[:, -1], 0), 0
        ),
        "touch": lambda y: (y.min(1) <= BARRIER["touch"]) * 1.0,
        "asian": lambda y: np.maximum(y[:, when].mean(1) - 1, 0),
    }
    found = ch.simulate(t, pays, curve(m), own_var(m), cuts(m), n=50_000, seed=seed)
    return {k: (1000 * a, 1000 * b) for k, (a, b) in found.items()}


def section_products() -> Dict:
    m, out = market(), {}
    ours = owns([((n, m), {}) for n in PRODUCTS])
    theirs = owns([((n, m), dict(how="grid")) for n in PRODUCTS])
    fine = {n: (2000, 400, 600) if n == "asian" else (6000, 16, 1000) for n in PRODUCTS}
    finer = owns([((n, m), dict(grid=fine[n])) for n in PRODUCTS])
    paths = run_all(_check_paths, range(1, 13))
    for i, n in enumerate(PRODUCTS):
        r = site.price(m, n)
        unit = site.unit(m, n)
        out[n] = {
            "own": ours[i],
            "own_on_grid": theirs[i],
            "own_finer": finer[i],
            "site": unit * r.npv,
            "model": r.model_choice.model,
            "gap": unit * r.npv - ours[i],
        }
        if n in GRIDDED:
            out[n]["announced"] = library(n, m)["announced"]
            out[n]["solver"] = unit * r.npv - theirs[i]
        if n != "american":
            x = np.array([p[n] for p in paths])
            out[n]["paths"] = float(x[:, 0].mean())
            out[n]["paths_se"] = float(np.sqrt((x[:, 1] ** 2).sum()) / len(x))
    c = curve(m)
    T = site.times("american")[-1]
    F, df = float(c.forward(T)) / m.spot, float(c.discount(T))
    vol = float(surface(m).svi.implied_vol(-math.log(F), T))
    european = 1000 * float(ch.black(F, 1.0, vol * math.sqrt(T), df, False))
    out["american"]["european"] = european
    return out


def _site_asian(seed: int) -> List[float]:
    m = market()
    r = site.price(m, "asian", seed=seed)
    return [site.unit(m, "asian") * r.npv, site.unit(m, "asian") * r.mc_std_error]


def section_noise() -> Dict:
    """The asian is the one of the five the site simulates."""
    x = np.array(run_all(_site_asian, range(1, 49)))
    exact = saved("products")["asian"]["own"]
    sd = float(x[:, 0].std(ddof=1))
    return {
        "runs": len(x),
        "mean": float(x[:, 0].mean()),
        "se": sd / math.sqrt(len(x)),
        "gap": float(x[:, 0].mean()) - exact,
        "deviation": sd,
        "announced": float(np.sqrt((x[:, 1] ** 2).mean())),
    }


STEPS = (252, 1008)


def section_simulation() -> Dict:
    """The library's plain simulation under local vol, at two steps a year: its
    Euler step leaves a bias that the grid does not have."""
    m, out = market(), {"steps": list(STEPS)}
    for n in PRODUCTS:
        for steps in STEPS:
            r = pooled(n, m, seeds=16, paths=2**17, steps=steps)
            r["gap"] = r["price"] - saved("products")[n]["own"]
            out[f"{n}_{steps}"] = r
    return out


# --------------------------------------------------------------------------
# The smile the model expects later

LATER = (0.0, 0.25, 0.75, 1.75)
MONEYNESS = (0.9, 1.0, 1.1)


def _later_job(seed: int) -> Dict:
    """Three-month options struck on the spot of a later day, by the
    challenger's simulation: no library."""
    m = market()
    dates = sorted({t + d for t in LATER for d in (0.0, 0.25) if t + d > 0})
    at = {t: i for i, t in enumerate(dates)}

    def pay(start, k):
        def f(y):
            r = y[:, at[start + 0.25]] / (y[:, at[start]] if start else 1.0)
            return np.maximum(r - k, 0) if k >= 1 else np.maximum(k - r, 0)

        return f

    pays = {f"{t:g}_{k:g}": pay(t, k) for t in LATER for k in MONEYNESS}
    found = ch.simulate(dates, pays, curve(m), own_var(m), cuts(m), n=50_000, seed=seed)
    return {k: v[0] for k, v in found.items()}


def section_forward_smile() -> Dict:
    m, runs = market(), run_all(_later_job, range(1, 17))
    c, rows = curve(m), []
    df = float(c.discount(LATER[-1] + 0.25))  # every payoff is paid there
    for start in LATER:
        before = float(c.forward(start)) if start else m.spot
        g, row = float(c.forward(start + 0.25)) / before, {"start": start}
        for k in MONEYNESS:
            vols = [
                ch.implied_vol(r[f"{start:g}_{k:g}"], g, k, 0.25, df, k >= 1)
                for r in runs
            ]
            row[f"{k:g}"] = float(np.mean(vols))
            row[f"{k:g}_se"] = float(np.std(vols, ddof=1) / math.sqrt(len(vols)))
        row["slope"] = 100 * (row["0.9"] - row["1.1"])
        rows.append(row)
    return {"rows": rows, "fall": 1 - rows[-1]["slope"] / rows[0]["slope"]}


# --------------------------------------------------------------------------
# Greeks


def _up(m: Market, e: float) -> Market:
    """The curve with the rate up by e, the dividends as they are."""
    return replace(
        m,
        rate=m.rate + e,
        curve_forwards=[
            f * math.exp(e * t) for f, t in zip(m.curve_forwards, m.curve_times)
        ],
        curve_dfs=[d * math.exp(-e * t) for d, t in zip(m.curve_dfs, m.curve_times)],
    )


def _in_today(name: str, e: float) -> float:
    """The challenger prices per unit of its spot, 1 + e times today's; the
    one-touch pays cash, whatever the spot."""
    return 1.0 if name == "touch" else 1 + e


#: A second difference needs more digits than a price.
FINE = (6000, 16, 1000)


def _fine(name: str) -> Dict:
    return {} if name == "asian" else {"grid": FINE}


def held(name: str, m: Market, e: float, var=None, **terms) -> float:
    """The price, in units of today's spot, when the spot is today's times
    1 + e and the local vol stays where it is in S."""
    base = var or own_var(m)
    moved = lambda x, t: base(x + math.log1p(e), t)
    price = own(name, m, var=moved, struck=1 / (1 + e), **terms, **_fine(name))
    return _in_today(name, e) * price


def _held_at(job) -> float:
    return held(job[0], market(), job[1])


def _moneyness_at(job) -> float:
    """The same, the smile moving with the spot."""
    name, e = job
    return _in_today(name, e) * own(name, market(), struck=1 / (1 + e), **_fine(name))


def _rate_job(job) -> float:
    """The rate moves the forward; the local vol stays where it is in S."""
    name, e = job
    m = market()
    base, before, x1 = own_var(m), curve(m), _up(m, e)
    after = curve(x1)

    def var(x, t):
        return base(x + math.log(float(after.forward(t) / before.forward(t))), t)

    return own(name, x1, var=var)


def _scaled_job(job) -> float:
    name, f = job
    m = market()
    rows = tuple((s[0], s[1] * f * f, s[2] * f * f, *s[3:]) for s in m.slices)
    return own(name, replace(m, slices=rows))


def _ratio(t: float, e: float = 0.01) -> float:
    """How far the at-the-money vol moves with the spot in this model, in
    units of the smile's slope (the skew-stickiness ratio)."""
    m = market()
    c, s, base, vols = curve(m), surface(m), own_var(m), []
    F, df = float(c.forward(t)) / m.spot, float(c.discount(t))
    for u in (e, -e):
        var = lambda x, t_: base(x + math.log1p(u), t_)
        v = ch.value(ch.Product((t,), call(F)), c, var, cuts(m))
        vols.append(ch.implied_vol(v, F, F, t, df, True))
    slope = (
        float(s.svi.implied_vol(1e-4, t)) - float(s.svi.implied_vol(-1e-4, t))
    ) / 2e-4
    return (vols[0] - vols[1]) / (math.log1p(e) - math.log1p(-e)) / slope


def section_greeks() -> Dict:
    m, out = market(), {}
    e, jobs = 0.005, []
    names = PRODUCTS
    for n in names:
        jobs += [(n, e), (n, -e)]
    held, sticky = run_all(_held_at, jobs), run_all(_moneyness_at, jobs)
    base = saved("products")
    vol = owns([((n, m), dict(shift=s)) for n in names for s in (0.001, -0.001)])
    rate = run_all(_rate_job, [(n, s) for n in names for s in (1e-4, -1e-4)])
    scaled = run_all(_scaled_job, [(n, f) for n in names for f in (1.02, 0.98)])
    c, level = curve(m), slv._atm_vol(m, 1.0)
    # the instant's carry and variance, for theta by the equation itself
    dt = 1e-4
    r0 = -math.log(float(c.discount(dt))) / dt
    mu = math.log(float(c.forward(dt)) / m.spot) / dt
    v0 = float(own_var(m)(np.zeros(1), 1e-6)[0])
    for i, n in enumerate(names):
        mid = "own" if n == "asian" else "own_finer"
        price, (up, dn) = base[n][mid], held[2 * i : 2 * i + 2]
        delta = (up - dn) / (2 * e)
        gamma = (up - 2 * price + dn) / e**2
        exact = {
            # per 1 % of spot, per 1 % squared, per vol point, per year, per 1 %
            "delta": delta / 100,
            "gamma": gamma / 1e4,
            "vega": (vol[2 * i] - vol[2 * i + 1]) / 0.2,
            "rho": (rate[2 * i] - rate[2 * i + 1]) / 0.02,
            "theta": (r0 * price - mu * delta - 0.5 * v0 * gamma) / 365,
        }
        g, unit = {}, site.unit(m, n)
        if n in GRIDDED:
            x = site.price(m, n, greeks_method="aad").greeks
            runs = [x]
        else:
            full = [site.price(m, n, greeks_method="aad", seed=s) for s in range(1, 9)]
            runs = [x.greeks for x in full]
            # no vega on the page: the sum of its ladder, one line a node
            ladder = [
                sum(r.value for r in x.risks if r.label.startswith("lvol"))
                for x in full
            ]
            g["vega"] = unit * 0.01 * float(np.mean(ladder))
            g["vega_sd"] = unit * 0.01 * float(np.std(ladder, ddof=1))
        for k, scale in (
            ("delta", m.spot / 100),
            ("gamma", m.spot**2 / 1e4),
            ("vega", 0.01),
            ("rho", 0.01),
            ("theta", 1 / 365),
        ):
            found = [getattr(x, k) for x in runs]
            found = [unit * scale * v for v in found if v is not None]
            if found:
                g[k] = float(np.mean(found))
                if len(found) > 1:
                    g[k + "_sd"] = float(np.std(found, ddof=1))
        s_up, s_dn = sticky[2 * i : 2 * i + 2]
        out[n] = {
            "exact": exact,
            "site": g,
            "delta_moneyness": (s_up - s_dn) / (2 * e) / 100,
            "vega_implied": (scaled[2 * i] - scaled[2 * i + 1]) / (0.04 * 100 * level),
        }
    ratio = _ratio(1.0)
    for n in names:
        # linear in the ratio: 0 when the smile follows the spot
        a, b = out[n]["delta_moneyness"], out[n]["exact"]["delta"]
        out[n]["delta_measured"] = a + (b - a) * MEASURED_RATIO / ratio
    out["ratio"] = {
        "model": ratio,
        "three_months": _ratio(0.25),
        "measured": MEASURED_RATIO,
    }
    return out


def _early(m: Market) -> ch.LocalVariance:
    """Our formula, held before the grid's first column at what it is there."""
    f, first = own_var(m), m.T_grid[0]
    return lambda x, t: f(x, max(t, first))


def _early_job(job) -> float:
    name, e = job
    m = market()
    return held(name, m, e, var=_early(m))


def _asian_delta(job) -> float:
    steps, seed = job
    m = market()
    kw = dict(greeks_method="aad", steps_per_year=steps, seed=seed)
    found = site.price(m, "asian", **kw).greeks.delta
    return site.unit(m, "asian") * m.spot / 100 * found


def section_first_column() -> Dict:
    """What the grid's first days do: the local vol today, and the deltas."""
    m, e = market(), 0.005
    at = np.array([0.0])
    vol = lambda f, t: 100 * float(np.sqrt(f(at, t))[0])
    found = run_all(_early_job, [(n, s) for n in PRODUCTS for s in (e, 0.0, -e)])
    out: Dict = {
        "days": 365 * m.T_grid[0],
        "today": vol(own_var(m), 1e-6),
        "today_grid": vol(grid_var(m), 1e-6),
    }
    g, p = saved("greeks"), saved("products")
    for i, n in enumerate(PRODUCTS):
        up, mid, dn = found[3 * i : 3 * i + 3]
        exact = g[n]["exact"]["delta"]
        out[n] = {
            "price": mid - p[n]["own"],
            "delta_percent": 100 * ((up - dn) / (2 * e) / 100 / exact - 1),
            "site_percent": 100 * (g[n]["site"]["delta"] / exact - 1),
        }
    jobs = [(steps, seed) for steps in (126, 252, 504) for seed in range(1, 9)]
    x = np.array(run_all(_asian_delta, jobs)).reshape(3, 8)
    exact = g["asian"]["exact"]["delta"]
    out["asian_steps"] = {
        str(k): 100 * (float(v) / exact - 1) for k, v in zip((126, 252, 504), x.mean(1))
    }
    return out


#: quant-research, studies/hedging/note.md, "What a desk can use": the ratio
#: that hedged S&P 500 options of 183 to 365 days best, 2013-2026.
MEASURED_RATIO = 1.31


# --------------------------------------------------------------------------
# What the quotes leave open


def _noise_job(seed: int) -> List[float]:
    """Each expiry's vols moved as a block by 0.2 point (one deviation), the
    site's calibration made again."""
    m = market()
    noise = 0.002 * np.random.default_rng(seed).standard_normal(len(m.slices))
    x = rebuilt(m, noise=noise)
    return [
        library(n, x)["price"] if n in GRIDDED else own(n, x, grid=(600, 150, 150))
        for n in PRODUCTS
    ]


def section_surfaces() -> Dict:
    """Other surfaces through the same quotes."""
    m = market()
    out: Dict = {}
    again, svi = rebuilt(m), rebuilt(m, "svi")
    base = owns([((n, m), {}) for n in PRODUCTS])
    flat = owns([((n, m), dict(how="flat")) for n in PRODUCTS])
    linear = owns([((n, m), dict(how="linear")) for n in PRODUCTS])
    refit = owns([((n, again), {}) for n in PRODUCTS])
    other = owns([((n, svi), dict(how="svi")) for n in PRODUCTS])
    noisy = np.array(run_all(_noise_job, range(1, 17)))
    for i, n in enumerate(PRODUCTS):
        out[n] = {
            "flat_wings": flat[i] - base[i],
            "linear": linear[i] - base[i],
            "refit": refit[i] - base[i],
            "svi": other[i] - base[i],
            "noise": float(noisy[:, i].std(ddof=1)),
        }
    return out


# --------------------------------------------------------------------------
# Rivals


def _volatile(name: str, m: Market, leverage=None) -> float:
    """The library's two-factor finite differences, for the American put a
    simulation prices too low."""
    t = list(site.times(name))
    x = qm.PdeStochVolInput()
    p = qm.PdeLocalVolInput()
    p.spot, p.rate, p.dividend = m.spot, m.rate, m.dividend
    for k, v in m.curve().items():
        setattr(p, k, v)
    p.maturity, p.strike, p.is_call, p.compute_greeks = t[-1], m.spot, False, False
    p.exercise, p.exercise_dates = "bermudan", t[:-1]
    x.product = p
    for k, v in m.heston.items():
        setattr(x, k, v)
    if leverage is not None:
        x.lev_K_grid, x.lev_T_grid = leverage.K, leverage.T
        x.leverage_flat = leverage.flat
    x.x_steps, x.v_steps, x.t_steps = 300, 100, 500
    return 1000 / m.spot * qm.price_pde_stoch_vol(x)["npv"]


def section_rivals() -> Dict:
    m = market().with_heston(**heston.site.heston(market()))
    rows: List[Dict] = []
    fits = jumps.fits(MARKET)
    rough = heston._rough_fit(m)
    engines = []
    for label, factor in (("slv_low", 0.5), ("slv", 1.0), ("slv_high", 1.25)):
        x = m.with_heston(xi=m.heston["xi"] * factor)
        lev = co.calibrate_leverage(x)
        engines.append(
            (
                label,
                x,
                dict(model="slv", steps=504, leverage=lev),
                100 * lev.clamped_mass,
            )
        )
    engines.append(("heston", m, dict(model="heston", steps=252), fits[0]["rmse"]))
    for r in fits[1:]:
        if r["label"] in ("bates", "published", "crash"):
            kw = jumps.engine(r["params"])
            engines.append((r["label"], m, {**kw, "steps": 252}, r["rmse"]))
    kw = dict(
        model="rough_bergomi",
        steps=252,
        rough_bergomi={p: float(rough[p]) for p in ("H", "eta", "rho")},
        xi_times=list(rough["xi_times"]),
        xi_values=list(rough["xi_values"]),
    )
    engines.append(("rough_bergomi", m, kw, 100 * float(rough["iv_rmse"])))
    base = {n: saved("products")[n]["own"] for n in PRODUCTS}
    # each simulation against the same one under local vol: the same steps, so
    # the same bias
    under = {
        steps: {n: pooled(n, m, model="local_vol", steps=steps) for n in PRODUCTS}
        for steps in (252, 504)
    }
    for label, x, kw, misfit in engines:
        row: Dict = {"label": label, "misfit": misfit}
        for n in PRODUCTS:
            r, low = pooled(n, x, **kw), under[kw["steps"]][n]
            row[n] = {
                "move": r["price"] - low["price"],
                "se": math.hypot(r["se"], low["se"]),
            }
            if n == "american" and label.startswith(("slv", "heston")):
                # two-factor finite differences; the simulation's as a check
                price = _volatile(n, x, kw.get("leverage"))
                row["american_simulated"] = row[n]
                row[n] = {"move": price - base[n], "se": 0.0}
        rows.append(row)
        print(label, {n: round(row[n]["move"], 2) for n in PRODUCTS}, flush=True)
    flat: Dict = {}
    for n in PRODUCTS:
        r = site.price(m, n, model="black_scholes")
        flat[n] = site.unit(m, n) * r.npv - base[n]
    return {"rows": rows, "black_scholes": flat, "base": base}


# --------------------------------------------------------------------------
# Stress


def _on_grid(m: Market) -> Market:
    """The market with its grid filled from its slices by our own formula."""
    f, c, K = own_var(m), curve(m), np.array(m.K_grid)
    columns = []
    for j, t in enumerate(m.T_grid):
        x = np.log(K / float(c.forward(t)))
        columns.append(np.sqrt(f(x, _past(m, j))))
    return replace(m, sigma_loc=[float(v) for v in np.array(columns).T.ravel()])


def _essvi_row(t, theta, rho, psi, lo, hi):
    phi, root = psi / theta, math.sqrt(1 - rho * rho)
    return (t, theta * root**2 / 2, psi / 2, rho, -rho / phi, root / phi, lo, hi)


def _vols_times(m: Market, f: float) -> Market:
    rows = tuple((s[0], s[1] * f * f, s[2] * f * f, *s[3:]) for s in m.slices)
    return _on_grid(replace(m, slices=rows))


def _steeper(m: Market, f: float) -> Market:
    """The slope of every smile times f, its level at the forward kept."""
    rows = []
    for t, a, b, rho, _, _, lo, hi in m.slices:
        rows.append(_essvi_row(t, 2 * a / (1 - rho**2), rho * f, 2 * b, lo, hi))
    return _on_grid(replace(m, slices=tuple(rows)))


def _spot_moved(m: Market, f: float) -> Market:
    """The local vol stays where it is in S; the product is struck again."""
    return replace(
        m, spot=f * m.spot, curve_forwards=[f * x for x in m.curve_forwards], slices=()
    )


STRESSES = (
    ("vols doubled", lambda m: _vols_times(m, 2.0), {}),
    ("vols halved", lambda m: _vols_times(m, 0.5), {}),
    ("smiles flatter by half", lambda m: _steeper(m, 0.5), {}),
    (
        "spot down 20 %, local vol held, struck at the new spot",
        lambda m: _spot_moved(m, 0.8),
        {},
    ),
    (
        "spot up 20 %, local vol held, struck at the new spot",
        lambda m: _spot_moved(m, 1.2),
        {},
    ),
    ("rate up 5 points", lambda m: _up(m, 0.05), {}),
    ("rate down 7 points", lambda m: _up(m, -0.07), {}),
)
#: The same market, harder terms: (case, product, terms).
TERMS = (
    ("barrier 102 %, strike 90 %", "up_out", dict(barrier=1.02, strike=0.9)),
    ("barrier 100.5 %, strike 90 %", "up_out", dict(barrier=1.005, strike=0.9)),
    ("barrier 98 %", "down_in", dict(barrier=0.98)),
    ("barrier 99.5 %", "down_in", dict(barrier=0.995)),
    ("level 98 %", "touch", dict(barrier=0.98)),
    ("level 99 %", "touch", dict(barrier=0.99)),
    ("level 99.5 %", "touch", dict(barrier=0.995)),
    ("level 99.5 %, four dates", "touch", dict(barrier=0.995, dates="quarters")),
    ("four exercise dates", "american", dict(dates="quarters")),
    ("strike 130 %", "american", dict(strike=1.3)),
    (
        "one month, 20 closes, barrier 105 %",
        "up_out",
        dict(dates="month", barrier=1.05),
    ),
    ("one month, 20 closes, level 95 %", "touch", dict(dates="month", barrier=0.95)),
    ("one month, every close", "american", dict(dates="month")),
    (
        "three months, 62 closes, level 90 %",
        "touch",
        dict(dates="season", barrier=0.9),
    ),
    ("two years, every close, barrier 150 %", "up_out", dict(dates="two", barrier=1.5)),
    ("two years, every close", "down_in", dict(dates="two")),
    ("two years, every close", "american", dict(dates="two")),
)


QUARTERS = (0.25, 0.5, 0.75, 1.0)


def _dates(which, name):
    if which == "quarters":
        return QUARTERS
    t = site.times("up_out")  # every close
    if which == "month":
        return tuple(t[:20])
    if which == "season":
        return tuple(t[:62])
    if which == "two":
        return tuple(t) + tuple(t[-1] + x for x in t if t[-1] + x < 2.0)
    return tuple(site.times(name))


def _stressed_own(job) -> float:
    i, n = job
    x = STRESSES[i][1](market())
    return own(n, x, var=grid_var(x))


def _stressed_library(job) -> Dict:
    i, n = job
    x = STRESSES[i][1](market())
    if n in GRIDDED:
        return library(n, x)
    r = [site.price(x, n, seed=s) for s in range(1, 9)]
    unit = site.unit(x, n)
    return {
        "price": unit * float(np.mean([a.npv for a in r])),
        "announced": unit * r[0].mc_std_error,
    }


def _terms_job(i: int) -> Dict:
    label, n, kw = TERMS[i]
    kw = {**kw, "dates": _dates(kw.get("dates"), n)}
    m = market()
    # the challenger reads the library's grid: the solver alone is stretched
    exact = own(n, m, var=grid_var(m), grid=(6000, 16, 1000), **kw)
    r = library(n, m, **kw)
    return {
        "case": label,
        "product": n,
        "exact": exact,
        "gap": r["price"] - exact,
        # from the slices: the gap of the grid of local vols with it
        "total": r["price"] - own(n, m, grid=(6000, 16, 1000), **kw),
        "announced": r["announced"],
    }


def section_stress() -> Dict:
    jobs = [(i, n) for i in range(len(STRESSES)) for n in PRODUCTS]
    exact, found = run_all(_stressed_own, jobs), run_all(_stressed_library, jobs)
    rows: List[Dict] = [{"case": s[0]} for s in STRESSES]
    for (i, n), e, r in zip(jobs, exact, found):
        rows[i][n] = {"exact": e, "gap": r["price"] - e, "announced": r["announced"]}
    return {"markets": rows, "terms": run_all(_terms_job, range(len(TERMS)))}


# --------------------------------------------------------------------------
# Reserve and the recorded prices


def section_reserve() -> Dict:
    """The model risk AVA (Regulation (EU) 2016/101, Article 11): the 90 %
    adverse point of the rivals, equal weights, on each side."""
    d, out = saved("rivals"), {}
    for n in PRODUCTS:
        x = np.sort([r[n]["move"] for r in d["rows"]])
        k = math.ceil(0.9 * len(x))
        out["alternatives"] = len(x)
        out[n] = {
            "low": float(x[0]),
            "high": float(x[-1]),
            "holder": max(-float(x[len(x) - k]), 0.0),
            "seller": max(float(x[k - 1]), 0.0),
        }
    return out


def pinned_price(name: str) -> float:
    """The site's price; for the asian a short simulation, seed included."""
    m = co.read_market(MARKET)
    if name == "asian":
        return simulated(name, m, paths=2**14, seed=1, steps=252)[0]
    return library(name, m)["price"]


def section_pinned() -> Dict:
    return {name: pinned_price(name) for name in PRODUCTS}


SECTIONS: Dict[str, Callable[[], Dict]] = {
    k[len("section_") :]: v
    for k, v in list(globals().items())
    if k.startswith("section_")
}


def write(name: str, result: Dict, seconds: float = 0.0) -> None:
    # the last commit that changed the library
    git = ["git", "log", "-1", "--abbrev=10", "--format=%h", "--"]
    paths = ["src", "include", "bindings", "api/app/pde_library.py"]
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
