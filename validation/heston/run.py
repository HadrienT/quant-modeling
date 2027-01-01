"""Every number of docs/validation/heston.md.

    PYTHONPATH=. OPENBLAS_NUM_THREADS=1 python -m validation.heston.run           # all, about ten minutes on 4 cores
    PYTHONPATH=. OPENBLAS_NUM_THREADS=1 python -m validation.heston.run greeks    # one section

One JSON file per section in results/; `python -m validation.render` writes
them into the document. Prices are per 1,000 of the spot (of the notional for
the cliquet).
"""

from __future__ import annotations

import json
import math
import subprocess
import sys
import time
from concurrent.futures import ProcessPoolExecutor
from functools import lru_cache
from pathlib import Path
from typing import Dict, List, Sequence

import numpy as np
import quantmodeling as qm

from api.app import pricing_service as ps
from api.app import rough_vol
from api.app import stochastic_vol as sv

from .. import common as co
from .. import jumps
from ..autocall_slv import run as slv
from ..common import Market
from . import challenger as ch
from . import site

OUT = Path(__file__).resolve().parent / "results"
#: The market the document cites.
MARKET = co.ROOT / "benchmarks/data/slv_spy_2026-12-04.txt"
CORES = 4
PRODUCTS = tuple(site.PRODUCTS)
CAP, BARRIER = 0.03, 0.7
SITE_PATHS = 50_000
STEPS = ps.HESTON_STEPS_PER_YEAR
#: Fang & Oosterlee, "A novel pricing method for European options based on
#: Fourier-cosine series expansions", SIAM J. Sci. Comput. 31(2), 2008, §5.2:
#: S = K = 100, no rates, one and ten years.
PUBLISHED = dict(v0=0.0175, kappa=1.5768, theta=0.0398, xi=0.5751, rho=-0.5711)
PUBLISHED_CALLS = {1.0: 5.785155435, 10.0: 22.318945791474590}


@lru_cache(None)
def market() -> Market:
    """The frozen market, under the parameters the site fits to it."""
    m = co.read_market(MARKET)
    return m.with_heston(**site.heston(m))


def curve(m: Market) -> ch.Curve:
    return slv.curve(m)


def run_all(f, jobs: Sequence) -> List:
    with ProcessPoolExecutor(CORES) as pool:
        return list(pool.map(f, jobs))


def saved(name: str) -> Dict:
    return json.loads((OUT / f"{name}.json").read_text())


# --------------------------------------------------------------------------
# The three exotics, by each side


def own(name: str, m: Market, h=None, struck=1.0, grid=(500, 80, 3)) -> float:
    """The challenger's price. `struck`: the spot the levels were struck on,
    over today's."""
    h, c, t = h or m.heston, curve(m), site.times(name)
    if name == "put":
        return 1000 * ch.down_and_in_put(c, h, struck, BARRIER * struck, t, *grid)
    if name == "forward":
        return 1000 / m.spot * ch.forward_start(c, h, 1.0, t[0], t[-1])
    return 1000 * ch.cliquet(c, h, t, CAP, struck)


def _own_job(job) -> float:
    return own(*job)


def closed_form(m: Market, kind: str, K: float, T: float, h=None, flat=False) -> Dict:
    on = {} if flat else m.curve()
    return qm.heston_closed_form_on_curve(
        kind, m.spot, m.rate, m.dividend, h or m.heston, K, T, 1.0, **on
    )


def mc(name: str, m: Market, paths: int, seed: int, steps=STEPS, model="heston", **kw):
    """The library's simulation of the site's script, with the site's step;
    (price, standard error). The put as the site prices it under Heston: the
    closed form less the knock-out."""
    script, parts = site.scripts(name)
    unit = 1.0 if name == "cliquet" else 1000 / m.spot
    total, var = 0.0, 0.0
    lines = [(1, script)]
    if parts and model == "heston":
        total = closed_form(m, "put", m.spot, site.times(name)[-1])["price"]
        lines = [parts[1]]
        assert lines[0][0] == -1
    for sign, text in lines:
        text = "\n".join(x for x in text.splitlines() if not x.startswith("#"))
        r = co.price(m, text, model, paths=paths, seed=seed, steps=steps, **kw)
        total += sign * r["npv"]
        var += r["mc_std_error"] ** 2
    return unit * total, unit * math.sqrt(var)


def _mc_job(job):
    args, kw = job
    return mc(*args, **kw)


def pooled(jobs: Sequence) -> Dict:
    x = np.array(run_all(_mc_job, jobs))
    return {
        "price": float(x[:, 0].mean()),
        "se": float(x[:, 0].std(ddof=1) / math.sqrt(len(x))),
    }


# --------------------------------------------------------------------------
# The market and the fit


def _targets(m: Market):
    """(expiry, strike over the flat forward, vol) of the site's quotes."""
    K, T, V = map(np.array, sv.heston_targets(site.stored(m)))
    return T, K / (m.spot * np.exp((m.rate - m.dividend) * T)), V


def _by_expiry(T, k, keep=None):
    keep = np.ones(len(T), bool) if keep is None else keep
    return {t: k[keep & (T == t)] for t in np.unique(T[keep])}


def section_inputs() -> Dict:
    m = market()
    h, (T, k, V) = m.heston, _targets(m)
    errors = ch.model_vols(_by_expiry(T, k), h) - V
    rows = []
    for t in np.unique(T):
        e = 100 * errors[T == t]
        rows.append(
            {
                "t": float(t),
                "rmse": float(np.sqrt((e**2).mean())),
                "worst": float(e[np.abs(e).argmax()]),
                "at_strike": float(k[T == t][np.abs(e).argmax()]),
            }
        )
    e = 100 * errors
    frozen = co.read_market(MARKET).heston
    return {
        "spot": m.spot,
        "heston": h,
        "feller": 2 * h["kappa"] * h["theta"] / h["xi"] ** 2,
        "frozen": frozen,
        "quotes": len(T),
        "expiries": len(rows),
        "first": float(T.min()),
        "last": float(T.max()),
        "k_low": float(k.min()),
        "k_high": float(k.max()),
        "fit_rmse": float(np.sqrt((e**2).mean())),
        "fit_worst": float(np.abs(e).max()),
        "by_expiry": rows,
        "steps_per_year": STEPS,
        "prices": {name: own(name, m) for name in PRODUCTS},
    }


def section_calibration() -> Dict:
    m = market()
    T, k, V = _targets(m)
    F = m.spot * np.exp((m.rate - m.dividend) * T)
    by = _by_expiry(T, k)

    def library(vols):
        r = qm.calibrate_heston(k * F, T, vols, m.spot, m.rate, m.dividend)
        return {p: float(r[p]) for p in ch.KEYS}

    def rmse(h):
        return 100 * float(np.sqrt(np.mean((ch.model_vols(by, h) - V) ** 2)))

    starts = [(0.04, 2.0, 0.05, 1.0, -0.7), (0.03, 6.0, 0.06, 2.0, -0.7)]
    mine, _ = ch.calibrate(by, V, starts)
    # vols made with known parameters
    back = []
    for h in (
        dict(v0=0.02, kappa=2.0, theta=0.04, xi=0.6, rho=-0.6),
        dict(v0=0.09, kappa=5.0, theta=0.05, xi=1.5, rho=-0.8),
        dict(v0=0.04, kappa=0.8, theta=0.09, xi=0.9, rho=-0.3),
    ):
        got = library(ch.model_vols(by, h))
        back.append(max(abs(got[p] / h[p] - 1) for p in ch.KEYS))
    # what a noise of 0.2 vol point on every quote does
    rng, noisy = np.random.default_rng(3), []
    for _ in range(12):
        h = library(V + 0.002 * rng.standard_normal(len(V)))
        noisy.append(h)
    prices = {
        name: run_all(_own_job, [(name, m, h, 1.0, (300, 50, 2)) for h in noisy])
        for name in PRODUCTS
    }
    return {
        "library_rmse": rmse(m.heston),
        "own": mine,
        "own_rmse": rmse(mine),
        "recovered_worst": max(back),
        "noise_sd": {p: float(np.std([h[p] for h in noisy], ddof=1)) for p in ch.KEYS},
        "noise_price_sd": {n: float(np.std(x, ddof=1)) for n, x in prices.items()},
        "own_prices": {n: own(n, m, mine) for n in PRODUCTS},
    }


def section_vanillas() -> Dict:
    """Europeans of the model against the surface, in price: what the misfit
    is worth on the plain options."""
    m, rows = market(), []
    c, s = curve(m), slv.surface(m)
    for t in (0.25, 0.5, 1.0, 2.0):
        for K in (0.7, 0.8, 0.9, 1.0, 1.1, 1.2):
            F, df = float(c.forward(t)), float(c.discount(t))
            k = K * m.spot / F
            vol = float(s.implied_vol(math.log(k), t))
            quoted = float(ch.black(np.array(k), np.array(vol * math.sqrt(t))))
            model = float(ch.calls_of_ratio([k], t, m.heston)[0])
            got = float(ch.implied_vol(np.array([model]), np.array([k]), t)[0])
            rows.append(
                {
                    "t": t,
                    "strike": K,
                    "vol": vol,
                    "vol_error": 100 * (got - vol),
                    "price_error": 1000 * df * F / m.spot * (model - quoted),
                }
            )
    return {
        "rows": rows,
        "worst": max(abs(r["price_error"]) for r in rows),
        "worst_vol": max(abs(r["vol_error"]) for r in rows),
    }


# --------------------------------------------------------------------------
# The closed form


def section_formula() -> Dict:
    """The challenger first: its exponents against the differential equations,
    its prices against published ones. Then the library against it."""
    m = market()
    gaps = []
    for u in (0.5 - 0.5j, 3 - 0.5j, 40 - 0.5j, 200 + 0j):
        for t in (0.1, 1.0, 5.0):
            a, b = ch.exponents(np.array([u]), t, m.heston), ch.riccati(u, t, m.heston)
            gaps.append(max(abs(a[0][0] - b[0]), abs(a[1][0] - b[1])))
    flat = ch.Curve.flat(100.0, 0.0, 0.0)
    published = {}
    for t, x in PUBLISHED_CALLS.items():
        lib = qm.heston_closed_form_on_curve(
            "call", 100.0, 0.0, 0.0, PUBLISHED, 100.0, t
        )
        mine = float(ch.european(flat, PUBLISHED, 100.0, t, True)[0])
        published[f"{t:g}"] = {
            "published": x,
            "own_gap": abs(mine - x),
            "library_gap": abs(lib["price"] - x),
            "library_against_own": abs(lib["price"] - mine),
        }
    rows = []
    for t in (7 / 365, 1 / 12, 0.25, 1.0, 2.0, 4.0):
        for K in (0.6, 0.8, 0.9, 1.0, 1.1, 1.2, 1.4):
            for kind in ("call", "put"):
                lib = closed_form(m, kind, K * m.spot, t)["price"]
                x = ch.european(curve(m), m.heston, K * m.spot, t, kind == "call")[0]
                rows.append(1000 / m.spot * abs(lib - x))
    return {
        "riccati_gap": float(max(gaps)),
        "published": published,
        "spy_gap": float(max(rows)),
        "spy_options": len(rows),
    }


def _random_set(seed: int, wide: bool) -> Dict:
    r = np.random.default_rng([seed, int(wide)])

    def log(lo, hi):
        return float(np.exp(r.uniform(np.log(lo), np.log(hi))))

    h = dict(
        v0=log(1e-4, 1.0) if wide else log(0.005, 0.2),
        kappa=log(0.05, 15.0) if wide else log(0.3, 8.0),
        theta=log(1e-3, 1.0) if wide else log(0.01, 0.2),
        xi=log(0.05, 4.0) if wide else log(0.2, 2.5),
        rho=float(r.uniform(-0.99, 0.5)),
    )
    return {"heston": h, "T": log(0.02, 30.0) if wide else log(0.05, 5.0)}


def _random_job(job) -> Dict:
    s = _random_set(*job)
    h, T = s["heston"], s["T"]
    k1, th = h["kappa"], h["theta"]
    mean = th + (h["v0"] - th) * (1 - math.exp(-k1 * T)) / (k1 * T)
    sd = math.sqrt(mean * T)
    k = np.exp(np.array([-3, -2, -1, 0, 1, 2]) * sd * np.array([1, 1, 1, 1, 0.7, 0.7]))
    vega = math.sqrt(T / (2 * math.pi))
    mine = ch.calls_of_ratio(k, T, h)
    try:
        lib = np.array(
            [
                qm.heston_closed_form_on_curve("call", 1.0, 0.0, 0.0, h, x, T)["price"]
                for x in k
            ]
        )
    except Exception as e:
        return {**s, "refused": str(e)[:120]}
    return {**s, "error_bp": float(np.abs(lib - mine).max() / vega * 1e4)}


def section_random() -> Dict:
    """Random parameters: a range fits to equity surfaces fall in, then the
    whole box the calibration may search. The error is in bp of vol at the
    money, the worst of six strikes."""
    out = {}
    for label, wide, n in (("market", False, 2000), ("box", True, 2000)):
        with ProcessPoolExecutor(CORES) as pool:
            r = list(pool.map(_random_job, [(i, wide) for i in range(n)], chunksize=50))
        priced = [x for x in r if "error_bp" in x]
        e = np.array([x["error_bp"] for x in priced])
        worst = priced[int(e.argmax())]
        out[label] = {
            "sets": n,
            "refused": n - len(priced),
            "over_1bp": int((e > 1).sum()),
            "worst": worst,
            "median": float(np.median(e)),
        }
    return out


# --------------------------------------------------------------------------
# The simulation


def section_exotics() -> Dict:
    """The site's step, many paths, against the exact prices; then one run of
    the site, from the product's name to its answer."""
    m, out = market(), {}
    for name in PRODUCTS:
        exact = own(name, m)
        r = pooled([((name, m, 2**17, s), {}) for s in range(1, 13)])
        s = site.price(m, name)
        unit = 1.0 if name == "cliquet" else 1000 / m.spot
        runs = np.array(
            run_all(_mc_job, [((name, m, 2**15, 100 + s), {}) for s in range(16)])
        )
        scale = math.sqrt(2**15 / SITE_PATHS)
        out[name] = {
            "exact": exact,
            **r,
            "gap": r["price"] - exact,
            "site": unit * s.npv,
            "site_se": unit * s.mc_std_error,
            "sd_one_run": float(runs[:, 0].std(ddof=1)) * scale,
            "se_reported": float(runs[:, 1].mean()) * scale,
        }
    out["put_grid_move"] = abs(own("put", m) - own("put", m, grid=(1000, 120, 4)))
    t = site.times("put")
    x, se = ch.simulate(curve(m), m.heston, 1.0, BARRIER, t, n=1_000_000)
    out["put_simulated"] = {"price": 1000 * x, "se": 1000 * se}
    return out


def section_steps() -> Dict:
    """The simulation's own time step. The put is left out: its 246 closes
    set a step of a day at least."""
    m, rows = market(), []
    for steps in (4, 8, 16, 32, 64, 252):
        row: Dict = {"steps": steps}
        for name in ("forward", "cliquet"):
            jobs = [((name, m, 2**17, s, steps), {}) for s in range(1, 9)]
            r = pooled(jobs)
            row[name] = {**r, "gap": r["price"] - own(name, m)}
        rows.append(row)
    return {"rows": rows}


# --------------------------------------------------------------------------
# Greeks


def section_greeks() -> Dict:
    """One run of the site's greeks against bumps of the exact prices. The
    levels already struck stay where they are."""
    m, out = market(), {}
    e, h = 0.002, m.heston
    bumps = {"v0": 0.02, "kappa": 0.02, "theta": 0.02, "xi": 0.02, "rho": 0.01}
    jobs = [(n, m, None, x) for n in PRODUCTS for x in (1 / (1 + e), 1 / (1 - e))]
    for n in PRODUCTS:
        for p, r in bumps.items():
            d = r * abs(h[p])
            jobs += [(n, m, {**h, p: h[p] + d}, 1.0), (n, m, {**h, p: h[p] - d}, 1.0)]
    found = run_all(_own_job, jobs)
    at = dict(zip(((j[0], str(j[2]), j[3]) for j in jobs), found))
    for n in PRODUCTS:
        # the price in units of today's spot, levels struck at 1 / (1 + e)
        up, dn = at[(n, "None", 1 / (1 + e))], at[(n, "None", 1 / (1 - e))]
        if n == "cliquet":
            delta = (up - dn) / (2 * e)
        else:
            delta = (up * (1 + e) - dn * (1 - e)) / (2 * e)
            if n == "forward":  # not struck yet: the price is the spot's share
                delta = own(n, m)
        exact = {"delta": delta}
        for p, r in bumps.items():
            d = r * abs(h[p])
            pair = [at[(n, str({**h, p: h[p] + s * d}), 1.0)] for s in (1, -1)]
            exact[p] = (pair[0] - pair[1]) / (2 * d)
        unit = 1.0 if n == "cliquet" else 1000 / m.spot
        runs = []
        for seed in (1, 2, 3, 4):
            r = site.price(m, n, greeks_method="aad", seed=seed)
            risk = {x.label: x.value for x in r.risks}
            row = {p: unit * risk[p] for p in bumps}
            # for a spot up by 1, that is 100 %: per 1,000
            row["delta"] = unit * risk["spot"] * m.spot
            runs.append(row)
        mean = {p: float(np.mean([r[p] for r in runs])) for p in exact}
        sd = {p: float(np.std([r[p] for r in runs], ddof=1)) for p in exact}
        out[n] = {"exact": exact, "site": mean, "site_sd": sd}
        # the delta when the variance moves with the spot, as the model says
        out[n]["delta_with_variance"] = delta + h["rho"] * h["xi"] * exact["v0"]
    # every implied vol up by one part in fifty, the model fitted again
    base = slv._atm_vol(m, 1.0)
    both = []
    for f in (1.02, 0.98):
        x = _scaled(m, f)
        both.append([own(n, x) for n in PRODUCTS])
    for i, n in enumerate(PRODUCTS):
        out[n]["vega_refitted"] = (both[0][i] - both[1][i]) / (0.04 * 100 * base)
    return out


def _scaled(m: Market, f: float) -> Market:
    """Every implied vol times f, the site's fit made again."""
    from dataclasses import replace

    slices = tuple((x[0], x[1] * f * f, x[2] * f * f, *x[3:]) for x in m.slices)
    x = replace(m, slices=slices)
    return x.with_heston(**site.heston(x))


# --------------------------------------------------------------------------
# Rivals


def _refit_job(job) -> Dict:
    label, fixed, lo, hi = job
    m = market()
    T, k, V = _targets(m)
    keep = (T >= lo) & (T <= hi)
    starts = [tuple(m.heston.values()), (0.04, 2.0, 0.05, 1.0, -0.7)]
    h, rmse = ch.calibrate(_by_expiry(T, k, keep), V[keep], starts, fixed)
    full = ch.model_vols(_by_expiry(T, k), h) - V
    row = {"label": label, "heston": h, "rmse": 100 * rmse}
    row["rmse_all"] = 100 * float(np.sqrt(np.mean(full**2)))
    for name in PRODUCTS:
        row[name] = own(name, m, h)
    return row


def section_rivals() -> Dict:
    m = market()
    h = m.heston
    refits = [
        ("mean reversion halved", {"kappa": h["kappa"] / 2}, 0, 9),
        ("mean reversion doubled", {"kappa": h["kappa"] * 2}, 0, 9),
        ("vol of vol a third lower", {"xi": h["xi"] * 2 / 3}, 0, 9),
        ("vol of vol a third higher", {"xi": h["xi"] * 4 / 3}, 0, 9),
        ("correlation weaker by 0.1", {"rho": h["rho"] + 0.1}, 0, 9),
        ("correlation stronger by 0.1", {"rho": h["rho"] - 0.1}, 0, 9),
        ("fitted to expiries up to one year", {}, 0, 1.1),
        ("fitted to expiries from three months", {}, 0.24, 9),
    ]
    rows = run_all(_refit_job, refits)
    out: Dict = {"refits": rows, "base": {n: own(n, m) for n in PRODUCTS}}
    # models that give the vanillas back, or nearly
    leverage = co.calibrate_leverage(m)
    fit = _rough_fit(m)
    rough = dict(
        rough_bergomi={p: float(fit[p]) for p in ("H", "eta", "rho")},
        xi_times=list(fit["xi_times"]),
        xi_values=list(fit["xi_values"]),
    )
    models = {
        "local_vol": dict(model="local_vol", steps=252),
        "slv": dict(model="slv", steps=504, leverage=leverage),
        "rough_bergomi": dict(model="rough_bergomi", steps=252, **rough),
        "black_scholes": dict(
            model="black_scholes", steps=252, vol=slv._atm_vol(m, 1.0)
        ),
    }
    for name in PRODUCTS:
        for label, kw in models.items():
            jobs = [((name, m, 2**16, s), kw) for s in range(1, 9)]
            out.setdefault(label, {})[name] = pooled(jobs)
    out["rough_fit_error"] = 100 * float(fit["iv_rmse"])
    return out


def _rough_fit(m: Market) -> Dict:
    """Rough Bergomi fitted to the surface as the site does it."""
    s, ttm, w, targets = slv.surface(m), [], [], []
    for x in m.slices:
        t = x[0]
        ttm.append(t)
        w.append(float(slv._variance_swap(s, t)))
        if not rough_vol.MIN_TTM <= t <= rough_vol.MAX_TTM:
            continue
        sd = float(s.implied_vol(0.0, t)) * math.sqrt(t)
        for z in rough_vol.Z_POINTS:
            if x[6] <= z * sd <= x[7]:
                targets.append((t, z * sd, float(s.implied_vol(z * sd, t))))
    return qm.calibrate_rough_bergomi(
        targets,
        ttm,
        w,
        n_paths=rough_vol.N_PATHS,
        steps_per_year=rough_vol.STEPS_PER_YEAR,
    )


def _jumps_job(job) -> Dict:
    params, name = job
    m = market()
    lines = site.scripts(name)[0].splitlines()
    script = "\n".join(x for x in lines if not x.startswith("#"))
    unit = 1.0 if name == "cliquet" else 1000 / m.spot
    return jumps.pooled(
        lambda engine, seed: unit
        * co.price(m, script, paths=2**16, seed=seed, **engine)["npv"],
        params,
    )


def section_jumps() -> Dict:
    """Jumps in the spot (Bates) against none, both fitted to this surface."""
    rows = jumps.fits(MARKET)
    found = iter(
        run_all(_jumps_job, [(r["params"], n) for r in rows for n in PRODUCTS])
    )
    rows = [{**r, **{n: next(found) for n in PRODUCTS}} for r in rows]
    return {"rows": rows, "summary": jumps.summary(rows, PRODUCTS)}


# --------------------------------------------------------------------------
# Stress


STRESSES = (
    ("vol of vol doubled", dict(xi=2.0), 1),
    ("vol of vol halved", dict(xi=0.5), 1),
    ("correlation -0.95", dict(rho=-0.95), 0),
    ("correlation 0", dict(rho=0.0), 0),
    ("variances times 4 (vol doubled)", dict(v0=4.0, theta=4.0, xi=2.0), 1),
    ("variances divided by 4 (vol halved)", dict(v0=0.25, theta=0.25, xi=0.5), 1),
    ("mean reversion divided by 8", dict(kappa=0.125), 1),
    ("vol of vol doubled, mean reversion divided by 4", dict(xi=2.0, kappa=0.25), 1),
)


#: Between the site's fit and the vol of vol doubled.
VOLS_OF_VOL = (1.8, 2.0, 2.25, 2.5, 3.0, 4.0)


def section_cliquet_limit() -> Dict:
    """From which vol of vol the cliquet's simulation leaves its limit."""
    m = market()
    cases = [m.with_heston(xi=x) for x in VOLS_OF_VOL]
    exact = run_all(_own_job, [("cliquet", x) for x in cases])
    jobs = [(("cliquet", x, 2**16, s), {}) for x in cases for s in range(1, 5)]
    found = np.array(run_all(_mc_job, jobs)).reshape(len(cases), 4, 2)
    rows = []
    for x, e, four in zip(cases, exact, found):
        f = x.heston
        rows.append(
            {
                "xi": f["xi"],
                "feller": 2 * f["kappa"] * f["theta"] / f["xi"] ** 2,
                "exact": e,
                "gap": float(four[:, 0].mean()) - e,
                "se": float(np.sqrt((four[:, 1] ** 2).sum()) / 4),
            }
        )
    return {"rows": rows}


def section_stress() -> Dict:
    """Parameters pushed one way at a time: the site's step and four times as
    many paths, against the exact prices."""
    m, rows, jobs, sims = market(), [], [], []
    for label, change, factor in STRESSES:
        h = {p: (m.heston[p] * x if factor else x) for p, x in change.items()}
        x = m.with_heston(**h)
        f = x.heston
        rows.append(
            {"case": label, "feller": 2 * f["kappa"] * f["theta"] / f["xi"] ** 2}
        )
        jobs += [(n, x) for n in PRODUCTS]
        sims += [((n, x, 2**16, s), {}) for n in PRODUCTS for s in range(1, 5)]
    exact = iter(run_all(_own_job, jobs))
    found = iter(run_all(_mc_job, sims))
    for r in rows:
        for n in PRODUCTS:
            e, four = next(exact), np.array([next(found) for _ in range(4)])
            se = float(np.sqrt((four[:, 1] ** 2).sum()) / 4)
            price = float(four[:, 0].mean())
            r[n] = {"exact": e, "price": price, "se": se, "gap": price - e}
    return {"rows": rows}


# --------------------------------------------------------------------------
# Reserve and the recorded prices


def section_reserve() -> Dict:
    """The model risk AVA (Regulation (EU) 2016/101, Article 11): the 90 %
    adverse point of the refits and of the models that give the vanillas back
    or nearly, equal weights, for a holder and for a seller."""
    d = saved("rivals")
    out: Dict = {}
    for name in PRODUCTS:
        x = [r[name] for r in d["refits"]]
        x += [d[k][name]["price"] for k in ("local_vol", "slv", "rough_bergomi")]
        x, fair, n = np.sort(x), d["base"][name], math.ceil(0.9 * len(x))
        out["alternatives"] = len(x)
        out[name] = {
            "fair": fair,
            "low": float(x[0]),
            "high": float(x[-1]),
            "holder_reserve": max(fair - float(x[len(x) - n]), 0.0),
            "seller_reserve": max(float(x[n - 1]) - fair, 0.0),
        }
    return out


def pinned_price(name: str) -> float:
    """A short run at the site's settings, the same numbers every time."""
    m = co.read_market(MARKET)
    if name == "call":
        return 1000 / m.spot * closed_form(m, "call", m.spot, 1.0)["price"]
    return mc(name, m, 2**14, 1)[0]


def pinned_fit() -> Dict:
    """The parameters the site fits to the frozen market."""
    return {k: float(v) for k, v in site.heston(co.read_market(MARKET)).items()}


def section_pinned() -> Dict:
    prices = {name: pinned_price(name) for name in ("call", *PRODUCTS)}
    return {**prices, "fit": pinned_fit()}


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
        start = time.time()
        result = SECTIONS[name]()
        write(name, result, time.time() - start)
        print(f"{name}: {time.time() - start:.0f} s", flush=True)


if __name__ == "__main__":
    main(sys.argv[1:])
