"""Stored UTC timestamps (#724): written timezone-aware, read the same
whether a record predates #724 (naive UTC), comes from the browser (`Z`) or
from the demos (`+00:00`)."""

from __future__ import annotations

import warnings
from datetime import date, datetime, timezone

from api.app import portfolio_ledger as L
from api.app.portfolio_schemas import EquitySpec, Instrument, Portfolio, Trade
from api.app.timestamps import EPOCH, parse_timestamp, utc_now_iso

# A portfolio as stored before #724: naive UTC stamps, no offset.
OLD_RECORD = {
    "id": "old",
    "name": "Before #724",
    "created_at": "2026-11-02T09:15:42.123456",
    "updated_at": "2026-12-01T17:03:09.654321",
    "version": 2,
    "instruments": [{"id": "EQ:AAA", "spec": {"kind": "equity", "ticker": "AAA"}}],
    "transactions": [
        {
            "id": "t1",
            "instrument_id": "EQ:AAA",
            "trade_date": "2026-11-02",
            "quantity": 10,
            "price": 100.0,
            "created_at": "2026-11-02T09:15:43.000001",
        }
    ],
}


def test_an_old_record_reads_back_unchanged_and_as_utc():
    pf = Portfolio(**OLD_RECORD)
    # the stored strings are kept as they are, not rewritten on read
    assert pf.created_at == OLD_RECORD["created_at"]
    assert pf.updated_at == OLD_RECORD["updated_at"]
    assert pf.transactions[0].created_at == "2026-11-02T09:15:43.000001"
    # and parse to the instant the old writer meant: UTC
    assert parse_timestamp(pf.created_at) == datetime(
        2026, 11, 2, 9, 15, 42, 123456, tzinfo=timezone.utc
    )
    # the migration's creation date is the same as before #724
    assert datetime.fromisoformat(pf.created_at).date() == date(2026, 11, 2)


def test_new_stamps_are_aware_utc_and_raise_no_deprecation_warning():
    with warnings.catch_warnings():
        warnings.simplefilter("error", DeprecationWarning)
        pf = Portfolio(id="new")
        trade = Trade(
            id="t", instrument_id="i", trade_date=date(2026, 12, 17),
            quantity=1, price=1.0,
        )  # fmt: skip
        stamp = utc_now_iso()
    for s in (pf.created_at, pf.updated_at, trade.created_at, stamp):
        assert s.endswith("+00:00")
        parsed = parse_timestamp(s)
        assert parsed.utcoffset().total_seconds() == 0
        assert abs((datetime.now(timezone.utc) - parsed).total_seconds()) < 60


def test_the_three_stored_formats_parse_to_the_same_instant():
    instant = datetime(2026, 9, 1, 10, 0, 5, 500000, tzinfo=timezone.utc)
    for s in (
        "2026-09-01T10:00:05.500000",  # before #724 (naive UTC)
        "2026-09-01T10:00:05.500Z",  # browser, toISOString()
        "2026-09-01T10:00:05.500000+00:00",  # after #724, demos
        "2026-09-01T12:00:05.500000+02:00",  # any explicit offset
    ):
        assert parse_timestamp(s) == instant
    assert parse_timestamp("") == EPOCH
    assert parse_timestamp(None) == EPOCH
    assert parse_timestamp("not a date") == EPOCH


def test_same_day_trades_are_ordered_by_instant_whatever_the_format():
    # A string sort puts "...05Z" after "...05.4": the later trade is the
    # naive one, entered 0.4 s after the browser's.
    def trade(tid, stamp, q, p):
        return Trade(
            id=tid, instrument_id="EQ:AAA", trade_date=date(2026, 9, 1),
            quantity=q, price=p, created_at=stamp,
        )  # fmt: skip

    first = trade("b", "2026-09-01T10:00:05Z", 100, 10.0)
    second = trade("a", "2026-09-01T10:00:05.400000", -150, 12.0)
    assert [t.id for t in L.sorted_trades([second, first])] == ["b", "a"]
    pf = Portfolio(
        id="p",
        version=2,
        instruments=[Instrument(id="EQ:AAA", spec=EquitySpec(ticker="AAA"))],
        transactions=[second, first],
    )
    # buy 100 then sell 150: a short of 50 opened at the sale price
    h = L.holdings(pf)["EQ:AAA"]
    assert h.quantity == -50 and h.average_cost == 12.0
