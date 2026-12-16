"""Heston under Hull-White rates (model='heston_hull_white', issue 616):
Heston's five parameters fitted to the stored surface given the Hull-White
rates and the two rates correlations, the script then priced by the C++
model models/hybrid/heston_hull_white_sim_model.hpp (CPU, QE variance).

The fit is calibrate_heston's (the same SVI targets as stochastic_vol.py,
Levenberg-Marquardt on COS prices) with each quote priced by Grzelak and
Oosterlee's H1-HW approximation (SIAM J. Financial Math. 2, 2011, §3.2): under
Hull-White a call is P(0, T) E^T[(F_T - K)^+], the bond's own variance and
its covariance with the stock enter the forward's law, so the Heston
variance fitted with stochastic rates is lower than the deterministic-rate
fit's at long maturities. H1-HW replaces sqrt(v) by its mean in the
equity-rates and variance-rates cross terms: exact with both correlations
at zero, an approximation otherwise (testHestonHullWhite.cpp measures it
against the Monte-Carlo model: within 0.4 % in price; the rho_{v,r}
coupling is the weak point, 90 % of the Monte-Carlo's effect at xi = 0.5,
the gap reaching 75 % at xi = 1). Grzelak and Oosterlee's §4.3 finds the
deterministic approximation biased at high strikes when rho_{S,r} is high,
and their stochastic H2-HW essentially bias-free; H2-HW was measured in #664
(blueprint/wp/34-literature-corpus.md §9) and not adopted: its function
exceeds 1 in modulus, leaving no price, on SPY's fit at xi = 1 and T = 10 and
whenever Var[sqrt(v)] stops growing; it misses BENCHOP-SLV 3 by more than
H1-HW; and a calibration costs over 200 times more.
H1-HW serves the calibration only; the Monte-Carlo model prices.

The warning (`rho_variance_approximation`, decided 2026-12-15): whenever
rho_{v,r} != 0, since H1-HW is exact only at 0; worded as a strong warning
when the fitted xi exceeds XI_STRONG_WARNING = 0.5, past which the
measured coupling gap grows from about 10 % to 75 % at xi = 1.

The correlations, each with its source:
- rho_{S,r} (`hull_white.rho`): by default the historical estimate
  (decided 2026-12-15): weekly log returns of the ticker against weekly
  changes of the 5-year Treasury yield over CORRELATION_YEARS = 2 years,
  with its 95 % interval (xva_equity._correlation, the xVA page's
  estimator on a shorter window, as the correlation is unstable: its sign
  turned in 2022). Bouzoubaa and Osseiran (Exotic Options and Hybrids,
  2010, §20.1.1) on equity-rates hybrids: "This correlation cannot be
  implied from the market ... historical estimates are the best starting
  point. Risk-related margins will need to be taken." A typed `rho`
  overrides it. Without a history for the ticker, the default falls back
  to 0 with a warning (`rho_spot_rate_default`), not silently; asking for
  it explicitly (`hull_white.rho_historical`) is an error then.
- rho_{v,r} (`hull_white.rho_variance`): typed, 0 by default. Its history
  was measured (issue 665, benchmarks/rho_vr_vix_study.py, WP 34 §8):
  weekly changes of VIX^2 (FRED VIXCLS, stored since 1990) against weekly
  changes of the 5-year yield give -0.29 [-0.46, -0.11] on 2 years and a
  trailing 2-year estimate that forecasts the next year better than 0, but
  against the short rate (DTB3, DFF) no estimate beats 0, and at SPY's
  fitted xi (1.13) a nonzero value moves prices by under 0.1 vol point while
  H1-HW, exact only at 0, misses most of the coupling. So 0 stays, and the
  maintainer decides. VIX is the S&P 500's variance: a proxy for an index,
  not for a single stock. The literature does the same: de Graaf, Kandhai and Reisinger
  (2016, §5.5): "it is unclear how to estimate the correlations between
  the stochastic variance and the other risk factors ... they are assumed
  to be zero"; Briani, Caramellino and Zanette (2015, §2): the important
  correlations are (S, v) and (S, r).

The fit is cached in process on (the surface's store key, a, sigma_r,
rho_{S,r}, rho_{v,r}): a few seconds, repeated for every price otherwise.
"""

from __future__ import annotations

import time
from dataclasses import dataclass
from datetime import date
import math
from typing import Callable, Dict, List, Optional, Tuple

import quantmodeling as qm

from .keyed_cache import KeyedCache
from .market_snapshot import LocalVolMarket
from .stochastic_vol import (
    HESTON_KEYS,
    MAX_IV_RMSE,
    CalibrationUnavailable,
    heston_targets,
    store_key,
    too_few_maturities,
)
from .telemetry import tracer

_CACHE_SIZE = 16
#: The window of the historical rho_{S,r}, years of weekly data.
CORRELATION_YEARS = 2
#: Above this fitted xi, a nonzero rho_{v,r} gets the strong warning.
XI_STRONG_WARNING = 0.5
_cache: KeyedCache["HestonHullWhiteFit"] = KeyedCache(_CACHE_SIZE)


@dataclass(frozen=True)
class HestonHullWhiteFit:
    ticker: str
    snapshot: date
    heston: Dict[str, float]
    iv_rmse: float
    iv_worst: float
    n_quotes: int
    n_maturities: int
    feller: bool
    mean_reversion: float
    sigma: float
    rho_spot_rate: float
    rho_variance_rate: float
    #: rho_{S,v}'s bounds: the (S, v, r) correlation matrix stays positive
    #: semi-definite inside them.
    rho_bounds: Tuple[float, float]
    seconds: float


@dataclass(frozen=True)
class RatesCorrelation:
    """rho_{S,r} with where it comes from (and its interval when estimated)."""

    value: float
    source: str
    low: Optional[float] = None
    high: Optional[float] = None


def historical_spot_rate_correlation(ticker: str, as_of: date) -> RatesCorrelation:
    """rho_{S,r} from the store's history: xva_equity's estimate (weekly log
    returns of `ticker` against weekly changes of the 5-year Treasury
    yield). An error when the history is missing: never a silent zero."""
    from . import xva_equity, xva_fx

    try:
        est, start, end = xva_equity._correlation(  # noqa: SLF001
            ticker, as_of, CORRELATION_YEARS
        )
    except xva_equity.EquityUnavailable as exc:
        raise ValueError(
            f"hull_white.rho_historical: no historical correlation of {ticker} with "
            f"the 5-year Treasury yield: {exc}"
        ) from exc
    return RatesCorrelation(
        value=max(min(est.value, 0.99), -0.99),
        source=(
            f"historical: weekly {ticker} log returns against weekly changes of the "
            f"5-year Treasury yield ({xva_fx.USD_RATE_SERIES}), {start.isoformat()} to "
            f"{end.isoformat()}, {est.weeks} weeks, 95 % interval "
            f"[{est.low:.2f}, {est.high:.2f}]"
        ),
        low=est.low,
        high=est.high,
    )


def rho_variance_warning(rho_vr: float, xi: float) -> Optional[Dict[str, str]]:
    """The warning a nonzero rho_{v,r} gets: H1-HW is exact only at 0."""
    if rho_vr == 0.0:
        return None
    if xi > XI_STRONG_WARNING:
        message = (
            f"rho_v,r = {rho_vr:.2f} with a fitted xi of {xi:.2f}: the Heston fit "
            "uses Grzelak and Oosterlee's H1-HW approximation, exact only at "
            "rho_v,r = 0. At this vol of vol it misses up to 75 % of the variance-rate "
            "coupling's effect (measured against the Monte-Carlo model at xi = 1), "
            "so the fitted parameters, not the pricing, are approximate."
        )
        severity = "warning"
    else:
        message = (
            f"rho_v,r = {rho_vr:.2f}: the Heston fit uses Grzelak and Oosterlee's "
            "H1-HW approximation, exact only at rho_v,r = 0; at xi = 0.5 it "
            "captures about 90 % of the variance-rate coupling's effect. The "
            "Monte-Carlo model prices with the full coupling."
        )
        severity = "info"
    return {
        "code": "rho_variance_approximation",
        "severity": severity,
        "message": message,
    }


#: The rho_{S,r} bump of the sensitivity, each way.
RHO_BUMP = 0.2
#: |rho_{S,r}| is kept at most this (the fit's own bound).
RHO_MAX = 0.99
#: Paired replicates the sensitivity's standard errors come from.
RHO_REPLICATES = 8


def rho_scenarios(
    base: float, interval: Optional[Tuple[float, float]]
) -> List[Tuple[str, float, bool]]:
    """(label, rho, clamped) for rho_{S,r} -/+ RHO_BUMP and, when rho_{S,r}
    is the historical estimate, its 95 % interval's bounds: the margin
    Bouzoubaa and Osseiran (2010, §20.1.1) ask a seller to take on a
    correlation no instrument implies."""
    out = []
    for label, sign in (("-0.2", -1.0), ("+0.2", 1.0)):
        raw = base + sign * RHO_BUMP
        rho = max(-RHO_MAX, min(RHO_MAX, raw))
        out.append((label, rho, rho != raw))
    if interval is not None:
        for label, raw in (("95 % low", interval[0]), ("95 % high", interval[1])):
            rho = max(-RHO_MAX, min(RHO_MAX, raw))
            out.append((label, rho, rho != raw))
    return out


def paired_changes(
    price: Callable[[Dict[str, float], float, int, int], float],
    refit: Callable[[float], Dict[str, float]],
    base_heston: Dict[str, float],
    base_rho: float,
    scenarios: List[Tuple[str, float, bool]],
    n_paths: int,
    seed: int,
    replicates: int = RHO_REPLICATES,
) -> List[Dict]:
    """Each scenario's price change on common random numbers: `replicates`
    pairs of runs of n_paths / replicates paths, the base and the bumped
    correlation on the same seed (so the same draws), Heston re-fitted at the
    bumped correlation by `refit` (H1-HW: the fit depends on rho_{S,r}). The
    change is the pairs' mean difference, its standard error their spread
    over sqrt(replicates). A scenario whose fit fails carries the reason."""
    n = max(n_paths // replicates, 1)
    seeds = [seed * 1009 + i + 1 for i in range(replicates)]
    base = [price(base_heston, base_rho, n, s) for s in seeds]
    out = []
    for label, rho, clamped in scenarios:
        row: Dict = {"label": label, "rho": rho, "clamped": clamped}
        try:
            heston = refit(rho)
        except CalibrationUnavailable as exc:
            row["error"] = f"the Heston fit failed at rho_S,r = {rho:.2f}: {exc}"
            out.append(row)
            continue
        diffs = [price(heston, rho, n, s) - b for s, b in zip(seeds, base)]
        mean = sum(diffs) / replicates
        var = sum((d - mean) ** 2 for d in diffs) / (replicates - 1)
        row["change"] = mean
        row["change_std_error"] = math.sqrt(var / replicates)
        out.append(row)
    return out


def _refuse_poor_fit(market: LocalVolMarket, fit: dict) -> None:
    if float(fit["iv_rmse"]) <= MAX_IV_RMSE:
        return
    raise CalibrationUnavailable(
        f"the Heston-Hull-White fit to the {market.ticker} surface of "
        f"{market.valuation_date.isoformat()} does not reprice it: implied-vol RMSE "
        f"of {float(fit['iv_rmse']) * 100:.1f} vol points (worst point "
        f"{float(fit['iv_worst']) * 100:.1f}), above the {MAX_IV_RMSE * 100:g} accepted"
    )


def _calibrate(
    market: LocalVolMarket, a: float, sigma: float, rho_sr: float, rho_vr: float
) -> HestonHullWhiteFit:
    start = time.perf_counter()
    strikes, ttms, vols = heston_targets(market)
    if len(set(ttms)) < 2:
        raise CalibrationUnavailable(too_few_maturities(market))
    rates = dict(mean_reversion=a, sigma=sigma, rho=rho_sr, rho_variance=rho_vr)
    try:
        fit = qm.calibrate_heston(
            strikes,
            ttms,
            vols,
            market.spot,
            market.rate,
            market.dividend,
            hull_white=rates,
        )
    except (RuntimeError, ValueError) as exc:
        raise CalibrationUnavailable(str(exc)) from exc
    _refuse_poor_fit(market, fit)
    c, h = rho_sr * rho_vr, ((1 - rho_sr**2) * (1 - rho_vr**2)) ** 0.5
    return HestonHullWhiteFit(
        ticker=market.ticker,
        snapshot=market.valuation_date,
        heston={k: float(fit[k]) for k in HESTON_KEYS},
        iv_rmse=float(fit["iv_rmse"]),
        iv_worst=float(fit["iv_worst"]),
        n_quotes=int(fit["n_quotes"]),
        n_maturities=int(fit["n_maturities"]),
        feller=bool(fit["feller"]),
        mean_reversion=a,
        sigma=sigma,
        rho_spot_rate=rho_sr,
        rho_variance_rate=rho_vr,
        rho_bounds=(max(-0.99, c - h), min(0.99, c + h)),
        seconds=time.perf_counter() - start,
    )


def calibrate(
    market: LocalVolMarket, a: float, sigma: float, rho_sr: float, rho_vr: float
) -> HestonHullWhiteFit:
    """The fit for this surface and these rates: cached in process."""
    key = "|".join(
        [store_key(market), repr(a), repr(sigma), repr(rho_sr), repr(rho_vr)]
    )

    def compute() -> HestonHullWhiteFit:
        with tracer.start_as_current_span(
            "calibration.heston_hull_white",
            attributes={"qm.valuation_date": str(market.valuation_date)},
        ):
            return _calibrate(market, a, sigma, rho_sr, rho_vr)

    return _cache.get(key, compute)


__all__ = [
    "RHO_BUMP",
    "RHO_REPLICATES",
    "paired_changes",
    "rho_scenarios",
    "CORRELATION_YEARS",
    "CalibrationUnavailable",
    "HestonHullWhiteFit",
    "RatesCorrelation",
    "calibrate",
    "historical_spot_rate_correlation",
    "rho_variance_warning",
]
