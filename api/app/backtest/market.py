"""What a backtest reads, in the shape the `quantbacktest` wheel takes
(blueprint/wp/24-backtest.md, lot B8; ~/quant-backtest/docs/contract.md §3).

Reads and reshapes only: rows become tables with one row per date and one
column per ticker, a missing quote stays a NaN, and nothing is filled, adjusted
or computed here. The two conversions a backtest needs (an annual rate into
period rates, raw closes and events into total returns) are functions of the
wheel.

Missing data is an error, never a fallback: a ticker without a quote in the
window, or a window the short rate does not cover, raises `MissingData`.
"""

from __future__ import annotations

from dataclasses import dataclass
from datetime import date, timedelta
from typing import Sequence

import numpy as np

from .. import db
from ..cache import TTLCache

#: The total-return benchmark: SPY with its dividends (data-ingest README).
BENCHMARK = "SPY"
#: 3-month Treasury constant maturity, percent a year, as FRED publishes it.
CASH_SERIES = "DGS3MO"
#: Money-market day count of the US dollar.
CASH_BASIS = 360.0
#: Kenneth French's datasets; `RF` is read from `ff3` whatever the dataset.
FACTOR_DATASETS = {
    "ff3": ("Mkt-RF", "SMB", "HML"),
    "ff5": ("Mkt-RF", "SMB", "HML", "RMW", "CMA"),
}

Events = tuple[np.ndarray, np.ndarray, np.ndarray]


class MissingData(ValueError):
    """A datum the run needs is not in the database. Shown as it is (422)."""

    user_facing = True


@dataclass(frozen=True)
class Market:
    """Bars as quoted for a list of tickers over a window. `dates` is the set
    of days on which at least one of them was quoted."""

    tickers: tuple[str, ...]
    dates: np.ndarray  # datetime64[D], strictly increasing
    open: np.ndarray  # days × tickers, NaN = no quote
    high: np.ndarray
    low: np.ndarray
    close: np.ndarray
    volume: np.ndarray
    dividends: Events  # (column, ex-date, amount per share)
    splits: Events  # (column, date, new shares per old)
    #: (column, first day out, kind): see `_delistings`.
    delistings: Events = (
        np.zeros(0, dtype=np.int64),
        np.zeros(0, dtype="datetime64[D]"),
        np.zeros(0, dtype="<U11"),
    )


def _events(rows: Sequence[tuple], column: dict[str, int]) -> Events:
    return (
        np.array([column[t] for t, _, _ in rows], dtype=np.int64),
        np.array([d for _, d, _ in rows], dtype="datetime64[D]"),
        np.array([v for _, _, v in rows], dtype=np.float64),
    )


#: Form 25 reasons (data-ingest `sources/sp500_delistings.py`, SEC Rule
#: 12d2-2) into the kinds of the engine's delisting return (quant-backtest
#: ADR-021, Shumway 1997): removed by the exchange (12d2-2(b)) or a bank failure
#: on the FDIC list → `performance`; the security substituted or extinguished
#: in a merger (12d2-2(a)(3), (a)(4)) → `merger`; any other end of listing →
#: `other`. `symbol_change`, `reorganised` and `still_trading` rows are not
#: read (`db.sp500_delistings`).
DELISTING_KINDS = {
    "exchange": "performance",
    "bank_failure": "performance",
    "substituted": "merger",
    "extinguished": "merger",
}
#: How far, in calendar days, the last quote of a column may lie from the
#: index removal or the Form 25 filing of a row for that row to describe it.
#: Measured on 2026-12-21 over the 21 ending rows whose ticker has prices: the
#: five exits the prices cover (AES, AVB, EA, KVUE, TECH) are at most 4 days
#: from their last quote; the other 16 rows are tickers reused by a later
#: company, more than a year away. A month lies between the two.
DELISTING_MATCH_DAYS = 31


def _delistings(
    dates: np.ndarray, close: np.ndarray, tickers: tuple[str, ...]
) -> Events:
    """The columns that stop quoting inside the window because their company
    stopped trading. The date is the first day of the calendar after the
    column's last quote, the day the engine closes a position still held
    (quant-backtest `docs/contract.md`, `delistings`). A column quoted on the
    window's last day has no delisting in it. A row of
    `prices.sp500_delistings` applies when the last quote lies within
    `DELISTING_MATCH_DAYS` of its index removal or its filing, so a ticker
    reused by a later company does not inherit the earlier one's exit."""
    quoted = ~np.isnan(close)
    out: list[tuple[int, np.datetime64, str]] = []
    rows = db.sp500_delistings(tickers) if len(dates) else []
    by_ticker: dict[str, list[tuple]] = {}
    for row in rows:
        by_ticker.setdefault(row[0], []).append(row)
    slack = np.timedelta64(DELISTING_MATCH_DAYS, "D")
    for col, ticker in enumerate(tickers):
        days = np.flatnonzero(quoted[:, col])
        if not len(days) or days[-1] == len(dates) - 1 or ticker not in by_ticker:
            continue
        last = dates[days[-1]]
        for _, removed, filed, _status, reason in by_ticker[ticker]:
            near = [
                d
                for d in (removed, filed)
                if d is not None and abs(np.datetime64(d, "D") - last) <= slack
            ]
            if near:
                out.append(
                    (
                        col,
                        last + np.timedelta64(1, "D"),
                        DELISTING_KINDS.get(reason or "", "other"),
                    )
                )
                break
    return (
        np.array([c for c, _, _ in out], dtype=np.int64),
        np.array([d for _, d, _ in out], dtype="datetime64[D]"),
        np.array([k for _, _, k in out], dtype="<U11"),
    )


# Keyed by tickers AND dates: two windows never share their prices (finding 1
# of the old page, an acceptance criterion of WP 24).
# Bounded in bytes too: a window of the whole S&P 500 holds a hundred times
# more than one of ten tickers, and the container has 2 GB for everything.
_MARKETS_BYTES = 256 << 20


def _bytes(market: Market) -> int:
    bars = (market.open, market.high, market.low, market.close, market.volume)
    return market.dates.nbytes + sum(field.nbytes for field in bars)


_markets: TTLCache[tuple, Market] = TTLCache(
    max_size=32, ttl_seconds=15 * 60, max_bytes=_MARKETS_BYTES, size_of=_bytes
)


def market(tickers: Sequence[str], start: date, end: date) -> Market:
    tickers = tuple(tickers)
    key = (tickers, start, end)
    cached = _markets.get(key)
    if cached is not None:
        return cached

    bars = db.raw_daily_bars(tickers, start, end)
    quoted = {row[1] for row in bars}
    absent = [t for t in tickers if t not in quoted]
    if absent:
        raise MissingData(
            f"No quote for {', '.join(absent)} between {start} and {end}."
        )

    column = {t: i for i, t in enumerate(tickers)}
    dates = np.array(sorted({row[0] for row in bars}), dtype="datetime64[D]")
    row_of = {d: i for i, d in enumerate(dates.astype(object))}
    fields = np.full((5, len(dates), len(tickers)), np.nan)
    for day, ticker, *values in bars:
        fields[:, row_of[day], column[ticker]] = [
            np.nan if v is None else v for v in values
        ]
    result = Market(
        tickers=tickers,
        dates=dates,
        open=fields[0],
        high=fields[1],
        low=fields[2],
        close=fields[3],
        volume=fields[4],
        dividends=_events(db.dividends(tickers, start, end), column),
        splits=_events(db.splits(tickers, start, end), column),
        delistings=_delistings(dates, fields[3], tickers),
    )
    _markets.set(key, result)
    return result


def annual_cash_rate(dates: np.ndarray) -> np.ndarray:
    """The 3-month Treasury rate known at each date, as a decimal a year: the
    last value published on or before it. FRED has no value on a bond-market
    holiday; the rate known that day is then the previous one."""
    start = dates[0].astype(object) - timedelta(days=15)
    rows = db.fred_first_vintage(CASH_SERIES, start, dates[-1].astype(object))
    if not rows:
        raise MissingData(f"No {CASH_SERIES} rate before {dates[0]}.")
    published = np.array([d for d, _ in rows], dtype="datetime64[D]")
    values = np.array([v for _, v in rows]) / 100.0  # percent → decimal
    index = np.searchsorted(published, dates, side="right") - 1
    if index[0] < 0:
        raise MissingData(f"No {CASH_SERIES} rate on or before {dates[0]}.")
    return values[index]


@dataclass(frozen=True)
class Factors:
    dataset: str
    names: tuple[str, ...]
    dates: np.ndarray
    values: np.ndarray  # days × factors, decimal per day
    risk_free: np.ndarray  # French's RF, decimal per day


def factors(dataset: str, start: date, end: date) -> Factors:
    """One dataset at a time (`SMB` is not the same number in `ff3` and
    `ff5`), stored in percent and handed over as decimals."""
    names = FACTOR_DATASETS[dataset]
    table: dict[date, dict[str, float]] = {}
    for day, factor, value in db.french_first_vintage(dataset, start, end):
        table.setdefault(day, {})[factor] = value
    risk_free = {
        day: value
        for day, factor, value in db.french_first_vintage("ff3", start, end)
        if factor == "RF"
    }
    days = sorted(
        d for d, row in table.items() if all(n in row for n in names) and d in risk_free
    )
    if not days:
        raise MissingData(f"No {dataset} factors between {start} and {end}.")
    return Factors(
        dataset=dataset,
        names=names,
        dates=np.array(days, dtype="datetime64[D]"),
        values=np.array([[table[d][n] for n in names] for d in days]) / 100.0,
        risk_free=np.array([risk_free[d] for d in days]) / 100.0,
    )


def sp500_members(
    start: date, end: date
) -> tuple[list[str], list[tuple[str, date, date | None]]]:
    """The S&P 500 members of a window that have prices in it, and their
    spells. A member without prices (a delisted company) cannot be held: the
    survivorship the page warns about."""
    spells = db.sp500_membership()
    if not spells:
        raise MissingData("prices.sp500_membership is empty.")
    in_window = sorted(
        {
            t
            for t, added, removed in spells
            if added <= end and (removed is None or removed > start)
        }
    )
    coverage = db.raw_daily_coverage(in_window)
    tickers = [
        t
        for t in in_window
        if t in coverage and coverage[t][0] <= end and coverage[t][1] >= start
    ]
    if len(tickers) < 2:
        raise MissingData(
            f"Fewer than two S&P 500 members with prices between {start} and {end}."
        )
    return tickers, [sp for sp in spells if sp[0] in set(tickers)]


def membership(m: Market, spells: list[tuple[str, date, date | None]]) -> np.ndarray:
    """days × tickers: True on the days a ticker is a member (added on or
    before, removed after). A change of shape of the spells, no more."""
    column = {t: i for i, t in enumerate(m.tickers)}
    mask = np.zeros(m.close.shape, dtype=bool)
    for ticker, added, removed in spells:
        lo = int(np.searchsorted(m.dates, np.datetime64(added)))
        hi = (
            len(m.dates)
            if removed is None
            else int(np.searchsorted(m.dates, np.datetime64(removed)))
        )
        mask[lo:hi, column[ticker]] = True
    return mask


# ── The tables a strategy script may name (issue #734) ───────────────────────

#: The name a script gives a factor (`factor("mkt_rf")`, the lists of
#: `residual_volatility` and `low_idiosyncratic_volatility`) → French's dataset
#: and column. `SMB` and `HML` are not the same numbers in `ff3` and `ff5`
#: (data-ingest's French source): the three-factor ones keep the short names,
#: the five-factor ones carry `_ff5`, so that a regression names its factors
#: from one dataset. `Mkt-RF` and `RF` are the same in both.
SCRIPT_FACTORS = {
    "mkt_rf": ("ff3", "Mkt-RF"),
    "smb": ("ff3", "SMB"),
    "hml": ("ff3", "HML"),
    "rf": ("ff3", "RF"),
    "umd": ("momentum", "UMD"),
    "smb_ff5": ("ff5", "SMB"),
    "hml_ff5": ("ff5", "HML"),
    "rmw": ("ff5", "RMW"),
    "cma": ("ff5", "CMA"),
}


#: Days after the end of a value's month when it is taken as published, for the
#: values of the first load (`factors.french_daily` starts on 2026-10-11 with a
#: century of history): the longest lag measured on the vintages stored so far,
#: 41, 31 and 43 days, so that no value is read early on what was seen
#: (decision of 2026-12-19, issue #783). To measure again as vintages come.
FACTOR_PUBLICATION_LAG_DAYS = 43


@dataclass(frozen=True)
class FactorSeries:
    """The values of one factor and the day each became available. A day French
    revised is there once per value; `dates` is sorted."""

    dates: np.ndarray
    values: np.ndarray  # decimal per day
    available_from: np.ndarray

    @property
    def table(self) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
        """As `quantbacktest.run_strategy(factors=...)` reads it."""
        return self.dates, self.values, self.available_from


def assumed_publication(day: date) -> date:
    """The end of the value's month plus the lag: French publishes a month at a
    time."""
    next_month = (day.replace(day=1) + timedelta(days=32)).replace(day=1)
    return next_month + timedelta(days=FACTOR_PUBLICATION_LAG_DAYS - 1)


def factor_series(
    names: Sequence[str], start: date, end: date
) -> dict[str, FactorSeries]:
    """name → every value stored of each named factor between two dates, with
    the day it became available: the day it was stored, or, for the first load,
    the day assumed by `assumed_publication`. Read and converted from percent,
    nothing else: a day French has no value for is absent."""
    by_dataset: dict[str, dict[str, str]] = {}
    for name in names:
        dataset, column = SCRIPT_FACTORS[name]
        by_dataset.setdefault(dataset, {})[column] = name
    out: dict[str, FactorSeries] = {}
    for dataset, columns in sorted(by_dataset.items()):
        # (day, available from) → value. Two versions stored on one day (the
        # ingestion run twice) are one for a decision: the last stored.
        rows: dict[str, dict[tuple[date, date], float]] = {
            n: {} for n in columns.values()
        }
        for day, column, value, stored, first_load in db.french_vintages(
            dataset, start, end
        ):
            if column in columns:
                available = assumed_publication(day) if first_load else stored
                rows[columns[column]][day, available] = value
        for name, found in rows.items():
            if not found:
                raise MissingData(f"No {name} factor return between {start} and {end}.")
            values = [
                (day, available, found[day, available])
                for day, available in sorted(found)
            ]
            out[name] = FactorSeries(
                dates=np.array([d for d, _, _ in values], dtype="datetime64[D]"),
                values=np.array([v for _, _, v in values]) / 100.0,  # percent → decimal
                available_from=np.array(
                    [a for _, a, _ in values], dtype="datetime64[D]"
                ),
            )
    return out


def check_no_hole(name: str, series: FactorSeries, dates: np.ndarray) -> None:
    """Every trading day the factor covers must have its value. The engine
    leaves a day without one out of the regressions and reaches further back,
    so a hole would pass unseen: it is named instead."""
    covered = dates[(dates >= series.dates[0]) & (dates <= series.dates[-1])]
    absent = covered[~np.isin(covered, series.dates)]
    if len(absent):
        raise MissingData(
            f"No {name} factor return on {absent[0]} ({len(absent)} trading "
            "day(s) without one)."
        )


#: The fundamentals a script may name, as quant-backtest B12 §3 defines them
#: (`value` and `market_equity` read the first two, `profitability` the last
#: two). "any": the latest balance sheet of every filing, 10-K or 10-Q, and the
#: cover page for the shares. "annual": the fiscal year of an annual report
#: (Novy-Marx 2013, gross profits over assets, novymarx-2013-other-side-value-gross).
SCRIPT_FUNDAMENTALS = {
    "book_equity": "any",
    "shares_outstanding": "any",
    "gross_profit": "annual",
    "total_assets": "annual",
}
ANNUAL_FORMS = ("10-K", "10-K/A")
#: A fiscal year in days: 52- and 53-week years are 364 and 371 days long.
FISCAL_YEAR_DAYS = (350, 380)


def filing_values(
    rows: Sequence[tuple], tickers: Sequence[str], names: Sequence[str]
) -> dict[str, Events]:
    """name → (asset indices, filing dates, values): what the filings say of
    each table, each value known from its filing date (the engine reads a
    value only from then on). Selection, no computation: nothing is restated,
    averaged or filled.

    - A filing reports its own period and comparatives: it gives the figure
      of its latest period end, among its rows that qualify (annual reports
      only and, for a flow, a period of a fiscal year, for an "annual" table).
    - A filing whose period is older than one already filed (a 10-K/A that
      restates an earlier year after the next 10-Q) says nothing new of the
      latest balance sheet: it is passed over; a restatement of the same
      period replaces it from its own filing date.
    - Two filings of one day (Apple filed a 10-Q and a 10-K/A on 2010-01-25):
      the later period wins, then the later accession.
    """
    column = {t: i for i, t in enumerate(tickers)}
    per_filing: dict[tuple[str, str], tuple] = {}  # (accession, item) → row
    for row in rows:
        _, item, period_end, duration, _, form, _, accession = row
        if item not in names:
            continue
        if SCRIPT_FUNDAMENTALS[item] == "annual":
            if form not in ANNUAL_FORMS:
                continue
            if duration and not (
                FISCAL_YEAR_DAYS[0] <= duration <= FISCAL_YEAR_DAYS[1]
            ):
                continue
        key = (accession, item)
        if key not in per_filing or period_end > per_filing[key][2]:
            per_filing[key] = row
    # (item, asset) → [(filed, period end, accession, value)]
    filings: dict[tuple[str, int], list[tuple]] = {}
    for (accession, item), row in per_filing.items():
        for ticker in row[0].split():
            if ticker in column:
                filings.setdefault((item, column[ticker]), []).append(
                    (row[6], row[2], accession, row[4])
                )
    events: dict[str, list[tuple[date, int, float]]] = {n: [] for n in names}
    for (item, asset), found in filings.items():
        found.sort()
        latest_period = None
        kept: dict[date, tuple] = {}
        for filed, period_end, accession, value in found:
            if latest_period is not None and period_end < latest_period:
                continue
            latest_period = period_end
            kept[filed] = (filed, asset, value)  # the later of one day wins
        events[item].extend(kept.values())
    out: dict[str, Events] = {}
    for item, found in events.items():
        found.sort()
        out[item] = (
            np.array([c for _, c, _ in found], dtype=np.int64),
            np.array([d for d, _, _ in found], dtype="datetime64[D]"),
            np.array([v for _, _, v in found], dtype=np.float64),
        )
    return out


def fundamentals(
    tickers: Sequence[str], names: Sequence[str], end: date
) -> dict[str, Events]:
    """The named tables of B12 for the run's tickers, every filing made on or
    before `end`. A company without a filing has no value: the engine leaves
    its signal undefined, nothing is filled."""
    names = sorted(names)
    rows = db.filing_items(tickers, names, end)
    if not rows:
        raise MissingData(
            f"No 10-K or 10-Q figure in fundamentals.items for {', '.join(tickers[:5])}"
            f"{'...' if len(tickers) > 5 else ''} filed by {end}."
        )
    return filing_values(rows, tickers, names)


#: The groups a script may name (`rank(x) within sector`, `neutral(sector,
#: by=sector)`, `neutralize(x, by=ff49)`) → the scheme and the column of
#: `prices.sp500_sectors` (data-ingest's sp500-sectors). `sector` is the GICS
#: sector, the classification the index itself uses; `gics` is the same table,
#: under the name the engine's own message suggests (`neutral(sector,
#: by=gics)`). `ff12` and `ff49` are the SIC code of each 10-K mapped to Kenneth
#: French's 12 sectors and 49 industries.
SCRIPT_GROUPS = {
    "sector": ("gics", "sector"),
    "gics": ("gics", "sector"),
    "ff12": ("sic", "sector"),
    "ff49": ("sic", "industry"),
}


@dataclass(frozen=True)
class Groups:
    """One classification on the run's days: `codes` is days × tickers, the
    index in `labels` of the group in force at each day's close, -1 for none
    (a ticker outside the S&P 500 that day, or a spell the sources say nothing
    about)."""

    codes: np.ndarray  # int64
    labels: tuple[str, ...]


def groups(name: str, m: Market) -> Groups:
    """The group of each ticker on each day of `m`, as `run_strategy(groups=)`
    reads it (quant-backtest#69): a spell from `valid_from` holds on every day
    d with valid_from <= d < valid_to, as `membership` reads the index's
    spells. A change of shape, no more: nothing is carried back or filled."""
    scheme, column = SCRIPT_GROUPS[name]
    first, last = m.dates[0].astype(object), m.dates[-1].astype(object)
    rows = db.sp500_sectors(scheme, m.tickers, first, last)
    if not rows:
        raise MissingData(
            f"prices.sp500_sectors holds no {scheme} classification of "
            f"{', '.join(m.tickers[:5])}{'...' if len(m.tickers) > 5 else ''} "
            f"between {first} and {last} (data-ingest's sp500-sectors source)."
        )
    value_of = 3 if column == "sector" else 4
    labels = tuple(sorted({r[value_of] for r in rows if r[value_of] is not None}))
    code = {label: i for i, label in enumerate(labels)}
    asset = {t: i for i, t in enumerate(m.tickers)}
    codes = np.full(m.close.shape, -1, dtype=np.int64)
    written = np.zeros(m.close.shape, dtype=bool)
    for row in rows:
        ticker, valid_from, valid_to = row[:3]
        lo = int(np.searchsorted(m.dates, np.datetime64(valid_from)))
        hi = (
            len(m.dates)
            if valid_to is None
            else int(np.searchsorted(m.dates, np.datetime64(valid_to)))
        )
        j = asset[ticker]
        if written[lo:hi, j].any():
            raise MissingData(
                f"prices.sp500_sectors gives {ticker} two {scheme} spells on "
                f"one day (the one from {valid_from} overlaps another)."
            )
        written[lo:hi, j] = True
        if row[value_of] is not None:
            codes[lo:hi, j] = code[row[value_of]]
    return Groups(codes=codes, labels=labels)
