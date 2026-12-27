"""The market the trial portfolios of the FRTB page are valued on
(blueprint/wp/37-frtb-sa.md §13).

Everything is read from the store, with no fallback: a series that is missing,
or whose last value is older than `MAX_AGE_DAYS`, is an explicit error. Only
what a portfolio needs is read.

Each input keeps the date of the value it took. Handed back as `dates`, these
make a later run read the same values, whatever data-ingest has added since:
that is how a recorded capital is replayed (`frtb_record.py`).
"""

from __future__ import annotations

import bisect
import math
from dataclasses import dataclass, field
from datetime import date, timedelta
from typing import Any, Dict, List, Mapping, Optional, Tuple

import quantmodeling as qm

from . import (
    credit,
    db,
    market_snapshot,
    portfolio_valuation,
    rates,
    rates_derivatives,
    swaption_market,
    vol_smile,
)
from .audit.payloads import MarketInputStatus

#: An input older than this, in calendar days, is refused.
MAX_AGE_DAYS = 10
#: The share of the portfolios.
SHARE = "MSFT"
#: The swaption sold: the grid's point closest to this expiry and tenor.
SWAPTION_POINT = (1.0, 5.0)
#: A swap curve with fewer tenors is not one.
_MIN_TENORS = 5
RATING_SERIES = {
    r.label: r.series_id for r in credit.RATINGS if r.label in ("BBB", "BB")
}


_IMPLIED_VOL = f"implied_vol:{SHARE}"
_REALISED_VOL = f"realised_vol:{SHARE}"
_USD_RATE = "usd_1y_rate"


class FrtbUnavailable(RuntimeError):
    """An input the capital needs is not in the store."""


@dataclass(frozen=True)
class Curve:
    """Continuously compounded zero rates; ln DF is linear between two pillars
    and the zero rate flat outside, as in the library's trade risks."""

    times: List[float]
    rates: List[float]

    @classmethod
    def of(cls, times: List[float], dfs: List[float]) -> "Curve":
        pillars = [(t, d) for t, d in zip(times, dfs) if t > 0.0]
        return cls([t for t, _ in pillars], [-math.log(d) / t for t, d in pillars])

    def discount(self, t: float) -> float:
        if t <= self.times[0]:
            return math.exp(-self.rates[0] * t)
        if t >= self.times[-1]:
            return math.exp(-self.rates[-1] * t)
        i = bisect.bisect_right(self.times, t)
        a, b = self.times[i - 1], self.times[i]
        x, y = a * self.rates[i - 1], b * self.rates[i]
        return math.exp(-(x * (b - t) + y * (t - a)) / (b - a))


@dataclass(frozen=True)
class Input:
    name: str
    label: str
    #: The figure the page shows for it.
    value: float
    #: "rate", "price" or "vol".
    unit: str
    source: str
    as_of: date
    status: MarketInputStatus
    #: What was read, whole: its hash goes to the audit event.
    content: Any


@dataclass
class Market:
    """Reads each input once, when a trade asks for it."""

    as_of: date
    dates: Mapping[str, date] = field(default_factory=dict)
    inputs: Dict[str, Input] = field(default_factory=dict)
    warnings: List[str] = field(default_factory=list)

    def __post_init__(self) -> None:
        self._data = portfolio_valuation.MarketData(self.as_of)
        self._swaps: Optional[Tuple[date, Dict[date, list], Curve]] = None
        self._kept: Dict[str, Any] = {}

    def _limit(self, name: str) -> date:
        """The last day the input may come from."""
        return self.dates.get(name, self.as_of)

    def _record(
        self,
        name: str,
        label: str,
        value: float,
        unit: str,
        source: str,
        observed: date,
        content: Any,
        status: MarketInputStatus = MarketInputStatus.OBSERVED,
    ) -> None:
        age = (self.as_of - observed).days
        if age > MAX_AGE_DAYS:
            raise FrtbUnavailable(
                f"The latest {label} is from {observed.isoformat()}, {age} days "
                f"before {self.as_of.isoformat()}: data-ingest has not run, or its "
                "source has not published since"
            )
        if age > rates.STALE_AFTER_DAYS:
            self.warnings.append(
                f"The latest {label} is from {observed.isoformat()}, {age} days ago."
            )
            if status is MarketInputStatus.OBSERVED:
                status = MarketInputStatus.STALE
        self.inputs[name] = Input(
            name, label, value, unit, source, observed, status, content
        )

    # ── interest rates ───────────────────────────────────────────────────────

    def _swap_market(self) -> Tuple[date, Dict[date, list], Curve]:
        if self._swaps is None:
            name = "sofr_swap_curve"
            limit = self._limit(name)
            window = rates_derivatives.MARKET_WINDOW_DAYS + MAX_AGE_DAYS
            quotes = {
                d: q
                for d, q in db.dtcc_swap_curves(
                    rates_derivatives.SOFR_SWAP, limit - timedelta(days=window)
                ).items()
                if d <= limit and len(q) >= _MIN_TENORS
            }
            if not quotes:
                raise FrtbUnavailable(
                    "No SOFR swap curve in the store (run data-ingest's "
                    "dtcc-swap-rates source)"
                )
            observed = max(quotes)
            pillars = [(float(q.tenor_years), q.rate) for q in quotes[observed]]
            built = qm.bootstrap_ois_curve([], pillars)
            shown = min(pillars, key=lambda p: abs(p[0] - 10.0))
            self._record(
                name,
                f"SOFR swap curve, {shown[0]:g}-year rate",
                shown[1],
                "rate",
                "db:rates.dtcc_swap_rates",
                observed,
                pillars,
            )
            curve = Curve.of(built["times"], built["discount_factors"])
            self._swaps = (observed, quotes, curve)
        return self._swaps

    def usd(self) -> Curve:
        return self._swap_market()[2]

    def swaption_vol(self) -> Tuple[float, float, float]:
        """(expiry, tenor, at-the-money normal volatility)."""
        if "swaption" not in self._kept:
            observed, quotes, _ = self._swap_market()
            start = observed - timedelta(days=rates_derivatives.MARKET_WINDOW_DAYS)
            trades = [
                t
                for t in db.dtcc_swaption_trades(rates_derivatives.SOFR_SWAP, start)
                if t.report_date <= observed
            ]
            points = swaption_market.atm_normal_vols(trades, quotes).points
            if not points:
                raise FrtbUnavailable(
                    "No swaption volatility could be built from the "
                    f"{len(trades)} trades reported since {start.isoformat()}"
                )
            expiry, tenor = SWAPTION_POINT
            p = min(
                points,
                key=lambda p: (
                    abs(math.log(p.expiry / expiry)) + abs(math.log(p.tenor / tenor)),
                    p.expiry,
                    p.tenor,
                ),
            )
            self._record(
                "swaption_vol",
                f"USD swaption, normal volatility, {p.expiry:g} y into {p.tenor} y",
                p.normal_vol,
                "vol",
                "db:rates.dtcc_swaptions",
                # The curve pins the window; the trades may stop before it.
                max(t.report_date for t in trades),
                [p.expiry, p.tenor, p.normal_vol],
            )
            self._kept["swaption"] = (p.expiry, float(p.tenor), p.normal_vol)
        return self._kept["swaption"]

    def eur(self) -> Curve:
        if "eur" not in self._kept:
            got = self._data.curve("EUR").at(self._limit("eur_curve"))
            if got is None:
                raise FrtbUnavailable(
                    "No EUR government curve in the store (run data-ingest's "
                    "intl-rates source)"
                )
            observed, (times, dfs) = got
            curve = Curve.of(times, dfs)
            shown = min(range(len(curve.times)), key=lambda i: abs(curve.times[i] - 1))
            self._record(
                "eur_curve",
                f"EUR AAA government curve, {curve.times[shown]:g}-year zero rate",
                curve.rates[shown],
                "rate",
                "db:macro.intl_rates",
                observed,
                [curve.times, curve.rates],
            )
            self._kept["eur"] = curve
        return self._kept["eur"]

    def eurusd(self) -> float:
        if "eurusd" not in self._kept:
            got = self._data.fx("EUR", "USD").at(self._limit("spot:EURUSD"))
            if got is None:
                raise FrtbUnavailable("No EUR/USD reference rate in the store")
            observed, spot = _day(got[0]), float(got[1])
            self._record(
                "spot:EURUSD",
                "EUR/USD, ECB reference rate",
                spot,
                "price",
                "db:fx.ecb_reference_rates",
                observed,
                spot,
            )
            self._kept["eurusd"] = spot
        return self._kept["eurusd"]

    # ── credit ───────────────────────────────────────────────────────────────

    def spread(self, rating: str) -> float:
        """The option-adjusted spread of the ICE BofA index of the rating."""
        name = f"credit_spread:{rating}"
        if name not in self._kept:
            limit = self._limit(name)
            series = RATING_SERIES[rating]
            found = [
                (d, v)
                for d, v in db.rates_history(
                    "fred", series, limit - timedelta(days=MAX_AGE_DAYS)
                )
                if d <= limit
            ]
            if not found:
                raise FrtbUnavailable(
                    f"No {rating} credit spread within {MAX_AGE_DAYS} days of "
                    f"{limit.isoformat()} in the store (run data-ingest's "
                    "fred-macro source)"
                )
            observed, percent = found[-1]
            self._record(
                name,
                f"Spread of the ICE BofA US {rating} index",
                percent / 100.0,
                "rate",
                "db:macro.fred_series_latest",
                observed,
                percent,
            )
            self._kept[name] = percent / 100.0
        return self._kept[name]

    # ── the share ────────────────────────────────────────────────────────────

    def share(self) -> Tuple[float, float]:
        """(close, dividend yield)."""
        if "share" not in self._kept:
            got = self._data.closes(SHARE).at(self._limit(f"spot:{SHARE}"))
            if got is None:
                raise FrtbUnavailable(f"No close of {SHARE} in the store")
            spot = float(got[1])
            self._record(
                f"spot:{SHARE}",
                f"{SHARE}, close",
                spot,
                "price",
                "db:prices.sp500_daily",
                _day(got[0]),
                spot,
            )
            paid = self._data.dividends(SHARE).at(self._limit(f"dividend:{SHARE}"))
            if paid is None:
                raise FrtbUnavailable(f"No dividend yield of {SHARE} in the store")
            dividend = float(paid[1])
            self._record(
                f"dividend:{SHARE}",
                f"{SHARE}, dividend yield",
                dividend,
                "rate",
                "db:prices.dividend_yields",
                _day(paid[0]),
                dividend,
            )
            self._kept["share"] = (spot, dividend)
        return self._kept["share"]

    def share_vol(self, expiry: float) -> float:
        """At the money: the smile of the stored option chain or, where there is
        no recent chain, the realised volatility, a proxy the page names (the
        Portfolio page's rule, portfolio_models.py). The two are different
        inputs, so that a replay takes the one that was recorded."""
        if "share_vol" not in self._kept:
            if self.dates:
                implied = _IMPLIED_VOL in self.dates
            else:
                implied = self._chain_date(self.as_of) is not None
            self._kept["share_vol"] = (
                self._implied_vol(expiry) if implied else self._realised_vol()
            )
        return self._kept["share_vol"]

    @staticmethod
    def _chain_date(day: date) -> Optional[date]:
        """The date of the option chain valid on `day`. Not
        vol_smile.snapshot_for, which takes a database that does not answer for
        a missing chain."""
        found = db.options_snapshot_date_on_or_before(SHARE, day)
        gap = market_snapshot.MAX_SNAPSHOT_GAP_DAYS
        return found if found is not None and (day - found).days <= gap else None

    def _implied_vol(self, expiry: float) -> float:
        rate: List[Tuple[date, float]] = []

        def one_year_rate(day: date) -> float:
            got = self._data.zero_rate("USD", self.dates.get(_USD_RATE, day), 1.0)
            if got is None:
                raise FrtbUnavailable("No USD government curve in the store")
            rate.append((_day(got[0]), float(got[1])))
            return got[1]

        limit = self._limit(_IMPLIED_VOL)
        smile = vol_smile.smile_for(SHARE, limit, one_year_rate)
        if smile is None:
            # A chain is there: the realised volatility would hide a failure.
            raise FrtbUnavailable(
                f"The option chain of {SHARE} on or before {limit.isoformat()} gives "
                "no volatility surface"
            )
        observed_rate, level = rate[-1]
        self._record(
            _USD_RATE,
            "US Treasury curve, 1-year zero rate",
            level,
            "rate",
            "db:macro.fred_series_latest",
            observed_rate,
            level,
        )
        spot, _ = self.share()
        vol = smile.implied_vol(spot, expiry)
        stored = market_snapshot.option_data() == "chain_iv"
        self._record(
            _IMPLIED_VOL,
            f"{SHARE}, implied volatility, {expiry:g} y at the money",
            vol,
            "vol",
            "db:options.chain_iv" if stored else "db:options.chain_snapshot",
            # The chain that was calibrated, which may be older than the last
            # one stored: its implied volatilities are computed after it lands.
            smile.snapshot,
            vol,
        )
        return vol

    def _realised_vol(self) -> float:
        last = self._data.closes(SHARE).at(self._limit(_REALISED_VOL))
        # The window ends on a close, so that a replay reads the same.
        got = self._data.realised_vol(SHARE, _day(last[0])) if last else None
        if got is None:
            raise FrtbUnavailable(
                f"No option chain and too short a price history for {SHARE}"
            )
        observed, vol = _day(got[0]), float(got[1])
        self.warnings.append(
            f"No option chain of {SHARE} is stored within "
            f"{market_snapshot.MAX_SNAPSHOT_GAP_DAYS} days: its volatility is the "
            "realised one over 63 business days."
        )
        self._record(
            _REALISED_VOL,
            f"{SHARE}, realised volatility, 63 days",
            vol,
            "vol",
            "db:prices.sp500_daily",
            observed,
            vol,
            MarketInputStatus.PROXIED,
        )
        return vol


def _day(d: Any) -> date:
    """A date, from one or from a pandas timestamp."""
    return d.date() if hasattr(d, "date") else d
