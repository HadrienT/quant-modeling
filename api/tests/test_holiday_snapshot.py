"""Issue #936: the snapshot a price reads is a trading session's. data-ingest
stores a market holiday's snapshot of the stocks and ETFs (the previous
session's quotes again) without the index chains, so on 2026-12-25 SPY was
calibrated on its own American options and SLV was refused.

The query runs on SQLite, whose attached databases stand for the schemas."""

import sqlite3
from contextlib import contextmanager
from datetime import date

import pytest
from fastapi import FastAPI
from fastapi.testclient import TestClient

from app import db, market_snapshot, vol_smile
from app.routers.pricing import router

LOADS = [
    (ticker, day)
    for ticker, days in {
        "SPY": ("2026-12-23", "2026-12-24", "2026-12-25", "2026-12-28"),
        "^SPX": ("2026-12-23", "2026-12-24", "2026-12-28"),
        "NEW": ("2026-12-26",),  # a Saturday, as A and NFLX in production
    }.items()
    for day in days
]


@pytest.fixture
def store(monkeypatch):
    conn = sqlite3.connect(":memory:", check_same_thread=False)
    conn.execute("ATTACH ':memory:' AS options")
    conn.execute("ATTACH ':memory:' AS refdata")
    conn.execute(
        "CREATE TABLE options.chain_iv_loads "
        "(ticker, date, row_count, checksum, method_version, curve_source)"
    )
    conn.execute("CREATE TABLE refdata.exchange_sessions (exchange, day)")
    conn.execute(
        "CREATE TABLE refdata.calendar_coverage (exchange, first_day, last_day)"
    )
    conn.executemany(
        "INSERT INTO options.chain_iv_loads VALUES (?, ?, 10, 'x', 9, 'parity')", LOADS
    )
    # CME is open where NYSE is not: only NYSE's row counts
    conn.executemany(
        "INSERT INTO refdata.exchange_sessions VALUES (?, ?)",
        [("NYSE", d) for d in ("2026-12-23", "2026-12-24", "2026-12-28")]
        + [("CME", "2026-12-25")],
    )
    conn.execute(
        "INSERT INTO refdata.calendar_coverage "
        "VALUES ('NYSE', '2000-01-01', '2027-12-27')"
    )

    class Cursor:
        def execute(self, query, params):
            self.rows = conn.execute(
                query.replace("%s", "?"),
                [p.isoformat() if isinstance(p, date) else p for p in params],
            )

        def fetchone(self):
            row = self.rows.fetchone()
            return row and (date.fromisoformat(row[0]), *row[1:])

    @contextmanager
    def cursor():
        yield Cursor()

    monkeypatch.setattr(db, "_cursor", cursor)
    monkeypatch.setenv(market_snapshot.OPTION_DATA_ENV, "chain_iv")
    return conn


def served(ticker, day):
    load = db.options_chain_iv_load_on_or_before(ticker, date.fromisoformat(day))
    return load and load.snapshot_date.isoformat()


@pytest.mark.parametrize("asked", ["2026-12-24", "2026-12-25", "2026-12-27"])
def test_a_holiday_serves_the_session_before_with_its_index_chain(store, asked):
    assert served("SPY", asked) == served("^SPX", asked) == "2026-12-24"


def test_a_session_is_served_the_day_it_is_stored(store):
    assert served("SPY", "2026-12-23") == "2026-12-23"
    assert served("SPY", "2026-12-28") == "2026-12-28"


def refusal(ticker):
    """The API's answer to the Pricing page."""
    app = FastAPI()
    app.include_router(router)
    r = TestClient(app).post(
        "/price/scripted-product",
        json={
            "product": "european-call",
            "ticker": ticker,
            "model": "auto",
            "valuation_date": "2026-12-27",
        },
    )
    return r.status_code, str(r.json()["detail"])


def test_a_ticker_never_stored_on_a_session_is_a_clear_error(store):
    assert served("NEW", "2026-12-27") is None
    status, detail = refusal("NEW")
    assert status == 422
    assert "'NEW' dated a trading session on or before 2026-12-27" in detail


def test_a_day_past_the_calendar_is_a_clear_error(store):
    store.execute("UPDATE refdata.calendar_coverage SET last_day = '2026-12-24'")
    status, detail = refusal("SPY")
    assert status == 422
    assert "calendar" in detail and "2026-12-25" in detail


def test_a_portfolio_mark_reads_its_rate_on_the_same_session(store):
    asked = date(2026, 12, 27)
    assert vol_smile.snapshot_for("SPY", asked) == date(2026, 12, 24)
    assert vol_smile.snapshot_for("NEW", asked) is None
