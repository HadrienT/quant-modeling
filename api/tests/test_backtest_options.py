"""The reader of option strategies (quant-backtest B18): the history chain,
its forwards and the settlements, reshaped for `qb.option_strategy`, on a
synthetic Black-76 market whose rows stand for the database's."""

import json
import math
import os
import time
from datetime import date, timedelta

import numpy as np
import pytest
from fastapi.testclient import TestClient
from pydantic import ValidationError

os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

from api.app import db  # noqa: E402
from api.app.audit.sinks import (  # noqa: E402
    InMemorySink,
    reset_sink_for_testing,
    set_sink_for_testing,
)
from api.app.backtest import market, options, record  # noqa: E402
from api.app.main import app  # noqa: E402
from api.app.replay import ReplayOutcome  # noqa: E402

pytest.importorskip("quantbacktest", reason="run scripts/install_quantbacktest.sh")

START = date(2024, 1, 2)
VOL, RATE = 0.2, 0.03
SCRIPT = """strategy "Put-write"
underlying SPX
schedule roll at_expiry
options short put(expiry=first_after, days=0, strike=atm_below)
size collateral(100%)
costs fill(half_spread=50%)
"""


def _call(forward, strike, ttm, discount):
    sd = VOL * math.sqrt(ttm)
    d1 = math.log(forward / strike) / sd + 0.5 * sd
    n = lambda x: 0.5 * math.erfc(-x / math.sqrt(2.0))  # noqa: E731
    return discount * (forward * n(d1) - strike * n(d1 - sd))


class Store:
    def __init__(self, days=70):
        self.days = [START + timedelta(days=k) for k in range(days)]
        self.level = {
            d: 4000.0 * (1 + 0.05 * math.sin(k / 9)) for k, d in enumerate(self.days)
        }
        self.expiries = [START + timedelta(days=n) for n in (30, 60, 90)]
        self.asked: dict = {}

    def closes(self, ticker, start, end):
        assert ticker == "^GSPC"
        return [(d, self.level[d]) for d in self.days if start <= d <= end]

    def _terms(self, start, end, horizon):
        for d in self.days:
            if not start <= d <= end:
                continue
            for e in self.expiries:
                if d < e <= d + timedelta(days=horizon):
                    ttm = (e - d).days / 365.0
                    discount = math.exp(-RATE * ttm)
                    yield d, e, self.level[d] / discount, discount, ttm

    def terms(self, source, ticker, root, start, end, horizon):
        self.asked["terms"] = (source, ticker, root)
        return [(*t[:4], False) for t in self._terms(start, end, horizon)]

    def quotes(self, source, ticker, root, start, end, horizon, band, closes):
        assert closes == self.closes("^GSPC", start, end)
        self.asked["band"] = (horizon, band)
        rows = []
        for d, e, forward, discount, ttm in self._terms(start, end, horizon):
            for strike in range(3000, 5001, 25):
                if abs(math.log(strike / forward)) > band:
                    continue
                call = _call(forward, strike, ttm, discount)
                put = call - discount * (forward - strike)
                for is_call, price in ((True, call), (False, put)):
                    price = max(price, 1e-9)
                    half = min(0.05 + 0.01 * price, 0.4 * price)
                    rows.append(
                        (d, e, is_call, float(strike), price - half, price + half)
                    )
        rows.sort(key=lambda r: (r[0], r[1], not r[2], r[3]))
        return rows

    def settlements(self, trading_class):
        return [(e, self.level[e]) for e in self.expiries if e in self.level]


@pytest.fixture
def store(monkeypatch):
    fake = Store()
    monkeypatch.setattr(db, "index_closes", fake.closes)
    monkeypatch.setattr(db, "option_history_terms", fake.terms)
    monkeypatch.setattr(db, "option_history_quotes", fake.quotes)
    monkeypatch.setattr(db, "final_settlements", fake.settlements)
    monkeypatch.setattr(
        db,
        "fred_first_vintage",
        lambda s, a, b: [(a + timedelta(days=k), 3.0) for k in range((b - a).days + 1)],
    )
    return fake


def test_a_put_write_runs_on_the_history_and_adds_up(store):
    inputs = options.option_inputs("SPX", "thetadata", START, store.days[-1], 1e6)
    assert store.asked["terms"] == ("thetadata", "^SPX", "SPX")
    assert store.asked["band"] == (
        options.MAX_EXPIRY_DAYS,
        options.MAX_ABS_LOG_MONEYNESS,
    )
    assert (
        inputs.facts["settlement"] == "cash_am" and inputs.facts["multiplier"] == 100.0
    )
    result = options.run_option_script(SCRIPT, inputs)
    parts = result["pnl_parts"]
    total = (
        parts["premiums"]
        + parts["settlements"]
        + parts["interest"]
        + parts["open_value"]
        - parts["costs"]
    )
    assert result["equity"][-1] - 1e6 == pytest.approx(total, abs=1e-6)
    assert result["journal"]["event"].count("settled") == 2
    assert "50% of the quoted half-spread" in result["conventions"]


def test_a_day_without_a_forward_is_shown_and_does_not_stop_the_run(store, monkeypatch):
    request = options.OptionStrategyRequest(
        script=SCRIPT, start=START, end=store.days[-1]
    )
    clean = options.run_option_strategy(request)
    assert clean.unusable_days.date == [] and clean.crossed_quotes == 0

    lost = store.days[5]
    monkeypatch.setattr(
        db,
        "option_history_terms",
        lambda *a: [t for t in store.terms(*a) if t[0] != lost],
    )
    result = options.run_option_strategy(request)
    days = result.unusable_days
    assert days.date == [lost]
    assert days.expiry == [clean.journal.expiry[0]]
    assert (days.reason, days.action) == (["no_forward"], ["marked_at_mid"])
    assert result.equity == pytest.approx(clean.equity)


def test_an_expiry_without_a_forward_is_waited_for_not_passed_over(store, monkeypatch):
    """Its quotes are read, so the run knows it was listed (#1018)."""
    request = options.OptionStrategyRequest(
        script=SCRIPT, start=START, end=store.days[-1]
    )
    first = options.run_option_strategy(request).journal.expiry[0]
    monkeypatch.setattr(
        db,
        "option_history_terms",
        lambda *a: [t for t in store.terms(*a) if t[:2] != (START, first)],
    )
    result = options.run_option_strategy(request)
    days = result.unusable_days
    assert (days.date, days.expiry) == ([START], [first])
    assert (days.reason, days.action) == (["no_forward"], ["opening_postponed"])
    assert (result.journal.date[0], result.journal.expiry[0]) == (store.days[1], first)


def test_a_held_contract_is_marked_at_its_mid_without_a_forward(store, monkeypatch):
    request = options.OptionStrategyRequest(
        script=SCRIPT, start=START, end=store.days[-1]
    )
    clean = options.run_option_strategy(request)
    held, lost = clean.journal.expiry[0], store.days[5:15]
    monkeypatch.setattr(
        db,
        "option_history_terms",
        lambda *a: [t for t in store.terms(*a) if t[1] != held or t[0] not in lost],
    )
    result = options.run_option_strategy(request)
    assert result.unusable_days.date == lost
    assert set(result.unusable_days.action) == {"marked_at_mid"}
    assert result.equity == pytest.approx(clean.equity)


def test_a_forward_rejected_on_dispersion_is_used_and_listed(store, monkeypatch):
    request = options.OptionStrategyRequest(
        script=SCRIPT, start=START, end=store.days[-1]
    )
    clean = options.run_option_strategy(request)
    assert clean.dispersed_forwards.date == []
    noisy = {store.days[0], store.days[7], store.days[30]}
    monkeypatch.setattr(
        db,
        "option_history_terms",
        lambda *a: [(*t[:4], t[0] in noisy) for t in store.terms(*a)],
    )
    result = options.run_option_strategy(request)
    assert result.equity == clean.equity
    # The held or opened contract's only: other expiries were noisy too.
    used = result.dispersed_forwards
    first, second = clean.journal.expiry[0], clean.journal.expiry[2]
    assert list(zip(used.date, used.expiry)) == [
        (store.days[0], first),
        (store.days[7], first),
        (store.days[30], second),
    ]


def _noisy(store, monkeypatch, days):
    monkeypatch.setattr(
        db,
        "option_history_terms",
        lambda *a: [(*t[:4], t[0] in days) for t in store.terms(*a)],
    )


def test_the_book_of_a_periodic_roll_lists_both_expiries(store, monkeypatch):
    """Closed and opened on the same close: the two contracts leaned on it."""
    script = SCRIPT.replace("at_expiry", "every(21d)").replace(
        "expiry=first_after, days=0", "expiry=nearest, days=30"
    )
    request = options.OptionStrategyRequest(
        script=script, start=START, end=store.days[-1]
    )
    j = options.run_option_strategy(request).journal
    at = j.event.index("closed")
    assert (j.event[at + 1], j.date[at + 1]) == ("opened", j.date[at])
    _noisy(store, monkeypatch, {j.date[at]})
    used = options.run_option_strategy(request).dispersed_forwards
    assert used.date == [j.date[at]] * 2
    assert used.expiry == [j.expiry[at], j.expiry[at + 1]]


def test_an_opening_postponed_on_such_a_forward_says_so(store, monkeypatch):
    request = options.OptionStrategyRequest(
        script=SCRIPT, start=START, end=store.days[-1]
    )
    first = options.run_option_strategy(request).journal
    day, expiry, strike = first.date[0], first.expiry[0], first.strike[0]

    def off_parity(*a):
        return [
            (*q[:4], q[4] + 5, q[5] + 5) if q[:4] == (day, expiry, True, strike) else q
            for q in store.quotes(*a)
        ]

    monkeypatch.setattr(db, "option_history_quotes", off_parity)
    _noisy(store, monkeypatch, {day})
    result = options.run_option_strategy(request)
    assert result.unusable_days.action == ["opening_postponed"]
    assert result.unusable_days.reason == ["parity"]
    used = result.dispersed_forwards
    assert (used.date, used.expiry) == ([day], [expiry])


def test_an_expiry_never_given_a_forward_stops_the_run_and_says_so(store, monkeypatch):
    """Rather than trading another expiry: quant-backtest's ADR-031."""
    request = options.OptionStrategyRequest(
        script=SCRIPT, start=START, end=store.days[-1]
    )
    first = options.run_option_strategy(request).journal.expiry[0]
    monkeypatch.setattr(
        db,
        "option_history_terms",
        lambda *a: [t for t in store.terms(*a) if t[1] != first],
    )
    with pytest.raises(options.UserError, match="could be opened for 6 trading days"):
        options.run_option_strategy(request)


def test_a_refused_renewal_is_a_readable_result(store, monkeypatch):
    """Its journal line has no price: null, since NaN is not JSON."""
    script = SCRIPT.replace("roll at_expiry", "roll every(5d)")
    assert script != SCRIPT
    request = options.OptionStrategyRequest(
        script=script, start=START, end=store.days[-1]
    )
    first = options.run_option_strategy(request).journal
    held, due = (first.expiry[0], first.strike[0]), first.date[1]

    def quotes(*args):
        rows = [list(q) for q in store.quotes(*args)]
        for q in rows:
            if q[0] == due and (q[1], q[3]) == held and not q[2]:
                q[4] = 0.0
        return [tuple(q) for q in rows]

    monkeypatch.setattr(db, "option_history_quotes", quotes)
    result = options.run_option_strategy(request)
    line = result.journal.event.index("rejected_no_quote")
    assert result.journal.date[line] == due and result.journal.price[line] is None
    json.dumps(result.model_dump(mode="json"), allow_nan=False)


def test_the_weeklies_settle_on_the_close_and_read_no_settlement(store):
    inputs = options.option_inputs("SPXW", "optionsdx", START, store.days[-1], 1e6)
    assert inputs.settlements is None and inputs.facts["settlement"] == "cash_pm"


def test_the_fingerprint_follows_the_data(store):
    a = options.option_inputs("SPX", "thetadata", START, store.days[-1], 1e6)
    store.level[store.days[5]] += 1.0
    b = options.option_inputs("SPX", "thetadata", START, store.days[-1], 1e6)
    assert a.fingerprint != b.fingerprint


def test_a_source_without_forwards_is_refused(store):
    with pytest.raises(ValueError, match="one of thetadata"):
        options.option_inputs("SPX", "yfinance", START, store.days[-1], 1e6)


def test_no_forward_is_missing_data(store, monkeypatch):
    monkeypatch.setattr(db, "option_history_terms", lambda *a: [])
    with pytest.raises(market.MissingData, match="chain_history_iv_expiries"):
        options.option_inputs("SPX", "thetadata", START, store.days[-1], 1e6)


@pytest.fixture
def sink():
    memory = InMemorySink()
    set_sink_for_testing(memory)
    yield memory
    reset_sink_for_testing()


REQUEST = dict(
    script=SCRIPT, root="SPX", source="thetadata", start="2024-01-02", end="2024-03-10"
)


def _wait(client, task_id: str, timeout: float = 60.0) -> dict:
    deadline = time.time() + timeout
    while time.time() < deadline:
        body = client.get(f"/api/backtest/tasks/{task_id}").json()
        if body["status"] not in ("queued", "running"):
            return body
        time.sleep(0.05)
    raise AssertionError("the task did not finish")


def test_the_route_runs_a_task_records_it_and_it_replays(store, sink):
    client = TestClient(app)
    response = client.post("/api/backtest/options", json=REQUEST)
    assert response.status_code == 202
    body = _wait(client, response.json()["id"])
    assert body["status"] == "done", body["error"]
    result = body["options"]
    assert result["journal"]["event"].count("settled") == 2
    assert result["data"]["fingerprints"]["options"]
    (event,) = [e for e in sink.events if e.type == "backtest.run"]
    payload = event.model_dump(mode="json")["payload"]
    assert payload["kind"] == "options" and "pnl.premiums" in payload["headline"]
    replayed = record.replay(event.model_dump(mode="json"))
    assert replayed.outcome == ReplayOutcome.REPRODUCED
    assert replayed.differences == []


def test_an_engine_refusal_is_shown_as_it_is(store):
    client = TestClient(app)
    no_fill = SCRIPT.replace("costs fill(half_spread=50%)\n", "")
    body = _wait(
        client,
        client.post(
            "/api/backtest/options", json={**REQUEST, "script": no_fill}
        ).json()["id"],
    )
    assert body["status"] == "failed" and body["error"]


def test_requests_are_checked():
    with pytest.raises(ValidationError, match="at most 2 years"):
        options.OptionStrategyRequest(
            **{**REQUEST, "start": "2020-01-02", "end": "2023-01-02"}
        )
    # A stock lists far fewer contracts: its runs may be longer.
    options.OptionStrategyRequest(
        **{**REQUEST, "root": "MSFT", "start": "2020-01-02", "end": "2023-01-02"}
    )
    with pytest.raises(ValidationError, match="end must be after start"):
        options.OptionStrategyRequest(**{**REQUEST, "end": "2024-01-01"})


# ── Covered calls: on the index, and on a stock whose shares are delivered ──

COVERED = """strategy "Covered call"
underlying MSFT
schedule roll at_expiry
options short call(expiry=nearest, days=30, strike=moneyness, value=101%)
size covered(100%)
costs fill(half_spread=50%)
"""


class StockStore(Store):
    """The same market a tenth of the size, with the tables a stock is read from."""

    TICKER = "MSFT"

    def __init__(self):
        super().__init__()
        self.level = {d: v / 10 for d, v in self.level.items()}
        self.ex_dates = [(self.TICKER, self.days[20], 0.75)]
        self.split_dates: list = []

    def closes(self, ticker, start, end):
        return [(d, self.level[d]) for d in self.days if start <= d <= end]

    def bars(self, tickers, start, end):
        assert tickers == [self.TICKER]
        return [
            (d, self.TICKER, None, None, None, v, None)
            for d, v in self.closes(None, start, end)
        ]

    def quotes(self, source, ticker, root, start, end, horizon, band, closes):
        rows = []
        for d, e, forward, discount, ttm in self._terms(start, end, horizon):
            for strike in range(300, 501, 5):
                if abs(math.log(strike / forward)) > band:
                    continue
                call = _call(forward, strike, ttm, discount)
                for is_call, price in (
                    (True, call),
                    (False, call - discount * (forward - strike)),
                ):
                    price = max(price, 1e-9)
                    half = min(0.05, 0.4 * price)
                    rows.append(
                        (d, e, is_call, float(strike), price - half, price + half)
                    )
        return sorted(rows, key=lambda r: (r[0], r[1], not r[2], r[3]))


@pytest.fixture
def stock(store, monkeypatch):
    fake = StockStore()
    monkeypatch.setattr(db, "raw_daily_bars", fake.bars)
    monkeypatch.setattr(db, "dividends", lambda *a: fake.ex_dates)
    monkeypatch.setattr(db, "splits", lambda *a: fake.split_dates)
    monkeypatch.setattr(db, "option_history_terms", fake.terms)
    monkeypatch.setattr(db, "option_history_quotes", fake.quotes)
    return fake


def _covered(stock, **changes):
    return options.OptionStrategyRequest(
        **{
            **dict(script=COVERED, root="MSFT", start=START, end=stock.days[-1]),
            **changes,
        }
    )


def test_a_covered_call_on_a_stock_holds_the_shares_and_delivers_them(stock):
    result = options.run_option_strategy(_covered(stock))
    assert stock.asked["terms"] == ("thetadata", "MSFT", "MSFT")
    parts = result.pnl_parts
    assert parts["dividends"] > 0 and parts["premiums"] > 0
    assert result.equity[-1] - 1e6 == pytest.approx(
        sum(v for k, v in parts.items() if k != "costs") - parts["costs"], abs=1e-6
    )
    events = result.journal.event
    assert "underlying_traded" in events and "assigned" in events
    shares = events.index("underlying_traded")
    assert result.journal.expiry[shares] is None
    assert result.journal.strike[shares] is None
    assert max(result.underlying_value) > 0.9e6
    assert result.underlying_close[0] == stock.level[START]
    json.dumps(result.model_dump(mode="json"), allow_nan=False)


def test_a_stock_that_split_since_is_refused(stock):
    """Its stored closes are restated, the strikes of its chain are not."""
    stock.split_dates = [("MSFT", date(2025, 6, 2), 2.0)]
    with pytest.raises(market.MissingData, match="split on 2025-06-02"):
        options.run_option_strategy(_covered(stock))


def test_expiries_dated_on_a_saturday_end_on_their_last_session(stock, monkeypatch):
    """As the monthly options were until 2015: the run is the one of the Fridays."""
    stock.days = [d for d in stock.days if d.weekday() < 5]
    fridays = [date(2024, 2, 2), date(2024, 3, 1), date(2024, 3, 29)]
    stock.expiries = fridays
    plain = options.run_option_strategy(_covered(stock))
    assert "assigned" in plain.journal.event or "settled" in plain.journal.event

    def dated_saturday(read):
        return lambda *a: [(r[0], r[1] + timedelta(days=1), *r[2:]) for r in read(*a)]

    monkeypatch.setattr(db, "option_history_terms", dated_saturday(stock.terms))
    monkeypatch.setattr(db, "option_history_quotes", dated_saturday(stock.quotes))
    moved = options.run_option_strategy(_covered(stock))
    assert moved.journal == plain.journal
    assert moved.equity == pytest.approx(plain.equity)


def test_the_last_trading_day_of_an_expiry():
    day = lambda *texts: np.array(texts, dtype="datetime64[D]")  # noqa: E731
    sessions = day("2014-04-15", "2014-04-16", "2014-04-17", "2014-04-21")
    # Good Friday, April 18: the Saturday expiry last trades on the Thursday,
    # which has one of its own on the second day.
    moved, kept = options._last_trading_day(
        day("2014-04-19", "2014-04-17", "2014-04-19", "2014-04-19", "2014-05-17"),
        day("2014-04-15", "2014-04-16", "2014-04-16", "2014-04-17", "2014-04-17"),
        sessions,
    )
    assert list(moved) == list(
        day("2014-04-17", "2014-04-17", "2014-04-17", "2014-04-17", "2014-05-16")
    )
    assert list(kept) == [True, True, False, False, True]


def test_a_put_on_a_stock_is_refused_by_the_engine(stock):
    script = SCRIPT.replace("underlying SPX", "underlying MSFT")
    with pytest.raises(options.UserError, match="covered by the shares"):
        options.run_option_strategy(_covered(stock, script=script))


def test_a_script_and_a_run_on_two_roots_are_refused_before_any_read():
    request = options.OptionStrategyRequest(**{**REQUEST, "script": COVERED})
    with pytest.raises(options.UserError, match="written on MSFT .* asked on SPX"):
        options.run_option_strategy(request)
    over_assets = 'strategy "x"\nuniverse all\nschedule rebalance monthly\n'
    over_assets += "portfolio equal_weight()\n"
    with pytest.raises(options.UserError, match="not over options"):
        options.run_option_strategy(
            options.OptionStrategyRequest(**{**REQUEST, "script": over_assets})
        )


def test_a_covered_call_on_the_index_collects_its_dividends(store, monkeypatch):
    """Read from the total return: 1 bp a day here."""

    def total_return(tickers, start, end):
        assert tickers == [options.TOTAL_RETURN]
        return [
            (d, tickers[0], None, None, None, store.level[d] * 1.0001**k, None)
            for k, d in enumerate(store.days)
            if start <= d <= end
        ]

    monkeypatch.setattr(db, "raw_daily_bars", total_return)
    script = COVERED.replace("underlying MSFT", "underlying SPX")
    result = options.run_option_strategy(
        options.OptionStrategyRequest(script=script, start=START, end=store.days[-1])
    )
    held = sum(result.underlying_value[:-1])
    assert result.pnl_parts["dividends"] == pytest.approx(1e-4 * held, rel=0.02)

    monkeypatch.setattr(db, "raw_daily_bars", lambda *a: total_return(*a)[:-3])
    with pytest.raises(market.MissingData, match="and 2 other days"):
        options.option_inputs(
            "SPX", "thetadata", START, store.days[-1], 1e6, covered=True
        )


COVERAGE = [
    ("optionsdx", "^SPX", date(2010, 1, 4), date(2023, 12, 29)),
    ("thetadata", "^SPX", date(2023, 6, 1), date(2026, 12, 30)),
    ("thetadata", "MSFT", date(2023, 6, 1), date(2026, 12, 30)),
    ("yfinance", "SPY", date(2024, 1, 2), date(2024, 1, 3)),
]


def test_the_route_lists_what_an_option_strategy_can_run_on(monkeypatch):
    monkeypatch.setattr(db, "option_history_coverage", lambda: COVERAGE)
    body = TestClient(app).get("/api/backtest/options/history").json()
    assert [(h["root"], h["source"]) for h in body] == [
        ("SPX", "thetadata"),
        ("SPX", "optionsdx"),
        ("SPXW", "thetadata"),
        ("SPXW", "optionsdx"),
        ("MSFT", "thetadata"),
    ]
    assert body[0]["european"] and body[0]["max_years"] == 2
    assert not body[-1]["european"] and body[-1]["max_years"] == 5
    assert (body[-1]["first"], body[-1]["last"]) == ("2023-06-01", "2026-12-30")


def test_what_the_page_cannot_run_is_said(monkeypatch):
    monkeypatch.setattr(db, "option_history_coverage", lambda: COVERAGE)
    available = options.histories()
    covered, collateral = {"call": "covered"}, {"call": "collateral"}
    say = lambda root, size: options.support(  # noqa: E731
        {"underlying": root, "size": size}, available
    )
    assert say("MSFT", covered) == [] and say("SPX", collateral) == []
    assert "covered" in say("MSFT", collateral)[0]
    assert "TSLA has no option history here" in say("TSLA", covered)[0]
    assert "SPX, SPXW, MSFT" in say("TSLA", covered)[0]
    assert "cannot be read" in options.support({"underlying": "SPX"}, None)[0]
