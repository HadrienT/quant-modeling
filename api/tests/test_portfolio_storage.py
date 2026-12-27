"""Portfolio storage round-trip on the real JSON backend: a ledger (dates in
trades and derivative expiries) is written and read back in the current
form, written back once migrated."""

from datetime import date

import pytest

from api.app import fixings
from api.app import portfolio_ledger as L
from api.app import portfolio_storage
from api.app.portfolio_schemas import (
    DerivativeSpec,
    EquitySpec,
    Instrument,
    Portfolio,
    Trade,
)
from api.app.storage import LocalJsonStorage


def test_a_ledger_with_dates_is_saved_and_read_back(tmp_path, monkeypatch):
    store = LocalJsonStorage(tmp_path)
    monkeypatch.setattr(portfolio_storage, "get_storage", lambda: store)
    # the close the option was struck on (no database in the tests)
    monkeypatch.setattr(fixings, "close_on", lambda t, d: 8000.0)
    pf = Portfolio(
        id="p1",
        owner="alice",
        version=2,
        instruments=[
            Instrument(id="EQ:MC.PA", spec=EquitySpec(ticker="MC.PA")),
            Instrument(
                id="call",
                spec=DerivativeSpec(
                    product="vanilla",
                    underlying="^FCHI",
                    expiry=date(2027, 3, 19),
                    params={"strike": 8200.0, "is_call": True},
                ),
            ),
        ],
        transactions=[
            Trade(
                id="t1",
                instrument_id="EQ:MC.PA",
                trade_date=date(2026, 9, 24),
                quantity=10,
                price=397.1,
            ),
            Trade(
                id="t2",
                instrument_id="call",
                trade_date=date(2026, 9, 24),
                quantity=-2,
                price=205.0,
            ),
        ],
    )
    portfolio_storage.save_portfolio(pf)
    back = portfolio_storage.get_portfolio("p1", "alice")
    # read back in the current form: its option the library's European,
    # struck at 8200 on the close of its first trade (WP 36 lot 4)
    assert back == L.migrate(pf)
    spec = back.instruments[-1].spec
    assert (spec.product, spec.start, spec.expiry) == (
        "european-call",
        date(2026, 9, 24),
        date(2027, 3, 19),
    )
    assert spec.terms["strike"] * 8000.0 == pytest.approx(8200.0)
    # and written back: the next read does not migrate again
    assert store.read_json("portfolios/alice/p1")["version"] == L.VERSION
    [summary] = portfolio_storage.list_portfolios("alice")
    assert summary.n_positions == 2
