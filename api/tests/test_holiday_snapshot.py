"""Issue #936: the snapshot a price reads is a trading session's. data-ingest
stores a market holiday's snapshot of the stocks and ETFs (the previous
session's quotes again) without the index chains, so on 2026-12-25 SPY was
calibrated on its own American options and SLV was refused.

The query runs on SQLite, whose attached databases stand for the schemas."""

import sqlite3
from contextlib import contextmanager
from datetime import date

import pytest

from app import db

LOADS = [
    (ticker, day)
    for ticker, days in {
        "SPY": ("2026-12-23", "2026-12-24", "2026-12-25", "2026-12-28"),
        "^SPX": ("2026-12-23", "2026-12-24", "2026-12-28"),
        "NEW": ("2026-12-25",),
    }.items()
    for day in days
]


@pytest.fixture
def store(monkeypatch):
    conn = sqlite3.connect(":memory:")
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


def test_a_ticker_stored_on_a_holiday_only_has_no_chain(store):
    assert served("NEW", "2026-12-27") is None


def test_a_day_outside_the_calendar_is_kept(store):
    store.execute("UPDATE refdata.calendar_coverage SET last_day = '2026-12-24'")
    assert served("SPY", "2026-12-27") == "2026-12-25"
