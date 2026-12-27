"""Portfolio valuation on a controlled fake market (db replaced).

Properties: daily P&L summed over a portfolio's life equals its total P&L
(realised + unrealised), in one currency and across currencies; a purchase
day's P&L is quantity × (close − price) − fees; a derivative is revalued with
the day's spot and the time left to expiry, and says which inputs are
proxied; an expired derivative is not valued; a past day's mark is computed
once; old portfolios are migrated on the fly.
"""

from __future__ import annotations

import math
import os
from datetime import date, timedelta

os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

import pandas as pd
import pytest
from fastapi.testclient import TestClient

from api.app import db, portfolio_models, portfolio_scripts
from api.app import portfolio_valuation as pv
from api.app.main import app
from api.app.portfolio_schemas import (
    EquitySpec,
    Instrument,
    Portfolio,
    Trade,
)


def black_scholes_call(S, K, T, r, q, vol):
    """Hull, ch. 15, written here independently of the pricers: the oracle
    of the portfolio's marks."""
    N = lambda x: 0.5 * math.erfc(-x / math.sqrt(2.0))  # noqa: E731
    sd = vol * math.sqrt(T)
    d1 = (math.log(S / K) + (r - q + 0.5 * vol * vol) * T) / sd
    return S * math.exp(-q * T) * N(d1) - K * math.exp(-r * T) * N(d1 - sd)


START = date(2026, 6, 1)
END = date(2026, 9, 18)
DAYS = [d.date() for d in pd.bdate_range(START - timedelta(days=200), END)]


def _path(start: float, drift: float, wiggle: float):
    return {
        d: start * math.exp(drift * i + wiggle * math.sin(i / 3.0))
        for i, d in enumerate(DAYS)
    }


CLOSES = {
    "AAA": _path(100.0, 0.0004, 0.02),  # EUR
    "BBB": _path(50.0, -0.0002, 0.03),  # USD
}
CCY = {"AAA": "EUR", "BBB": "USD"}
EURUSD = _path(1.10, 0.0001, 0.01)  # USD per EUR


class DictStorage:
    def __init__(self):
        self.data = {}

    def read_json(self, key):
        return self.data.get(key)

    def write_json(self, key, value):
        import json

        self.data[key] = json.loads(json.dumps(value))


@pytest.fixture(autouse=True)
def market(monkeypatch):
    monkeypatch.setattr(
        db,
        "price_history",
        lambda t, since: [(d, v) for d, v in sorted(CLOSES[t].items()) if d >= since],
    )
    monkeypatch.setattr(db, "ticker_currency", lambda t: CCY.get(t))

    def ecb(currencies, since):
        frame = pd.DataFrame({"USD": pd.Series(EURUSD)}).sort_index()
        frame["EUR"] = 1.0
        frame = frame[[c for c in currencies]]
        return frame[frame.index >= since] if since else frame

    monkeypatch.setattr(db, "ecb_fx_history", ecb)
    monkeypatch.setattr(db, "rates_curve_history", lambda table, ids, since: [])
    monkeypatch.setattr(db, "dividend_yield_history", lambda t, since: [])
    # No option chain stored: no smile, the realised-vol proxy everywhere.
    monkeypatch.setattr(db, "options_snapshot_date_on_or_before", lambda t, d: None)
    store = DictStorage()
    monkeypatch.setattr(pv, "get_storage", lambda: store)
    monkeypatch.setattr(pv, "_STORE", pv.MarkStore())
    return store


def _equity_pf(base="EUR", trades=None) -> Portfolio:
    return Portfolio(
        id="p",
        version=2,
        base_currency=base,
        instruments=[
            Instrument(id="EQ:AAA", label="AAA", spec=EquitySpec(ticker="AAA")),
            Instrument(id="EQ:BBB", label="BBB", spec=EquitySpec(ticker="BBB")),
        ],
        transactions=trades
        or [
            Trade(
                id="1",
                instrument_id="EQ:AAA",
                trade_date=date(2026, 6, 2),
                quantity=100,
                price=101.0,
                fees=3,
            ),
            Trade(
                id="2",
                instrument_id="EQ:AAA",
                trade_date=date(2026, 7, 6),
                quantity=-40,
                price=104.0,
                fees=2,
            ),
            Trade(
                id="3",
                instrument_id="EQ:AAA",
                trade_date=date(2026, 8, 3),
                quantity=-90,
                price=106.0,
                fees=2,
            ),
        ],
    )


def test_daily_pnl_sums_to_the_total_pnl_in_one_currency():
    pf = _equity_pf()
    points, _ = pv.history(pf, START, END)
    snap = pv.snapshot(pf, END)
    assert points[-1].cumulative_pnl == pytest.approx(snap.total_pnl, abs=1e-8)
    assert snap.total_pnl == pytest.approx(snap.realised + snap.unrealised, abs=1e-8)
    # the short opened by selling 90 against 60 held is still open
    aaa = next(p for p in snap.positions if p.instrument_id == "EQ:AAA")
    assert aaa.quantity == pytest.approx(-30)


def test_a_window_after_the_first_trade_still_ends_on_the_total_pnl():
    pf = _equity_pf()
    points, _ = pv.history(pf, date(2026, 8, 20), END)
    assert points[0].date == date(2026, 8, 20)
    assert points[-1].cumulative_pnl == pytest.approx(
        pv.snapshot(pf, END).total_pnl, abs=1e-8
    )


def test_and_across_currencies_fx_included():
    trades = [
        Trade(
            id="1",
            instrument_id="EQ:BBB",
            trade_date=date(2026, 6, 2),
            quantity=200,
            price=49.0,
            fees=1,
        ),
        Trade(
            id="2",
            instrument_id="EQ:AAA",
            trade_date=date(2026, 6, 10),
            quantity=10,
            price=100.0,
        ),
        Trade(
            id="3",
            instrument_id="EQ:BBB",
            trade_date=date(2026, 8, 12),
            quantity=-50,
            price=51.0,
            fees=1,
        ),
    ]
    pf = _equity_pf(base="EUR", trades=trades)
    points, _ = pv.history(pf, START, END)
    snap = pv.snapshot(pf, END)
    assert points[-1].cumulative_pnl == pytest.approx(snap.total_pnl, abs=1e-8)


def test_a_purchase_days_pnl_is_quantity_times_close_minus_price_minus_fees():
    pf = _equity_pf(
        trades=[
            Trade(
                id="1",
                instrument_id="EQ:AAA",
                trade_date=date(2026, 6, 2),
                quantity=100,
                price=101.0,
                fees=3,
            )
        ]
    )
    points, _ = pv.history(pf, START, END)
    first = next(p for p in points if p.date == date(2026, 6, 2))
    assert first.daily_pnl == pytest.approx(
        100 * (CLOSES["AAA"][date(2026, 6, 2)] - 101.0) - 3
    )


def _option_pf(expiry=date(2027, 3, 19)) -> Portfolio:
    """A library European call struck at 105 on the close of its first
    trade (portfolio_scripts.book, WP 36 lot 4)."""
    opened = date(2026, 6, 2)
    return Portfolio(
        id="o",
        version=4,
        base_currency="EUR",
        instruments=[
            Instrument(
                id="opt",
                label="AAA call",
                spec=portfolio_scripts.book(
                    "european-call",
                    {"strike": 105.0 / CLOSES["AAA"][opened]},
                    opened,
                    "AAA",
                    "EUR",
                    end=expiry,
                ),
            )
        ],
        transactions=[
            Trade(
                id="1",
                instrument_id="opt",
                trade_date=date(2026, 6, 2),
                quantity=10,
                price=6.0,
            )
        ],
    )


def test_a_derivative_is_revalued_with_the_days_market():
    snap = pv.snapshot(_option_pf(), END)
    [pos] = snap.positions
    inputs = {i.name.split(" ")[0]: i for i in pos.inputs}
    assert inputs["time"].value == pytest.approx(
        (date(2027, 3, 19) - END).days / 365.25
    )
    assert inputs["spot"].value == pytest.approx(CLOSES["AAA"][END])
    assert inputs["vol"].status == "proxied"  # realised vol, not the 90 % typed in
    assert inputs["rate"].status == "default"  # no curve in this fake market
    # the mark is the vanilla price on exactly those inputs
    assert pos.mark == pytest.approx(
        black_scholes_call(
            CLOSES["AAA"][END],
            105.0,
            inputs["time"].value,
            inputs["rate"].value,
            0.0,
            inputs["vol"].value,
        ),
        rel=1e-12,
    )


def test_an_expired_derivative_is_not_valued_and_says_what_to_do():
    snap = pv.snapshot(_option_pf(expiry=date(2026, 9, 1)), END)
    [pos] = snap.positions
    assert pos.mark is None and "settlement" in pos.note
    assert any("settlement" in w for w in snap.warnings)


def test_a_past_days_mark_is_computed_once(monkeypatch, market):
    calls = []
    real = portfolio_models._catalog
    monkeypatch.setattr(
        portfolio_models, "_catalog", lambda *a: calls.append(1) or real(*a)
    )
    pf = _option_pf()
    pv.history(pf, date(2026, 9, 1), END)
    first = len(calls)
    monkeypatch.setattr(pv, "_STORE", pv.MarkStore())  # a fresh process: memory empty
    pv.history(pf, date(2026, 9, 1), END)
    assert first > 0 and len(calls) == first  # every past mark read back, none repriced
    assert any(k.startswith(pv.MarkStore.PREFIX) for k in market.data)


# ── Endpoints ────────────────────────────────────────────────────────────────


def test_snapshot_endpoint_migrates_an_old_portfolio_on_the_fly():
    legacy = {
        "id": "old",
        "created_at": "2026-06-02T10:00:00",
        "positions": [
            {
                "id": "a",
                "label": "Call",
                "product_type": "vanilla",
                "quantity": 1,
                "entry_price": 5,
                "parameters": {
                    "spot": 100,
                    "strike": 100,
                    "maturity": 1,
                    "rate": 2,
                    "dividend": 0,
                    "vol": 20,
                    "is_call": True,
                },
            }
        ],
    }
    r = TestClient(app).post(
        "/api/portfolio-valuation/snapshot",
        json={"portfolio": legacy, "as_of": "2026-09-18"},
    )
    assert r.status_code == 200, r.text
    assert r.json()["positions"][0]["quantity"] == 1


def test_a_trade_on_an_unknown_instrument_is_refused():
    pf = _equity_pf().model_dump(mode="json")
    pf["transactions"][0]["instrument_id"] = "EQ:ZZZ"
    r = TestClient(app).post(
        "/api/portfolio-valuation/snapshot", json={"portfolio": pf}
    )
    assert r.status_code == 422 and "unknown instruments" in r.json()["message"]


def test_close_endpoint_gives_the_close_on_or_before_a_date():
    r = (
        TestClient(app)
        .get("/api/portfolio-valuation/close?ticker=AAA&date=2026-09-19")
        .json()
    )
    assert r["date"] == "2026-09-18" and r["currency"] == "EUR"
    assert r["close"] == pytest.approx(CLOSES["AAA"][date(2026, 9, 18)])


# ── Realised-vol proxy and long-dated trades ─────────────────────────────────


def test_realised_vol_does_not_depend_on_the_history_loaded():
    near = pv.MarketData(pv.previous_business_day(END)).realised_vol("AAA", END)
    far = pv.MarketData(date(2026, 1, 5)).realised_vol("AAA", END)
    assert near == far


def test_missing_closes_lengthen_a_return_instead_of_faking_a_daily_move(
    monkeypatch,
):
    """A lognormal path with 25 % vol: removing three weeks of closes (a
    source outage) must leave the estimate close to the full-data one, since
    the return across the gap is measured over the three weeks it spans."""
    import numpy as np

    rng = np.random.default_rng(7)
    days = [d.date() for d in pd.bdate_range(END - timedelta(days=130), END)]
    sigma = 0.25
    r = rng.normal(-0.5 * sigma**2 / 252, sigma / np.sqrt(252), len(days))
    path = dict(zip(days, 100 * np.exp(np.cumsum(r))))
    gap = {
        d: v for d, v in path.items() if not date(2026, 7, 20) <= d <= date(2026, 8, 7)
    }
    monkeypatch.setitem(CLOSES, "FULL", path)
    monkeypatch.setitem(CLOSES, "GAP", gap)
    md = pv.MarketData(END)
    full = md.realised_vol("FULL", END)[1]
    gapped = md.realised_vol("GAP", END)[1]
    assert full == pytest.approx(sigma, rel=0.25)
    assert gapped == pytest.approx(full, rel=0.1)


def test_a_trade_older_than_the_lookback_is_converted_at_its_trade_date_fx():
    """The snapshot loads market data from the first trade, so a purchase in
    another currency long ago still has its trade-date FX (no NaN)."""
    trades = [
        Trade(
            id="1",
            instrument_id="EQ:BBB",
            trade_date=date(2026, 1, 5),
            quantity=100,
            price=50.0,
            fees=1,
        )
    ]
    pf = _equity_pf(base="EUR", trades=trades)
    snap = pv.snapshot(pf, END)
    assert math.isfinite(snap.total_pnl)
    points, _ = pv.history(pf, date(2026, 1, 1), END)
    assert points[-1].cumulative_pnl == pytest.approx(snap.total_pnl, abs=1e-8)


# ── A day without a mark (#173) ──────────────────────────────────────────────


def _without_marks(monkeypatch, instrument_id: str, missing: set):
    """AAA cannot be marked on the `missing` days, as when its close or a
    derivative's input is absent."""
    real = pv.mark

    def mark(instrument, d, md, today=None):
        if instrument.id == instrument_id and d in missing:
            return pv.Mark(None, "EUR", note="no close stored")
        return real(instrument, d, md, today)

    monkeypatch.setattr(pv, "mark", mark)


# A Friday and a Monday without a mark; the Monday carries a sale.
GAP = {date(2026, 7, 3), date(2026, 7, 6)}


def test_a_day_without_a_mark_does_not_break_the_daily_pnl_chain(monkeypatch):
    pf = _equity_pf()
    full, _ = pv.history(pf, START, END)
    _without_marks(monkeypatch, "EQ:AAA", GAP)
    gapped, warnings = pv.history(pf, START, END)
    by_day = {p.date: p for p in gapped}
    full_by_day = {p.date: p for p in full}
    for d in GAP:
        assert by_day[d].daily_pnl is None and by_day[d].market_value is None
    after = by_day[date(2026, 7, 7)]
    # measured from Thursday's value, with Monday's sale in its cash flows:
    # the P&L of the three days the full history has, to rounding
    assert after.pnl_since == date(2026, 7, 2)
    assert after.daily_pnl == pytest.approx(
        sum(full_by_day[d].daily_pnl for d in sorted(GAP) + [date(2026, 7, 7)]),
        abs=1e-8,
    )
    # every other day is untouched, and the chain still ends on the total P&L
    for d, p in by_day.items():
        if d not in GAP and d != date(2026, 7, 7):
            assert p.pnl_since is None
            assert p.daily_pnl == pytest.approx(full_by_day[d].daily_pnl, abs=1e-8)
    assert gapped[-1].cumulative_pnl == pytest.approx(full[-1].cumulative_pnl, abs=1e-8)
    assert gapped[-1].cumulative_pnl == pytest.approx(
        pv.snapshot(pf, END).total_pnl, abs=1e-8
    )
    assert any("2026-07-03" in w and "2026-07-06" in w for w in warnings)


@pytest.mark.parametrize("seed", range(6))
def test_bridged_pnl_adds_up_to_the_value_change_plus_flows(monkeypatch, seed):
    """Property: whatever days lack a mark, the P&L between two marked days a
    and b (the sum of the daily P&L after a, up to b) is the value change
    V(b) - V(a) plus every trade's cash flow dated in (a, b], each bridged
    day carrying the P&L of the unmarked days before it."""
    import random

    pf = _equity_pf()
    full, _ = pv.history(pf, START, END)
    days = [p.date for p in full]
    rng = random.Random(seed)
    # Unmarked runs of 1 to 3 business days; the window's first day stays
    # marked (an unmarked opening restarts the chain, tested below), and the
    # Monday sale of 2026-07-06 sometimes falls inside one.
    gap = set()
    for start_index in rng.sample(range(1, len(days) - 4), 5):
        gap.update(days[start_index : start_index + rng.randint(1, 3)])
    _without_marks(monkeypatch, "EQ:AAA", gap)
    gapped, _ = pv.history(pf, START, END)
    marked = [p for p in gapped if p.market_value is not None]
    assert any(p.pnl_since is not None for p in marked)  # something is bridged
    md = pv.MarketData(START)
    by_id = {i.id: i for i in pf.instruments}

    def flows(a, b):
        return sum(
            pv._flows_base(
                pf, t.instrument_id, d, md, pv._ccy(by_id[t.instrument_id], md)
            )
            for t in {t.instrument_id: t for t in pf.transactions}.values()
            for d in pv._days_between(a, b)
        )

    for a, b in zip(marked, marked[1:]):
        # consecutive marks: the bridged day's own P&L, and what it spans
        assert b.daily_pnl == pytest.approx(
            b.market_value - a.market_value + flows(a.date, b.date), abs=1e-8
        )
        expected_since = None if pv.previous_business_day(b.date) == a.date else a.date
        assert b.pnl_since == expected_since
    a, b = marked[0], marked[-1]
    window = sum(
        p.daily_pnl
        for p in gapped
        if a.date < p.date <= b.date and p.daily_pnl is not None
    )
    assert window == pytest.approx(
        b.market_value - a.market_value + flows(a.date, b.date), abs=1e-7
    )
    # the chain still ends on the full history's and the snapshot's total
    assert gapped[-1].cumulative_pnl == pytest.approx(full[-1].cumulative_pnl, abs=1e-7)


def test_a_window_opening_on_an_unmarked_day_restarts_from_the_total_pnl(
    monkeypatch,
):
    pf = _equity_pf()
    _without_marks(monkeypatch, "EQ:AAA", {date(2026, 8, 19)})
    points, _ = pv.history(pf, date(2026, 8, 20), END)
    assert points[0].daily_pnl is None
    assert points[0].cumulative_pnl == pytest.approx(
        pv.snapshot(pf, date(2026, 8, 20)).total_pnl, abs=1e-8
    )
    assert points[-1].cumulative_pnl == pytest.approx(
        pv.snapshot(pf, END).total_pnl, abs=1e-8
    )


def test_the_snapshot_day_pnl_runs_from_the_last_mark(monkeypatch):
    pf = _equity_pf()
    full, _ = pv.history(pf, START, END)
    full_by_day = {p.date: p for p in full}
    _without_marks(monkeypatch, "EQ:AAA", GAP)
    snap = pv.snapshot(pf, date(2026, 7, 7))
    aaa = next(p for p in snap.positions if p.instrument_id == "EQ:AAA")
    assert aaa.day_pnl_since == date(2026, 7, 2)
    assert aaa.day_pnl_base == pytest.approx(
        sum(full_by_day[d].daily_pnl for d in sorted(GAP) + [date(2026, 7, 7)]),
        abs=1e-8,
    )
    assert snap.day_pnl == pytest.approx(aaa.day_pnl_base, abs=1e-12)
    assert any("measured from its last mark, on 2026-07-02" in w for w in snap.warnings)
    # marked the day before: nothing to bridge
    plain = pv.snapshot(pf, date(2026, 7, 2))
    assert all(p.day_pnl_since is None for p in plain.positions)


def test_the_snapshot_day_pnl_does_not_reach_back_past_a_week(monkeypatch):
    pf = _equity_pf()
    long_gap = {d for d in pv.business_days(date(2026, 6, 22), date(2026, 7, 6))}
    _without_marks(monkeypatch, "EQ:AAA", long_gap)
    aaa = next(
        p
        for p in pv.snapshot(pf, date(2026, 7, 7)).positions
        if p.instrument_id == "EQ:AAA"
    )
    assert aaa.day_pnl_base is None and aaa.day_pnl_since is None
