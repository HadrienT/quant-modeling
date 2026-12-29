"""The reader of option strategies (quant-backtest B18): the history chain,
its forwards and the settlements, reshaped for `qb.option_strategy`, on a
synthetic Black-76 market whose rows stand for the database's."""

import json
import math
import os
import time
from datetime import date, timedelta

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


@pytest.mark.parametrize(
    "root, source", [("XSP", "thetadata"), ("SPX", "github-mirror")]
)
def test_a_root_or_source_out_of_scope_is_refused(store, root, source):
    with pytest.raises(ValueError):
        options.option_inputs(root, source, START, store.days[-1], 1e6)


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
    with pytest.raises(ValidationError, match="end must be after start"):
        options.OptionStrategyRequest(**{**REQUEST, "end": "2024-01-01"})
