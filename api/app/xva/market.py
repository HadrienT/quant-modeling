"""Market inputs of the computation: rates, credit curves, historical dynamics."""

from __future__ import annotations

from dataclasses import dataclass
from datetime import date
from typing import TYPE_CHECKING, List, Optional, Sequence, Tuple

import pandas as pd
import quantmodeling as qm

from .. import cancellation, credit, db, issuer_credit, rates_derivatives, xva_fx

if TYPE_CHECKING:  # pragma: no cover — xva_equity imports the portfolio modules
    pass
from ..xva_schemas import (
    CreditInput,
    HistoricalCurrencies,
    HistoricalDynamics,
    HistoricalRate,
    StressWindow,
    XvaRequest,
)
from .base import (
    CREDIT_HISTORY_SERIES,
    FOREIGN_HISTORY_SERIES,
    HISTORY_SERIES,
    HISTORY_SINCE,
    XvaUnavailable,
    _BUSINESS_DAYS,
)
from . import issuers
from .demos import _RATING_SERIES


@dataclass(frozen=True)
class _Rates:
    as_of: date
    label: str
    times: List[float]
    dfs: List[float]
    mean_reversion: float
    sigma: float
    rmse_bp: float
    vol_points: int
    swaption_trades: int
    quotes: List[Tuple[float, float]]
    vols: List[Tuple[float, float, float]]
    #: The number of trades behind each of `vols`, in the same order.
    vol_trades: List[int]
    #: False when the fit stopped at a bound of the mean reversion.
    mean_reversion_free: bool


def _rates_market(today: Optional[date]) -> _Rates:
    try:
        m = rates_derivatives.market_request(today)
    except rates_derivatives.RatesMarketUnavailable as exc:
        raise XvaUnavailable(str(exc)) from exc
    quotes = [(q["tenor"], q["rate"]) for q in m["ois"]]
    vols = [(v["expiry"], v["tenor"], v["normal_vol"]) for v in m["swaption_vols"]]
    behind = {(v["expiry"], v["tenor"]): v["trades"] for v in m["market_vols"]}
    curve = qm.bootstrap_ois_curve([], quotes)
    t, d = curve["times"], curve["discount_factors"]
    hw = cancellation.stoppable(qm.calibrate_hull_white, t, d, t, d, vols, 1, 1, None)
    return _Rates(
        m["as_of"],
        m["label"],
        list(t),
        list(d),
        hw["mean_reversion"],
        hw["sigma"],
        hw["rmse_bp"],
        len(vols),
        m["trades_used"],
        quotes,
        vols,
        [behind[(expiry, tenor)] for expiry, tenor, _ in vols],
        hw["mean_reversion_free"],
    )


def _credit(
    rating: str, recovery: float, rates: _Rates, warnings: List[str]
) -> CreditInput:
    """The flat hazard rate that reprices a five-year CDS at the rating's
    spread, as on the credit page."""
    snap = db.rates_curve_snapshot("fred", list(_RATING_SERIES.values()))
    if snap is None:
        raise XvaUnavailable(
            "No date on which every ICE BofA rating spread is in the store "
            "(run data-ingest's fred-macro source)"
        )
    as_of, values = snap
    stale = credit.staleness_warning(as_of, "credit spreads by rating")
    if stale and stale not in warnings:
        warnings.append(stale)
    spread = values[_RATING_SERIES[rating]] / 100.0
    boot = qm.bootstrap_credit_curve(
        [(credit.RATING_HAZARD_MATURITY, spread)], rates.times, rates.dfs, recovery
    )
    return CreditInput(
        rating=rating, spread=spread, hazard=boot["hazards"][0], as_of=as_of
    )


def _party(
    rating: str,
    key: Optional[str],
    recovery: float,
    rates: _Rates,
    warnings: List[str],
    today: Optional[date],
) -> CreditInput:
    """The credit curve of one party: its rating's or, when the request names an
    issuer, the one of its CDS. An issuer without a usable one is given its
    rating's, and the answer says why."""
    if key is None:
        return _credit(rating, recovery, rates, warnings)
    issuer = issuers.find(key)
    try:
        return issuers.cds_curve(issuer, rating, recovery, today)
    except issuer_credit.IssuerCurveUnavailable as exc:
        proxy = _credit(rating, recovery, rates, warnings)
        return proxy.model_copy(update={"issuer": issuer.name, "not_cds": str(exc)})


def _hazard_curve(
    party: CreditInput, horizon: List[float]
) -> Tuple[List[float], List[float]]:
    if party.source == "cds":
        return party.times, party.hazards
    return horizon, [party.hazard]


def _spreads(
    party: CreditInput, tenors: Sequence[float], rates: _Rates, recovery: float
) -> List[Tuple[float, float]]:
    """The spread quoted at each tenor: the same at all of them for a rating, the
    par spreads of the curve for CDS."""
    if party.source == "rating":
        return [(t, party.spread) for t in tenors]
    discount = (rates.times, rates.dfs)
    return [
        (t, issuers.par_spread(party.times, party.hazards, t, discount, recovery))
        for t in tenors
    ]


def _credit_warning(counterparty: CreditInput, own: CreditInput) -> str:
    """What the two credit curves are, and that two methods do not compare."""
    if counterparty.issuer is None and own.issuer is None:
        return (
            "Counterparty and own credit curves are rating proxies built from bond "
            "spreads (ICE BofA indices), not CDS quotes of a name"
        )

    def said(who: str, c: CreditInput) -> str:
        if c.source == "cds":
            return (
                f"The credit curve of {who}, {c.issuer}, is built from "
                f"{sum(q.trades for q in c.quotes)} CDS trades published by DTCC up "
                f"to {c.as_of.isoformat()}: medians of trades, not dealer quotes, "
                f"with the spread held flat after {c.quotes[-1].maturity.year}"
            )
        named = f", {c.issuer}," if c.issuer else ""
        why = f" ({c.not_cds})" if c.not_cds else ""
        return (
            f"The credit curve of {who}{named} is the proxy of the rating "
            f"{c.rating}, from bond spreads{why}"
        )

    text = f"{said('the counterparty', counterparty)}. {said('the bank', own)}"
    if counterparty.source != own.source:
        text += (
            ". One party is on CDS and the other on bond spreads, which hold a "
            "liquidity premium as well: the CVA and the DVA are not on one scale"
        )
    return text


def _historical(req: XvaRequest) -> HistoricalDynamics:
    series = db.fred_series(HISTORY_SERIES, HISTORY_SINCE)
    if len(series) < 500:
        raise XvaUnavailable(
            f"The history of {HISTORY_SERIES} is not in the store "
            "(run data-ingest's fred-macro source with --full)"
        )
    values = [float(v) / 100.0 for v in series.to_list()]
    dt = 1.0 / _BUSINESS_DAYS
    sigma = qm.estimate_historical_volatility(values, dt)
    a = theta = a_error = theta_error = None
    try:
        e = qm.estimate_historical_rate_dynamics(values, dt)
        a, theta, sigma = e["mean_reversion"], e["long_run_rate"], e["sigma"]
        a_error, theta_error = (
            e["mean_reversion_std_error"],
            e["long_run_rate_std_error"],
        )
    except RuntimeError:
        pass  # no measurable mean reversion: a and θ must come from the request
    h = req.historical
    if (a is None and h.mean_reversion is None) or (
        theta is None and h.long_run_rate is None
    ):
        raise XvaUnavailable(
            f"No mean reversion can be measured on {HISTORY_SERIES} since "
            f"{HISTORY_SINCE.isoformat()}: set the mean reversion and the long-run rate"
        )
    overridden = [
        name
        for name, given in (
            ("mean_reversion", h.mean_reversion),
            ("long_run_rate", h.long_run_rate),
            ("sigma", h.sigma),
        )
        if given is not None
    ]
    return HistoricalDynamics(
        mean_reversion=h.mean_reversion if h.mean_reversion is not None else a,
        long_run_rate=h.long_run_rate if h.long_run_rate is not None else theta,
        sigma=h.sigma if h.sigma is not None else sigma,
        estimated_mean_reversion=a,
        estimated_long_run_rate=theta,
        estimated_sigma=sigma,
        mean_reversion_std_error=a_error,
        long_run_rate_std_error=theta_error,
        series=HISTORY_SERIES,
        since=series.index[0].date(),
        observations=len(values),
        overridden=overridden,
    )


#: Fewer weeks than this do not tell how a rate moves: five years.
_MIN_HISTORY_WEEKS = 260
_WEEK = 7.0 / 365.25


def _historical_rate(
    currency: str, series: str, estimate: dict, given: dict, prefix: str
) -> HistoricalRate:
    """One short rate: its estimate, with what the request sets in its place."""
    reverts = estimate["mean_reverting"]
    a, theta, sigma = (
        given[prefix + "mean_reversion"],
        given[prefix + "long_run_rate"],
        given[prefix + "sigma"],
    )
    if not reverts and (a is None) != (theta is None):
        raise xva_fx.TwoCurrencyUnavailable(
            f"the history of {series} shows no mean reversion, so neither its speed "
            f"nor its level can be estimated: set both `{prefix}mean_reversion` and "
            f"`{prefix}long_run_rate`, or neither"
        )
    if reverts:
        a = estimate["mean_reversion"] if a is None else a
        theta = estimate["long_run_rate"] if theta is None else theta

    def estimated(name: str) -> Optional[float]:
        return estimate[name] if reverts else None

    return HistoricalRate(
        currency=currency,
        series=series,
        mean_reversion=0.0 if a is None else a,
        long_run_rate=theta,
        sigma=estimate["sigma"] if sigma is None else sigma,
        estimated_mean_reversion=estimated("mean_reversion"),
        estimated_long_run_rate=estimated("long_run_rate"),
        estimated_sigma=estimate["sigma"],
        mean_reversion_std_error=estimated("mean_reversion_std_error"),
        long_run_rate_std_error=estimated("long_run_rate_std_error"),
        sigma_std_error=estimate["sigma_std_error"],
    )


def _historical_currencies(req: XvaRequest, as_of: date) -> HistoricalCurrencies:
    """The two short rates and the exchange rate, estimated together on their
    common weeks up to `as_of` (#154 M2).

    The drift of the exchange rate is estimated and shown, but not used unless
    the request sets it: a sample says little about it, and "no change" is the
    forecast that models have failed to beat (Meese & Rogoff 1983)."""
    levels = xva_fx.weekly_levels(
        HISTORY_SERIES, FOREIGN_HISTORY_SERIES, HISTORY_SINCE, as_of
    )
    if len(levels) < _MIN_HISTORY_WEEKS:
        raise xva_fx.TwoCurrencyUnavailable(
            f"{HISTORY_SERIES}, {FOREIGN_HISTORY_SERIES} and EUR/USD have only "
            f"{len(levels)} common weeks in a row in the store up to "
            f"{as_of.isoformat()}, since their last gap if any, and it takes "
            f"{_MIN_HISTORY_WEEKS}"
        )
    try:
        e = qm.estimate_historical_currency_dynamics(
            levels["domestic"].to_list(),
            levels["foreign"].to_list(),
            levels["spot"].to_list(),
            _WEEK,
        )
    except RuntimeError as exc:
        raise xva_fx.TwoCurrencyUnavailable(str(exc)) from exc
    given = req.historical.model_dump()
    rho = e["correlations"]
    return HistoricalCurrencies(
        domestic=_historical_rate(
            xva_fx.DOMESTIC, HISTORY_SERIES, e["domestic"], given, ""
        ),
        foreign=_historical_rate(
            xva_fx.FOREIGN, FOREIGN_HISTORY_SERIES, e["foreign"], given, "foreign_"
        ),
        fx_drift=given["fx_drift"] or 0.0,
        estimated_fx_drift=e["spot_drift"],
        fx_drift_std_error=e["spot_drift_std_error"],
        fx_volatility=given["fx_volatility"] or e["spot_volatility"],
        estimated_fx_volatility=e["spot_volatility"],
        fx_volatility_std_error=e["spot_volatility_std_error"],
        correlation_rates=rho[0],
        correlation_domestic_fx=rho[1],
        correlation_foreign_fx=rho[2],
        since=levels.index[0].date(),
        until=levels.index[-1].date(),
        observations=len(levels),
        overridden=[name for name, value in given.items() if value is not None],
    )


def _currencies_argument(h: HistoricalCurrencies) -> dict:
    """What qm.xva_netting_set takes as `historical_currencies`."""
    domestic, foreign = (
        (r.mean_reversion, r.long_run_rate or 0.0, r.sigma)
        for r in (h.domestic, h.foreign)
    )
    return {
        "domestic": domestic,
        "foreign": foreign,
        "spot_drift": h.fx_drift,
        "spot_volatility": h.fx_volatility,
        "correlations": (
            h.correlation_rates,
            h.correlation_domestic_fx,
            h.correlation_foreign_fx,
        ),
    }


#: "Three years of data that include a period of stress" (CRE53.51).
_STRESS_YEARS = 3
#: Fewer daily observations than this is not three years of data.
_STRESS_OBSERVATIONS = 700


def _stress_window() -> Tuple[float, StressWindow]:
    """The realised volatility of the most volatile three years of the stored
    rate history during which credit spreads were increased, and the window.

    CRE53.51 asks for three years of data that include a period of stress to
    the credit spreads of the bank's counterparties, and lets corporate bond
    spreads stand for them. The spread is that of Moody's Baa yield over the
    ten-year Treasury, whose history is long; "increased" is read here as: on
    average over the window above its average since the history starts. Nothing
    is assumed when the store does not cover such a window: it is an error."""
    rates = db.fred_series(HISTORY_SERIES, HISTORY_SINCE)
    if len(rates) < _STRESS_OBSERVATIONS:
        raise XvaUnavailable(
            f"The history of {HISTORY_SERIES} in the store ({len(rates)} daily values) "
            f"does not cover {_STRESS_YEARS} years: no stress period can be estimated. "
            "Set the stressed volatility, or run data-ingest's fred-macro source "
            "with --full"
        )
    corporate, treasury = CREDIT_HISTORY_SERIES
    yields = db.fred_series(corporate, HISTORY_SINCE)
    spreads = (yields - db.fred_series(treasury, HISTORY_SINCE)).dropna()
    if len(spreads) < _STRESS_OBSERVATIONS:
        raise XvaUnavailable(
            f"The history of the credit spread {corporate} − {treasury} in the store "
            f"({len(spreads)} daily values) does not cover {_STRESS_YEARS} years: "
            "nothing says which period was one of credit stress. Set the stressed "
            "volatility, or run data-ingest's fred-macro source with --full"
        )
    long_run = float(spreads.mean())
    width = pd.DateOffset(years=_STRESS_YEARS)

    def volatility(window: pd.Series) -> float:
        values = [float(v) / 100.0 for v in window.to_list()]
        return qm.estimate_historical_volatility(values, 1.0 / _BUSINESS_DAYS)

    def ending(series: pd.Series, end: pd.Timestamp) -> pd.Series:
        return series[(series.index > end - width) & (series.index <= end)]

    best: Optional[Tuple[float, pd.Series, float]] = None
    # The windows that end with each month of the history, and the latest one.
    ends = rates.index.to_series().groupby(rates.index.to_period("M")).max()
    for end in ends:
        window, credit_window = ending(rates, end), ending(spreads, end)
        if min(len(window), len(credit_window)) < _STRESS_OBSERVATIONS:
            continue
        average = float(credit_window.mean())
        if not average > long_run:
            continue
        sigma = volatility(window)
        if best is None or sigma > best[0]:
            best = (sigma, window, average)
    if best is None:
        raise XvaUnavailable(
            f"The stored history, {rates.index[0].date()} to {rates.index[-1].date()}, "
            f"holds no {_STRESS_YEARS} years of {HISTORY_SERIES} during which the credit "
            f"spread {corporate} − {treasury} was above its average: it does not cover "
            "a stress period. Set the stressed volatility"
        )
    sigma, window, average = best
    return sigma, StressWindow(
        series=HISTORY_SERIES,
        start=window.index[0].date(),
        end=window.index[-1].date(),
        observations=len(window),
        spread_series=f"{corporate} − {treasury}",
        average_spread=average / 100.0,
        long_run_spread=long_run / 100.0,
        history_start=max(rates.index[0], spreads.index[0]).date(),
        recent_sigma=volatility(ending(rates, rates.index[-1])),
    )
