"""Read access to the local Postgres filled by the `data-ingest` service.

Market data no longer comes from live yfinance / FRED calls: `data-ingest`
(a separate self-hosted service) writes it to a local Postgres on a schedule.
This module is read-only: it never writes and never creates tables (the
one write path, caching a live yfinance chain, went with the live fallback
on 2026-11-26, WP 31).

Tables it reads:
  prices.sp500_daily          (date, ticker, open, high, low, close, volume)
  prices.intl_equity_daily    (date, ticker, …, close, volume, currency)  CAC 40, DAX, FTSE 100, Nikkei 225
  prices.equity_universe      (market, ticker, name, kind, currency, as_of)
  prices.dividend_yields      (date, ticker, trailing_yield)
  macro.fred_series_latest    (series_id, date, value)  — current vintage view
  options.chain_history       (source, date, ticker, expiry, root, option_type,
                                strike, bid, ask, …)  through option_history.py, which
                                can read it from its Parquet files instead, with its
                                companions chain_history_loads and chain_history_iv_expiries
  options.chain_snapshot      (date, ticker, expiry, option_type, strike,
                                bid, ask, last_price, volume, open_interest,
                                implied_volatility)
  fundamentals.sec_facts      (cik, tickers, taxonomy, concept, unit, period_start,
                                period_end, duration_days, value, fiscal_year,
                                fiscal_period, form, filed, accession, frame)
  fundamentals.sec_filings    (cik, tickers, accession, form, filed, report_date,
                                url, entity_name, sic, sic_description)
  fundamentals.items          (cik, tickers, item, period_start, period_end,
                                duration_days, value, concept, form, filed, accession)
  factors.french_daily        (dataset, factor, date, value, observed_at)  K. French's library
  prices.sp500_sectors        (scheme, ticker, valid_from, valid_to, sector, industry,
                                sic, evidence, source, as_of)  sector of each member at the time
  rates.dtcc_swap_rates       (date, product, currency, tenor_years, rate,
                                rate_p25, rate_p75, trades)  par swap rates of the day's trades
  rates.dtcc_swaptions        (dissemination_id, report_date, action_type, event_type,
                                execution_timestamp, option_type, underlier, expiry,
                                underlier_maturity, strike, notional, notional_capped,
                                premium, platform, …)  swaption trades as published by DTCC
  credit.dtcc_cds_trades      (dissemination_id, original_dissemination_id, report_date,
                                action_type, event_type, execution_timestamp, product, upi,
                                red_entity, maturity, notional, currency, coupon, spread,
                                upfront, …)  single-name CDS messages as published by DTCC

If PGHOST is unset or the store is unreachable, callers get a clear 503 rather
than a silent fallback to a different data source.
"""

from __future__ import annotations

import os
from contextlib import contextmanager
from dataclasses import dataclass
from datetime import date, datetime
from functools import lru_cache
from typing import Dict, Iterator, List, Optional, Sequence, Tuple

import pandas as pd

try:  # psycopg is optional at import time so the OpenAPI dump / tests still load
    import psycopg
    from psycopg_pool import ConnectionPool
except Exception:  # pragma: no cover
    psycopg = None  # type: ignore
    ConnectionPool = None  # type: ignore

# pyarrow is installed for the option history's files (option_files.py). pandas
# would take it for every column of text: they stay Python strings, as before.
pd.set_option("mode.string_storage", "python")


def _dsn() -> str:
    host = os.getenv("PGHOST", "")
    if not host:
        raise RuntimeError(
            "PGHOST is not set — the data-ingest Postgres is not configured"
        )
    port = os.getenv("PGPORT", "5432")
    db = os.getenv("PGDATABASE", "dataingest")
    user = os.getenv("PGUSER", "dataingest")
    pw = os.getenv("PGPASSWORD", "")
    pw_part = f" password={pw}" if pw else ""
    return f"host={host} port={port} dbname={db} user={user}{pw_part} connect_timeout=5"


@lru_cache(maxsize=1)
def _pool() -> "ConnectionPool":
    if psycopg is None or ConnectionPool is None:
        raise RuntimeError("psycopg is not installed")
    # timeout: fail a checkout in 10s (→ 503) rather than hang a request;
    # check: validate a pooled connection before handing it out.
    pool = ConnectionPool(
        _dsn(),
        min_size=1,
        max_size=4,
        timeout=10.0,
        max_waiting=8,
        check=ConnectionPool.check_connection,
        open=False,
    )
    pool.open()
    return pool


def close_pool() -> None:
    """Called on API shutdown."""
    if _pool.cache_info().currsize:
        _pool().close()
        _pool.cache_clear()


class StoreUnavailable(RuntimeError):
    """Raised when the ingest Postgres cannot be reached — surfaced as 503."""


@contextmanager
def _cursor() -> Iterator["psycopg.Cursor"]:
    try:
        with _pool().connection() as conn, conn.cursor() as cur:
            yield cur
    except Exception as exc:  # noqa: BLE001
        raise StoreUnavailable(str(exc)) from exc


# ── prices.sp500_daily ───────────────────────────────────────────────────────


def sp500_tickers() -> List[str]:
    with _cursor() as cur:
        cur.execute("SELECT DISTINCT ticker FROM prices.sp500_daily ORDER BY ticker")
        return [r[0] for r in cur.fetchall()]


#: Every daily-close table, as one relation: the S&P 500 (USD) and data-ingest's
#: CAC 40 / DAX / FTSE 100 / Nikkei 225 table (currency per row, pence already
#: converted to pounds). Equity tickers never collide (Yahoo suffixes .PA, .DE,
#: .L, .T), but the S&P 500 list also carries a few index symbols, among them
#: ^FCHI, ^GDAXI, ^FTSE and ^N225 — so one close per date is kept, the
#: international table's first: it is refreshed for those markets and its
#: closes are never NULL.
_ALL_CLOSES = (
    "(SELECT date, ticker, close, 0 AS priority FROM prices.intl_equity_daily "
    " UNION ALL SELECT date, ticker, close, 1 FROM prices.sp500_daily) AS closes"
)


def price_history(
    ticker: str, since: Optional[date] = None
) -> List[Tuple[date, float]]:
    sql = (
        f"SELECT DISTINCT ON (date) date, close FROM {_ALL_CLOSES} "
        "WHERE ticker = %s AND close IS NOT NULL"
    )
    params: list = [ticker.upper()]
    if since is not None:
        sql += " AND date >= %s"
        params.append(since)
    sql += " ORDER BY date ASC, priority ASC"
    with _cursor() as cur:
        cur.execute(sql, params)
        return [(r[0], float(r[1])) for r in cur.fetchall()]


# ── prices.equity_universe (markets and their members) ──────────────────────


@dataclass(frozen=True, slots=True)
class MarketMember:
    ticker: str
    name: Optional[str]
    kind: str  # "index" | "equity"
    currency: str


def equity_markets() -> List[Tuple[str, int, date]]:
    """(market, number of members, as_of) for each market's CURRENT
    composition — its latest as_of; a company that left an index keeps an
    older row, which this ignores."""
    with _cursor() as cur:
        cur.execute(
            "SELECT market, count(*) FILTER (WHERE kind = 'equity'), max(as_of) "
            "FROM prices.equity_universe u "
            "WHERE as_of = (SELECT max(as_of) FROM prices.equity_universe "
            "               WHERE market = u.market) "
            "GROUP BY market"
        )
        return [(m, int(n), d) for m, n, d in cur.fetchall()]


def market_members(market: str) -> List[MarketMember]:
    with _cursor() as cur:
        cur.execute(
            "SELECT ticker, name, kind, currency FROM prices.equity_universe "
            "WHERE market = %s AND as_of = (SELECT max(as_of) "
            "FROM prices.equity_universe WHERE market = %s) "
            "ORDER BY kind DESC, ticker",  # the index first, then its members
            (market, market),
        )
        return [MarketMember(*row) for row in cur.fetchall()]


def ticker_currency(ticker: str) -> Optional[str]:
    """The ISO currency a ticker's prices are stored in, or None if unknown
    (e.g. an index ETF outside the universe; those are US listings)."""
    with _cursor() as cur:
        cur.execute(
            "SELECT currency FROM prices.equity_universe WHERE ticker = %s LIMIT 1",
            (ticker.upper(),),
        )
        row = cur.fetchone()
        return row[0] if row else None


def prices_wide(tickers: Sequence[str], since: Optional[date] = None) -> pd.DataFrame:
    """date-indexed, one column per ticker, adjusted close.

    S&P 500 only, on purpose: this feeds the multi-asset backtest, and closes
    in EUR, GBP and JPY side by side with USD would be summed as if they were
    one currency. Opening it to the other markets needs FX conversion first."""
    sql = (
        "SELECT date, ticker, close FROM prices.sp500_daily "
        "WHERE ticker = ANY(%s) AND close IS NOT NULL"
    )
    params: list = [list({t.upper() for t in tickers})]
    if since is not None:
        sql += " AND date >= %s"
        params.append(since)
    sql += " ORDER BY date ASC"
    with _cursor() as cur:
        cur.execute(sql, params)
        rows = cur.fetchall()
    if not rows:
        return pd.DataFrame()
    df = pd.DataFrame(rows, columns=["date", "ticker", "close"])
    wide = df.pivot(index="date", columns="ticker", values="close")
    wide.index = pd.to_datetime(wide.index).tz_localize("UTC")
    return wide.sort_index()


# ── macro.fred_series_latest ─────────────────────────────────────────────────


def fred_series(series_id: str, since: Optional[date] = None) -> "pd.Series":
    sql = (
        "SELECT date, value FROM macro.fred_series_latest "
        "WHERE series_id = %s AND value IS NOT NULL"
    )
    params: list = [series_id]
    if since is not None:
        sql += " AND date >= %s"
        params.append(since)
    sql += " ORDER BY date ASC"
    with _cursor() as cur:
        cur.execute(sql, params)
        rows = cur.fetchall()
    if not rows:
        return pd.Series(dtype="float64")
    s = pd.Series(
        [float(v) for _, v in rows],
        index=pd.to_datetime([d for d, _ in rows]),
        name=series_id,
    )
    return s


# ── Rates: macro.fred_series_latest (USD) and macro.intl_rates (EUR/GBP/CHF/JPY) ─

#: The two tables of rate series, both shaped (series_id, date, value in %).
#: A whitelist: the table name is interpolated into SQL, never a caller string.
RATE_TABLES = {
    "fred": "macro.fred_series_latest",
    "intl": "macro.intl_rates",
}


def rates_curve_snapshot(
    table: str, series_ids: Sequence[str]
) -> Optional[Tuple[date, dict]]:
    """The latest date on which EVERY series of a curve has a value, with the
    values on that date — one market date for the whole curve, never pillars
    of different days spliced together. None if no such date exists."""
    relation = RATE_TABLES[table]
    ids = list(series_ids)
    with _cursor() as cur:
        cur.execute(
            f"SELECT date FROM {relation} "
            "WHERE series_id = ANY(%s) AND value IS NOT NULL "
            "GROUP BY date HAVING count(DISTINCT series_id) = %s "
            "ORDER BY date DESC LIMIT 1",
            (ids, len(set(ids))),
        )
        row = cur.fetchone()
        if row is None:
            return None
        cur.execute(
            f"SELECT series_id, value FROM {relation} "
            "WHERE series_id = ANY(%s) AND date = %s",
            (ids, row[0]),
        )
        return row[0], {sid: float(v) for sid, v in cur.fetchall()}


def rates_latest(table: str, series_ids: Sequence[str]) -> dict:
    """{series_id: (date, value)} — each series' own latest observation."""
    relation = RATE_TABLES[table]
    with _cursor() as cur:
        cur.execute(
            f"SELECT DISTINCT ON (series_id) series_id, date, value FROM {relation} "
            "WHERE series_id = ANY(%s) AND value IS NOT NULL "
            "ORDER BY series_id, date DESC",
            (list(series_ids),),
        )
        return {sid: (d, float(v)) for sid, d, v in cur.fetchall()}


def rates_history(table: str, series_id: str, since: date) -> List[Tuple[date, float]]:
    relation = RATE_TABLES[table]
    with _cursor() as cur:
        cur.execute(
            f"SELECT date, value FROM {relation} "
            "WHERE series_id = %s AND value IS NOT NULL AND date >= %s ORDER BY date",
            (series_id, since),
        )
        return [(d, float(v)) for d, v in cur.fetchall()]


def rates_curve_history(
    table: str, series_ids: Sequence[str], since: date
) -> List[Tuple[date, dict]]:
    """Every date since `since` on which ALL the curve's series have a value,
    with those values — one complete market date per curve, as
    rates_curve_snapshot, but for the whole window (daily revaluation)."""
    relation = RATE_TABLES[table]
    ids = list(series_ids)
    with _cursor() as cur:
        cur.execute(
            f"SELECT date, series_id, value FROM {relation} "
            "WHERE series_id = ANY(%s) AND value IS NOT NULL AND date >= %s "
            "ORDER BY date",
            (ids, since),
        )
        rows = cur.fetchall()
    by_date: dict = {}
    for d, sid, v in rows:
        by_date.setdefault(d, {})[sid] = float(v)
    n = len(set(ids))
    return [(d, vals) for d, vals in sorted(by_date.items()) if len(vals) == n]


# ── rates.dtcc_* (DTCC public dissemination: traded swaps and swaptions) ─────
#
# data-ingest stores the swaption messages raw; which of them are prices, and
# how a premium becomes a volatility, is decided by the reader
# (swaption_market.py).


@dataclass(frozen=True, slots=True)
class SwapRate:
    tenor_years: int
    rate: float
    trades: int


def dtcc_swap_curves(product: str, since: date) -> dict:
    """{date: [SwapRate, ...]} — the par swap curve of each day since `since`,
    tenors ascending: the median fixed rate of that day's traded swaps."""
    with _cursor() as cur:
        cur.execute(
            "SELECT date, tenor_years, rate, trades FROM rates.dtcc_swap_rates "
            "WHERE product = %s AND date >= %s ORDER BY date, tenor_years",
            (product, since),
        )
        rows = cur.fetchall()
    curves: dict = {}
    for d, tenor, rate, trades in rows:
        curves.setdefault(d, []).append(SwapRate(int(tenor), float(rate), int(trades)))
    return curves


@dataclass(frozen=True, slots=True)
class SwaptionTrade:
    report_date: date
    trade_date: date
    option_type: str  # "call" | "put" | "other"
    expiry: date
    underlier_maturity: date
    strike: float
    notional: float
    premium: float
    platform: Optional[str]


def dtcc_swaption_trades(underlier: str, since: date) -> List[SwaptionTrade]:
    """New swaption trades on `underlier` reported since `since` that carry a
    price: a premium, a strike, a full (uncapped) notional and both dates.

    Novations, amendments, terminations and exercises are messages about an
    older trade, not prices; a capped notional makes premium / notional
    meaningless (the premium is published in full, the notional is not)."""
    with _cursor() as cur:
        cur.execute(
            "SELECT report_date, COALESCE((execution_timestamp AT TIME ZONE 'UTC')::date, "
            "report_date), option_type, expiry, underlier_maturity, strike, notional, "
            "premium, platform FROM rates.dtcc_swaptions "
            "WHERE underlier = %s AND report_date >= %s "
            "AND action_type = 'NEWT' AND event_type = 'TRAD' AND NOT notional_capped "
            "AND premium > 0 AND notional > 0 AND strike IS NOT NULL "
            "AND expiry IS NOT NULL AND underlier_maturity IS NOT NULL "
            "ORDER BY report_date, dissemination_id",
            (underlier, since),
        )
        return [
            SwaptionTrade(
                r[0],
                r[1],
                r[2],
                r[3],
                r[4],
                float(r[5]),
                float(r[6]),
                float(r[7]),
                r[8],
            )
            for r in cur.fetchall()
        ]


@dataclass(frozen=True, slots=True)
class FxOptionTrade:
    report_date: date
    trade_date: date
    executed: Optional[datetime]
    option_type: str  # "call" | "put", about the first currency of the pair
    call_currency: Optional[str]
    call_amount: Optional[float]
    put_currency: Optional[str]
    put_amount: Optional[float]
    strike: float
    expiry: date
    premium: float
    premium_currency: str


def dtcc_fx_option_trades(pair: str, since: date) -> List[FxOptionTrade]:
    """New vanilla option trades on `pair` ("EUR USD", as DTCC names it)
    reported since `since` that carry a price: a premium in a known currency,
    a strike, an expiry and uncapped amounts (data-ingest's dtcc-fx-options;
    the rules are in that source's docstring)."""
    with _cursor() as cur:
        cur.execute(
            "SELECT report_date, COALESCE((execution_timestamp AT TIME ZONE 'UTC')::date, "
            "report_date), execution_timestamp, option_type, call_currency, call_amount, "
            "put_currency, put_amount, strike, expiry, premium, premium_currency "
            "FROM fx.dtcc_options "
            "WHERE pair = %s AND report_date >= %s "
            "AND action_type = 'NEWT' AND event_type = 'TRAD' AND NOT notional_capped "
            "AND premium > 0 AND premium_currency IS NOT NULL AND strike > 0 "
            "AND expiry IS NOT NULL "
            "ORDER BY report_date, dissemination_id",
            (pair, since),
        )
        return [
            FxOptionTrade(
                r[0],
                r[1],
                r[2],
                r[3],
                r[4],
                None if r[5] is None else float(r[5]),
                r[6],
                None if r[7] is None else float(r[7]),
                float(r[8]),
                r[9],
                float(r[10]),
                r[11],
            )
            for r in cur.fetchall()
        ]


@dataclass(frozen=True, slots=True)
class CdsMessage:
    """One message about a single-name CDS, as DTCC published it."""

    dissemination_id: str
    original_dissemination_id: Optional[str]
    report_date: date
    action_type: Optional[str]
    event_type: Optional[str]
    executed_at: Optional[datetime]
    product: str
    upi: Optional[str]
    red_entity: Optional[str]
    effective_date: Optional[date]
    maturity: Optional[date]
    notional: Optional[float]
    currency: Optional[str]
    coupon: Optional[float]
    spread: Optional[float]
    spread_notation: Optional[str]
    upfront: Optional[float]
    upfront_currency: Optional[str]
    platform: Optional[str]
    package: Optional[bool]
    non_standard: Optional[bool]


#: The columns of `credit.dtcc_cds_trades` a CdsMessage holds, in its order.
CDS_MESSAGE_COLUMNS = (
    "dissemination_id",
    "original_dissemination_id",
    "report_date",
    "action_type",
    "event_type",
    "execution_timestamp",
    "product",
    "upi",
    "red_entity",
    "effective_date",
    "maturity",
    "notional",
    "currency",
    "coupon",
    "spread",
    "spread_notation",
    "upfront",
    "upfront_currency",
    "platform",
    "package",
    "non_standard",
)


def dtcc_cds_messages(since: date, until: date) -> List[CdsMessage]:
    """Every single-name CDS message reported from `since` to `until`, of every
    issuer: a message may correct one of another day, and an issuer is found
    through the messages of the others (data-ingest's dtcc-cds-trades). What
    they mean is decided by the reader, issuer_credit.py."""
    with _cursor() as cur:
        # The session's time zone must not move a trade to another day.
        columns = ", ".join(
            (
                "execution_timestamp AT TIME ZONE 'UTC'"
                if c == "execution_timestamp"
                else c
            )
            for c in CDS_MESSAGE_COLUMNS
        )
        cur.execute(
            f"SELECT {columns} FROM credit.dtcc_cds_trades "
            "WHERE report_date BETWEEN %s AND %s "
            "ORDER BY report_date, dissemination_id",
            (since, until),
        )
        return [CdsMessage(*row) for row in cur.fetchall()]


# ── fundamentals.sec_* (SEC EDGAR 10-K / 10-Q, S&P 500) ──────────────────────
#
# `tickers` holds every ticker of a company, space-separated ("GOOG GOOGL"):
# a company is looked up by ticker once, in the small filings table, and
# everything else is read by CIK.


@dataclass(frozen=True, slots=True)
class SecCompany:
    cik: int
    tickers: Tuple[str, ...]
    name: Optional[str]
    sic: Optional[str]
    sic_description: Optional[str]
    last_filed: date


def sec_companies() -> List[SecCompany]:
    """Every company with a report in the store, as its latest filing names it."""
    with _cursor() as cur:
        cur.execute(
            "SELECT DISTINCT ON (cik) cik, tickers, entity_name, sic, sic_description, filed "
            "FROM fundamentals.sec_filings ORDER BY cik, filed DESC"
        )
        rows = cur.fetchall()
    return [
        SecCompany(int(c), tuple(t.split()), n, s, sd, f) for c, t, n, s, sd, f in rows
    ]


def sec_company(ticker: str) -> Optional[SecCompany]:
    with _cursor() as cur:
        cur.execute(
            "SELECT cik, tickers, entity_name, sic, sic_description, filed "
            "FROM fundamentals.sec_filings WHERE %s = ANY(string_to_array(tickers, ' ')) "
            "ORDER BY filed DESC LIMIT 1",
            (ticker.upper(),),
        )
        row = cur.fetchone()
    if row is None:
        return None
    c, t, n, s, sd, f = row
    return SecCompany(int(c), tuple(t.split()), n, s, sd, f)


@dataclass(frozen=True, slots=True)
class SecFact:
    concept: str
    unit: str
    period_start: Optional[date]
    period_end: date
    duration_days: int
    value: float
    form: str
    filed: date
    accession: str


def sec_facts(cik: int, concepts: Sequence[str]) -> List[SecFact]:
    """Every stored fact of these concepts for one company, every filing's
    figure kept (a later 10-K restating a period is its own row)."""
    with _cursor() as cur:
        cur.execute(
            "SELECT concept, unit, period_start, period_end, duration_days, value, form, "
            "filed, accession FROM fundamentals.sec_facts "
            "WHERE cik = %s AND concept = ANY(%s) AND value IS NOT NULL",
            (cik, list(concepts)),
        )
        return [SecFact(*r[:5], float(r[5]), *r[6:]) for r in cur.fetchall()]


@dataclass(frozen=True, slots=True)
class SecFiling:
    accession: str
    form: str
    filed: date
    report_date: Optional[date]
    url: Optional[str]


def sec_filings(cik: int, limit: int = 12) -> List[SecFiling]:
    with _cursor() as cur:
        cur.execute(
            "SELECT accession, form, filed, report_date, url FROM fundamentals.sec_filings "
            "WHERE cik = %s ORDER BY filed DESC LIMIT %s",
            (cik, limit),
        )
        return [SecFiling(*r) for r in cur.fetchall()]


def sec_filing_urls(cik: int, accessions: Sequence[str]) -> dict:
    """{accession: document URL} — the source link of each figure shown."""
    with _cursor() as cur:
        cur.execute(
            "SELECT accession, url FROM fundamentals.sec_filings "
            "WHERE cik = %s AND accession = ANY(%s)",
            (cik, list(accessions)),
        )
        return {a: u for a, u in cur.fetchall()}


def dividend_yield_history(ticker: str, since: date) -> List[Tuple[date, float]]:
    """(date, trailing yield) rows since `since` — plus the last one before it,
    so an on-or-before lookup at the window's start has a value."""
    with _cursor() as cur:
        cur.execute(
            "(SELECT date, trailing_yield FROM prices.dividend_yields "
            " WHERE ticker = %s AND date < %s AND trailing_yield IS NOT NULL "
            " ORDER BY date DESC LIMIT 1) UNION ALL "
            "(SELECT date, trailing_yield FROM prices.dividend_yields "
            " WHERE ticker = %s AND date >= %s AND trailing_yield IS NOT NULL) "
            "ORDER BY 1",
            (ticker.upper(), since, ticker.upper(), since),
        )
        return [(d, float(v)) for d, v in cur.fetchall()]


# ── credit.rating_default_rates (ESMA CEREP: yearly, percent) ────────────────


def rating_default_rates(agency: str, rating: str) -> List[Tuple[date, int, float]]:
    """(1 January, defaults, default rate in percent) of each calendar year
    the agency reported for this rating category: the share of the issuers
    rated there at the start of the year that defaulted during it."""
    with _cursor() as cur:
        cur.execute(
            "SELECT period_start, defaults, default_rate "
            "FROM credit.rating_default_rates "
            "WHERE agency = %s AND rating = %s "
            "  AND period_end - period_start BETWEEN 364 AND 365 "
            "ORDER BY period_start",
            (agency, rating),
        )
        return [(d, int(n), float(r)) for d, n, r in cur.fetchall()]


# ── fx.ecb_reference_rates (units of currency per EUR) ───────────────────────


def ecb_fx_history(
    currencies: Sequence[str], since: Optional[date] = None
) -> "pd.DataFrame":
    """date-indexed, one column per currency, units per EUR — only the dates
    on which every requested currency was fixed (the ECB fixes them together,
    so this drops only a currency's first/last days)."""
    wanted = [c for c in currencies if c != "EUR"]
    sql = (
        "SELECT date, currency, value FROM fx.ecb_reference_rates "
        "WHERE currency = ANY(%s)"
    )
    params: list = [wanted]
    if since is not None:
        sql += " AND date >= %s"
        params.append(since)
    with _cursor() as cur:
        cur.execute(sql + " ORDER BY date", params)
        rows = cur.fetchall()
    frame = (
        pd.DataFrame(rows, columns=["date", "currency", "value"])
        .pivot(index="date", columns="currency", values="value")
        .dropna()
        if rows
        else pd.DataFrame(columns=wanted)
    )
    if "EUR" in currencies:
        frame["EUR"] = 1.0
    return frame.sort_index()


# ── options.chain_snapshot ───────────────────────────────────────────────────


@dataclass(frozen=True, slots=True)
class OptionChainRow:
    """One row of options.chain_snapshot, as written by data-ingest's
    options-chain-snapshot source — see ~/data-ingest's README for the
    schema and why history can only be built by running that source daily,
    never backfilled from yfinance."""

    snapshot_date: date
    expiry: date
    option_type: str  # "call" or "put"
    strike: float
    bid: Optional[float]
    ask: Optional[float]
    last_price: Optional[float]
    volume: int
    open_interest: int
    implied_volatility: Optional[float]


def latest_options_snapshot_date(ticker: str) -> Optional[date]:
    """The most recent date data-ingest captured a chain for this ticker, if any."""
    with _cursor() as cur:
        cur.execute(
            "SELECT MAX(date) FROM options.chain_snapshot WHERE ticker = %s",
            (ticker.upper(),),
        )
        row = cur.fetchone()
        return row[0] if row and row[0] is not None else None


def options_chain_tickers(since: date) -> List[str]:
    """The tickers with an option-chain snapshot on or after `since`: the
    universe data-ingest currently tracks (OPTIONS_CHAIN_TICKERS)."""
    with _cursor() as cur:
        cur.execute(
            "SELECT DISTINCT ticker FROM options.chain_snapshot WHERE date >= %s "
            "ORDER BY ticker",
            (since,),
        )
        return [r[0] for r in cur.fetchall()]


def options_chain_iv_tickers(since: date) -> List[str]:
    """The tickers whose computed chain (options.chain_iv, WP 31) has a
    non-empty load on or after `since`, from data-ingest's registry: the
    universe a pricing under QM_OPTION_DATA=chain_iv can read."""
    with _cursor() as cur:
        cur.execute(
            "SELECT DISTINCT ticker FROM options.chain_iv_loads "
            "WHERE date >= %s AND row_count > 0 ORDER BY ticker",
            (since,),
        )
        return [r[0] for r in cur.fetchall()]


def options_chain_snapshot(
    ticker: str, as_of: Optional[date] = None
) -> List[OptionChainRow]:
    """One ticker's full chain on `as_of` (or its latest stored date, if
    omitted). Empty list if data-ingest has never captured this ticker —
    options-chain-snapshot tracks a small fixed universe
    (OPTIONS_CHAIN_TICKERS), not every ticker sp500-prices does, so an empty
    result here is routine, not an error, and there is no live fallback.
    """
    snapshot_date = as_of or latest_options_snapshot_date(ticker)
    if snapshot_date is None:
        return []

    with _cursor() as cur:
        cur.execute(
            "SELECT date, expiry, option_type, strike, bid, ask, last_price, "
            "volume, open_interest, implied_volatility "
            "FROM options.chain_snapshot WHERE ticker = %s AND date = %s "
            "ORDER BY expiry, option_type, strike",
            (ticker.upper(), snapshot_date),
        )
        rows = cur.fetchall()

    return [
        OptionChainRow(
            snapshot_date=r[0],
            expiry=r[1],
            option_type=r[2],
            strike=float(r[3]),
            bid=float(r[4]) if r[4] is not None else None,
            ask=float(r[5]) if r[5] is not None else None,
            last_price=float(r[6]) if r[6] is not None else None,
            volume=int(r[7]),
            open_interest=int(r[8]),
            implied_volatility=float(r[9]) if r[9] is not None else None,
        )
        for r in rows
    ]


# ── options.chain_iv: the quotes cleaned at ingestion (WP 31) ────────────────


@dataclass(frozen=True, slots=True)
class ChainIvRow:
    """One row of options.chain_iv, written by data-ingest's options-chain-iv
    source from options.chain_snapshot: one OTM quote (both sides near the
    forward, the ITM one flagged `not_otm`), its expiry's forward and
    discount, and our own Black-76 implied vol on its European price. The
    contract, flags included, is data-ingest's docs/sources.md."""

    expiry: date
    root: str
    option_type: str  # "call" or "put"
    strike: float
    ttm: float  # ACT/365F, from the session's close to the settlement time
    bid: Optional[float]
    ask: Optional[float]
    mid: Optional[float]
    exercise: str  # "european" or "american"
    forward: float
    discount: float
    implied_vol: Optional[float]
    log_moneyness: float
    flags: int


@dataclass(frozen=True, slots=True)
class ChainIvExpiry:
    """One accepted (ticker, expiry, root) of options.chain_iv_expiries."""

    expiry: date
    root: str
    ttm: float
    forward: float
    discount: float
    spot: Optional[float]
    discount_source: Optional[str]  # "parity" or "fred"
    #: The years `discount` counts (data-ingest#111): from the premium's
    #: payment to the exercise's, 0 when both fall on one day. None on a row
    #: computed before that count existed: `discount` then counts `ttm`.
    discount_ttm: Optional[float] = None


@dataclass(frozen=True)
class ChainIvLoad:
    """The latest computed chain of a ticker on or before a date, from
    data-ingest's registry options.chain_iv_loads (one row per ticker and
    day, written with the rows)."""

    snapshot_date: date
    row_count: int
    checksum: Optional[str]
    method_version: int
    curve_source: Optional[str]
    #: False when the stored NYSE calendar does not reach snapshot_date:
    #: whether it was a session is not known (market_snapshot refuses it).
    calendar_covers: bool = True


def options_chain_iv_load_on_or_before(
    ticker: str, as_of: date
) -> Optional[ChainIvLoad]:
    """The latest load dated an NYSE session. data-ingest also stores the
    stocks' and ETFs' snapshot of a market holiday: the previous session's
    quotes again, under a later date and without the index chains (its #54),
    so SPY would lose its ^SPX surface that day (issue #936). A day outside
    the stored calendar is returned with calendar_covers False."""
    with _cursor() as cur:
        cur.execute(
            "SELECT l.date, l.row_count, l.checksum, l.method_version, "
            "l.curve_source, c.exchange IS NOT NULL "
            "FROM options.chain_iv_loads l "
            "LEFT JOIN refdata.calendar_coverage c ON c.exchange = 'NYSE' "
            "AND l.date BETWEEN c.first_day AND c.last_day "
            "WHERE l.ticker = %s AND l.date <= %s "
            "AND (c.exchange IS NULL OR EXISTS ("
            "SELECT 1 FROM refdata.exchange_sessions s "
            "WHERE s.exchange = 'NYSE' AND s.day = l.date)) "
            "ORDER BY l.date DESC LIMIT 1",
            (ticker.upper(), as_of),
        )
        row = cur.fetchone()
    if not row:
        return None
    return ChainIvLoad(
        snapshot_date=row[0],
        row_count=int(row[1]),
        checksum=row[2],
        method_version=int(row[3]),
        curve_source=row[4],
        calendar_covers=bool(row[5]),
    )


def options_chain_iv(ticker: str, as_of: date) -> List[ChainIvRow]:
    """Every stored row of a ticker's computed chain on `as_of`, flags
    included: the reader decides what to keep (market_snapshot)."""
    with _cursor() as cur:
        cur.execute(
            "SELECT expiry, root, option_type, strike, ttm, bid, ask, mid, exercise, "
            "forward, discount, implied_vol, log_moneyness, flags "
            "FROM options.chain_iv WHERE ticker = %s AND date = %s "
            "ORDER BY expiry, root, option_type, strike",
            (ticker.upper(), as_of),
        )
        rows = cur.fetchall()

    def f(x):
        return float(x) if x is not None else None

    return [
        ChainIvRow(
            expiry=r[0],
            root=r[1],
            option_type=r[2],
            strike=float(r[3]),
            ttm=float(r[4]),
            bid=f(r[5]),
            ask=f(r[6]),
            mid=f(r[7]),
            exercise=r[8],
            forward=float(r[9]),
            discount=float(r[10]),
            implied_vol=f(r[11]),
            log_moneyness=float(r[12]),
            flags=int(r[13]),
        )
        for r in rows
    ]


def options_chain_iv_expiries(ticker: str, as_of: date) -> List[ChainIvExpiry]:
    """The accepted expiries of a ticker's computed chain on `as_of`, in
    maturity order: the market's forwards and discounts.

    `discount_ttm` is read through the row's JSON, where a column that does
    not exist yet is a NULL like any other (data-ingest#111 adds it): one
    statement serves both schemas, and every database error stays one."""
    with _cursor() as cur:
        cur.execute(
            "SELECT expiry, root, ttm, forward, discount, spot, discount_source, "
            "(to_jsonb(e) ->> 'discount_ttm')::double precision "
            "FROM options.chain_iv_expiries e WHERE ticker = %s AND date = %s "
            "AND status = 'accepted' AND forward IS NOT NULL AND discount IS NOT NULL "
            "AND ttm > 0 ORDER BY ttm",
            (ticker.upper(), as_of),
        )
        rows = cur.fetchall()
    return [
        ChainIvExpiry(
            expiry=r[0],
            root=r[1],
            ttm=float(r[2]),
            forward=float(r[3]),
            discount=float(r[4]),
            spot=float(r[5]) if r[5] is not None else None,
            discount_source=r[6],
            discount_ttm=float(r[7]) if r[7] is not None else None,
        )
        for r in rows
    ]


def options_chain_iv_dividends(ticker: str, as_of: date) -> List[Tuple[float, float]]:
    """The discrete cash dividends a ticker's American forwards were computed
    with on `as_of` (options.chain_iv_dividends, data-ingest#41): (ttm,
    amount), in ex-date order. Empty when none is stored (an index priced by
    parity, a ticker on the trailing yield) or the table does not exist."""
    with _cursor() as cur:
        cur.execute("SELECT to_regclass('options.chain_iv_dividends')")
        if cur.fetchone()[0] is None:
            return []
        cur.execute(
            "SELECT ttm, amount FROM options.chain_iv_dividends "
            "WHERE ticker = %s AND date = %s AND ttm > 0 ORDER BY ttm",
            (ticker.upper(), as_of),
        )
        rows = cur.fetchall()
    return [(float(r[0]), float(r[1])) for r in rows]


# ── prices.sp500_daily / prices.dividend_yields, for the vol-surface pipeline ──

# A close or a trailing yield older than this is treated as absent rather
# than used: sp500-prices and dividend-yields both run on a Mon-Fri schedule,
# so a healthy pipeline never produces a gap this wide, and using a stale
# number silently would be worse than falling back to a live fetch.
_MAX_PRICE_AGE_DAYS = 7
_MAX_DIVIDEND_AGE_DAYS = 30


def latest_price(ticker: str) -> Optional[Tuple[date, float]]:
    """Most recent (date, close) from prices.sp500_daily, or None if there is
    none or it is too stale. sp500-prices' tracked universe (519 tickers,
    including the index ETFs options-chain-snapshot uses) already covers
    everything the vol-surface pipeline's default ticker set needs."""
    with _cursor() as cur:
        cur.execute(
            "SELECT date, close FROM prices.sp500_daily "
            "WHERE ticker = %s AND close IS NOT NULL ORDER BY date DESC LIMIT 1",
            (ticker.upper(),),
        )
        row = cur.fetchone()
    if not row:
        return None
    as_of, price = row[0], float(row[1])
    if (date.today() - as_of).days > _MAX_PRICE_AGE_DAYS:
        return None
    return as_of, price


def latest_dividend_yield(ticker: str) -> Optional[Tuple[date, float]]:
    """Most recent (date, trailing_yield) from prices.dividend_yields, or
    None if there is none or it is too stale."""
    with _cursor() as cur:
        cur.execute(
            "SELECT date, trailing_yield FROM prices.dividend_yields "
            "WHERE ticker = %s AND trailing_yield IS NOT NULL ORDER BY date DESC LIMIT 1",
            (ticker.upper(),),
        )
        row = cur.fetchone()
    if not row:
        return None
    as_of, value = row[0], float(row[1])
    if (date.today() - as_of).days > _MAX_DIVIDEND_AGE_DAYS:
        return None
    return as_of, value


# ── As-of lookups, for pricing against a stored market date ────────────────
#
# Unlike latest_price / latest_dividend_yield above, these apply no
# staleness rule of their own: the caller is valuing on a specific stored
# date and decides how old is too old, and says so (see market_snapshot.py).


def options_snapshot_date_on_or_before(ticker: str, as_of: date) -> Optional[date]:
    """The latest date <= as_of on which data-ingest captured this ticker's chain."""
    with _cursor() as cur:
        cur.execute(
            "SELECT MAX(date) FROM options.chain_snapshot WHERE ticker = %s AND date <= %s",
            (ticker.upper(), as_of),
        )
        row = cur.fetchone()
        return row[0] if row and row[0] is not None else None


@dataclass(frozen=True)
class ChainSnapshotLoad:
    """The latest stored chain of a ticker on or before a date, with its row in
    data-ingest's load registry (`options.chain_snapshot_loads`, written in
    the same transaction as the chain). `checksum` is None when the registry
    has no row for that snapshot (not deployed yet, or a date it never saw):
    the caller then reads the chain to know what it holds."""

    snapshot_date: date
    loaded_at: Optional[datetime] = None
    row_count: Optional[int] = None
    checksum: Optional[str] = None


def options_chain_load_on_or_before(
    ticker: str, as_of: date
) -> Optional[ChainSnapshotLoad]:
    """One indexed read: the latest snapshot date <= as_of (from the chain
    itself, so a registry lagging behind cannot hide a newer chain) and its
    registry row, if any. None if the ticker has no snapshot at all."""
    t = ticker.upper()
    try:
        with _cursor() as cur:
            cur.execute(
                "SELECT s.d, l.loaded_at, l.row_count, l.checksum FROM "
                "(SELECT MAX(date) AS d FROM options.chain_snapshot "
                " WHERE ticker = %s AND date <= %s) s "
                "LEFT JOIN options.chain_snapshot_loads l "
                "ON l.ticker = %s AND l.date = s.d",
                (t, as_of, t),
            )
            row = cur.fetchone()
    except StoreUnavailable as exc:
        if psycopg is None or not isinstance(
            exc.__cause__, psycopg.errors.UndefinedTable
        ):
            raise
        # The registry does not exist yet: the snapshot date alone.
        snap = options_snapshot_date_on_or_before(t, as_of)
        return ChainSnapshotLoad(snap) if snap is not None else None
    if not row or row[0] is None:
        return None
    return ChainSnapshotLoad(
        snapshot_date=row[0],
        loaded_at=row[1],
        row_count=int(row[2]) if row[2] is not None else None,
        checksum=row[3],
    )


def price_on_or_before(ticker: str, as_of: date) -> Optional[Tuple[date, float]]:
    """Latest (date, close) with date <= as_of, from the same closes as
    price_history (the international table first, then sp500_daily)."""
    with _cursor() as cur:
        cur.execute(
            f"SELECT date, close FROM {_ALL_CLOSES} "
            "WHERE ticker = %s AND date <= %s AND close IS NOT NULL "
            "ORDER BY date DESC, priority ASC LIMIT 1",
            (ticker.upper(), as_of),
        )
        row = cur.fetchone()
    return (row[0], float(row[1])) if row else None


def dividend_yield_on_or_before(
    ticker: str, as_of: date
) -> Optional[Tuple[date, float]]:
    """Latest (date, trailing_yield) from prices.dividend_yields with date <= as_of.
    A non-payer is stored as 0.0, so an absent row means "never ingested",
    not "pays nothing"."""
    with _cursor() as cur:
        cur.execute(
            "SELECT date, trailing_yield FROM prices.dividend_yields "
            "WHERE ticker = %s AND date <= %s AND trailing_yield IS NOT NULL "
            "ORDER BY date DESC LIMIT 1",
            (ticker.upper(), as_of),
        )
        row = cur.fetchone()
    return (row[0], float(row[1])) if row else None


# ── Backtest reads (blueprint/wp/24-backtest.md, lot B8) ────────────────────
#
# prices.raw_daily   bars as quoted, never adjusted: the engine keeps a book in
#                    shares and cash and applies dividends and splits itself.
#                    Never prices.sp500_daily here: its closes are adjusted as
#                    of the day each row was written.
# prices.dividends   (ticker, ex_date, amount per share)
# prices.splits      (ticker, date, ratio = new shares per old)
# macro.fred_series, factors.french_daily: versioned (observed_at). The
#                    backtest reads the FIRST vintage stored for each date, the
#                    closest this database has to the value known that day, and
#                    one a later revision cannot move under a replay.


def raw_daily_bars(
    tickers: Sequence[str], start: date, end: date
) -> List[Tuple[date, str, float, float, float, float, Optional[int]]]:
    """(date, ticker, open, high, low, close, volume), by date then ticker.
    A day without a quote has no row."""
    with _cursor() as cur:
        cur.execute(
            "SELECT date, ticker, open, high, low, close, volume "
            "FROM prices.raw_daily "
            "WHERE ticker = ANY(%s) AND date BETWEEN %s AND %s "
            "ORDER BY date, ticker",
            (list(tickers), start, end),
        )
        return cur.fetchall()


def raw_daily_coverage(tickers: Sequence[str]) -> dict:
    """ticker → (first date, last date, number of bars)."""
    with _cursor() as cur:
        cur.execute(
            "SELECT ticker, min(date), max(date), count(*) FROM prices.raw_daily "
            "WHERE ticker = ANY(%s) GROUP BY ticker",
            (list(tickers),),
        )
        return {t: (lo, hi, int(n)) for t, lo, hi, n in cur.fetchall()}


def sp500_membership() -> List[Tuple[str, date, Optional[date]]]:
    """Every spell of a ticker in the S&P 500, from the latest snapshot of
    `prices.sp500_membership`: (ticker, date added, date removed or None). A
    ticker that left and came back has one row per spell."""
    with _cursor() as cur:
        cur.execute(
            "SELECT ticker, date_added, date_removed FROM prices.sp500_membership "
            "WHERE as_of = (SELECT max(as_of) FROM prices.sp500_membership) "
            "ORDER BY ticker, date_added"
        )
        return [(t, a, r) for t, a, r in cur.fetchall()]


def dividends(
    tickers: Sequence[str], start: date, end: date
) -> List[Tuple[str, date, float]]:
    with _cursor() as cur:
        cur.execute(
            "SELECT ticker, ex_date, amount FROM prices.dividends "
            "WHERE ticker = ANY(%s) AND ex_date BETWEEN %s AND %s "
            "ORDER BY ex_date, ticker",
            (list(tickers), start, end),
        )
        return cur.fetchall()


def splits(
    tickers: Sequence[str], start: date, end: date
) -> List[Tuple[str, date, float]]:
    with _cursor() as cur:
        cur.execute(
            "SELECT ticker, date, ratio FROM prices.splits "
            "WHERE ticker = ANY(%s) AND date BETWEEN %s AND %s "
            "ORDER BY date, ticker",
            (list(tickers), start, end),
        )
        return cur.fetchall()


def sp500_delistings(
    tickers: Sequence[str],
) -> List[Tuple[str, date, Optional[date], str, Optional[str]]]:
    """(ticker, date removed from the index, Form 25 filing date, status,
    reason) of the rows of `prices.sp500_delistings` that end a listing:
    status `delisted` or `deregistered` (data-ingest
    `sources/sp500_delistings.py`). A ticker reused by a later company can
    have several rows."""
    with _cursor() as cur:
        cur.execute(
            "SELECT ticker, date_removed, filed, status, reason "
            "FROM prices.sp500_delistings "
            "WHERE ticker = ANY(%s) AND status IN ('delisted', 'deregistered') "
            "ORDER BY ticker, date_removed",
            (list(tickers),),
        )
        return cur.fetchall()


# options.chain_history (end-of-day chains, data-ingest #51), with the
#                    forwards and discounts data-ingest computes on them in
#                    options.chain_history_iv_expiries; refdata.final_settlements
#                    (the AM settlement values). Each (source, date) is its own
#                    computation: a run reads one source. option_history.py
#                    chooses between chain_history and its files.


# The expiries whose forward a run may use (#1018): the accepted ones, and those
# whose recorded rejection is the dispersion of their quotes. data-ingest measured
# the forwards of these as good as the others' on ^SPX expiries of 14 days to a
# year, June 2020 to January 2021 (its docs/sources.md, #120). Their quotes are
# noisier: the engine checks parity on the strike it trades or marks, when both
# its call and its put are quoted.
_USABLE_FORWARD = (
    "(e.status = 'accepted' OR (e.rejection_reason = 'parity_dispersion' "
    "AND e.forward > 0 AND e.discount > 0))"
)


def option_history_coverage() -> List[Tuple[str, str, date, date]]:
    """(source, ticker, first day, last day) of the option history whose forwards
    are computed: what an option strategy can run on."""
    with _cursor() as cur:
        cur.execute("SELECT to_regclass('options.chain_history_iv_loads')")
        if cur.fetchone()[0] is None:
            return []
        cur.execute(
            "SELECT source, ticker, min(date), max(date) "
            "FROM options.chain_history_iv_loads GROUP BY source, ticker"
        )
        return cur.fetchall()


def option_history_terms(
    source: str, ticker: str, root: str, start: date, end: date, max_expiry_days: int
) -> List[Tuple[date, date, float, float, bool, Optional[float]]]:
    """(date, expiry, forward, discount, dispersed, parity_forward) of the expiries of one root
    whose forward can be used, up to `max_expiry_days` calendar days ahead.
    `dispersed`: rejected by data-ingest on the dispersion of its quotes.
    `parity_forward`: what the quotes of an American expiry imply, None for an
    index: `forward` rests on the close, which they are not of the moment of."""
    with _cursor() as cur:
        cur.execute(
            "SELECT e.date, e.expiry, e.forward, e.discount, e.status <> 'accepted', "
            "e.parity_forward "
            "FROM options.chain_history_iv_expiries e "
            f"WHERE e.source = %s AND e.ticker = %s AND e.root = %s AND {_USABLE_FORWARD} "
            "AND e.date BETWEEN %s AND %s AND e.expiry <= e.date + %s "
            "ORDER BY e.date, e.expiry",
            (source, ticker, root, start, end, max_expiry_days),
        )
        return cur.fetchall()


def option_history_quotes(
    source: str,
    ticker: str,
    root: str,
    start: date,
    end: date,
    max_expiry_days: int,
    max_abs_log_moneyness: float,
    closes: Sequence[Tuple[date, float]],
) -> List[Tuple[date, date, bool, float, Optional[float], Optional[float]]]:
    """(date, expiry, is_call, strike, bid, ask) of one root, sorted by date,
    within `max_abs_log_moneyness` of the expiry's forward: the chain an
    option strategy may trade, filtered as its conventions declare. An expiry
    without a usable forward is read too, around the index's close of the
    day (`closes`): the engine has to know that it was listed (#1018)."""
    with _cursor() as cur:
        cur.execute(
            "SELECT h.date, h.expiry, h.option_type = 'call', h.strike, h.bid, h.ask "
            "FROM options.chain_history h LEFT JOIN options.chain_history_iv_expiries e "
            "ON e.source = h.source AND e.ticker = h.ticker AND e.root = h.root "
            f"AND e.date = h.date AND e.expiry = h.expiry AND {_USABLE_FORWARD} "
            "LEFT JOIN unnest(%s::date[], %s::float8[]) c(date, close) ON c.date = h.date "
            "WHERE h.source = %s AND h.ticker = %s AND h.root = %s "
            "AND h.date BETWEEN %s AND %s AND h.expiry <= h.date + %s "
            "AND abs(ln(h.strike / coalesce(e.forward, c.close))) <= %s "
            "ORDER BY h.date, h.expiry, h.option_type, h.strike",
            (
                [d for d, _ in closes],
                [float(c) for _, c in closes],
                source,
                ticker,
                root,
                start,
                end,
                max_expiry_days,
                max_abs_log_moneyness,
            ),
        )
        return cur.fetchall()


def option_history_registry(
    table: str, source: str, ticker: str, start: date, end: date
) -> List[Tuple[date, int, int]]:
    """(date, rows, loaded_at in microseconds) of the sessions loaded of
    `chain_history` or `chain_history_iv`: what their files are held against."""
    from .option_files import REGISTRY_SQL, TABLES

    if table not in TABLES:
        raise ValueError(f"{table!r}: one of {', '.join(TABLES)}")
    with _cursor() as cur:
        cur.execute(REGISTRY_SQL.format(table=table), (source, ticker, start, end))
        return cur.fetchall()


def final_settlements(trading_class: str) -> List[Tuple[date, float]]:
    """(expiry, value) of one trading class (SPX: the AM special opening
    quotation)."""
    with _cursor() as cur:
        cur.execute(
            "SELECT expiry, value FROM refdata.final_settlements "
            "WHERE trading_class = %s ORDER BY expiry",
            (trading_class,),
        )
        return [(e, float(v)) for e, v in cur.fetchall()]


def index_closes(ticker: str, start: date, end: date) -> List[Tuple[date, float]]:
    """(date, close) of an index in prices.sp500_daily. An index level is not
    adjusted, unlike the stocks' and ETFs' closes there."""
    with _cursor() as cur:
        cur.execute(
            "SELECT date, close FROM prices.sp500_daily WHERE ticker = %s "
            "AND date BETWEEN %s AND %s AND close IS NOT NULL ORDER BY date",
            (ticker, start, end),
        )
        return [(d, float(c)) for d, c in cur.fetchall()]


def fred_first_vintage(
    series_id: str, start: date, end: date
) -> List[Tuple[date, float]]:
    """(date, value) of a FRED series, first vintage stored for each date."""
    with _cursor() as cur:
        cur.execute(
            "SELECT DISTINCT ON (date) date, value FROM macro.fred_series "
            "WHERE series_id = %s AND value IS NOT NULL "
            "AND date BETWEEN %s AND %s ORDER BY date, observed_at",
            (series_id, start, end),
        )
        return [(d, float(v)) for d, v in cur.fetchall()]


def french_first_vintage(
    dataset: str, start: date, end: date
) -> List[Tuple[date, str, float]]:
    """(date, factor, value in percent, as published) of one of Kenneth
    French's daily datasets, first vintage stored for each date."""
    with _cursor() as cur:
        cur.execute(
            "SELECT DISTINCT ON (date, factor) date, factor, value "
            "FROM factors.french_daily "
            "WHERE dataset = %s AND date BETWEEN %s AND %s "
            "ORDER BY date, factor, observed_at",
            (dataset, start, end),
        )
        return [(d, f, float(v)) for d, f, v in cur.fetchall()]


def french_vintages(
    dataset: str, start: date, end: date
) -> List[Tuple[date, str, float, date, bool]]:
    """(date, factor, value in percent, day it was stored, whether that was the
    first load of the dataset) of every vintage of one of Kenneth French's
    daily datasets: a day he revised has a row per value. The first load holds
    a century of history, so its day says nothing of when a value was
    published."""
    with _cursor() as cur:
        cur.execute(
            "SELECT date, factor, value, (observed_at AT TIME ZONE 'UTC')::date, "
            "observed_at = (SELECT min(observed_at) FROM factors.french_daily "
            "WHERE dataset = %s) "
            "FROM factors.french_daily "
            "WHERE dataset = %s AND date BETWEEN %s AND %s "
            "ORDER BY date, factor, observed_at",
            (dataset, dataset, start, end),
        )
        return [(d, f, float(v), o, bool(i)) for d, f, v, o, i in cur.fetchall()]


def sp500_sectors(
    scheme: str, tickers: Sequence[str], start: date, end: date
) -> List[Tuple[str, date, Optional[date], Optional[str], Optional[str]]]:
    """The spells of `prices.sp500_sectors` of one scheme (`gics` or `sic`) in
    force at some point between two dates, for these tickers: (ticker, valid
    from, valid to or None, sector, industry), a spell holding from its first
    day to the day before `valid_to`. `sector` is None where the sources say
    nothing (data-ingest never carries today's sector back). The table is
    replaced as a whole by each run of `sp500-sectors`, so it holds one
    version. Empty when the table does not exist yet: the caller says so."""
    with _cursor() as cur:
        cur.execute("SELECT to_regclass('prices.sp500_sectors') IS NOT NULL")
        (exists,) = cur.fetchone()
        if not exists:
            return []
        cur.execute(
            "SELECT ticker, valid_from, valid_to, sector, industry "
            "FROM prices.sp500_sectors "
            "WHERE scheme = %s AND ticker = ANY(%s) AND valid_from <= %s "
            "AND (valid_to IS NULL OR valid_to > %s) "
            "ORDER BY ticker, valid_from",
            (scheme, list(tickers), end, start),
        )
        return cur.fetchall()


def filing_items(
    tickers: Sequence[str], items: Sequence[str], end: date
) -> List[Tuple[str, str, date, int, float, str, date, str]]:
    """Every figure of these items in a filing made on or before `end` by a
    company one of `tickers` names, as `fundamentals.items` holds it:
    (company tickers space-separated, item, period end, duration in days,
    value, form, filing date, accession). A filing reports several periods
    (the comparatives): one row each."""
    with _cursor() as cur:
        cur.execute(
            "SELECT tickers, item, period_end, duration_days, value, form, filed, "
            "accession FROM fundamentals.items "
            "WHERE string_to_array(tickers, ' ') && %s::text[] "
            "AND item = ANY(%s) AND filed <= %s "
            "ORDER BY filed, accession, item, period_end",
            (list(tickers), list(items), end),
        )
        return [
            (t, i, p, int(d), float(v), f, fd, a)
            for t, i, p, d, v, f, fd, a in cur.fetchall()
        ]


# ── The Infrastructure page's aggregates (issue #404) ───────────────────────


def table_statistics(schemas: Sequence[str]) -> Dict[str, int]:
    """Every table of `schemas` with its row count as Postgres's statistics
    estimate it (pg_class.reltuples, refreshed by ANALYZE): instant, where a
    count(*) of the larger tables takes seconds. -1 (never analysed) is 0."""
    with _cursor() as cur:
        cur.execute(
            "SELECT n.nspname || '.' || c.relname, c.reltuples::bigint "
            "FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace "
            "WHERE n.nspname = ANY(%s) AND c.relkind IN ('r', 'p') "
            "AND NOT c.relispartition",
            (list(schemas),),
        )
        return {name: max(int(rows), 0) for name, rows in cur.fetchall()}


def table_last_date(table: str, column: str) -> Optional[date]:
    """The latest value of a table's DATE column: how far it goes."""
    from psycopg import sql

    schema, name = table.split(".", 1)
    with _cursor() as cur:
        cur.execute(
            sql.SQL("SELECT max({}) FROM {}.{}").format(
                sql.Identifier(column), sql.Identifier(schema), sql.Identifier(name)
            )
        )
        row = cur.fetchone()
        return row[0] if row else None


def registry_tickers(registry: str) -> int:
    """How many tickers a load registry (options.chain_*_loads) holds a
    non-empty load of on its latest date: a count, never the tickers."""
    from psycopg import sql

    schema, name = registry.split(".", 1)
    with _cursor() as cur:
        cur.execute(
            sql.SQL(
                "SELECT count(DISTINCT ticker) FROM {t} WHERE row_count > 0 "
                "AND date = (SELECT max(date) FROM {t})"
            ).format(t=sql.Identifier(schema, name))
        )
        row = cur.fetchone()
        return int(row[0]) if row else 0
