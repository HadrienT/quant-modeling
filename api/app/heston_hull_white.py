"""Heston under Hull-White rates (model='heston_hull_white', issue 616):
Heston's five parameters fitted to the stored surface given the Hull-White
rates and the two rates correlations, the script then priced by the C++
model models/hybrid/heston_hull_white_sim_model.hpp (CPU, QE variance).

The fit is calibrate_heston's (the same SVI targets as stochastic_vol.py,
Levenberg-Marquardt on COS prices) with each quote priced by Grzelak and
Oosterlee's H1-HW approximation (SIAM J. Financial Math. 2, 2011): under
Hull-White a call is P(0, T) E^T[(F_T - K)^+], the bond's own variance and
its covariance with the stock enter the forward's law, so the Heston
variance fitted with stochastic rates is lower than the deterministic-rate
fit's at long maturities. H1-HW replaces sqrt(v) by its mean in the
equity-rates and variance-rates cross terms: exact with both correlations
at zero, an approximation otherwise (testHestonHullWhite.cpp measures it
against the Monte-Carlo model: within 0.4 % in price, the rho_{v,r}
coupling 8 to 16 % weaker).

The correlations, each with its source:
- rho_{S,r} (`hull_white.rho`): typed, 0 by default -- no traded instrument
  implies it -- or, with `hull_white.rho_historical`, the historical
  estimate the xVA page uses (weekly log returns of the ticker against
  weekly changes of the 5-year Treasury yield over xva_fx.CORRELATION_YEARS
  years, with its 95 % interval; xva_equity._correlation);
- rho_{v,r} (`hull_white.rho_variance`): typed, 0 by default. Its history
  would need the variance's own history, which no stored series gives
  (realised variance is a noisy proxy of v; the stored option chains are
  snapshots, not a history of v0): zero is also the case where H1-HW is
  exact.

The fit is cached in process on (the surface's store key, a, sigma_r,
rho_{S,r}, rho_{v,r}): a few seconds, repeated for every price otherwise.
"""

from __future__ import annotations

import time
from dataclasses import dataclass
from datetime import date
from typing import Dict, Optional, Tuple

import quantmodeling as qm

from .keyed_cache import KeyedCache
from .market_snapshot import LocalVolMarket
from .stochastic_vol import (
    HESTON_KEYS,
    MAX_IV_RMSE,
    MIN_TTM,
    CalibrationUnavailable,
    heston_targets,
    store_key,
)
from .telemetry import tracer

_CACHE_SIZE = 16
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
        est, start, end = xva_equity._correlation(ticker, as_of)  # noqa: SLF001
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
        raise CalibrationUnavailable(
            f"the {market.ticker} surface of {market.valuation_date.isoformat()} "
            f"has fewer than two maturities beyond {MIN_TTM:g} years: not enough "
            "term structure to fit Heston"
        )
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
    "CalibrationUnavailable",
    "HestonHullWhiteFit",
    "RatesCorrelation",
    "calibrate",
    "historical_spot_rate_correlation",
]
