"""The second currency of the xVA page: a EUR rate model and the EUR/USD
exchange rate, on market data (blueprint/wp/23-xva.md §14.15, lot X10).

Everything is read from the store, with no fallback:

- the **Euribor swap curve** and the **EUR swaption vols** Hull-White is
  calibrated on, from the trades DTCC publishes, exactly as the USD ones
  (`swaption_market`). One curve both discounts and projects, unless two are
  asked for (#154 M6): the **€STR** swaps then discount, and the Euribor swaps
  give the curve the floating coupons are read on;
- the **spot**, the ECB's euro reference rate;
- the **volatility of the exchange rate**, from the at-the-money straddles
  traded on EUR/USD (`fx_option_market`): the model's spot volatility is the
  one that gives the option of the calibration expiry its market volatility;
- the three **correlations** — between the two rates, and of each with the
  exchange rate — which no free market price implies: they are historical
  estimates on weekly changes, each with its confidence interval, and are
  shown as estimates.
"""

from __future__ import annotations

import math
from dataclasses import dataclass, replace
from datetime import date, timedelta
from typing import Dict, List, Optional, Tuple

import pandas as pd
import quantmodeling as qm

from . import (
    cancellation,
    db,
    fx,
    fx_option_market,
    rates_derivatives,
    spot_volatility,
    swaption_market,
)

DOMESTIC = "USD"
FOREIGN = "EUR"
#: The swap EUR swaptions are written on, as DTCC names it.
EURIBOR_SWAP = "NA/Swap Fxd Flt EUR"
CURVE_LABEL = "EUR Euribor"
#: The overnight swaps on €STR, as DTCC names them: the discount curve, when two
#: curves are asked for.
ESTR_SWAP = "NA/Swap OIS EUR"
DISCOUNT_CURVE_LABEL = "EUR €STR"
#: The pair as DTCC names it.
PAIR = "EUR USD"
#: The spot volatility is calibrated on the longest expiry with at least this
#: many straddles behind it.
MIN_CALIBRATION_STRADDLES = 10
#: EUR swaption vol points below which the euro rate model is not calibrated.
MIN_VOL_POINTS = 3
#: How far back the EUR swaptions are read when the usual window gives too few on
#: every day allowed, as over Christmas and New Year (#1028).
LONGEST_WINDOW_DAYS = 21
#: Rate series the correlations are estimated on: five-year yields, the
#: middle of the curve the trades live on.
USD_RATE_SERIES = "DGS5"
EUR_RATE_SERIES = "EUR.AAA_SPOT_5Y"
CORRELATION_YEARS = 3
_MIN_WEEKS = 52


class TwoCurrencyUnavailable(RuntimeError):
    """An input the two-currency model needs is not in the store."""


@dataclass(frozen=True)
class ForeignRates:
    as_of: date
    label: str
    times: List[float]
    dfs: List[float]
    mean_reversion: float
    sigma: float
    rmse_bp: float
    vol_points: int
    swaption_trades: int
    #: What the curve and the model were built from: the par swap rates
    #: (tenor, rate), the swaption vols (expiry, tenor, normal vol), and the
    #: number of trades behind each vol, in the same order.
    quotes: List[Tuple[float, float]]
    vols: List[Tuple[float, float, float]]
    vol_trades: List[int]
    #: False when the fit stopped at a bound of the mean reversion.
    mean_reversion_free: bool
    #: With two curves, `times` and `dfs` are the €STR curve and this is the one
    #: Euribor is read on; None when the Euribor curve does both.
    projection: Optional[Tuple[List[float], List[float]]] = None
    #: Where the €STR curve comes from, with two curves.
    discount_label: Optional[str] = None
    #: The last €STR tenor, with two curves: nothing much longer has a price.
    discount_end: Optional[float] = None
    #: True when longer Euribor swaps were left out for want of a discount curve.
    swaps_left_out: bool = False
    #: Where the swaption window starts when it had to be longer than usual.
    long_window_start: Optional[date] = None

    def index_curve(self) -> Tuple[List[float], List[float]]:
        """The curve the floating coupons are read on."""
        return (
            self.projection if self.projection is not None else (self.times, self.dfs)
        )


@dataclass(frozen=True)
class Estimate:
    """A historical correlation with its 95 % confidence interval."""

    value: float
    low: float
    high: float
    weeks: int


@dataclass(frozen=True)
class Correlations:
    """The three of the two-currency model, and the weeks they rest on."""

    domestic_foreign: Estimate
    domestic_fx: Estimate
    foreign_fx: Estimate
    start: date
    end: date


@dataclass(frozen=True)
class FxVolatility:
    expiry: float
    market: float
    low: float
    high: float
    straddles: int
    model: float


@dataclass(frozen=True)
class TwoCurrencyMarket:
    rates: ForeignRates
    spot: float
    spot_as_of: date
    spot_volatility: float
    calibration_expiry: float
    fx_volatilities: List[FxVolatility]
    fx_window_start: date
    domestic_foreign: Estimate
    domestic_fx: Estimate
    foreign_fx: Estimate
    correlation_start: date
    correlation_end: date
    #: One volatility per period, when the request asks for it.
    term_structure: Optional[spot_volatility.TermStructure] = None

    def with_term_structure(
        self, usd_hull_white: Tuple[float, float]
    ) -> "TwoCurrencyMarket":
        """The same market with the volatility of the exchange rate fitted to
        every expiry with enough straddles to calibrate on."""
        quotes = [
            spot_volatility.Quote(v.expiry, v.market)
            for v in sorted(self.fx_volatilities, key=lambda v: v.expiry)
            if v.straddles >= MIN_CALIBRATION_STRADDLES
        ]
        hull_white = (self.rates.mean_reversion, self.rates.sigma)
        try:
            fitted = spot_volatility.fit(
                usd_hull_white, hull_white, self.correlations(), quotes
            )
            model = qm.cross_currency_fx_volatility_curve(
                usd_hull_white,
                hull_white,
                self.correlations(),
                fitted.quotes,
                [v.expiry for v in self.fx_volatilities],
            )["implied_volatilities"]
        except RuntimeError as exc:
            raise TwoCurrencyUnavailable(str(exc)) from exc
        return replace(
            self,
            spot_volatility=fitted.average(),
            calibration_expiry=fitted.quotes[-1][0],
            fx_volatilities=[
                replace(v, model=m)
                for v, m in zip(self.fx_volatilities, model, strict=True)
            ],
            term_structure=fitted,
        )

    def correlations(self) -> Tuple[float, float, float]:
        return (
            self.domestic_foreign.value,
            self.domestic_fx.value,
            self.foreign_fx.value,
        )

    def discount(self, t: float) -> float:
        """P_EUR(0, t) on the curve the engine uses: a constant forward rate
        before the first pillar."""
        return qm.rate_curve_discount_factors(self.rates.times, self.rates.dfs, [t])[0]

    def argument(self) -> dict:
        """What qm.xva_netting_set takes as `foreign`."""
        out = {
            "currency": FOREIGN,
            "domestic_currency": DOMESTIC,
            "discount_times": self.rates.times,
            "discount_factors": self.rates.dfs,
            "hull_white": (self.rates.mean_reversion, self.rates.sigma),
            "spot": self.spot,
            "fx_volatility": (
                self.spot_volatility
                if self.term_structure is None
                else self.term_structure.periods
            ),
            "correlations": self.correlations(),
        }
        if self.rates.projection is not None:
            out["projection_times"], out["projection_factors"] = self.rates.projection
        return out


def _window(day: date, length: int = rates_derivatives.MARKET_WINDOW_DAYS) -> date:
    """The first day whose trades a market of `day` is calibrated on."""
    return day - timedelta(days=length)


def _euro_vols(
    as_of: date,
    trades: List[db.SwaptionTrade],
    euribor: Dict[date, List[db.SwapRate]],
    estr: Optional[Dict[date, List[db.SwapRate]]],
    longest: int = rates_derivatives.MARKET_WINDOW_DAYS,
) -> Tuple[swaption_market.VolGrid, date]:
    """The EUR swaption vols of `as_of` and the first day of their window, from
    `trades` and curves that may cover more days. The window is the usual one; when
    it gives too few points, the shortest one that gives enough, up to `longest`
    days."""
    for length in range(rates_derivatives.MARKET_WINDOW_DAYS, longest + 1):
        start = _window(as_of, length)
        grid = swaption_market.atm_normal_vols(
            [t for t in trades if start <= t.report_date <= as_of], euribor, estr
        )
        if len(grid.points) >= MIN_VOL_POINTS:
            break
    return grid, start


def common_day(
    as_of: date, today: Optional[date], two_curves: bool = False
) -> Tuple[date, Optional[str]]:
    """The latest day, up to `as_of`, a netting set in both currencies can be valued
    on, and what `as_of` lacks when it is an earlier one. The day needs every swap
    curve (SOFR, Euribor and, with `two_curves`, €STR) and enough EUR swaptions in
    its window to calibrate the euro rate. Around Christmas neither is a given:
    dollar trades and no euro one on 2026-12-24 (#1014), nine EUR swaptions from
    the 24th to the 28th (#1028). No older than a dollar curve may be. When no day has
    enough swaptions, the latest one with every curve, on a longer window."""
    oldest = (today or date.today()) - timedelta(
        days=rates_derivatives.MARKET_STALE_AFTER_DAYS
    )
    needed = {"SOFR": rates_derivatives.SOFR_SWAP, "Euribor": EURIBOR_SWAP}
    if two_curves:
        needed["€STR"] = ESTR_SWAP
    # From the start of the longest window: its trades are priced on these curves.
    first = _window(oldest, LONGEST_WINDOW_DAYS)
    curves = {
        name: {
            d: rates
            for d, rates in db.dtcc_swap_curves(product, first).items()
            if len(rates) >= 5 and d <= as_of
        }
        for name, product in needed.items()
    }
    days = {name: {d for d in found if d >= oldest} for name, found in curves.items()}
    common = set.intersection(*days.values())
    if not common:
        names = " and ".join(
            f"{name} ({max(found).isoformat() if found else 'none'})"
            for name, found in days.items()
        )
        raise TwoCurrencyUnavailable(
            f"No day since {oldest.isoformat()} has every swap curve this netting set "
            f"needs; the latest of each: {names} (run data-ingest's dtcc-swap-rates "
            "source)"
        )
    trades = db.dtcc_swaption_trades(EURIBOR_SWAP, first)
    euro = (trades, curves["Euribor"], curves.get("€STR"))
    for day in sorted(common, reverse=True):
        grid, _ = _euro_vols(day, *euro)
        if len(grid.points) >= MIN_VOL_POINTS:
            if day == as_of:
                return day, None
            if as_of not in common:
                return day, "a euro swap curve is missing"
            return day, "too few euro swaptions can be used to calibrate its rate model"
    latest = max(common)
    grid, start = _euro_vols(latest, *euro, LONGEST_WINDOW_DAYS)
    if len(grid.points) >= MIN_VOL_POINTS:
        return latest, None if latest == as_of else "a euro swap curve is missing"
    raise TwoCurrencyUnavailable(
        f"No day since {oldest.isoformat()} has enough usable EUR swaptions to calibrate "
        f"a model in the {rates_derivatives.MARKET_WINDOW_DAYS} days before it: "
        f"{MIN_VOL_POINTS} vol points are needed. Even those traded from "
        f"{start.isoformat()} to {latest.isoformat()}, the last day with every curve, "
        f"give {len(grid.points)}"
    )


def _estr_curves(as_of: date, since: date) -> Dict[date, List[db.SwapRate]]:
    """The days of the window with a €STR swap curve; `as_of` must be one."""
    curves = {
        d: rates
        for d, rates in db.dtcc_swap_curves(ESTR_SWAP, since).items()
        if len(rates) >= 5 and d <= as_of
    }
    if as_of not in curves:
        raise TwoCurrencyUnavailable(
            f"No €STR swap curve for {as_of.isoformat()} in the store (run "
            "data-ingest's dtcc-swap-rates source): without it the euro side has "
            "one curve, Euribor's"
        )
    return curves


def _foreign_rates(as_of: date, two_curves: bool = False) -> ForeignRates:
    """The Euribor curve of `as_of` and Hull-White calibrated on the EUR
    swaptions of the window before it; discounted on €STR with `two_curves`."""
    first = _window(as_of, LONGEST_WINDOW_DAYS)
    curves = db.dtcc_swap_curves(EURIBOR_SWAP, first)
    complete = {
        d: rates for d, rates in curves.items() if len(rates) >= 5 and d <= as_of
    }
    if as_of not in complete:
        raise TwoCurrencyUnavailable(
            f"No Euribor swap curve for {as_of.isoformat()} in the store (run "
            "data-ingest's dtcc-swap-rates source)"
        )
    estr = _estr_curves(as_of, first) if two_curves else None
    trades = [
        t
        for t in db.dtcc_swaption_trades(EURIBOR_SWAP, first)
        if t.report_date <= as_of
    ]
    grid, window_start = _euro_vols(as_of, trades, complete, estr, LONGEST_WINDOW_DAYS)
    if len(grid.points) < MIN_VOL_POINTS:
        raise TwoCurrencyUnavailable(
            f"Only {len(grid.points)} EUR swaption vol points could be built from the "
            f"{len(trades)} trades reported since {window_start.isoformat()}: not "
            "enough to calibrate a model"
        )
    quotes = [(float(r.tenor_years), r.rate) for r in complete[as_of]]
    discounting = quotes
    discount_end, swaps_left_out = None, False
    if estr is not None:
        discounting = [(float(r.tenor_years), r.rate) for r in estr[as_of]]
        # A Euribor swap longer than every €STR swap has no discount curve.
        discount_end = discounting[-1][0]
        swaps_left_out = quotes[-1][0] > discount_end + 1.0
        quotes = [q for q in quotes if q[0] <= discount_end + 1.0]
    curve = qm.bootstrap_ois_curve([], discounting)
    t, d = list(curve["times"]), list(curve["discount_factors"])
    projection = (
        swaption_market.projection_curve(t, d, quotes) if estr is not None else None
    )
    vols = [(p.expiry, float(p.tenor), p.normal_vol) for p in grid.points]
    hw = cancellation.stoppable(
        qm.calibrate_hull_white, t, d, *(projection or (t, d)), vols, 1, 1, None
    )
    return ForeignRates(
        as_of,
        f"{CURVE_LABEL}, from the swaps and swaptions traded and published by DTCC: "
        f"swap curve of {as_of.isoformat()}, swaption vols from {grid.trades_used} "
        f"trades since {window_start.isoformat()}. Medians of trades, not dealer quotes.",
        t,
        d,
        hw["mean_reversion"],
        hw["sigma"],
        hw["rmse_bp"],
        len(vols),
        grid.trades_used,
        quotes,
        vols,
        [p.trades for p in grid.points],
        hw["mean_reversion_free"],
        projection,
        (
            f"{DISCOUNT_CURVE_LABEL}, from the overnight swaps traded and published by "
            f"DTCC: swap curve of {as_of.isoformat()}. Medians of trades, not dealer "
            "quotes."
            if estr is not None
            else None
        ),
        discount_end,
        swaps_left_out,
        window_start if window_start < _window(as_of) else None,
    )


def _weekly(series: pd.Series, as_of: date) -> pd.Series:
    """The last observation of each week ending Friday, on observations up to
    `as_of` only. The week holding `as_of` is labelled `as_of` rather than
    its Friday (#715): resample's label is the bin's end, a date the data
    never reached, which made a window read as ending after the as-of date."""
    s = series.sort_index()
    s.index = pd.to_datetime(s.index)
    cutoff = pd.Timestamp(as_of)
    s = s[s.index <= cutoff]
    weekly = s.resample("W-FRI").last().dropna()
    weekly.index = weekly.index.map(lambda d: min(d, cutoff))
    return weekly


def _correlation(a: pd.Series, b: pd.Series) -> Estimate:
    """Pearson correlation of two series of weekly changes on their common
    weeks, with the 95 % interval of the Fisher transform."""
    joined = pd.concat([a, b], axis=1, join="inner").dropna()
    n = len(joined)
    if n < _MIN_WEEKS:
        raise TwoCurrencyUnavailable(
            f"Only {n} common weeks of history to estimate a correlation on: too few"
        )
    rho = float(joined.iloc[:, 0].corr(joined.iloc[:, 1]))
    z = math.atanh(max(min(rho, 0.999999), -0.999999))
    half = 1.959964 / math.sqrt(n - 3)
    return Estimate(rho, math.tanh(z - half), math.tanh(z + half), n)


def weekly_changes(as_of: date) -> Tuple[pd.Series, pd.Series, pd.Series]:
    """Weekly changes of the dollar rate, of the euro rate and of the logarithm
    of the exchange rate, up to `as_of`."""
    since = as_of - timedelta(days=365 * CORRELATION_YEARS)
    usd = db.fred_series(USD_RATE_SERIES, since)
    eur_rows = db.rates_history("intl", EUR_RATE_SERIES, since)
    try:
        spot = fx.pair_history(FOREIGN, DOMESTIC, since)
    except fx.FxUnavailable as exc:
        raise TwoCurrencyUnavailable(str(exc)) from exc
    if usd.empty or not eur_rows:
        raise TwoCurrencyUnavailable(
            f"No history of {USD_RATE_SERIES} or {EUR_RATE_SERIES} in the store to "
            "estimate the correlations on (data-ingest's fred-macro and intl-rates)"
        )
    eur = pd.Series([v for _, v in eur_rows], index=[d for d, _ in eur_rows])
    # Rates move by differences, the exchange rate by log returns.
    # Every series is cut at as_of (#715: the EUR rate and the exchange rate
    # were not, so a past as_of read the weeks after it).
    d_usd = _weekly(usd, as_of).diff().dropna()
    d_eur = _weekly(eur, as_of).diff().dropna()
    d_fx = _weekly(spot, as_of).map(math.log).diff().dropna()
    return d_usd, d_eur, d_fx


def weekly_levels(
    domestic_series: str, foreign_series: str, since: date, as_of: date
) -> pd.DataFrame:
    """The two rates (decimals) and the exchange rate (dollars per euro) at the
    end of each complete week up to `as_of`, one column each, without a gap: the
    weeks after the last one that misses an observation, because the estimate
    assumes steps of one length."""
    eur_rows = db.rates_history("intl", foreign_series, since)
    usd = db.fred_series(domestic_series, since)
    try:
        spot = fx.pair_history(FOREIGN, DOMESTIC, since)
    except fx.FxUnavailable as exc:
        raise TwoCurrencyUnavailable(str(exc)) from exc
    if usd.empty or not eur_rows:
        raise TwoCurrencyUnavailable(
            f"no history of {domestic_series} or {foreign_series} in the store "
            "(data-ingest's fred-macro and intl-rates)"
        )
    eur = pd.Series([v for _, v in eur_rows], index=[d for d, _ in eur_rows])
    weekly = [
        # _weekly labels the week in progress `as_of`: only whole weeks here,
        # because the estimate assumes steps of one length.
        w[w.index.dayofweek == 4]
        for w in (
            _weekly(usd, as_of) / 100.0,
            _weekly(eur, as_of) / 100.0,
            _weekly(spot, as_of),
        )
    ]
    levels = pd.concat(weekly, axis=1, join="inner").dropna().sort_index()
    levels.columns = ["domestic", "foreign", "spot"]
    gaps = levels.index.to_series().diff() > pd.Timedelta(days=7)
    if gaps.any():
        levels = levels[levels.index >= gaps[gaps].index[-1]]
    return levels


def _correlations(as_of: date) -> Correlations:
    """The exchange rate is in dollars per euro: a positive correlation with
    the dollar rate means the euro rises when dollar rates do."""
    d_usd, d_eur, d_fx = weekly_changes(as_of)
    rates_together = _correlation(d_usd, d_eur)
    common = pd.concat([d_usd, d_eur, d_fx], axis=1, join="inner").dropna()
    return Correlations(
        rates_together,
        _correlation(d_usd, d_fx),
        _correlation(d_eur, d_fx),
        common.index[0].date(),
        common.index[-1].date(),
    )


def market(
    as_of: date,
    usd_times: List[float],
    usd_dfs: List[float],
    usd_hull_white: Tuple[float, float],
    correlations: Optional[Correlations] = None,
    two_curves: bool = False,
) -> TwoCurrencyMarket:
    """The EUR side and the exchange rate on the date of the USD curve.
    `correlations`: those to calibrate with, when the netting set holds shares
    too and all of them come from one sample (xva_equity.beside_currency).
    `two_curves`: the euro side discounts on €STR and projects on Euribor.

    No fallback: a missing curve, too few swaptions or straddles, or too
    short a history is an explicit TwoCurrencyUnavailable.
    """
    rates = _foreign_rates(as_of, two_curves)
    try:
        history = fx.pair_history(FOREIGN, DOMESTIC, as_of - timedelta(days=60))
    except fx.FxUnavailable as exc:
        raise TwoCurrencyUnavailable(str(exc)) from exc
    history = history[[d <= as_of for d in history.index]]
    if history.empty:
        raise TwoCurrencyUnavailable("No EUR/USD reference rate in the store")
    spot_as_of = history.index[-1]
    if (as_of - spot_as_of).days > rates_derivatives.MARKET_STALE_AFTER_DAYS:
        raise TwoCurrencyUnavailable(
            f"The latest EUR/USD reference rate is from {spot_as_of.isoformat()}: "
            "data-ingest's ecb-fx source has not run"
        )
    spots: Dict[date, float] = {d: float(v) for d, v in history.items()}

    window_start = as_of - timedelta(days=rates_derivatives.MARKET_WINDOW_DAYS)
    trades = [
        t
        for t in db.dtcc_fx_option_trades(PAIR, window_start)
        if t.report_date <= as_of
    ]
    grid = fx_option_market.atm_volatilities(
        trades,
        FOREIGN,
        DOMESTIC,
        spots,
        lambda t: qm.rate_curve_discount_factors(usd_times, usd_dfs, [t])[0],
    )
    liquid = [p for p in grid.points if p.trades >= MIN_CALIBRATION_STRADDLES]
    if not liquid:
        raise TwoCurrencyUnavailable(
            f"No EUR/USD expiry with {MIN_CALIBRATION_STRADDLES} at-the-money straddles "
            f"among the {len(trades)} option trades reported since "
            f"{window_start.isoformat()} (run data-ingest's dtcc-fx-options source)"
        )
    target = max(liquid, key=lambda p: p.expiry)

    found = correlations if correlations is not None else _correlations(as_of)
    rho = (
        found.domestic_foreign.value,
        found.domestic_fx.value,
        found.foreign_fx.value,
    )
    try:
        fit = qm.cross_currency_fx_volatility(
            usd_hull_white,
            (rates.mean_reversion, rates.sigma),
            rho,
            target.expiry,
            target.volatility,
            [p.expiry for p in grid.points],
        )
    except RuntimeError as exc:
        raise TwoCurrencyUnavailable(str(exc)) from exc
    return TwoCurrencyMarket(
        rates=rates,
        spot=float(history.iloc[-1]),
        spot_as_of=spot_as_of,
        spot_volatility=fit["spot_volatility"],
        calibration_expiry=target.expiry,
        fx_volatilities=[
            FxVolatility(p.expiry, p.volatility, p.low, p.high, p.trades, model)
            for p, model in zip(grid.points, fit["implied_volatilities"])
        ],
        fx_window_start=window_start,
        domestic_foreign=found.domestic_foreign,
        domestic_fx=found.domestic_fx,
        foreign_fx=found.foreign_fx,
        correlation_start=found.start,
        correlation_end=found.end,
    )


def par_coupon(times: List[float], dfs: List[float], maturity: float) -> float:
    """The annual coupon that makes a bond of this curve worth par."""
    years = [float(k) for k in range(1, int(round(maturity)) + 1)]
    discounts = qm.rate_curve_discount_factors(times, dfs, years)
    return (1.0 - discounts[-1]) / sum(discounts)
