"""The shares of a netting set that holds equity options — what the exposure
engine needs of them beside the interest rate (blueprint/wp/23-xva.md, lot X14).

The engine simulates the share as it simulates a second currency: its price
is the "exchange rate", its dividend yield the "foreign rate", known and
constant (models/rates/cross_currency_hull_white.hpp, make_asset_model). So
the share is lognormal under a Hull-White interest rate, and correlated with
it. Everything is read from the store, with no fallback:

- the close and the dividend yield of the share (a missing yield is zero,
  and said);
- its volatility: the implied volatility of the day's smile at the strike
  and expiry of the option the model is calibrated on, or, when no option
  chain is stored for it, its realised volatility over 63 business days — a
  proxy, shown as such (the Portfolio page's own rule, portfolio_models.py);
- the smile of each expiry of its options, which are valued on it, each at its
  own implied volatility (option_smiles.py);
- its correlation with the interest rate: a historical estimate on weekly
  changes of the five-year Treasury yield and weekly log returns of the
  share, with its confidence interval. No traded price implies it;
- with several shares (§14.19), the correlation of each pair, estimated in the
  same way. All the correlations then come from the same weeks, those every
  series has: estimated on different ones, they could contradict each other
  (the matrix would not be positive);
- next to a second currency, the correlations of each share with the euro rate
  and with the exchange rate, and all the others again, on the weeks every
  series has, for the same reason (beside_currency).
"""

from __future__ import annotations

import math
from dataclasses import dataclass, field, replace
from datetime import date, timedelta
from itertools import combinations
from typing import Callable, List, Optional, Sequence, Tuple

import pandas as pd

from . import (
    db,
    option_smiles,
    portfolio_models,
    portfolio_valuation,
    spot_volatility,
    vol_smile,
    xva_fx,
)
from .portfolio_schemas import DerivativeSpec

#: The expiries of the smile the volatility is fitted to, when it may change
#: with time: the listed one nearest to each of these, up to the calibration
#: option's.
TERM_STRUCTURE_TENORS = (1 / 12, 0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 7.0)
#: Two expiries closer than this are one: over a few days the noise of two
#: volatilities is larger than the variance in between.
MIN_PERIOD = 1 / 24

#: A close older than this is not the price of the day.
STALE_AFTER_DAYS = 7


class EquityUnavailable(RuntimeError):
    """An input the share's model needs is not in the store."""


@dataclass(frozen=True)
class AssetMarket:
    ticker: str
    #: An index (or a fund on one), for the supervisory factor of SA-CCR.
    index: bool
    spot: float
    spot_as_of: date
    dividend_yield: float
    dividend_as_of: Optional[date]
    #: The Black volatility the model is calibrated to, and of which option.
    market_volatility: float
    volatility_source: str
    volatility_proxied: bool
    calibration_strike: float
    calibration_expiry: float
    correlation: xva_fx.Estimate
    correlation_start: date
    correlation_end: date
    #: The day's smile; None for a proxied volatility.
    smile: Optional[vol_smile.Smile] = field(default=None, repr=False, compare=False)
    #: One volatility per period, when the request asks for it.
    term_structure: Optional[spot_volatility.TermStructure] = None
    #: What its options are valued on, one per expiry that has a smile.
    option_smiles: Tuple[option_smiles.OptionSmile, ...] = ()

    def volatility_quotes(
        self, option_expiries: Sequence[float]
    ) -> List[spot_volatility.Quote]:
        """The smile at several expiries: the calibration option's, with its own
        volatility, those of the other trades of the netting set on the share,
        and listed ones near TERM_STRUCTURE_TENORS, up to the last trade's.

        Each is read at the strike as far from its forward, in proportion, as
        the calibration option's: along such strikes the variance of a surface
        without arbitrage does not fall (Gatheral & Jacquier 2014), which it may
        along a fixed strike. Without a smile there is one quote."""
        own = spot_volatility.Quote(
            self.calibration_expiry, self.market_volatility, self.calibration_strike
        )
        if self.smile is None:
            return [own]
        listed = self.smile.ttms
        last = max([own.expiry, *option_expiries])
        kept = [own.expiry]
        nearest = [min(listed, key=lambda t: abs(t - x)) for x in TERM_STRUCTURE_TENORS]
        # The options' own expiries first: those are the ones to reprice.
        for t in [*option_expiries, *nearest]:
            if (
                listed[0] <= t <= last
                and t >= MIN_PERIOD
                and all(abs(t - k) >= MIN_PERIOD for k in kept)
            ):
                kept.append(t)

        def forward(t: float) -> float:
            # The smile is held beyond its last expiry (Smile.implied_vol).
            return self.smile.forward(min(max(t, listed[0]), listed[-1]))

        moneyness = self.calibration_strike / forward(own.expiry)
        quotes = [own]
        for t in kept[1:]:
            strike = moneyness * forward(t)
            quotes.append(
                spot_volatility.Quote(t, self.smile.implied_vol(strike, t), strike)
            )
        return sorted(quotes, key=lambda q: q.expiry)


@dataclass(frozen=True)
class PairCorrelation:
    """The correlation of two shares of the netting set."""

    first: str
    second: str
    estimate: xva_fx.Estimate


@dataclass(frozen=True)
class CurrencyCorrelation:
    """How a share moves with the second currency of its netting set."""

    ticker: str
    #: With the euro interest rate, and with the exchange rate (dollars per
    #: euro: positive when the share rises with the euro).
    foreign_rate: xva_fx.Estimate
    fx: xva_fx.Estimate


@dataclass(frozen=True)
class EquityMarkets:
    """The shares of a netting set, in the order of its trades."""

    shares: Tuple[AssetMarket, ...]
    #: One per pair of shares, on the weeks of their correlations with the
    #: interest rate.
    correlations: Tuple[PairCorrelation, ...] = ()
    #: One per share next to a second currency; empty without one.
    with_currency: Tuple[CurrencyCorrelation, ...] = ()

    @property
    def tickers(self) -> List[str]:
        return [s.ticker for s in self.shares]

    def only(self, tickers: Sequence[str]) -> "EquityMarkets":
        """These shares alone, with their correlations."""
        return EquityMarkets(
            tuple(s for s in self.shares if s.ticker in tickers),
            tuple(
                c
                for c in self.correlations
                if c.first in tickers and c.second in tickers
            ),
            tuple(c for c in self.with_currency if c.ticker in tickers),
        )

    def correlation_matrix(self) -> List[List[float]]:
        """One row and one column per share."""
        at = {t: k for k, t in enumerate(self.tickers)}
        out = [[float(i == j) for j in range(len(at))] for i in range(len(at))]
        for pair in self.correlations:
            i, j = at[pair.first], at[pair.second]
            out[i][j] = out[j][i] = pair.estimate.value
        return out


def _weekly_changes(
    tickers: Sequence[str], as_of: date, years: float
) -> Tuple[pd.Series, List[pd.Series]]:
    """Weekly changes of the interest rate, and of the price of each share."""
    since = as_of - timedelta(days=round(365 * years))
    rate = db.fred_series(xva_fx.USD_RATE_SERIES, since)
    # The rate moves by differences, a share by log returns; both cut at
    # as_of, the last week labelled by as_of, not its Friday (#715).
    shares = []
    for ticker in tickers:
        closes = db.price_history(ticker, since)
        if rate.empty or not closes:
            raise EquityUnavailable(
                f"No history of {xva_fx.USD_RATE_SERIES} or of {ticker} in the store "
                "to estimate their correlation on"
            )
        share = pd.Series([float(c) for _, c in closes], index=[d for d, _ in closes])
        shares.append(
            xva_fx._weekly(share, as_of).map(math.log).diff().dropna()  # noqa: SLF001
        )
    return xva_fx._weekly(rate, as_of).diff().dropna(), shares  # noqa: SLF001


def _correlation(ticker: str, as_of: date, years: float = xva_fx.CORRELATION_YEARS):
    d_rate, (d_share,) = _weekly_changes([ticker], as_of, years)
    try:
        estimate = xva_fx._correlation(d_rate, d_share)  # noqa: SLF001
    except xva_fx.TwoCurrencyUnavailable as exc:
        raise EquityUnavailable(f"{ticker} and the interest rate: {exc}") from exc
    common = pd.concat([d_rate, d_share], axis=1, join="inner").dropna()
    return estimate, common.index[0].date(), common.index[-1].date()


def market(option: DerivativeSpec, as_of: date) -> AssetMarket:
    """The share under `option`, calibrated on that option, on `as_of`."""
    ticker = option.underlying
    if not ticker:
        raise EquityUnavailable("an option without a listed underlying")
    md = portfolio_valuation.MarketData(as_of)
    got = md.closes(ticker).at(as_of)
    if got is None or (as_of - got[0]).days > STALE_AFTER_DAYS:
        raise EquityUnavailable(
            f"No close of {ticker} within {STALE_AFTER_DAYS} days of {as_of} in the store"
        )
    spot_as_of, spot = got[0], float(got[1])
    dividend = md.dividends(ticker).at(as_of)
    strike = float(option.params["strike"])
    expiry = (option.expiry - as_of).days / portfolio_valuation.YEAR_DAYS
    vol, param, _, smile = portfolio_models._asset_vol(  # noqa: SLF001
        option, dict(option.params), as_of, md, strike, expiry
    )
    if param.status == "default":
        raise EquityUnavailable(
            f"No option chain and too short a price history for {ticker}: no "
            "volatility to simulate it with"
        )
    estimate, start, end = _correlation(ticker, as_of)
    return AssetMarket(
        ticker=ticker,
        index=ticker.startswith("^"),
        spot=spot,
        spot_as_of=spot_as_of,
        dividend_yield=float(dividend[1]) if dividend else 0.0,
        dividend_as_of=dividend[0] if dividend else None,
        market_volatility=float(vol),
        volatility_source=param.source,
        volatility_proxied=smile is None,
        calibration_strike=strike,
        calibration_expiry=expiry,
        correlation=estimate,
        correlation_start=start,
        correlation_end=end,
        smile=smile,
    )


def _joint(
    shares: Sequence[AssetMarket], as_of: date, others: Sequence[pd.Series] = ()
) -> Tuple[EquityMarkets, Callable[[int, int], xva_fx.Estimate]]:
    """The shares with the correlations of the interest rate, of `others` and of
    all of them, on the weeks every series has: the matrix of one sample. Also
    the estimate of any pair: 0 is the interest rate, then `others`, then the
    shares."""
    tickers = [s.ticker for s in shares]
    d_rate, d_shares = _weekly_changes(tickers, as_of, xva_fx.CORRELATION_YEARS)
    common = pd.concat([d_rate, *others, *d_shares], axis=1, join="inner").dropna()
    first = 1 + len(others)

    def estimate(i: int, j: int) -> xva_fx.Estimate:
        return xva_fx._correlation(common.iloc[:, i], common.iloc[:, j])  # noqa: SLF001

    try:
        found = EquityMarkets(
            tuple(
                replace(
                    share,
                    correlation=estimate(0, first + k),
                    correlation_start=common.index[0].date(),
                    correlation_end=common.index[-1].date(),
                )
                for k, share in enumerate(shares)
            ),
            tuple(
                PairCorrelation(tickers[i], tickers[j], estimate(first + i, first + j))
                for i, j in combinations(range(len(tickers)), 2)
            ),
        )
        return found, estimate
    except xva_fx.TwoCurrencyUnavailable as exc:
        raise EquityUnavailable(
            f"{', '.join(tickers)} and the interest rate: {exc}"
        ) from exc


def beside_currency(
    equity: EquityMarkets, as_of: date
) -> Tuple[EquityMarkets, xva_fx.Correlations]:
    """The shares next to a second currency: every correlation of the dollar
    rate, the euro rate, the exchange rate and the shares, estimated again on the
    weeks all the series have. One sample, so that no two of them contradict
    each other. Raises EquityUnavailable when those weeks are too few."""
    _, d_eur, d_fx = xva_fx.weekly_changes(as_of)
    found, estimate = _joint(equity.shares, as_of, (d_eur, d_fx))
    share = found.shares[0]
    return (
        replace(
            found,
            with_currency=tuple(
                CurrencyCorrelation(s.ticker, estimate(1, 3 + k), estimate(2, 3 + k))
                for k, s in enumerate(found.shares)
            ),
        ),
        xva_fx.Correlations(
            estimate(0, 1),
            estimate(0, 2),
            estimate(1, 2),
            share.correlation_start,
            share.correlation_end,
        ),
    )


def markets(
    options: Sequence[DerivativeSpec], as_of: date
) -> Tuple[EquityMarkets, List[str]]:
    """The shares under `options`, one option per share, each calibrated on
    its option; and why a share is not among them, when the store lacks an
    input of its model and another share remains. Raises when none does."""
    found: List[AssetMarket] = []
    missing: List[EquityUnavailable] = []
    said: List[str] = []
    for option in options:
        try:
            found.append(market(option, as_of))
        except EquityUnavailable as exc:
            missing.append(exc)
            said.append(
                f"The options on {option.underlying} are left out of this netting "
                f"set: {exc}."
            )
    if not found:
        raise missing[0]
    if len(found) == 1:
        return EquityMarkets((found[0],)), said
    return _joint(found, as_of)[0], said


__all__ = [
    "AssetMarket",
    "CurrencyCorrelation",
    "EquityMarkets",
    "EquityUnavailable",
    "PairCorrelation",
    "beside_currency",
    "market",
    "markets",
]
