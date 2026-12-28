"""Every number of docs/validation/cva.md.

    PYTHONPATH=. OPENBLAS_NUM_THREADS=1 python -m validation.cva.run            # all, about 40 minutes on 4 cores
    PYTHONPATH=. OPENBLAS_NUM_THREADS=1 python -m validation.cva.run rivals     # one section

One JSON file per section in results/; `python -m validation.render` writes
them into the document. Amounts are in dollars, for trades of 10 million.
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import time
from dataclasses import replace
from functools import lru_cache
from pathlib import Path
from types import SimpleNamespace
from typing import Dict, List, Optional, Sequence

import numpy as np
import quantmodeling as qm

from . import challenger as ch

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
OUT = HERE / "results"
N = 1e7
LGD = 0.6
LAG = 10 / 250
CSA = dict(
    threshold_counterparty=0.0,
    threshold_bank=0.0,
    minimum_transfer_amount=0.0,
    margin_period_of_risk=LAG,
    cashflows="paid",
)
SEEDS = range(1, 9)
FIGURES = ("cva", "dva", "unilateral")
THREADS = int(os.environ.get("QM_THREADS", "4"))


# --------------------------------------------------------------------------
# The frozen market, read by both sides


@lru_cache(None)
def frozen() -> Dict:
    return json.loads((HERE / "market.json").read_text())


def swap_quotes():
    return [(t, r) for t, r, _ in frozen()["swap_rates"]]


def vol_quotes(which: str = "swaption_vols"):
    """`former_swaption_vols`: those the site fitted before issue #887."""
    return [(e, n, v) for e, n, v, *_ in frozen()[which]]


@lru_cache(None)
def former_model() -> ch.HullWhite:
    return ch.fit(curve(), vol_quotes("former_swaption_vols"))


@lru_cache(None)
def library_market() -> Dict:
    """What api/app/xva/market.py builds: curve, Hull-White, hazard rates."""
    b = qm.bootstrap_ois_curve([], swap_quotes())
    t, d = b["times"], b["discount_factors"]
    fit = qm.calibrate_hull_white(t, d, t, d, vol_quotes(), 1, 1, None)
    c = frozen()["credit"]
    hazards = [
        qm.bootstrap_credit_curve([(5.0, c[who][1])], t, d, 1 - LGD)["hazards"][0]
        for who in ("counterparty", "own")
    ]
    return dict(t=list(t), d=list(d), fit=fit, hazards=hazards)


@lru_cache(None)
def curve() -> ch.Curve:
    return ch.bootstrap(swap_quotes())


@lru_cache(None)
def model() -> ch.HullWhite:
    """The library's parameters, in the challenger's formulas."""
    fit = library_market()["fit"]
    return ch.HullWhite(fit["mean_reversion"], fit["sigma"], curve())


def credit(hazards: Optional[Sequence[float]] = None):
    return [ch.Credit((5.0,), (h,)) for h in (hazards or library_market()["hazards"])]


# --------------------------------------------------------------------------
# The netting sets of the site's xVA page


def _swap(tenor: float, side: int, n: float = N) -> ch.Swap:
    return ch.Swap(side, 0.0, tenor, ch.par_rate(curve(), 0, tenor), n)


def _option(expiry: float, tenor: float, n: float, q: float) -> ch.Swaption:
    return ch.european(expiry, tenor, ch.par_rate(curve(), expiry, tenor), 1, n, q)


@lru_cache(None)
def sets() -> Dict[str, List]:
    return {
        "single_swap": [_swap(10, 1)],
        "bought_swaption": [_option(1.0, 10, N, 1.0)],
        "sold_swaption": [_option(1.0, 10, N, -1.0)],
        "directional": [_swap(2, 1), _swap(5, 1), _swap(10, 1), _swap(20, 1)],
        "balanced": [
            _swap(10, 1),
            _swap(10, -1, 0.8 * N),
            _swap(5, 1, 0.6 * N),
            _swap(7, -1, 0.6 * N),
            _swap(2, -1),
            _option(2.0, 10, 0.5 * N, 1.0),
        ],
    }


def horizon(trades) -> float:
    return max(t.end for t in trades)


def as_library(trades) -> List[Dict]:
    out = []
    for t in trades:
        s = t if isinstance(t, ch.Swap) else t.swap
        out.append(
            {
                "kind": "swap" if s is t else "swaption",
                "start" if s is t else "expiry": s.start,
                "tenor": float(s.tenor),
                "fixed_rate": s.rate,
                "notional": s.notional,
                "payer": s.side > 0,
                "quantity": 1.0 if s is t else t.quantity,
                "fixed_frequency": 1,
                "float_frequency": 1,
            }
        )
    return out


def library(
    trades: Sequence[Dict], end: float, paths: int, csa=None, seed: int = 42, **over
) -> Dict:
    m = library_market()
    hw = over.pop("hull_white", (m["fit"]["mean_reversion"], m["fit"]["sigma"]))
    hazards = over.pop("hazards", m["hazards"])
    dfs = over.pop("dfs", m["d"])
    return qm.xva_netting_set(
        m["t"],
        dfs,
        hw,
        trades,
        ([end], [hazards[0]]),
        ([end], [hazards[1]]),
        LGD,
        LGD,
        csa,
        0.0,
        0.0,
        None,
        paths,
        seed,
        0.95,
        threads=THREADS,
        **over,
    )


def library_mean(trades: Sequence[Dict], end: float, paths: int, seeds) -> Dict:
    """The mean of runs that differ by their seed, and its standard error read
    from their spread."""
    runs = [library(trades, end, paths, seed=k) for k in seeds]

    def mean(v: Sequence[float]) -> Dict:
        error = float(np.std(v, ddof=1) / np.sqrt(len(v)))
        return dict(value=float(np.mean(v)), error=error)

    out: Dict = {k: mean([r[k]["value"] for r in runs]) for k in ("cva", "dva")}
    out["unilateral"] = mean([r["cva_unilateral"] for r in runs])
    out["first"] = runs[0]
    return out


def exact(trades, times=None, m=None, hazards=None, last=False) -> ch.Adjustments:
    times = ch.dates(horizon(trades)) if times is None else times
    return ch.adjustments(
        times, *ch.integral(m or model(), trades, times), *credit(hazards), last=last
    )


def fine(trades) -> ch.Adjustments:
    """The limit of ever finer dates, no collateral: regular dates, 48 then 96
    a year, each period valued at its end, whose error halves with the step."""
    a, b = (exact(trades, ch.dates(horizon(trades), n), last=True) for n in (48, 96))
    return ch.Adjustments(*(2 * getattr(b, k) - getattr(a, k) for k in FIGURES))


def _pair(ours: float, theirs: Dict, own_error: float = 0.0) -> Dict:
    """`own_error`: the challenger's, when it is a simulation too."""
    error = float(np.hypot(theirs["error"], own_error))
    return dict(
        challenger=ours,
        library=theirs["value"],
        own_error=own_error,
        error=error,
        gap=theirs["value"] - ours,
        percent=100 * (theirs["value"] / ours - 1),
        z=(theirs["value"] - ours) / error,
    )


def over_seeds(runs: Sequence[float]) -> tuple:
    """The mean of the challenger's runs, and its standard error."""
    return float(np.mean(runs)), float(np.std(runs, ddof=1) / np.sqrt(len(runs)))


def with_lags(times) -> np.ndarray:
    early = times[times > LAG + 1e-9] - LAG
    return np.unique(np.round(np.concatenate([times, early]), 12))


def value_today(trades, m) -> float:
    return sum(float(np.ravel(t.value(m, 0.0, np.zeros(1)))[0]) for t in trades)


def simulated_csa(
    trades,
    times=None,
    m=None,
    paths: int = 2**16,
    threshold=0.0,
    minimum: float = 0.0,
    cashflows: str = "paid",
    seed: int = 1,
    last: bool = False,
) -> ch.Adjustments:
    """`threshold`: that of both parties, or the counterparty's and the bank's."""
    m = m or model()
    times = ch.dates(horizon(trades), lag=LAG) if times is None else times
    both = threshold if isinstance(threshold, tuple) else (threshold, threshold)
    grid = with_lags(times)
    sim = ch.Simulation(m, trades, grid, paths, seed)
    columns = [int(np.argmin(np.abs(grid - t))) for t in times]
    e = ch.collateralised(
        sim,
        sim.values(),
        value_today(trades, m),
        times,
        LAG,
        *both,
        minimum,
        cashflows,
    )
    return ch.adjustments(times, *sim.expected(e, columns), *credit(), last=last)


# --------------------------------------------------------------------------
# Sections


def inputs() -> Dict:
    m, f = library_market(), frozen()
    quotes = vol_quotes()
    ours = ch.fit(curve(), quotes)
    t = [q["value"] if isinstance(q, dict) else q for q in f["site"]["hull_white"]]
    k = library(as_library(sets()["single_swap"]), 10.0, f["site"]["paths"])
    rows = [
        dict(
            expiry=e,
            tenor=n,
            market=1e4 * v,
            trades=raw[5],
            low=1e4 * raw[3],
            high=1e4 * raw[4],
            model=1e4 * mv,
        )
        for (e, n, v), raw, mv in zip(
            quotes, f["swaption_vols"], m["fit"]["model_vols"]
        )
    ]
    own = [
        ch.flat_hazard(curve(), f["credit"][w][1], 1 - LGD)
        for w in ("counterparty", "own")
    ]
    return dict(
        as_of=f["as_of"],
        credit_as_of=f["credit"]["as_of"],
        spreads=[1e4 * f["credit"][w][1] for w in ("counterparty", "own")],
        hazards=m["hazards"],
        hazard_gap=max(abs(a / b - 1) for a, b in zip(own, m["hazards"])),
        curve_gap=float(np.max(np.abs(np.array(m["d"]) - curve()(np.array(m["t"]))))),
        par10=ch.par_rate(curve(), 0, 10),
        a=m["fit"]["mean_reversion"],
        sigma=m["fit"]["sigma"],
        rmse=m["fit"]["rmse_bp"],
        our_a=ours.a,
        our_sigma=ours.sigma,
        site_a=t[0],
        site_sigma=t[1],
        site_cva=f["site"]["cva"]["value"],
        site_asked=f["site"]["asked"],
        site_error=f["site"]["cva"]["error"],
        site_paths=f["site"]["paths"],
        site_exact=exact(sets()["single_swap"]).cva,
        site_rerun=k["cva"]["value"],
        vol_gap=max(
            abs(r["model"] - 1e4 * ch.atm_vol(model(), r["expiry"], r["tenor"]))
            for r in rows
        ),
        vols=rows,
        history=f["spread_history"],
    )


def former_quotes() -> Dict:
    """What the quotes served before issue #887 did to each netting set."""
    old, was = former_model(), vol_quotes("former_swaption_vols")
    miss = [1e4 * (ch.atm_vol(old, e, n) - v) for e, n, v in was]
    out: Dict = dict(
        a=old.a,
        sigma=old.sigma,
        rmse=float(np.sqrt(np.mean(np.square(miss)))),
        count=len(was),
        worst_vol=1e4 * max(v for _, _, v in was),
        sets={},
    )

    def keep(name: str, now: ch.Adjustments, before: ch.Adjustments) -> None:
        out["sets"][name] = dict(
            cva=now.cva,
            former=before.cva,
            percent=100 * (before.cva / now.cva - 1),
            dva_percent=100 * (before.dva / now.dva - 1),
        )

    for name, trades in sets().items():
        keep(name, exact(trades), exact(trades, m=old))
    trades = sets()["single_swap"]
    keep("collateralised", simulated_csa(trades), simulated_csa(trades, m=old))
    return out


def degenerate() -> Dict:
    """Cases whose answer is known without a model."""
    m = library_market()
    end, trades = 10.0, sets()["single_swap"]
    swap = as_library(trades)
    # An option that was paid for is worth its price until it expires.
    option = as_library(sets()["bought_swaption"])
    r = library(option, 11.0, 200_000)
    today = r["trade_values_today"][0]
    before = [
        e / today - 1
        for t, e in zip(r["exposure"]["times"], r["exposure"]["discounted_ee"])
        if t < 1.0
    ]
    # Discounted positive and negative exposures of a par swap: what is left
    # once the coupons already exchanged are counted.
    p = library(swap, end, 200_000)
    ours = ch.integral(model(), trades, ch.dates(end))
    drift = np.array(p["exposure"]["discounted_ee"]) + np.array(
        p["exposure"]["discounted_ene"]
    )
    # A counterparty that cannot default, and one that recovers everything.
    never = library(swap, end, 10_000, hazards=[0.0, m["hazards"][1]])
    # The two sides of one trade see the same number.
    other = [{**swap[0], "payer": False}]
    q = library(other, end, 50_000, hazards=m["hazards"][::-1])
    p50 = library(swap, end, 50_000)
    # No volatility: the exposure is the forward value.
    still = library(swap, end, 2_000, hull_white=(0.05, 1e-7))
    frozen_model = ch.HullWhite(0.05, 1e-7, curve())
    flat = exact(trades, m=frozen_model)
    return dict(
        option_percent=100 * max(abs(x) for x in before),
        option_price=today,
        option_error_percent=100
        * max(
            e / today
            for t, e in zip(
                r["exposure"]["times"], r["exposure"]["discounted_ee_error"]
            )
            if t < 1.0
        ),
        forward_gap=float(np.max(np.abs(drift - (ours[0] + ours[1])))),
        never=never["cva"]["value"],
        mirror=q["dva"]["value"] + p50["cva"]["value"],
        no_vol=still["cva"]["value"],
        no_vol_exact=flat.cva,
        offset=library(swap + other, end, 2_000)["cva"]["value"],
    )


def exposure() -> Dict:
    """Without collateral: the library's simulation against the integral."""
    out = {}
    for name, trades in sets().items():
        end = horizon(trades)
        t = ch.dates(end)
        ee, ene = ch.integral(model(), trades, t)
        ours = ch.adjustments(t, ee, ene, *credit())
        r = library_mean(as_library(trades), end, 50_000, range(1, 17))
        e = r["first"]["exposure"]
        same = len(e["times"]) == len(t) and np.allclose(e["times"], t)
        gaps = np.array(e["discounted_ee"]) - ee if same else np.array([np.nan])
        sim = ch.Simulation(model(), trades, t)
        second = ch.adjustments(t, *sim.expected(sim.values()), *credit())
        out[name] = dict(
            cva=_pair(ours.cva, r["cva"]),
            dva=_pair(ours.dva, r["dva"]),
            unilateral=_pair(ours.unilateral, r["unilateral"]),
            our_simulation=second.cva,
            same_dates=bool(same),
            worst_date=float(100 * np.max(np.abs(gaps)) / ee.max()),
            dates=len(t),
        )
        if name in ("single_swap", "balanced"):
            out[name]["profile"] = dict(t=list(t), ee=list(ee), ene=list(ene))
    # What each trade adds to the balanced set.
    trades = sets()["balanced"]
    r = library(as_library(trades), 12.0, 200_000)
    whole = exact(trades).cva
    out["incremental"] = [
        dict(
            challenger=whole - exact(trades[:i] + trades[i + 1 :], ch.dates(12.0)).cva,
            library=c["incremental_cva"],
            error=c["incremental_cva_error"],
            marginal=c["marginal_cva"],
        )
        for i, c in enumerate(r["contributions"])
    ]
    out["marginal_sum"] = sum(c["marginal_cva"] for c in r["contributions"])
    out["marginal_total"] = r["cva"]["value"]
    return out


def collateral() -> Dict:
    out = {}
    cases = [
        ("no threshold", 0.0, 0.0, "paid"),
        ("threshold 100,000", 1e5, 0.0, "paid"),
        ("minimum transfer 100,000", 0.0, 1e5, "paid"),
        ("only the counterparty posts", (0.0, 1e9), 0.0, "paid"),
        ("payments withheld", 0.0, 0.0, "withheld"),
        ("only the bank pays", 0.0, 0.0, "only_bank_pays"),
    ]
    for name in ("single_swap", "balanced"):
        trades = sets()[name]
        rows = []
        for label, h, mta, flows in cases:
            if name == "balanced" and flows != "paid":
                continue
            ours = [
                simulated_csa(trades, None, None, 2**13, h, mta, flows, seed)
                for seed in range(1, 17)
            ]
            cva, cva_error = over_seeds([x.cva for x in ours])
            dva, dva_error = over_seeds([x.dva for x in ours])
            both = h if isinstance(h, tuple) else (h, h)
            csa = {
                **CSA,
                "threshold_counterparty": both[0],
                "threshold_bank": both[1],
                "minimum_transfer_amount": mta,
                "cashflows": flows,
            }
            r = library(as_library(trades), horizon(trades), 100_000, csa)
            rows.append(
                dict(
                    label=label,
                    cva=_pair(cva, r["cva"], cva_error),
                    dva=_pair(dva, r["dva"], dva_error),
                )
            )
        out[name] = rows
    return out


def wrong_way() -> Dict:
    out = {}
    scales = (-10.0, 10.0, 20.0)
    for name in ("single_swap", "balanced"):
        trades = sets()[name]
        t = ch.dates(horizon(trades))
        found: Dict = {}
        for seed in range(1, 9):
            sim = ch.Simulation(model(), trades, t, 2**14, seed)
            values = sim.values()
            for b in (0.0, *scales):
                for priced in (False, True) if b else (False,):
                    x = ch.wrong_way(sim, values, *credit(), b / N, priced=priced)
                    found.setdefault((b, priced), []).append(x)
        base = over_seeds(found[0.0, False])[0]
        rows = []
        for b in scales:
            ours, error = over_seeds(found[b, True])
            r = library(as_library(trades), horizon(trades), 100_000, wrong_way_b=b / N)
            former = over_seeds(found[b, False])[0]
            rows.append(
                dict(
                    b=b,
                    cva=_pair(ours, r["cva"], error),
                    ratio=ours / base,
                    former_percent=100 * (former / ours - 1),
                )
            )
        out[name] = dict(rows=rows, independent=base)
    return out


def bermudans() -> Dict:
    """For each case: the library's trades, the challenger's swaps and right."""
    k1, k10 = ch.par_rate(curve(), 1, 9), ch.par_rate(curve(), 0, 10)
    base = dict(tenor=9.0, notional=N, quantity=1.0, expiry=1.0)
    base.update(fixed_frequency=1, float_frequency=1, kind="bermudan")
    swap = _swap(10, 1)
    return {
        "bermudan": (
            [{**base, "fixed_rate": k1, "payer": True}],
            [],
            ch.Swap(1, 1.0, 9.0, k1, N),
        ),
        "cancellable": (
            as_library([swap]) + [{**base, "fixed_rate": k10, "payer": False}],
            [swap],
            ch.Swap(-1, 1.0, 9.0, k10, N),
        ),
    }


def _defects(swaps, right, ours: ch.Adjustments) -> Dict:
    """The library's dates against fine ones, now and before issue #886, and
    the quotes it fitted before issue #887."""

    def other(m, times, last=False) -> ch.Adjustments:
        ee, ene, _ = ch.bermudan_exposure(m, swaps, right, times)
        return ch.adjustments(times, ee, ene, *credit(), last=last)

    a, b = (other(model(), ch.dates(10, n), True) for n in (24, 48))
    limit = {k: 2 * getattr(b, k) - getattr(a, k) for k in ("cva", "dva")}
    dates = other(model(), ch.dates(10, sides=False), True)
    quotes = other(former_model(), ch.dates(10))
    return {
        "dates": {k: 100 * (getattr(ours, k) / limit[k] - 1) for k in limit},
        "former_dates": {k: 100 * (getattr(dates, k) / limit[k] - 1) for k in limit},
        "former_quotes": {
            k: 100 * (getattr(quotes, k) / getattr(ours, k) - 1) for k in limit
        },
    }


def bermudan() -> Dict:
    t = ch.dates(10)
    out = {}
    for name, (trades, swaps, right) in bermudans().items():
        ee, ene, today = ch.bermudan_exposure(model(), swaps, right, t, 2401, 401)
        ours = ch.adjustments(t, ee, ene, *credit())
        r = library_mean(trades, 10.0, 50_000, range(1, 41))
        out[name] = dict(
            cva=_pair(ours.cva, r["cva"]),
            dva=_pair(ours.dva, r["dva"]),
            today=today,
            **_defects(swaps, right, ours),
            library_today=r["first"]["trade_values_today"][-1],
        )
    # Exercisable once: the integral's own European option.
    once = ch.Swap(1, 9.0, 1.0, ch.par_rate(curve(), 9, 1), N)
    _, _, v = ch.bermudan_exposure(model(), [], once, [0.5], 2401, 401)
    e = float(ch.Swaption(once, 1.0).value(model(), 0.0, np.zeros(1))[0])
    out["self_check"] = dict(grid=v, closed=e)
    return out


def date_grid() -> Dict:
    """The library's dates against finer ones: no library here, the integral
    gives the same formula on any dates. `former`: its dates and its sum before
    issue #886, each period valued at its end."""
    out: Dict = {}

    def gaps(site: ch.Adjustments, former, limit) -> Dict:
        return {
            f"{label}{k}_percent": 100 * (getattr(x, k) / getattr(limit, k) - 1)
            for label, x in (("", site), ("former_", former))
            for k in ("cva", "dva")
        }

    for name, trades in sets().items():
        end = horizon(trades)
        site, limit = exact(trades), fine(trades)
        former = exact(trades, ch.dates(end, sides=False), last=True)
        out[name] = dict(
            dates=len(ch.dates(end)),
            former_dates=len(ch.dates(end, sides=False)),
            site=site.cva,
            former=former.cva,
            limit=limit.cva,
            **gaps(site, former, limit),
        )
    for name in ("single_swap", "balanced"):
        trades = sets()[name]
        end = horizon(trades)
        jobs = {
            "site": {},
            "former": dict(times=ch.dates(end, sides=False), last=True),
            "50": dict(times=ch.dates(end, 50), last=True),
            "100": dict(times=ch.dates(end, 100), last=True),
        }
        runs = {
            label: [simulated_csa(trades, paths=2**13, seed=k, **over) for k in SEEDS]
            for label, over in jobs.items()
        }
        mean = {
            label: ch.Adjustments(
                *(over_seeds([getattr(x, k) for x in xs])[0] for k in FIGURES)
            )
            for label, xs in runs.items()
        }
        # as above, the error of a period valued at its end halves with it
        limit = ch.Adjustments(
            *(2 * getattr(mean["100"], k) - getattr(mean["50"], k) for k in FIGURES)
        )
        limits = [2 * b.cva - a.cva for a, b in zip(runs["50"], runs["100"])]
        errors = [over_seeds([x.cva for x in runs["site"]])[1], over_seeds(limits)[1]]
        out[name + "_csa"] = dict(
            seeds=len(SEEDS),
            dates=len(ch.dates(end, lag=LAG)),
            former_dates=len(ch.dates(end, sides=False)),
            site=mean["site"].cva,
            former=mean["former"].cva,
            by50=mean["50"].cva,
            by100=mean["100"].cva,
            limit=limit.cva,
            error_percent=100 * float(np.hypot(*errors)) / abs(limit.cva),
            **gaps(mean["site"], mean["former"], limit),
        )
    return out


def noise() -> Dict:
    """One run of the site, over two hundred seeds."""
    out = {}
    for name, csa, over, paths in (
        ("single_swap", None, {}, 10_000),
        ("single_swap", None, {}, 5_000),
        ("single_swap", None, {}, 20_000),
        ("balanced", None, {}, 10_000),
        ("single_swap", CSA, {}, 10_000),
        ("single_swap", None, {"wrong_way_b": 10 / N}, 10_000),
    ):
        trades = as_library(sets()[name])
        end = horizon(sets()[name])
        runs = [library(trades, end, paths, csa, seed, **over) for seed in range(200)]
        v = np.array([r["cva"]["value"] for r in runs])
        label = name + ("_csa" if csa else "") + ("_wrong_way" if over else "")
        label += "" if paths == 10_000 else f"_{paths}"
        out[label] = dict(
            mean=float(v.mean()),
            deviation=float(v.std(ddof=1)),
            percent=float(-100 * v.std(ddof=1) / v.mean()),
            announced=float(np.mean([r["cva"]["error"] for r in runs])),
        )
    return out


def _market_vol(expiry: float, tenor: float) -> float:
    """The quoted vol of a swap rate: straight lines in the tenor then in the
    expiry between the quotes, the last one held beyond."""
    by_expiry: Dict[float, List] = {}
    for e, n, v in vol_quotes():
        by_expiry.setdefault(e, []).append((n, v))
    column = [
        (e, float(np.interp(tenor, *zip(*sorted(q))))) for e, q in by_expiry.items()
    ]
    return float(np.interp(expiry, *zip(*sorted(column))))


def _strip(lognormal: bool, vols: str) -> float:
    """CVA of the swap from the options on what is left of it, one per payment
    date; between two dates, the model's profile times the ratio of the two."""
    m, swap = model(), sets()["single_swap"][0]
    t = ch.dates(10)
    ee, ene = ch.integral(m, [swap], t)
    whole = np.arange(1, 10)
    ratio = []
    for k in whole:
        left = 10 - k
        vol = _market_vol(k, left) if vols == "market" else ch.atm_vol(m, k, left)
        ratio.append(
            ch.swaption_strip(curve(), swap, float(k), vol, lognormal)
            / ch.exposure(m, [swap], float(k))[0]
        )
    return ch.adjustments(t, ee * np.interp(t, whole, ratio), ene, *credit()).cva


def rivals() -> Dict:
    trades, book = sets()["single_swap"], sets()["balanced"]
    swaps = [s for s in book if isinstance(s, ch.Swap)]
    good = vol_quotes()
    t = ch.dates(10)
    out: Dict = {}

    def error(vol, quotes=good) -> float:
        return float(
            np.sqrt(np.mean([(1e4 * (vol(e, n) - v)) ** 2 for e, n, v in quotes]))
        )

    def row(label, m, vol):
        return dict(
            label=label,
            single=exact(trades, m=m).cva,
            swaps=exact(swaps, m=m).cva,
            book=exact(book, m=m).cva,
            collateral=simulated_csa(trades, m=m, paths=2**15).cva,
            vol_error=error(vol),
        )

    clean = model()
    models = [("the site's model", clean)]
    for a in (0.0001, 0.03, 0.1):
        models.append((f"mean reversion {100 * a:g} %", ch.fit(curve(), good, a)))
    around = [q for q in good if 9 <= q[0] + q[1] <= 13]
    models.append(
        ("fitted to swaptions ending in 9 to 13 years", ch.fit(curve(), around))
    )
    edges = (0.0, 1.0, 3.0, 6.0)
    models.append(
        ("volatility by period", ch.fit_term_structure(curve(), good, clean.a, edges))
    )
    rows = [row(label, m, lambda e, n, m=m: ch.atm_vol(m, e, n)) for label, m in models]
    out["one_factor"] = rows

    # Two factors, against one factor on the same swaps with the same vols.
    two = []
    for target in (0.95, 0.9, 0.8):
        m = ch.fit_two_factors(curve(), good, target)
        values, discount = ch.two_factor_values(m, swaps, t)
        e = [(discount * f(values, 0.0)).mean(0) for f in (np.maximum, np.minimum)]
        one, d1 = ch.two_factor_values(m, trades, t)
        s = [(d1 * f(one, 0.0)).mean(0) for f in (np.maximum, np.minimum)]
        two.append(
            dict(
                rho=float(m.rho),
                a=[float(x) for x in m.a],
                sigma=[float(x) for x in m.sigma],
                correlation=m.rate_correlation(2.0, 10.0),
                vol_error=error(m.atm_vol),
                swaps=ch.adjustments(t, *e, *credit()).cva,
                single=ch.adjustments(t, *s, *credit()).cva,
            )
        )
    out["two_factors"] = two

    out["strip"] = dict(
        model=exact(trades).cva,
        model_check=_strip(False, "model"),
        market_vols=_strip(False, "market"),
        lognormal=_strip(True, "market"),
        vols=[
            dict(
                expiry=int(k),
                tenor=int(10 - k),
                market=1e4 * _market_vol(k, 10 - k),
                model=1e4 * ch.atm_vol(model(), float(k), float(10 - k)),
            )
            for k in range(1, 10)
        ],
    )
    return out


def credit_model() -> Dict:
    trades = sets()["single_swap"]
    t = ch.dates(10)
    ee, ene = ch.integral(model(), trades, t)
    f = frozen()
    spread = f["credit"]["counterparty"][1]
    base = ch.adjustments(t, ee, ene, *credit())
    own = credit()[1]

    def cva(c: ch.Credit, lgd: float = LGD) -> float:
        return ch.adjustments(t, ee, ene, c, own, lgd).cva

    out: Dict = dict(base=base.cva, dva=base.dva, unilateral=base.unilateral)
    # Another recovery at the same spread.
    out["recovery"] = [
        dict(
            recovery=r,
            cva=cva(ch.Credit((5.0,), (ch.flat_hazard(curve(), spread, r),)), 1 - r),
        )
        for r in (0.2, 0.4, 0.6)
    ]
    # A spread 30 % higher or lower: two names of the same rating.
    out["spread"] = [
        dict(
            factor=x,
            cva=cva(ch.Credit((5.0,), (ch.flat_hazard(curve(), x * spread, 0.4),))),
        )
        for x in (0.7, 1.3)
    ]
    # A sloped curve with the same five-year survival: hazards rising by date.
    h = library_market()["hazards"][0]
    out["slope"] = [
        dict(
            label=label,
            cva=cva(ch.Credit((5.0, 10.0), (h, x * h))),
        )
        for label, x in (
            ("after 5 years x 1.5", 1.5),
            ("after 5 years x 0.67", 1 / 1.5),
        )
    ]
    # A random hazard rate, correlated with the interest rate.
    sim = ch.Simulation(model(), trades, t, 2**17, extra=t.size)
    values = sim.values()
    history = f["spread_history"]
    rows = []
    for vol in (history["vol"], 0.8):
        for c in (0.0, history["correlation_with_rate"], -0.5, 0.5):
            x = ch.stochastic_hazard(sim, values, *credit(), vol, c)
            # x is the shock of the short rate: up when rates rise.
            rows.append(dict(vol=vol, correlation=c, cva=x, ratio=x / base.cva))
    out["random"] = rows
    # The same, on every set, at the volatility of the average.
    out["random_sets"] = {}
    for name, trades in sets().items():
        t = ch.dates(horizon(trades))
        sim = ch.Simulation(model(), trades, t, 2**16, extra=t.size)
        values, whole = sim.values(), exact(trades).cva
        out["random_sets"][name] = {
            str(c): ch.stochastic_hazard(sim, values, *credit(), history["vol"], c)
            / whole
            for c in (-0.5, 0.5)
        }
    out["random_sets"]["collateralised"] = _random_under_collateral(history["vol"])
    return out


def _random_under_collateral(vol: float) -> Dict:
    """The same on the swap with collateral, whose exposure needs the dates
    ten days before those the hazard rate is solved on."""
    trades = sets()["single_swap"]
    t = ch.dates(10, lag=LAG)
    grid, n = with_lags(t), len(t)
    sim = ch.Simulation(model(), trades, grid, 2**15, extra=n)
    e = ch.collateralised(sim, sim.values(), value_today(trades, model()), t, LAG)
    columns = [int(np.argmin(np.abs(grid - x))) for x in t]
    # The shock of a period: those of its steps, weighed by their length.
    steps = np.sqrt(np.diff(grid, prepend=0.0))
    starts = [0, *(c + 1 for c in columns[:-1])]
    rates = [
        (sim.normals[:, a : b + 1] @ steps[a : b + 1])
        / np.sqrt((steps[a : b + 1] ** 2).sum())
        for a, b in zip(starts, columns)
    ]
    seen = SimpleNamespace(
        times=t,
        discount=sim.discount[:, columns],
        normals=np.column_stack([*rates, sim.normals[:, len(grid) :]]),
    )
    base = ch.adjustments(t, *sim.expected(e, columns), *credit()).cva
    return {
        str(c): ch.stochastic_hazard(seen, e, *credit(), vol, c) / base
        for c in (-0.5, 0.5)
    }


def sensitivities() -> Dict:
    """The library's adjoint against bumps of the challenger, whose market is
    built again from the bumped quotes, Hull-White fitted again."""
    trades = sets()["single_swap"]
    q, v = swap_quotes(), vol_quotes()
    f = frozen()["credit"]
    s, own = f["counterparty"][1], library_market()["hazards"][1]
    runs = [
        qm.xva_sensitivities(
            q,
            v,
            as_library(trades),
            [(x, s) for x in (0.5, 1.0, 3.0, 5.0, 10.0)],
            ([10.0], [own]),
            1 - LGD,
            LGD,
            LGD,
            None,
            0.0,
            0.0,
            20_000,
            seed,
            THREADS,
        )
        for seed in range(1, 13)
    ]
    t = ch.dates(10)

    def ours(quotes=q, vols=v, spread=s) -> ch.Adjustments:
        c = ch.bootstrap(quotes)
        m = ch.fit(c, vols)
        h = ch.flat_hazard(c, spread, 1 - LGD)
        return ch.adjustments(
            t, *ch.integral(m, trades, t), ch.Credit((5.0,), (h,)), credit()[1]
        )

    def move(size: float, **both) -> List[float]:
        up, down = ours(**both["up"]), ours(**both["down"])
        return [
            1e-4 * (getattr(up, k) - getattr(down, k)) / (2 * size)
            for k in ("cva", "dva")
        ]

    def bumped(quotes, i, size):
        return [
            (*x[:-1], x[-1] + (size if i is None or i == j else 0.0))
            for j, x in enumerate(quotes)
        ]

    def compare(label, pick, theirs) -> Dict:
        """`pick`: the library's rows to add up, in one run. The quotes share
        the same paths, so the error of a sum is read over the seeds."""
        out = dict(label=label)
        for i, k in enumerate(("cva", "dva")):
            sums = [1e-4 * sum(x[k]["value"] for x in pick(r)) for r in runs]
            out[k] = dict(
                library=float(np.mean(sums)),
                error=float(np.std(sums, ddof=1) / np.sqrt(len(sums))),
                challenger=theirs[i],
            )
        return out

    size = 2e-4
    out = [
        compare(
            "every swap rate +1 bp",
            lambda r: r["swap_rates"],
            move(
                size,
                up=dict(quotes=bumped(q, None, size)),
                down=dict(quotes=bumped(q, None, -size)),
            ),
        ),
        compare(
            "every swaption vol +1 bp",
            lambda r: r["swaption_vols"],
            move(
                size,
                up=dict(vols=bumped(v, None, size)),
                down=dict(vols=bumped(v, None, -size)),
            ),
        ),
        compare(
            "counterparty spread +1 bp",
            lambda r: r["counterparty_spreads"],
            move(size, up=dict(spread=s + size), down=dict(spread=s - size)),
        ),
    ]
    for i, label in ((9, "10-year swap rate +1 bp"), (4, "5-year swap rate +1 bp")):
        out.append(
            compare(
                label,
                lambda r, i=i: [r["swap_rates"][i]],
                move(
                    size,
                    up=dict(quotes=bumped(q, i, size)),
                    down=dict(quotes=bumped(q, i, -size)),
                ),
            )
        )
    for i in (0, [x[:2] for x in v].index((5.0, 10.0))):
        label = f"{v[i][0]:g}-year into {v[i][1]:g}-year vol +1 bp"
        out.append(
            compare(
                label,
                lambda r, i=i: [r["swaption_vols"][i]],
                move(
                    size,
                    up=dict(vols=bumped(v, i, size)),
                    down=dict(vols=bumped(v, i, -size)),
                ),
            )
        )
    return dict(rows=out)


def stress() -> Dict:
    """Markets the site may meet: does the simulation still give the integral?"""
    a, sigma = model().a, model().sigma
    base = np.array(library_market()["t"])
    d = np.array(library_market()["d"])
    hazards = library_market()["hazards"]
    rows = []
    for label, hw, shift, h in (
        ("volatility x 2", (a, 2 * sigma), 0.0, hazards),
        ("volatility x 0.3", (a, 0.3 * sigma), 0.0, hazards),
        ("mean reversion 0.01 %", (1e-4, sigma), 0.0, hazards),
        ("mean reversion 50 %, volatility x 3", (0.5, 3 * sigma), 0.0, hazards),
        ("rates +3 %", (a, sigma), 0.03, hazards),
        ("rates -6 % (negative)", (a, sigma), -0.06, hazards),
        ("counterparty hazard 50 % a year", (a, sigma), 0.0, [0.5, hazards[1]]),
        ("both hazards 50 % a year", (a, sigma), 0.0, [0.5, 0.5]),
    ):
        dfs = d * np.exp(-shift * base)
        c = ch.Curve(base, dfs)
        m = ch.HullWhite(*hw, c)
        for name in ("single_swap", "balanced"):
            trades = sets()[name]
            ours = exact(trades, m=m, hazards=h)
            r = library(
                as_library(trades),
                horizon(trades),
                100_000,
                hull_white=hw,
                dfs=list(dfs),
                hazards=h,
            )
            rows.append(dict(label=label, set=name, cva=_pair(ours.cva, r["cva"])))
    return dict(rows=rows)


def _collateralised_swap(lag: float, jump: float = 0.0) -> ch.Adjustments:
    """The 10-year swap under collateral, by the challenger. `lag`: the margin
    period of risk, years. `jump`: the move of the short rate's state at the
    default, that no call has covered."""
    trades, m = sets()["single_swap"], model()
    t = ch.dates(10, lag=lag)
    early = t[t > lag + 1e-9] - lag
    grid = np.unique(np.round(np.concatenate([t, early]), 12))
    sim = ch.Simulation(m, trades, grid, 2**15)
    columns = [int(np.argmin(np.abs(grid - x))) for x in t]
    values = sim.values()
    e = ch.collateralised(sim, values, value_today(trades, m), t, lag)
    if jump:
        for i, (c, when) in enumerate(zip(columns, t)):
            k = float(np.floor(when + 1e-9))
            fixed = sim.at(k) if k > 0 else None
            for trade in trades:
                moved = trade.value(m, when, sim.x[:, c] + jump, k, fixed)
                e[:, i] += moved - trade.value(m, when, sim.x[:, c], k, fixed)
    return ch.adjustments(t, *sim.expected(e, columns), *credit())


def assumptions() -> Dict:
    """What the figures owe to choices no quote settles, by the challenger."""
    m, trades = model(), sets()["single_swap"]
    # The mean reversion of the random hazard rate behind the reserve.
    t = ch.dates(10)
    sim = ch.Simulation(m, trades, t, 2**16, extra=t.size)
    values, vol = sim.values(), frozen()["spread_history"]["vol"]
    base = exact(trades).cva
    out: Dict = dict(
        reversion=[
            dict(
                reversion=k,
                percent=100
                * (
                    ch.stochastic_hazard(sim, values, *credit(), vol, 0.5, reversion=k)
                    / base
                    - 1
                ),
            )
            for k in (1e-6, 0.05, 0.2, 0.5, 1.0)
        ]
    )
    # b = 10 as a volatility of the hazard rate: its log moves by b V.
    first = int(np.argmin(np.abs(t - 1.0)))
    out["b_vol"] = float(100 * 10 * values[:, first].std() / N)
    # The margin period of risk, and a move of rates at the default.
    plain = _collateralised_swap(LAG)
    out["margin"] = [
        dict(days=days, cva=_collateralised_swap(days / 250).cva)
        for days in (5, 10, 20)
    ]
    x = 1e-5

    def par(state: float) -> float:
        p = m.bond(0.0, np.arange(0, 11.0), np.array([state]))[0]
        return float((p[0] - p[-1]) / p[1:].sum())

    slope = (par(x) - par(-x)) / (2 * x)
    out["jump"] = [
        dict(bp=bp, cva=_collateralised_swap(LAG, 1e-4 * bp / slope).cva)
        for bp in (0, 10, 25, 50)
    ]
    out["ten_day_move"] = float(1e4 * m.sigma * slope * np.sqrt(LAG))
    out["collateralised"] = plain.cva
    # The accepted uses include receivers, which no set holds.
    k = ch.par_rate(curve(), 1.0, 10)
    receiver = [ch.european(1.0, 10, k, -1, N, 1.0)]
    r = library_mean(as_library(receiver), 11.0, 50_000, range(1, 17))
    ours = exact(receiver)
    out["receiver"] = dict(cva=_pair(ours.cva, r["cva"]), dva=_pair(ours.dva, r["dva"]))
    return out


def reserve() -> Dict:
    """From the saved sections: what to hold on top of the CVA."""
    grid, rival = saved("date_grid"), saved("rivals")
    hazard = saved("credit_model")["random_sets"]
    out: Dict = {"sets": {}}
    for name in (*sets(), "collateralised"):
        cva = grid["single_swap_csa" if name == "collateralised" else name]["site"]
        # the sign that hurts: rates up for a payer swap, down for a sold payer
        extra = max(hazard[name].values()) - 1
        out["sets"][name] = dict(
            cva=cva, dependence_percent=100 * extra, reserve=-cva * extra
        )
    # Models of the rate that miss the quotes by less than twice what the
    # site's does, each with the same weight.
    models = rival["one_factor"] + rival["two_factors"]
    site = models[0]
    kept = [r for r in models if r["vol_error"] <= 2 * site["vol_error"]]
    values = [r["single"] for r in kept]
    values += [rival["strip"]["market_vols"], rival["strip"]["lognormal"]]
    values = sorted(values)
    beyond = int(0.1 * len(values))
    out["rate_models"] = dict(
        count=len(values),
        dropped=len(models) - len(kept),
        largest=100 * (values[0] / site["single"] - 1),
        smallest=100 * (values[-1] / site["single"] - 1),
        # A tenth of the values, equally likely, lie beyond the 90 % point.
        cost=max(0.0, site["single"] - values[beyond]),
        benefit=values[-1 - beyond] - site["single"],
    )
    return out


def pinned() -> Dict:
    """Small runs a test repeats: the same seed gives the same number."""
    out = {}

    def keep(name: str, r: Dict) -> None:
        out[name] = r["cva"]["value"]
        out[name + "_dva"] = r["dva"]["value"]
        out[name + "_error"] = r["cva"]["error"]

    one_way = {**CSA, "threshold_bank": 3e5}
    for name in ("single_swap", "balanced"):
        trades = as_library(sets()[name])
        end = horizon(sets()[name])
        keep(name, library(trades, end, 4_000))
        keep(name + "_csa", library(trades, end, 4_000, CSA))
        keep(name + "_one_way", library(trades, end, 4_000, one_way))
        keep(name + "_wrong_way", library(trades, end, 4_000, wrong_way_b=10 / N))
    keep("bermudan", library(bermudans()["bermudan"][0], 10.0, 4_000))
    return out


SECTIONS = dict(
    inputs=inputs,
    former_quotes=former_quotes,
    degenerate=degenerate,
    exposure=exposure,
    collateral=collateral,
    wrong_way=wrong_way,
    bermudan=bermudan,
    date_grid=date_grid,
    noise=noise,
    rivals=rivals,
    credit_model=credit_model,
    sensitivities=sensitivities,
    stress=stress,
    assumptions=assumptions,
    reserve=reserve,
    pinned=pinned,
)


def saved(name: str) -> Dict:
    return json.loads((OUT / f"{name}.json").read_text())


def write(name: str, result: Dict, seconds: float = 0.0) -> None:
    # the last commit that changed the library
    git = ["git", "log", "-1", "--abbrev=10", "--format=%h", "--"]
    paths = ["src", "include", "bindings"]
    head = subprocess.run([*git, *paths], cwd=ROOT, capture_output=True, text=True)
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
