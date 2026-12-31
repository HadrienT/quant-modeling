"""The Infrastructure page's data (issue #404): every dataset behind the site,
where it comes from and what reads it, and the live figures that can be
shown publicly.

DATASETS is the one description of the data: the page draws its source ->
DAG -> table -> consumers graph from it (served by GET /api/site/
infrastructure, never copied into the front end). Each entry is keyed by its
data-ingest source name (one Airflow DAG per source, `ingest_<name>`), and the
live read checks the description against the database: a table data-ingest
writes that no entry describes is returned in `undescribed`, so a new DAG
cannot be silently missing from the page; scripts/check_infrastructure.py
compares it with data-ingest's own registry where both are on disk.

The live figures are aggregates only: a table's last date and its row count
(Postgres's statistics, an estimate, labelled as such), how many tickers a
registry holds, how many valuations were audited, the build, the GPUs. No
ticker, user, IP, hostname, port or credential is ever in the payload.
Anything a query cannot back is None, shown as "—".
"""

from __future__ import annotations

import logging
import threading
import time
from dataclasses import dataclass
from datetime import date
from typing import Callable, Dict, List, Optional, Tuple

from .logging_utils import LOGGER_NAME

_log = logging.getLogger(LOGGER_NAME)


@dataclass(frozen=True)
class Dataset:
    source: str  # data-ingest's source name: its DAG is ingest_<source>
    label: str
    provider: str  # the public source
    table: str  # schema.table
    cadence: str  # in words, from the source's cron (UTC)
    consumers: Tuple[str, ...]  # what reads it on the site
    #: the DATE column that says how far the table goes (its last refresh)
    date_column: Optional[str] = "date"
    #: a load registry counting the tickers of each day (options)
    registry: Optional[str] = None


DATASETS: Tuple[Dataset, ...] = (
    Dataset(
        "sp500-prices",
        "S&P 500 daily prices",
        "Yahoo Finance",
        "prices.sp500_daily",
        "weekdays after the US close",
        (
            "Market: price history",
            "Pricing: the spot",
            "Backtest: prices",
            "Portfolio: daily marks",
        ),
    ),
    Dataset(
        "equity-raw-prices",
        "Unadjusted daily bars",
        "Yahoo Finance",
        "prices.raw_daily",
        "weekdays after the US close",
        ("Backtest: point-in-time prices",),
    ),
    Dataset(
        "equity-splits",
        "Stock splits",
        "Yahoo Finance",
        "prices.splits",
        "weekdays after the US close",
        ("Backtest: corporate actions",),
    ),
    Dataset(
        "equity-dividends",
        "Cash dividends",
        "Yahoo Finance",
        "prices.dividends",
        "weekdays after the US close",
        ("Backtest: total return", "Pricing: the dividend of the implied vols"),
        date_column="ex_date",
    ),
    Dataset(
        "equity-universe",
        "Index constituents",
        "Index publishers' lists",
        "prices.equity_universe",
        "every Monday",
        ("Market: the five markets", "Pricing: the ticker picker"),
        date_column="as_of",
    ),
    Dataset(
        "sp500-membership",
        "S&P 500 membership since 1996",
        "Public index history",
        "prices.sp500_membership",
        "every Monday",
        ("Backtest: survivorship-free universe",),
        date_column="as_of",
    ),
    Dataset(
        "intl-equity-prices",
        "CAC 40, DAX, FTSE 100, Nikkei 225 prices",
        "Yahoo Finance",
        "prices.intl_equity_daily",
        "weekdays after the European close",
        ("Market: international prices", "Scripting: multi-asset scripts"),
    ),
    Dataset(
        "options-chain-snapshot",
        "Option chains",
        "Yahoo Finance",
        "options.chain_snapshot",
        "weekdays after the US close",
        ("Pricing: the implied vols, computed from it",),
        registry="options.chain_snapshot_loads",
    ),
    Dataset(
        "options-chain-iv",
        "Implied vols, forwards, discounts",
        "Computed from the chains (Black-76, put-call parity)",
        "options.chain_iv",
        "once its inputs have run",
        (
            "Pricing: eSSVI surface, Dupire local vol",
            "Pricing: Heston, SLV and rough Bergomi calibration",
            "Pricing: the market's forward curve",
        ),
        registry="options.chain_iv_loads",
    ),
    Dataset(
        "dividend-yields",
        "Dividend yields",
        "Yahoo Finance",
        "prices.dividend_yields",
        "weekdays after the US close",
        ("Pricing: the carry", "Scripting: multi-asset scripts"),
    ),
    Dataset(
        "fred-macro",
        "FRED series: Treasury curve, ICE BofA credit spreads, macro",
        "Federal Reserve Bank of St. Louis (FRED)",
        "macro.fred_series",
        "weekdays",
        (
            "Market: rate curves",
            "Credit: spreads and hazard rates",
            "Pricing: Hull-White's curve",
        ),
    ),
    Dataset(
        "intl-rates",
        "EUR, GBP, CHF, JPY rates and government curves",
        "ECB, Bank of England, SNB, Bank of Japan, Japan MoF",
        "macro.intl_rates",
        "weekdays",
        ("Market: rate curves", "xVA: the second currency"),
    ),
    Dataset(
        "ecb-fx",
        "Euro FX reference rates",
        "European Central Bank",
        "fx.ecb_reference_rates",
        "weekdays",
        ("Scripting: FX underlyings", "Pricing: the quanto drift"),
    ),
    Dataset(
        "fx-rates",
        "Major USD FX spot rates",
        "Federal Reserve H.10 (FRED)",
        "fx.daily_rates",
        "weekdays",
        ("Market: FX",),
    ),
    Dataset(
        "dtcc-swap-rates",
        "Par swap rates (SOFR, €STR, Euribor)",
        "DTCC public trade reports",
        "rates.dtcc_swap_rates",
        "every day, early morning",
        ("Pricing: the SOFR curve of rates products",),
    ),
    Dataset(
        "dtcc-swaptions",
        "Swaption trades",
        "DTCC public trade reports",
        "rates.dtcc_swaptions",
        "every day, early morning",
        ("Pricing: Hull-White calibrated to ATM swaption vols",),
        date_column="report_date",
    ),
    Dataset(
        "dtcc-fx-options",
        "FX option trades",
        "DTCC public trade reports",
        "fx.dtcc_options",
        "every day, early morning",
        ("xVA: EUR/USD vol from traded straddles",),
        date_column="report_date",
    ),
    Dataset(
        "sec-filings",
        "10-K / 10-Q filing index",
        "SEC EDGAR",
        "fundamentals.sec_filings",
        "every Saturday",
        ("Credit: company statements",),
        date_column="filed",
    ),
    Dataset(
        "sec-fundamentals",
        "Financial-statement facts (XBRL)",
        "SEC EDGAR",
        "fundamentals.sec_facts",
        "every Saturday",
        ("Credit: Merton and Black-Cox structural models",),
        date_column="filed",
    ),
    Dataset(
        "rating-default-rates",
        "Default rates by rating",
        "ESMA CEREP",
        "credit.rating_default_rates",
        "monthly",
        ("xVA: default probabilities by rating",),
        date_column="period_end",
    ),
    Dataset(
        "french-factors",
        "Fama-French factors and momentum",
        "Kenneth French's data library",
        "factors.french_daily",
        "every Saturday",
        ("Backtest: factor attribution",),
    ),
    Dataset(
        "commodity-prices",
        "Commodity futures (continuous)",
        "Yahoo Finance",
        "prices.commodity_daily",
        "weekdays",
        ("Market: commodities",),
    ),
    Dataset(
        "capture-catalogue",
        "Recorded order-book files",
        "Exchange public order-book feeds",
        "microstructure.capture_files",
        "every 15 minutes",
        ("Research: order-book microstructure",),
    ),
    Dataset(
        "microstructure-bars",
        "One-minute order-book bars",
        "Computed from the recorded order books",
        "microstructure.bars_1m",
        "hourly",
        ("Research: order-book microstructure",),
        date_column=None,
    ),
    Dataset(
        "microstructure-calibration",
        "Order-book measures of each day",
        "Computed from the recorded order books",
        "microstructure.daily_calibration",
        "daily",
        ("Market Making: quotes, model against market",),
    ),
)

#: Tables of data-ingest's schemas that are not a source's own table: views
#: and companions written by a described source.
COMPANION_TABLES = frozenset(
    {
        "factors.french_daily_latest",
        "macro.fred_series_latest",
        # The paper market maker, a service of its own and not a DAG.
        "microstructure.paper_maker_1m",
        "microstructure.paper_maker_config",
        "microstructure.paper_maker_fills",
        "microstructure.paper_maker_parameters",
        "options.chain_iv_expiries",
        "options.chain_iv_loads",
        "options.chain_snapshot_loads",
    }
)

#: data-ingest's schemas: a table in one of them is market data.
SCHEMAS = frozenset(d.table.split(".")[0] for d in DATASETS) | {"credit"}


@dataclass
class DatasetLive:
    last_date: Optional[date] = None
    rows_estimate: Optional[int] = None
    tickers: Optional[int] = None


@dataclass
class Live:
    datasets: Dict[str, DatasetLive]
    undescribed: List[str]
    audited_valuations: Optional[int]
    gpus: Optional[int]
    gpu_name: Optional[str]
    as_of: float


#: Seconds a live read is served from memory.
TTL_SECONDS = 300
_cache: Dict[str, Tuple[float, Live]] = {}
_guard = threading.Lock()


def _safe(fn: Callable, default=None):
    try:
        return fn()
    except Exception as exc:  # noqa: BLE001 -- a figure that fails is "—"
        _log.info("infrastructure figure unavailable: %s", exc)
        return default


def _store_figures() -> Tuple[Dict[str, DatasetLive], List[str]]:
    from . import db

    tables = db.table_statistics(sorted(SCHEMAS))
    out: Dict[str, DatasetLive] = {}
    for d in DATASETS:
        live = DatasetLive(rows_estimate=tables.get(d.table))
        if d.table in tables:
            if d.date_column:
                live.last_date = _safe(
                    lambda: db.table_last_date(d.table, d.date_column)
                )
            if d.registry:
                live.tickers = _safe(lambda: db.registry_tickers(d.registry))
        out[d.source] = live
    described = {d.table for d in DATASETS} | COMPANION_TABLES
    undescribed = sorted(t for t in tables if t not in described)
    return out, undescribed


def _audited() -> Optional[int]:
    from .audit.store import get_store

    return get_store().count_events("pricing.valuation")


def live() -> Live:
    """The live figures, read at most every TTL_SECONDS."""
    with _guard:
        hit = _cache.get("live")
        if hit and time.monotonic() - hit[0] < TTL_SECONDS:
            return hit[1]
    datasets, undescribed = _safe(
        _store_figures, ({d.source: DatasetLive() for d in DATASETS}, [])
    )
    gpus = _safe(_gpu_count, (None, None))
    result = Live(
        datasets=datasets,
        undescribed=undescribed,
        audited_valuations=_safe(_audited),
        gpus=gpus[0],
        gpu_name=gpus[1],
        as_of=time.time(),
    )
    with _guard:
        _cache["live"] = (time.monotonic(), result)
    return result


def _gpu_count() -> Tuple[Optional[int], Optional[str]]:
    """How many GPUs the API prices on, and their model when they are alike."""
    import quantmodeling as qm

    devices = [str(d) for d in qm.gpu_devices()]
    names = set(devices)
    return len(devices), (names.pop() if len(names) == 1 else None)


def clear_cache() -> None:
    with _guard:
        _cache.clear()
