"""Every number of docs/validation/autocall-slv.md.

    PYTHONPATH=. OPENBLAS_NUM_THREADS=1 python -m validation.autocall_slv.run            # all, one to two hours on 4 cores
    PYTHONPATH=. OPENBLAS_NUM_THREADS=1 python -m validation.autocall_slv.run rivals     # one section

One JSON file per section in results/; `python -m validation.render` writes
them into the document. Prices are per 1,000 of notional.
"""

from __future__ import annotations

import json
import math
import subprocess
import sys
import time
from concurrent.futures import ProcessPoolExecutor
from dataclasses import replace
from datetime import timedelta
from functools import lru_cache
from pathlib import Path
from types import SimpleNamespace
from typing import Dict, List

import numpy as np
import quantmodeling as qm
from scipy.interpolate import CubicHermiteSpline
from scipy.optimize import brentq
from scipy.stats import norm

from api.app import product_templates as pt
from api.app import rough_vol

from .. import common as co
from .. import jumps
from ..common import ATHENA, PHOENIX, Leverage, Market
from . import challenger as ch

OUT = Path(__file__).resolve().parent / "results"
#: benchmarks/data/slv_spy_2026-12-04.txt with the local-vol grid the library
#: makes since issue #880 (benchmarks/slv_regrid.cpp).
MARKET = Path(__file__).resolve().parent / "market.txt"
CORES = 4
#: The grid of every deterministic price below unless said (x, v, steps a
#: year); section `pde_grid` measures what it leaves.
GRID = (400, 80, 200)
NOTES = {"athena": (ATHENA, ch.athena), "phoenix": (PHOENIX, ch.phoenix)}


# --------------------------------------------------------------------------
# Tools


@lru_cache(None)
def market() -> Market:
    return co.read_market(MARKET)


def curve(m: Market) -> ch.Curve:
    return ch.Curve.of(m.spot, m.curve_times, m.curve_forwards, m.curve_dfs)


def surface(m: Market) -> ch.SviSurface:
    s = np.array(m.slices)
    return ch.SviSurface(s[:, 0], s[:, 1:6])


@lru_cache(None)
def production_leverage() -> Leverage:
    return co.calibrate_leverage(market())


def served(L: Leverage) -> bool:
    """Whether the site prices on this leverage: its own rule (issue #881)."""
    sv = SimpleNamespace(
        ticker="SPY",
        snapshot=co.VALUATION,
        leverage_clamped_mass=L.clamped_mass,
        heston=market().heston,
    )
    try:
        co.sv.refuse_clamped_leverage(sv)
    except co.sv.CalibrationUnavailable:
        return False
    return True


def note(name: str, **terms) -> ch.Note:
    terms_of, make = NOTES[name]
    return make(terms_of.times(), **terms)


def pde(m: Market, lev: Leverage, n: ch.Note, grid=GRID, **kw):
    n_x, n_v, steps = grid
    return ch.heston_leverage_pde(
        n, curve(m), m.heston, lev, n_x=n_x, n_v=n_v, max_dt=1 / steps, **kw
    )


def grid_local_var(m: Market):
    """The library's Dupire grid as its documentation says it is read: a
    cubic through the strikes, its slopes the weighted three-point ones,
    linear in t, flat outside."""
    K, T = np.array(m.K_grid), np.array(m.T_grid)
    sig = np.array(m.sigma_loc).reshape(len(K), len(T))
    h = np.diff(K)
    chord = np.diff(sig, axis=0) / h[:, None]
    slope = np.empty_like(sig)
    slope[0], slope[-1] = chord[0], chord[-1]
    left, right = h[:-1, None], h[1:, None]
    slope[1:-1] = (right * chord[:-1] + left * chord[1:]) / (left + right)
    both = np.stack([sig, slope])

    def f(S, t):
        j = int(np.searchsorted(T, t))
        if j == 0:
            y, d = both[:, :, 0]
        elif j == len(T):
            y, d = both[:, :, -1]
        else:
            w = (t - T[j - 1]) / (T[j] - T[j - 1])
            y, d = (1 - w) * both[:, :, j - 1] + w * both[:, :, j]
        return CubicHermiteSpline(K, y, d)(np.clip(S, K[0], K[-1])) ** 2

    return f


def own_local_var(m: Market):
    """Gatheral's formula on the SVI slices, no grid."""
    s, c = surface(m), curve(m)
    return lambda S, t: s.local_variance(np.log(S / float(c.forward(t))), t)


def lv_pde(m: Market, n: ch.Note, own=False, n_x=2000, steps=500, **kw):
    inner = [s[0] for s in m.slices] if own else m.T_grid
    f = own_local_var(m) if own else grid_local_var(m)
    return ch.local_vol_pde(
        n, curve(m), f, n_x=n_x, max_dt=1 / steps, inner=inner, **kw
    )


def with_vols_scaled(m: Market, factor: float) -> Market:
    """Every implied vol times `factor` (SVI's a and b by its square), the
    Dupire grid rebuilt by Gatheral's formula, Heston's variance scaled."""
    f2 = factor * factor
    slices = tuple((s[0], s[1] * f2, s[2] * f2, *s[3:]) for s in m.slices)
    h = m.heston
    out = replace(
        m,
        slices=slices,
        heston={
            **h,
            "v0": h["v0"] * f2,
            "theta": h["theta"] * f2,
            "xi": h["xi"] * factor,
        },
    )
    return with_own_dupire(out)


def with_own_dupire(m: Market) -> Market:
    f = own_local_var(m)
    K = np.array(m.K_grid)
    # a column on a slice's maturity takes the interval that ends there
    cols = [np.sqrt(f(K, t)) for t in m.T_grid]
    return replace(m, sigma_loc=[float(x) for x in np.array(cols).T.ravel()])


def with_spot(m: Market, factor: float, sticky: str) -> Market:
    """The spot times `factor`; the local vol stays where it is in S
    ('local_vol'), or moves with the spot ('moneyness')."""
    out = replace(
        m, spot=m.spot * factor, curve_forwards=[f * factor for f in m.curve_forwards]
    )
    if sticky == "moneyness":
        out = replace(out, K_grid=[k * factor for k in m.K_grid])
    return out


def mc(
    m, name, model, lev=None, paths=2**19, seeds=1, terms=None, script=None, **over
) -> Dict:
    """The library's price, pooled over independent seeds."""
    script = script or NOTES[name][0].script(terms)
    runs = [
        co.price(m, script, model, lev, paths=paths, seed=s + 1, **over)
        for s in range(seeds)
    ]
    return {
        "price": float(np.mean([r["npv"] for r in runs])),
        "se": float(math.sqrt(sum(r["mc_std_error"] ** 2 for r in runs)) / seeds),
        "paths": paths * seeds,
    }


def run_all(fn, items) -> List:
    with ProcessPoolExecutor(CORES) as pool:
        return list(pool.map(fn, items))


# --------------------------------------------------------------------------
# Sections


def section_inputs() -> Dict:
    m, c, s, L = market(), curve(market()), surface(market()), production_leverage()
    h = m.heston
    fit_market = SimpleNamespace(
        spot=m.spot,
        rate=m.rate,
        dividend=m.dividend,
        svi_slices=[
            dict(
                zip(("ttm", "a", "b", "rho", "m", "sigma"), x[:6]),
                quotes=[(x[6],), (x[7],)],
            )
            for x in m.slices
        ],
        curve=SimpleNamespace(times=m.curve_times),
    )
    K, T, V = co.sv.heston_targets(fit_market)
    errors = np.array(
        qm.heston_iv_errors(K, T, V, m.spot, m.rate, m.dividend, h)["iv_errors"]
    )
    dates = {}
    for name in NOTES:
        rows = []
        for t in NOTES[name][0].times():
            F = float(c.forward(t))
            j = int(np.argmin([abs(x[0] - t) for x in m.slices]))
            rows.append(
                {
                    "t": t,
                    "forward": F / m.spot,
                    "df": float(c.discount(t)),
                    "atm_vol": float(s.implied_vol(math.log(m.spot / F), t)),
                    "vol_60": float(s.implied_vol(math.log(0.6 * m.spot / F), t)),
                    "lowest_quoted": float(F * math.exp(m.slices[j][6]) / m.spot),
                    "slice": m.slices[j][0],
                }
            )
        dates[name] = rows
    M = L.matrix()
    T_grid = np.array(L.T)
    late = T_grid > 0.05
    # the leverage where the paths are: +- 2 sd of the forward at 6 m, 1 y, 3 y
    seen = {}
    for t in (0.5, 1.0, 3.0):
        F, vol = float(c.forward(t)), float(s.implied_vol(0.0, t))
        band = np.exp(np.linspace(-2, 1.5, 200) * vol * math.sqrt(t))
        v = L(F * band, t)
        seen[f"{t:g}"] = {"min": float(v.min()), "max": float(v.max())}
    past = [x for x in m.slices if x[0] > m.curve_times[-1]]
    return {
        "spot": m.spot,
        "heston": h,
        "feller": 2 * h["kappa"] * h["theta"] / h["xi"] ** 2,
        "fit_rmse_pts": 100 * float(np.sqrt(np.mean(errors**2))),
        "fit_worst_pts": 100 * float(np.abs(errors).max()),
        "fit_points": len(K),
        "fit_last_ttm": max(T),
        "curve_last_time": m.curve_times[-1],
        "slices_past_curve": [x[0] for x in past],
        "n_slices": len(m.slices),
        "K_low": m.K_grid[0] / m.spot,
        "K_high": m.K_grid[-1] / m.spot,
        "dates": dates,
        "leverage": {
            "nodes": [len(L.K), len(L.T)],
            "seen": seen,
            "at_cap_share": float(np.mean(M[:, late] >= 5.0 * (1 - 1e-12))),
            "clamped_mass": L.clamped_mass,
        },
    }


def section_black_scholes() -> Dict:
    m, c, rows = market(), curve(market()), []
    for name in NOTES:
        for vol in (0.1, 0.2, 0.4):
            exact = ch.black_scholes(note(name), c, vol)
            r = mc(m, name, "black_scholes", vol=vol, paths=2**20)
            rows.append({"note": name, "vol": vol, "exact": exact, **r})
    return {"rows": rows, "max_gap": max(abs(r["price"] - r["exact"]) for r in rows)}


def _degenerate(job):
    label, name, terms, exact = job
    r = mc(market(), name, "slv", production_leverage(), terms=terms, paths=2**18)
    return {"case": label, "exact": exact, **r}


def _surface_put_note(t: float, protection: float) -> float:
    """1,000 at t, or 1,000 S/S0 below the protection: a strip of vanillas on
    the surface, no model: the digital is -dC/dK."""
    m, c, s = market(), curve(market()), surface(market())
    F, df = float(c.forward(t)), float(c.discount(t))

    def put(K):
        k = math.log(K / F)
        sd = float(s.implied_vol(k, t)) * math.sqrt(t)
        d1 = -k / sd + sd / 2
        return df * (K * norm.cdf(sd - d1) - F * norm.cdf(-d1))

    K, e = protection * m.spot, 1e-3 * m.spot
    below = (put(K + e) - put(K - e)) / (2 * e)  # df P(S < K)
    e_s = K * below - put(K)  # df E[S; S < K]
    return 1000.0 * (df - below + e_s / m.spot)


def section_degenerate() -> Dict:
    c = curve(market())
    t1, t3 = ATHENA.times()[0], ATHENA.times()[-1]
    p1 = PHOENIX.times()
    df = lambda t: float(c.discount(t))  # noqa: E731
    jobs = [
        (
            "called at the first date for sure",
            "athena",
            {"autocall": 0.001},
            1080 * df(t1),
        ),
        (
            "never called: reverse convertible, no coupon",
            "athena",
            {"autocall": 100.0},
            _surface_put_note(t3, 0.6),
        ),
        (
            "never called, protection 80 %",
            "athena",
            {"autocall": 100.0, "protection": 0.8},
            _surface_put_note(t3, 0.8),
        ),
        (
            "phoenix called at the first date for sure",
            "phoenix",
            {"autocall": 0.001},
            1050 * df(p1[0]),
        ),
        (
            "phoenix, coupons and capital certain",
            "phoenix",
            {"autocall": 100.0, "coupon_barrier": 0.001, "protection": 0.001},
            50 * sum(df(t) for t in p1) + 1000 * df(p1[-1]),
        ),
    ]
    return {"rows": [_degenerate(j) for j in jobs]}


def _repricing_script(kind: str, day, level: float) -> str:
    m = market()
    K = level * m.spot
    flow = {
        "digital": f"if spot() >= {K!r} then pays 1000 endIf",
        "put": f"pays {1000 / m.spot!r} * max({K!r} - spot(), 0)",
        "call": f"pays {1000 / m.spot!r} * max(spot() - {K!r}, 0)",
    }[kind]
    return f"{day.isoformat()}\n    {flow}\n"


def surface_price(kind: str, level: float, t: float) -> Dict:
    """A vanilla of _repricing_script on the implied surface; a digital is
    -dC/dK, its smile's slope included."""
    m, c, s = market(), curve(market()), surface(market())
    F, df, K = float(c.forward(t)), float(c.discount(t)), level * m.spot
    k, rt = math.log(K / F), math.sqrt(t)
    iv = float(s.implied_vol(k, t))
    d1 = -k / (iv * rt) + iv * rt / 2
    d2 = d1 - iv * rt
    per = 1000 / m.spot
    if kind == "digital":
        e = 1e-4
        skew = (float(s.implied_vol(k + e, t)) - float(s.implied_vol(k - e, t))) / (
            2 * e
        )
        return {
            "price": 1000 * df * (norm.cdf(d2) - norm.pdf(d2) * rt * skew),
            "iv": iv,
            "vega": 0.0,
        }
    w = 1.0 if kind == "call" else -1.0
    price = df * w * (F * norm.cdf(w * d1) - K * norm.cdf(w * d2)) * per
    return {"price": price, "iv": iv, "vega": df * F * norm.pdf(d1) * rt * per}


def section_repricing() -> Dict:
    """The vanillas the notes are made of, against the surface."""
    m, L = market(), production_leverage()
    strikes = (
        ("digital", 1.0),
        ("put", 1.0),
        ("put", 0.6),
        ("digital", 0.6),
        ("call", 1.2),
    )
    rows = []
    for day, t in zip(ATHENA.dates, ATHENA.times()):
        for kind, level in strikes:
            s = surface_price(kind, level, t)
            row = {
                "t": t,
                "kind": kind,
                "level": level,
                "surface": s["price"],
                "iv": s["iv"],
            }
            for model in ("local_vol", "slv"):
                r = co.price(
                    m, _repricing_script(kind, day, level), model, L, paths=2**18
                )
                row[model] = r["npv"] - s["price"]
                row[model + "_se"] = r["mc_std_error"]
                if s["vega"]:
                    row[model + "_bp"] = row[model] / s["vega"] * 1e4
            rows.append(row)
    return {"rows": rows}


def section_pde_grid() -> Dict:
    grids = [(200, 40, 100), (400, 80, 200), (800, 120, 400)]
    jobs = [(name, g) for g in reversed(grids) for name in NOTES]
    prices = run_all(_pde_grid_job, jobs)
    out: Dict = {"grids": grids}
    for (name, g), p in zip(jobs, prices):
        out.setdefault(name, {})["x".join(map(str, g))] = p
    return out


def _pde_grid_job(job):
    name, g = job
    return pde(market(), production_leverage(), note(name), g)


VARIANTS = [
    ("athena", {}),
    ("athena", {"autocall": 0.9}),
    ("athena", {"autocall": 1.1}),
    ("athena", {"protection": 0.7}),
    ("athena", {"protection": 0.5}),
    ("phoenix", {}),
    ("phoenix", {"autocall": 1.05}),
    ("phoenix", {"coupon_barrier": 0.8}),
    ("phoenix", {"protection": 0.7}),
]


def _variant_pde(job):
    name, terms = job
    return pde(market(), production_leverage(), note(name, **terms), (600, 100, 300))


def _mc_against_pde(prices, seeds: Dict[int, int]) -> List[Dict]:
    m, L, rows = market(), production_leverage(), []
    for i, ((name, terms), p) in enumerate(zip(VARIANTS, prices)):
        r = mc(m, name, "slv", L, terms=terms, seeds=seeds.get(i, 1), paths=2**19)
        gap = r["price"] - p
        rows.append(
            {
                "note": name,
                "terms": terms,
                "pde": p,
                **r,
                "gap": gap,
                "z": gap / r["se"],
            }
        )
    return rows


def section_slv_pde() -> Dict:
    """The library's Monte Carlo against the challenger PDE, one leverage."""
    rows = _mc_against_pde(run_all(_variant_pde, VARIANTS), {0: 4, 5: 4})
    return {
        "rows": rows,
        "max_abs_gap": max(abs(r["gap"]) for r in rows),
        "max_abs_z": max(abs(r["z"]) for r in rows),
        "mean_gap": float(np.mean([r["gap"] for r in rows])),
        "chi2": float(sum(r["z"] ** 2 for r in rows)),
    }


def section_local_vol() -> Dict:
    m, out = market(), {}
    for name in NOTES:
        out[name] = {
            "library": mc(m, name, "local_vol", paths=2**20, seeds=2),
            "pde_same_grid": lv_pde(m, note(name)),
            "pde_same_grid_coarse": lv_pde(m, note(name), n_x=1000, steps=250),
            "pde_no_grid": lv_pde(m, note(name), own=True),
        }
    return out


def section_heston() -> Dict:
    """No leverage: the library's Heston, its SLV on a leverage of one, and
    the challenger PDE."""
    m, out = market(), {}
    one = Leverage([1.0, 1e4], [0.0, 5.0], [1.0] * 4, 0.0)
    for name in NOTES:
        out[name] = {
            "heston": mc(m, name, "heston"),
            "slv_unit": mc(m, name, "slv", one),
            "pde": pde(m, one, note(name), (600, 100, 300)),
        }
    return out


def _particle_job(job):
    seed, steps = job
    m = market()
    p = ch.ParticleSlv(
        curve(m), surface(m), m.heston, n=150_000, dt=1 / steps, seed=seed
    )
    return {name: p.price(note(name), n=400_000, seed=100 + seed) for name in NOTES}


def section_end_to_end() -> Dict:
    """From the SVI slices to the price with no line of the library."""
    jobs = [(s, 252) for s in range(1, 9)]
    runs = run_all(_particle_job, jobs)
    out: Dict = {
        "seeds": len(jobs),
        "particles": 150_000,
        "paths": 400_000,
        "steps": 252,
    }
    for name in NOTES:
        x = np.array([r[name][0] for r in runs])
        out[name] = {
            "price": float(x.mean()),
            "se": float(x.std(ddof=1) / math.sqrt(len(x))),
        }
    return out


def _time(f):
    t = time.perf_counter()
    r = f()
    return r, time.perf_counter() - t


def section_convergence() -> Dict:
    m, L = market(), production_leverage()
    steps = []
    for n in (63, 126, 252, 504, 1008):
        row = {"steps": n}
        for name in NOTES:
            row[name] = mc(m, name, "slv", L, paths=2**18, seeds=2, steps=n)
        steps.append(row)
    noise = []
    for paths in (2**11, 2**13, 2**15):
        row = {"paths": paths}
        for name in NOTES:
            r = [
                co.price(m, NOTES[name][0].script(), "slv", L, paths=paths, seed=s)
                for s in range(1, 13)
            ]
            x = np.array([y["npv"] for y in r])
            row[name] = {
                "sd_between_seeds": float(x.std(ddof=1)),
                "se_reported": float(np.mean([y["mc_std_error"] for y in r])),
            }
        noise.append(row)
    return {"steps": steps, "noise": noise}


CALIBRATIONS = [
    ("production", {}),
    ("half the time steps (100 a year)", {"steps_per_year": 100}),
    ("twice the time steps (400 a year)", {"steps_per_year": 400}),
    ("half the spot cells (200)", {"x_intervals": 200, "stride": 1}),
    ("twice the spot cells (800)", {"x_intervals": 800, "stride": 4}),
    ("every spot node kept", {"stride": 1}),
    ("twice the variance cells (200)", {"v_intervals": 200}),
    ("no corrector pass", {"corrector_iterations": 0}),
    ("spot grid not concentrated (1.0)", {"x_concentration": 1.0}),
]


def _calibration_job(job):
    label, over = job
    L, seconds = _time(lambda: co.calibrate_leverage(market(), **over))
    return {
        "label": label,
        "seconds": seconds,
        **{name: pde(market(), L, note(name)) for name in NOTES},
    }


def section_calibration() -> Dict:
    rows = run_all(_calibration_job, CALIBRATIONS)
    base = rows[0]
    for r in rows:
        for name in NOTES:
            r[name + "_move"] = r[name] - base[name]
    return {
        "rows": rows,
        "max_move": max(abs(r[n + "_move"]) for r in rows for n in NOTES),
        "own_dupire": _calibration_own_dupire(base),
    }


def _calibration_own_dupire(base) -> Dict:
    m = with_own_dupire(market())
    L = co.calibrate_leverage(m)
    return {name: pde(m, L, note(name)) - base[name] for name in NOTES}


def _at_the_money_put(m: Market, L: Leverage, t: float) -> float:
    """The error of the model on it, by the challenger's PDE, in bp of vol."""

    def flows(i, s, y):
        return 1000.0 * np.maximum(1.0 - y, 0.0), np.full(y.shape, -1)

    put = surface_price("put", 1.0, t)
    return (
        (pde(m, L, ch.Note((t,), 1, (1.0,), flows)) - put["price"]) / put["vega"] * 1e4
    )


def _dynamics_job(job):
    label, over = job
    m = market()
    if "mixing" in over:
        m = m.with_heston(xi=m.heston["xi"] * over["mixing"])
    else:
        m = m.with_heston(**over)
    L = co.calibrate_leverage(m)
    row = {"label": label, "heston": m.heston, "clamped_mass": L.clamped_mass}
    row.update({n: pde(m, L, note(n)) for n in NOTES})
    row["puts_bp"] = [
        _at_the_money_put(m, L, t) for t in (ATHENA.times()[0], ATHENA.times()[-1])
    ]
    return row


def _refits() -> List:
    """Heston fitted to a part of the same surface."""
    m, out = market(), []
    for label, lo, hi in (
        ("fitted under one year", 0.05, 1.0),
        ("fitted past one year", 1.0, 9.0),
    ):
        F = lambda t: m.spot * math.exp((m.rate - m.dividend) * t)  # noqa: E731
        s = surface(m)
        K, T, V = [], [], []
        for x in m.slices:
            t = x[0]
            if not lo <= t <= hi or t > m.curve_times[-1] + co.sv.HORIZON_SLACK:
                continue
            sd = float(s.implied_vol(0.0, t)) * math.sqrt(t)
            for z in co.sv.Z_POINTS:
                k = z * sd
                if x[6] <= k <= x[7]:
                    K.append(F(t) * math.exp(k))
                    T.append(t)
                    V.append(float(s.implied_vol(k, t)))
        fit = qm.calibrate_heston(K, T, V, m.spot, m.rate, m.dividend)
        out.append((label, {k: float(fit[k]) for k in co.sv.HESTON_KEYS}))
    return out


DUPIRE_GRIDS = [
    ("as in production", {}),
    ("four times the dates and strikes, same range", {"finer": 4}),
    ("strikes down to 20 % of the spot", {"low": 0.20}),
    ("strikes up to 300 % of the spot", {"high": 3.0}),
    ("strikes from 60 % of the spot, as before issue #880", {"cut": 0.595}),
]


def with_dupire_grid(m: Market, finer=1, low=None, high=None, cut=0.0) -> Market:
    """The Dupire grid on other nodes, the challenger's formula on each."""

    def refine(x):
        cells = [
            np.linspace(a, b, finer, endpoint=False) for a, b in zip(x[:-1], x[1:])
        ]
        return np.concatenate([*cells, x[-1:]])

    K, T = refine(np.array(m.K_grid)), refine(np.array(m.T_grid))
    K, ratio = K[K >= cut * m.spot], K[1] / K[0]
    while low is not None and K[0] / ratio > low * m.spot:
        K = np.r_[K[0] / ratio, K]
    while high is not None and K[-1] * ratio < high * m.spot:
        K = np.r_[K, K[-1] * ratio]
    out = replace(m, K_grid=[float(k) for k in K], T_grid=[float(t) for t in T])
    return with_own_dupire(out)


def _low_strike(kind: str, t: float) -> ch.Note:
    """The 60 % vanillas inside the notes, as one-date notes."""

    def flows(i, s, y):
        paid = 1000.0 * (np.maximum(0.6 - y, 0.0) if kind == "put" else y >= 0.6)
        return paid, np.full(y.shape, -1)

    return ch.Note((t,), 1, (0.6,), flows)


def _low_strikes(m: Market, own=False) -> List[Dict]:
    """The local vol's error on them, no noise: in price, and in bp of vol."""
    rows = []
    for t in ATHENA.times():
        put, digital = (surface_price(k, 0.6, t) for k in ("put", "digital"))
        gap = lv_pde(m, _low_strike("put", t), own=own) - put["price"]
        rows.append(
            {
                "t": t,
                "put_bp": gap / put["vega"] * 1e4,
                "digital": lv_pde(m, _low_strike("digital", t), own=own)
                - digital["price"],
            }
        )
    return rows


def _dupire_grid_job(job):
    label, over = job
    m = with_dupire_grid(market(), **over)
    L = co.calibrate_leverage(m)
    row = {
        "label": label,
        "K_low": m.K_grid[0] / m.spot,
        "nodes": [len(m.K_grid), len(m.T_grid)],
    }
    for name in NOTES:
        row[name] = {"local_vol": lv_pde(m, note(name)), "slv": pde(m, L, note(name))}
    row["low_strikes"] = _low_strikes(m)
    return row


def section_dupire_grid() -> Dict:
    """What the finite grid of local vols costs, and which part of it."""
    m = market()
    rows = run_all(_dupire_grid_job, DUPIRE_GRIDS)
    exact = {name: lv_pde(m, note(name), own=True) for name in NOTES}
    return {
        "rows": rows,
        "no_grid": {**exact, "low_strikes": _low_strikes(m, own=True)},
    }


def section_dynamics() -> Dict:
    """Other dynamics, the leverage calibrated again each time: every row
    reprices the same vanillas."""
    jobs = [(f"{x:g}", {"mixing": x}) for x in (0.05, 0.25, 0.5, 0.75, 1.0, 1.25)]
    h = market().heston
    jobs += [
        ("correlation -0.6", {"rho": -0.6}),
        ("correlation -0.9", {"rho": -0.9}),
        ("mean reversion halved", {"kappa": h["kappa"] / 2}),
        ("mean reversion doubled", {"kappa": h["kappa"] * 2}),
    ] + _refits()
    rows = run_all(_dynamics_job, jobs)
    return {"mixing": rows[:6], "others": rows[6:]}


def _atm_vol(m: Market, t: float) -> float:
    c = curve(m)
    return float(surface(m).implied_vol(math.log(m.spot / float(c.forward(t))), t))


def section_rivals() -> Dict:
    m, out = market(), {}
    s = surface(m)
    # rough Bergomi, fitted as api/app/rough_vol.py fits it
    ttm, w = [], []
    for x in m.slices:
        ttm.append(x[0])
        w.append(float(_variance_swap(s, x[0])))
    targets = []
    for x in m.slices:
        t = x[0]
        if not rough_vol.MIN_TTM <= t <= rough_vol.MAX_TTM:
            continue
        sd = float(s.implied_vol(0.0, t)) * math.sqrt(t)
        targets += [
            (t, z * sd, float(s.implied_vol(z * sd, t)))
            for z in rough_vol.Z_POINTS
            if x[6] <= z * sd <= x[7]
        ]
    fit = qm.calibrate_rough_bergomi(
        targets,
        ttm,
        w,
        n_paths=rough_vol.N_PATHS,
        steps_per_year=rough_vol.STEPS_PER_YEAR,
    )
    rough = {k: float(fit[k]) for k in ("H", "eta", "rho")}
    out["rough_bergomi_fit"] = {**rough, "iv_rmse_pts": 100 * float(fit["iv_rmse"])}
    for name in NOTES:
        t = NOTES[name][0].times()[-1]
        vol = _atm_vol(m, t)
        out[name] = {
            "black_scholes_vol": vol,
            "black_scholes": ch.black_scholes(note(name), curve(m), vol),
            "rough_bergomi": mc(
                m,
                name,
                "rough_bergomi",
                script=co.plain_phoenix() if name == "phoenix" else None,
                paths=2**17,
                seeds=2,
                rough_bergomi=rough,
                xi_times=list(fit["xi_times"]),
                xi_values=list(fit["xi_values"]),
                steps=252,
            ),
        }
    return out


def _variance_swap(s: ch.SviSurface, t: float) -> float:
    """-2 E[ln(S_T / F)] from the whole smile (Carr & Madan, 1998)."""
    k = np.linspace(-3.0, 3.0, 6001)
    sd = s.implied_vol(k, t) * math.sqrt(t)
    d1 = -k / sd + sd / 2
    call = norm.cdf(d1) - np.exp(k) * norm.cdf(d1 - sd)
    put = call - 1 + np.exp(k)
    otm = np.where(k < 0, put, call)
    return float(2 * np.trapezoid(otm * np.exp(-k), k))


def section_stochastic_rates() -> Dict:
    """What the deterministic curve leaves out: Heston with and without
    Hull-White rates, the same Heston, on the same carry."""
    m, out = market(), {}
    c = curve(m)
    t = [0.25, 0.5, 1.0, 2.0, 3.0, 4.0]
    dfs = [float(c.discount(x)) for x in t]
    carry = [float(c.forward(x)) / m.spot * d for x, d in zip(t, dfs)]
    base = dict(
        heston=m.heston,
        curve_times=t,
        curve_dfs=dfs,
        carry_times=t,
        carry_dfs=carry,
        forward_times=[],
        forwards=[],
        forward_dfs=[],
    )
    flat = replace(m, dividend=0.0)
    for name in NOTES:
        rows = []
        for sigma, rho in ((1e-6, 0.0), (0.01, 0.0), (0.01, 0.3), (0.01, -0.3)):
            r = mc(
                flat,
                name,
                "heston_hull_white",
                script=co.plain_phoenix() if name == "phoenix" else None,
                seeds=2,
                paths=2**18,
                steps=128,
                hull_white=dict(mean_reversion=0.03, sigma=sigma, rho=rho),
                **base,
            )
            rows.append({"sigma": sigma, "rho": rho, **r})
        for r in rows:
            r["move"] = r["price"] - rows[0]["price"]
        out[name] = rows
    return out


def section_forward_smile() -> Dict:
    """The one-year smile one year ahead: what separates the models."""
    m, L, c = market(), production_leverage(), curve(market())
    t1, t2 = ATHENA.times()[:2]
    d1, d2 = ATHENA.dates[:2]
    fwd = float(c.forward(t2) / c.forward(t1))
    df = float(c.discount(t2))
    rows = []
    for y in (0.8, 0.9, 1.0, 1.1, 1.2):
        K = y * fwd
        w = 1 if y >= 1 else -1
        body = f"spot() / s1 - {K!r}" if w == 1 else f"{K!r} - spot() / s1"
        script = f"{d1.isoformat()}\n    s1 = spot()\n{d2.isoformat()}\n    pays max({body}, 0)\n"
        row = {
            "moneyness": y,
            "today": float(surface(m).implied_vol(math.log(y), t2 - t1)),
        }
        for model in ("local_vol", "slv"):
            r = co.price(m, script, model, L, paths=2**18)
            row[model] = _implied(r["npv"] / df, fwd, K, t2 - t1, w)
        rows.append(row)
    return {"rows": rows}


def _implied(price, F, K, t, w) -> float:
    from scipy.optimize import brentq

    def f(v):
        sd = v * math.sqrt(t)
        d1 = math.log(F / K) / sd + sd / 2
        return w * (F * norm.cdf(w * d1) - K * norm.cdf(w * (d1 - sd))) - price

    return float(brentq(f, 1e-3, 3.0))


def _spot_job(job):
    name, factor, sticky = job
    m = with_spot(market(), factor, sticky)
    L = co.calibrate_leverage(m)
    # the levels stay struck on yesterday's spot
    y = 1 / factor
    terms = dict(autocall=y, protection=0.6 * y)
    if name == "phoenix":
        terms["coupon_barrier"] = 0.7 * y
    n = note(name, **terms)
    base = n.flows

    # below the protection the holder gets S / S0, S0 the strike's own spot
    def flows(i, s, perf):
        paid, nxt = base(i, s, perf)
        last = i == len(n.dates) - 1
        loss = last & (perf < 0.6 * y)
        return np.where(loss, paid * factor, paid), nxt

    return pde(m, L, replace(n, flows=flows))


def _vega_job(job):
    name, factor = job
    m = with_vols_scaled(market(), factor)
    return pde(m, co.calibrate_leverage(m), note(name))


def site_greeks(name: str, paths: int, seed: int) -> Dict:
    """The adjoint run the site takes its greeks from: Euler variance, the
    comparisons smoothed at the template's width (pricing_service)."""
    m, L = market(), production_leverage()
    eps = pt.get(NOTES[name][0].template).eps
    width = pt.width(eps, m.spot)
    script = NOTES[name][0].script()
    if name == "phoenix":
        script = pt.smoothed_last_step(script, width)
    r = co.price(
        m,
        script,
        "slv",
        L,
        paths=paths,
        seed=seed,
        greeks_method="aad",
        variance_scheme="euler",
        fuzzy=True,
        default_eps=width,
        knock_outs_as_thresholds=name == "phoenix",
    )
    risks = {x["label"]: (x["value"], x["std_error"]) for x in r["risks"][:8]}
    return {
        "npv": r["npv"],
        "delta": r["greeks"]["delta"],
        "delta_se": r["greeks"]["delta_std_error"],
        "vega": r["greeks"]["vega"],
        "risks": risks,
    }


def _site_greeks_job(job):
    return site_greeks(*job)


def section_greeks() -> Dict:
    m, L, out = market(), production_leverage(), {}
    bump, spots = 0.01, [
        (n, 1 + s * 0.01, k)
        for n in NOTES
        for k in ("local_vol", "moneyness")
        for s in (1, -1)
    ]
    moved = dict(zip(spots, run_all(_spot_job, spots)))
    vegas_jobs = [(n, f) for n in NOTES for f in (0.98, 1.02)]
    vegas = dict(zip(vegas_jobs, run_all(_vega_job, vegas_jobs)))
    for name in NOTES:
        x, u = pde(m, L, note(name), (800, 100, 200), profile=True)
        at = lambda f: float(np.interp(math.log(f), x, u))  # noqa: E731
        t = NOTES[name][0].times()[-1]
        points = 100 * _atm_vol(m, t)
        site = run_all(_site_greeks_job, [(name, 2**15, s) for s in range(1, 13)])
        deltas = np.array([s["delta"] for s in site])
        out[name] = {
            # per +1 % of spot
            "held": (at(1 + bump) - at(1 - bump)) / 2,
            "gamma_held": at(1 + bump) - 2 * at(1.0) + at(1 - bump),
            **{
                k: (moved[(name, 1 + bump, k)] - moved[(name, 1 - bump, k)]) / 2
                for k in ("local_vol", "moneyness")
            },
            # per vol point of the note's own at-the-money vol
            "vega": (vegas[(name, 1.02)] - vegas[(name, 0.98)]) / (0.04 * points),
            "atm_vol": points,
            "site": {
                "paths": 2**15,
                "seeds": len(site),
                "mean": float(deltas.mean()) * 0.01 * m.spot,
                "se_of_mean": float(deltas.std(ddof=1) / math.sqrt(len(site)))
                * 0.01
                * m.spot,
                "sd_one_run": float(deltas.std(ddof=1)) * 0.01 * m.spot,
                "se_reported": float(np.mean([s["delta_se"] for s in site]))
                * 0.01
                * m.spot,
                "vega": site[0]["vega"],
            },
        }
    return out


STRESSES = [
    ("every implied vol x 1.5", {"vols": 1.5}),
    ("every implied vol x 0.6", {"vols": 0.6}),
    ("vol of vol 3 (Feller ratio 0.05)", {"xi": 3.0}),
    ("correlation -0.95", {"rho": -0.95}),
    ("spot down 30 %, local vol held", {"spot": 0.7}),
    ("spot up 20 %, local vol held", {"spot": 1.2}),
    ("first date in one week", {"near": 7}),
    ("first date tomorrow", {"near": 1}),
]


def _stress_case(name, over):
    m, terms = market(), NOTES[name][0]
    if "vols" in over:
        m = with_vols_scaled(m, over["vols"])
    if "xi" in over or "rho" in over:
        m = m.with_heston(**over)
    if "spot" in over:
        m = with_spot(m, over["spot"], "local_vol")
    if "near" in over:
        shift = timedelta(days=(terms.dates[0] - co.VALUATION).days - over["near"])
        terms = replace(terms, dates=tuple(d - shift for d in terms.dates))
    return m, terms


def _stress_pde(job):
    name, over = job
    m, terms = _stress_case(name, over)
    L, n = co.calibrate_leverage(m), NOTES[name][1](terms.times())
    return [pde(m, L, n, g) for g in (GRID, (800, 120, 300))], L.clamped_mass, served(L)


def section_stress() -> Dict:
    jobs = [(name, label, over) for name in NOTES for label, over in STRESSES]
    pdes, rows = run_all(_stress_pde, [(n, o) for n, _, o in jobs]), []
    for (name, label, over), (p, clamped, priced) in zip(jobs, pdes):
        m, terms = _stress_case(name, over)
        L = co.calibrate_leverage(m)
        runs = [
            co.price(m, terms.script(), "slv", L, paths=2**18, seed=s) for s in (1, 2)
        ]
        price = float(np.mean([r["npv"] for r in runs]))
        se = math.sqrt(sum(r["mc_std_error"] ** 2 for r in runs)) / 2
        rows.append(
            {
                "note": name,
                "label": label,
                "pde": p[1],
                "pde_grid_move": p[1] - p[0],
                "price": price,
                "se": se,
                "gap": price - p[1],
                "clamped_mass": clamped,
                "served": priced,
            }
        )
    return {"rows": rows}


def _limit_job(xi):
    m = market()
    m = m if xi is None else m.with_heston(xi=xi)
    L, h = co.calibrate_leverage(m), m.heston
    return {
        "xi": h["xi"],
        "feller": 2 * h["kappa"] * h["theta"] / h["xi"] ** 2,
        "clamped_mass": L.clamped_mass,
        "served": served(L),
        "put_bp": _at_the_money_put(m, L, ATHENA.times()[-1]),
        "pde": pde(m, L, note("athena")),
    }


def section_limit() -> Dict:
    """How random the vol may be before the leverage no longer gives the
    vanillas back: the three-year at-the-money put, by the challenger's PDE,
    and the Athena by both methods."""
    rows = run_all(_limit_job, (None, 1.8, 2.0, 2.2, 2.4, 2.6, 3.0))
    for r in rows:
        m = market().with_heston(xi=r["xi"])
        x = mc(m, "athena", "slv", co.calibrate_leverage(m), paths=2**17)
        r.update(price=x["price"], se=x["se"])
    # which of the two methods is off at the far end: each one refined
    m = market().with_heston(xi=3.0)
    L = co.calibrate_leverage(m)
    steps = [
        {"steps": n, **mc(m, "athena", "slv", L, paths=2**17, steps=n)}
        for n in (504, 1008, 2016)
    ]
    grids = [pde(m, L, note("athena"), g) for g in (GRID, (800, 120, 400))]
    return {"rows": rows, "steps": steps, "grids": grids}


def _moved_spot_job(factor):
    m = with_spot(market(), factor, "local_vol")
    L, rows = co.calibrate_leverage(m), []
    for t in ATHENA.times():

        def flows(i, s, y):
            return 1000.0 * np.maximum(1.0 - y, 0.0), np.full(y.shape, -1)

        n = ch.Note((t,), 1, (1.0,), flows)
        F, df = float(curve(m).forward(t)) / m.spot, float(curve(m).discount(t))

        def black(vol):
            sd = vol * math.sqrt(t)
            d1 = math.log(F) / sd + sd / 2
            return 1000.0 * df * (norm.cdf(sd - d1) - F * norm.cdf(-d1))

        vol = [
            brentq(lambda v: black(v) - p, 0.01, 2.0)
            for p in (pde(m, L, n), lv_pde(m, n))
        ]
        rows.append({"t": t, "vol": vol[1], "bp": 1e4 * (vol[0] - vol[1])})
    return {
        "factor": factor,
        "clamped_mass": L.clamped_mass,
        "served": served(L),
        "puts": rows,
    }


def section_moved_spot() -> Dict:
    """After a move of the spot with the local vol held, does the leverage
    still give the at-the-money puts of local vol back? Both by the
    challenger's PDE."""
    return {"rows": run_all(_moved_spot_job, (0.7, 1.0, 1.2))}


def saved(name: str) -> Dict:
    return json.loads((OUT / f"{name}.json").read_text())


def section_reserve() -> Dict:
    """The model risk AVA (Regulation (EU) 2016/101, Article 11), from the
    sections above: the 90 % adverse point of the models that reprice the
    same quoted vanillas, equal weights, for a holder and for an issuer. The
    Annex counts half of it in a portfolio's total (Method 1, alpha = 50 %)."""
    dyn = saved("dynamics")
    rows = [r for r in dyn["mixing"] if r["label"] != "1"] + dyn["others"]
    fair = next(r for r in dyn["mixing"] if r["label"] == "1")
    base = saved("dupire_grid")["rows"][0]
    out: Dict = {"alternatives": len(rows)}
    for name in NOTES:
        x = np.sort([r[name] for r in rows])
        # the least value of the set that 90 % of it is better than or at
        n = math.ceil(0.9 * len(x))
        holder, issuer = float(x[len(x) - n]), float(x[n - 1])
        out[name] = {
            "fair": fair[name],
            "low": float(x[0]),
            "high": float(x[-1]),
            # the vanillas' other extreme, both by PDE on the same grid
            "to_local_vol": base[name]["slv"] - base[name]["local_vol"],
            "holder_point": holder,
            "issuer_point": issuer,
            "holder_reserve": max(fair[name] - holder, 0.0),
            "issuer_reserve": max(issuer - fair[name], 0.0),
        }
    return out


def _jumps_job(job) -> Dict:
    """One fit of validation/jumps.py on the notes, and on the put struck at
    60 % that the Phoenix holds at its last date, which the market prices."""
    params, name = job
    m = market()
    end = PHOENIX.dates[-1].isoformat()
    scripts = {
        "athena": ATHENA.script(),
        # a step with jumps is not conditioned on a level: plain comparisons
        "phoenix": co.plain_phoenix(),
        "put": f"{end}\n    pays 1000 * max(0.6 - spot() / {m.spot!r}, 0)\n",
    }
    return jumps.pooled(
        lambda engine, seed: co.price(
            m, scripts[name], paths=2**16, seed=seed, **engine
        )["npv"],
        params,
    )


def section_jumps() -> Dict:
    """Jumps in the spot (Bates) against none (Heston), neither with a
    leverage, both fitted to the same surface."""
    rows = jumps.fits(MARKET)
    names = (*NOTES, "put")
    found = iter(run_all(_jumps_job, [(r["params"], n) for r in rows for n in names]))
    rows = [{**r, **{n: next(found) for n in names}} for r in rows]
    return {
        "rows": rows,
        "summary": jumps.summary(rows, names),
        "market_put": surface_price("put", 0.6, PHOENIX.times()[-1])["price"],
    }


def pinned_price(name: str) -> float:
    """One short run at production's settings, the same numbers every time:
    api/tests/test_validation_files.py compares it with the recorded one."""
    m, L = market(), production_leverage()
    return co.price(m, NOTES[name][0].script(), "slv", L, paths=2**14)["npv"]


def section_pinned() -> Dict:
    return {name: pinned_price(name) for name in NOTES}


SECTIONS = {
    k[len("section_") :]: v
    for k, v in list(globals().items())
    if k.startswith("section_")
}


def write(name: str, result: Dict, seconds: float = 0.0) -> None:
    # the last commit that changed the library
    git = ["git", "log", "-1", "--abbrev=10", "--format=%h", "--"]
    paths = ["src", "include", "bindings", "api/app/stochastic_vol.py"]
    head = subprocess.run([*git, *paths], cwd=co.ROOT, capture_output=True, text=True)
    result["run"] = {"commit": head.stdout.strip(), "seconds": round(seconds)}
    OUT.mkdir(exist_ok=True)
    (OUT / f"{name}.json").write_text(json.dumps(result, indent=1) + "\n")


def main(names: List[str]) -> None:
    for name in names or list(SECTIONS):
        result, seconds = _time(SECTIONS[name])
        write(name, result, seconds)
        print(f"{name}: {seconds:.0f} s", flush=True)


if __name__ == "__main__":
    main(sys.argv[1:])
