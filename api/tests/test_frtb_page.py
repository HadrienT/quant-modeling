"""The FRTB page's route, audit event and replay (routers/frtb.py,
frtb_record.py), on a store in memory (WP 37 §13).

The charges themselves are tested elsewhere (test_frtb_*.py): here, that the
trades are dealt at the market, that each goes in the bucket and with the rating
of the text, and that a recorded capital is run again on the day it was made.
"""

from __future__ import annotations

import math
import os
from datetime import date, timedelta
from types import SimpleNamespace

os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

import pandas as pd
import pytest
from fastapi.testclient import TestClient

from api.app import db, frtb_book, frtb_capital, frtb_market, frtb_record
from api.app import portfolio_valuation, rates, swaption_market, vol_smile
from api.app import replay as valuation_replay
from api.app.audit.sinks import (
    InMemorySink,
    reset_sink_for_testing,
    route,
    set_sink_for_testing,
)
from api.app.audit.store import set_store_for_testing
from api.app.frtb_schemas import FrtbRequest
from api.app.main import app

DAY = date(2026, 12, 24)
RULES = ["BASEL", "EU", "EU_RELIEF", "UK", "US"]
PAR = {1: 0.0360, 2: 0.0345, 3: 0.0343, 5: 0.0350, 7: 0.0361, 10: 0.0378, 30: 0.0405}
VOLS = {(1.0, 5): 0.0092, (5.0, 5): 0.0088, (1.0, 10): 0.0085}
SPREADS = {"BBB": 1.02, "BB": 1.85}
EUR_PILLARS = {"3M": 0.020, "10Y": 0.028}


class Store:
    """The tables the capital reads, each a list of (date, value)."""

    def __init__(self) -> None:
        self.swaps = {DAY: dict(PAR)}
        self.spreads = {r: [(DAY, v)] for r, v in SPREADS.items()}
        self.closes = [
            (DAY - timedelta(days=k), 480.0 * math.exp(0.01 * math.sin(k)))
            for k in range(120, 0, -1)
        ] + [(DAY, 485.0)]
        self.dividends = [(DAY, 0.0075)]
        self.eurusd = [(DAY, 1.17)]
        self.smile: float | None = 0.26
        #: The chains stored, and those whose implied volatilities are computed.
        self.chains = [DAY]
        self.calibrated = [DAY]
        self.usd_rates = [(DAY, 0.035)]
        self.swaptions = [DAY]
        self.chains_down = False
        self.down = False

    def next_day(self) -> date:
        """What data-ingest adds on the following day: every series moves."""
        day = DAY + timedelta(days=1)
        self.swaps[day] = {t: r + 0.001 for t, r in PAR.items()}
        for r, rows in self.spreads.items():
            rows.append((day, SPREADS[r] * 1.1))
        self.closes.append((day, 470.0))
        self.dividends.append((day, 0.0080))
        self.eurusd.append((day, 1.15))
        self.chains.append(day)
        self.calibrated.append(day)
        self.usd_rates.append((day, 0.037))
        self.swaptions.append(day)
        return day


@pytest.fixture
def store(monkeypatch):
    s = Store()

    def swap_curves(product, since):
        if s.down:
            raise db.StoreUnavailable("no database")
        return {
            d: [db.SwapRate(t, r, 5) for t, r in q.items()]
            for d, q in s.swaps.items()
            if d >= since
        }

    def vols(trades, curves):
        # The vols of the day: the last one of the window that was asked for.
        shift = 0.0005 * len([d for d in s.swaps if d <= max(curves)])
        points = [
            swaption_market.VolPoint(e, t, v + shift, v, v, 9)
            for (e, t), v in VOLS.items()
        ]
        return swaption_market.VolGrid(points, {}, 27)

    monkeypatch.setattr(db, "dtcc_swap_curves", swap_curves)
    monkeypatch.setattr(
        db,
        "dtcc_swaption_trades",
        lambda product, since: [
            SimpleNamespace(report_date=d) for d in s.swaptions if d >= since
        ],
    )
    monkeypatch.setattr(swaption_market, "atm_normal_vols", vols)
    by_series = {frtb_market.RATING_SERIES[r]: r for r in SPREADS}
    monkeypatch.setattr(
        db,
        "rates_history",
        lambda table, series, since: [
            x for x in s.spreads[by_series[series]] if x[0] >= since
        ],
    )
    monkeypatch.setattr(
        db,
        "price_history",
        lambda ticker, since=None: [x for x in s.closes if x[0] >= since],
    )
    monkeypatch.setattr(db, "dividend_yield_history", lambda t, since: s.dividends)

    def ecb(currencies, since=None):
        index = [d for d, _ in s.eurusd]  # dates, as the driver returns them
        frame = pd.DataFrame({"USD": [v for _, v in s.eurusd]}, index=index)
        frame["EUR"] = 1.0
        return frame

    monkeypatch.setattr(db, "ecb_fx_history", ecb)

    def curve(self, ccy):
        times = [0.25, 1.0, 10.0]
        levels = [(DAY, 0.02)] if ccy == "EUR" else s.usd_rates
        return portfolio_valuation._OnOrBefore(
            [(d, (times, [math.exp(-r * t) for t in times])) for d, r in levels]
        )

    monkeypatch.setattr(portfolio_valuation.MarketData, "curve", curve)

    def chain_on(ticker, day):
        if s.chains_down:
            raise db.StoreUnavailable("no database")
        return max((d for d in s.chains if d <= day), default=None)

    def smile_for(ticker, day, rate_at):
        """As vol_smile.smile_for: the last chain calibrated up to the last
        stored one, on the rate of that one."""
        if s.smile is None:
            return None
        rate = rate_at(vol_smile.snapshot_for(ticker, day))
        used = max(d for d in s.calibrated if d <= day)
        level = s.smile + 0.01 * (used - DAY).days + 0.1 * (rate - 0.035)
        return SimpleNamespace(snapshot=used, implied_vol=lambda k, t: level)

    monkeypatch.setattr(db, "options_snapshot_date_on_or_before", chain_on)
    monkeypatch.setattr(vol_smile, "smile_for", smile_for)
    return s


@pytest.fixture
def sink():
    s = InMemorySink()
    set_sink_for_testing(s)
    yield s
    reset_sink_for_testing()


@pytest.fixture
def client(store, sink):
    return TestClient(app)


def run(client, **body) -> dict:
    r = client.post("/api/frtb/capital", json={"as_of": DAY.isoformat(), **body})
    assert r.status_code == 200, r.text
    return r.json()


def recorded(client, sink, **body) -> dict:
    """The event a run leaves, as the audit database returns it."""
    run(client, **body)
    event = [e for e in sink.events if e.type == "frtb.capital"][-1]
    return {"event_id": "f-1", "type": event.type, "payload": event.payload}


# ── The capital ──────────────────────────────────────────────────────────────


@pytest.mark.parametrize("portfolio", list(frtb_book.PORTFOLIOS))
def test_the_charges_add_up_under_every_text(client, portfolio):
    body = run(client, portfolio=portfolio)
    assert [c["rules"] for c in body["capital"]] == RULES
    for c in body["capital"]:
        totals = {s["scenario"]: s["total"] for s in c["scenarios"]}
        binding = totals[c["binding_scenario"]]
        assert binding == max(totals.values()) > 0.0
        assert c["sensitivities"] == pytest.approx(c["multiplier"] * binding)
        parts = sum(k["delta"] + k["vega"] + k["curvature"] for k in c["classes"])
        assert parts == pytest.approx(binding)
        buckets = sum(b["requirement"] for b in c["default_buckets"])
        assert buckets == pytest.approx(c["default_risk"])
        assert c["residual_risk"] == 0.0
        assert c["total"] == pytest.approx(c["sensitivities"] + c["default_risk"])
    assert body["warnings"] == [] and body["methodology"]


def test_the_trades_are_dealt_at_the_market(client):
    """Swaps, bond and forward are worth nothing beyond their price: the terms
    this module computes are the par terms of the library's own valuation."""
    values = {t["label"]: t["value"] for t in run(client)["trades"]}
    assert len(values) == 9
    assert values["10-year swap, fixed rate paid"] == pytest.approx(0.0, abs=1e-6)
    assert values["2-year swap, fixed rate received"] == pytest.approx(0.0, abs=1e-6)
    assert values["Euros sold forward"] == pytest.approx(0.0, abs=1e-6)
    assert values["5-year bond, bought"] == pytest.approx(10e6, abs=1e-6)
    assert values["MSFT shares, bought"] == pytest.approx(20_000 * 485.0)
    assert values["Payer swaption sold"] < 0.0 and values["MSFT calls, sold"] < 0.0


def _by_hand(weight_ig: float, weight_hy: float, values: dict) -> float:
    """The default risk of the credit portfolio, by hand: the bond is hedged by
    the CDS of the same issuer, the protection sold on the other is long."""
    bond, bought, sold = values.values()
    lgd = 0.75
    first = lgd * 10e6 + (bond - 10e6) - max(lgd * 10e6 - bought, 0.0)
    second = lgd * 10e6 + sold
    long, short = max(first, 0.0) + second, max(-first, 0.0)
    hedge = long / (long + short)
    return max(
        weight_ig * max(first, 0.0) + weight_hy * second - hedge * weight_ig * short,
        0.0,
    )


@pytest.mark.parametrize(
    "rules, ig, hy",
    [
        ("BASEL", 0.06, 0.15),  # MAR22.24, Table 2: BBB, BB
        ("EU", 0.06, 0.15),  # Art. 325y(1), Table 2: steps 3 and 4
        ("UK", 0.06, 0.15),  # Art. 325y(1), Table 2: BBB, BB
        ("US", 0.041, 0.22),  # § .210(b)(3), Table 1: corporates
    ],
)
def test_the_default_risk_has_the_ratings_of_each_text(client, rules, ig, hy):
    body = run(client, portfolio="credit")
    [c] = [c for c in body["capital"] if c["rules"] == rules]
    values = {t["label"]: t["value"] for t in body["trades"]}
    assert c["default_risk"] == pytest.approx(_by_hand(ig, hy, values), rel=1e-12)


def test_the_credit_buckets_are_those_of_each_text(store):
    """The same 3 % and 7 % of an industrial company, whatever its number."""
    market = frtb_market.Market(DAY)
    book = frtb_book.deals("credit", market)
    for name, rules in frtb_capital.RULES.items():
        for rating, bucket in zip(("BBB", "BB"), rules.industrial):
            weight = {"BBB": 0.03, "BB": 0.07}[rating]
            got = frtb_capital.qm.frtb_curvature_risk_weight(
                "CSR_NON_SEC", bucket, rules=name, reporting_currency="USD"
            )
            assert got == pytest.approx(weight), (name, rating)
        issuers = frtb_capital._factor_classes(book, rules)["issuers"]
        assert issuers["BBB:BOND"]["name"] == issuers["BBB:CDS"]["name"]
        assert issuers["BBB:BOND"]["bucket"] == rules.industrial[0]
        assert issuers["BB:CDS"]["bucket"] == rules.industrial[1]
        share = frtb_capital.qm.frtb_curvature_risk_weight(
            "EQUITY", frtb_capital.SHARE_BUCKET, rules=name, reporting_currency="USD"
        )
        assert share == pytest.approx(0.50)


@pytest.mark.parametrize(
    "day, maturity",
    [
        (date(2026, 3, 19), date(2030, 12, 20)),
        (date(2026, 3, 20), date(2031, 6, 20)),
        (date(2026, 9, 19), date(2031, 6, 20)),
        (date(2026, 9, 20), date(2031, 12, 20)),
        (date(2027, 1, 4), date(2031, 12, 20)),
    ],
)
def test_the_cds_have_the_standard_maturity(day, maturity):
    assert frtb_book.cds_maturity(day) == maturity


def test_a_portfolio_reads_only_what_it_needs(client):
    labels = [m["label"] for m in run(client, portfolio="equity")["market"]]
    assert len(labels) == 5 and not any("index" in x or "EUR" in x for x in labels)
    assert len(run(client)["market"]) == 10


# ── What is missing or old ───────────────────────────────────────────────────


def test_missing_data_is_an_error_and_leaves_no_event(client, store, sink):
    store.spreads["BB"] = []
    r = client.post("/api/frtb/capital", json={"as_of": DAY.isoformat()})
    assert r.status_code == 503 and "BB credit spread" in r.text
    assert run(client, portfolio="rates")  # which reads no spread
    store.down = True
    r = client.post("/api/frtb/capital", json={"as_of": DAY.isoformat()})
    assert r.status_code == 503 and "no database" not in r.text
    assert [e.type for e in sink.events].count("frtb.capital") == 1


def test_old_data_is_said(store):
    later = DAY + timedelta(days=rates.STALE_AFTER_DAYS + 1)
    body, _ = frtb_capital.compute(FrtbRequest(portfolio="rates", as_of=later))
    assert len(body.warnings) == 2  # the curve and the volatility
    assert {m.status for m in body.market} == {"stale"}


def test_data_too_old_is_refused(store):
    late = DAY + timedelta(days=frtb_market.MAX_AGE_DAYS + 1)
    with pytest.raises(frtb_market.FrtbUnavailable, match="11 days before"):
        frtb_capital.compute(FrtbRequest(portfolio="rates", as_of=late))
    last, _ = frtb_capital.compute(
        FrtbRequest(portfolio="rates", as_of=late - timedelta(days=1))
    )
    assert last.warnings


def test_without_an_option_chain_the_volatility_is_a_proxy_and_said(client, store):
    store.chains = []
    body = run(client, portfolio="equity")
    [vol] = [m for m in body["market"] if m["unit"] == "vol"]
    assert vol["status"] == "proxied" and "realised" in vol["label"]
    assert "No option chain" in body["warnings"][0]


def test_a_day_in_the_future_or_an_unknown_portfolio_is_refused(client):
    ahead = (date.today() + timedelta(days=1)).isoformat()
    for body in ({"as_of": ahead}, {"portfolio": "everything"}, {"rules": "US"}):
        assert client.post("/api/frtb/capital", json=body).status_code == 422, body


def test_the_portfolios_are_listed(client):
    listed = client.get("/api/frtb/portfolios").json()["portfolios"]
    assert [p["id"] for p in listed] == ["desk", "rates", "credit", "equity"]


def test_the_page_says_what_the_comparisons_found(client):
    """Its counts are those the comparison tests hold the library to."""
    import test_frtb_default_risk as default_risk
    import test_frtb_eba as aggregation
    import test_frtb_trades as trades

    body = client.get("/api/frtb/portfolios").json()
    rules, sensitivities, default, _, ours = body["checks"]
    rows, gaps = len(aggregation.DATA["rows"]), len(aggregation.GAPS)
    assert f"{rows - gaps} of {rows} figures" in rules["result"]
    portfolios, gaps = len(trades.SBM), len(trades.GAPS["local", "own"])
    assert f"{portfolios - gaps} of {portfolios} portfolios" in sensitivities["result"]
    assert sensitivities["limit"].startswith(f"{gaps} disagree")
    unexplained = [
        p
        for p in trades.GAPS["local", "own"]
        if trades.CAUSES[p].replace("\n", " ").startswith("Not explained")
        or ". Not explained" in trades.CAUSES[p]
    ]
    assert sorted(unexplained) == ["3009", "5027"]
    assert "two have none that we found" in sensitivities["limit"]
    agree = default_risk.SEEN["euro states at their step"][1]
    assert (
        f"{agree} of {agree + len(default_risk.GAPS)} portfolios" in default["result"]
    )
    assert ours["covers"] == "None"
    assert all(s["url"].startswith("https://") for s in body["sources"])


@pytest.mark.parametrize("field, bad", [("smile", 0.0), ("spread", 0.0), ("swap", 9.0)])
def test_a_stored_value_the_library_refuses_is_an_error(client, store, field, bad):
    if field == "smile":
        store.smile = bad
    elif field == "spread":
        store.spreads["BB"] = [(DAY, bad)]
    else:
        store.swaps[DAY][10] = -bad
    r = client.post("/api/frtb/capital", json={"as_of": DAY.isoformat()})
    assert r.status_code == 503 and "gives no capital" in r.text


def test_a_day_before_any_data_is_an_error(client):
    for day, status in (("0001-01-01", 422), ("2000-01-01", 503)):
        r = client.post("/api/frtb/capital", json={"as_of": day})
        assert r.status_code == status, r.text


def test_a_failure_is_not_taken_for_a_missing_chain(client, store):
    """The realised volatility stands for a chain that does not exist, never
    for one that could not be read or calibrated."""
    body = {"portfolio": "equity", "as_of": DAY.isoformat()}
    store.chains_down = True
    assert client.post("/api/frtb/capital", json=body).status_code == 503
    store.chains_down, store.smile = False, None
    r = client.post("/api/frtb/capital", json=body)
    assert r.status_code == 503 and "no volatility surface" in r.text


def test_old_swaptions_are_said_when_the_curve_is_recent(store):
    store.swaptions = [DAY - timedelta(days=rates.STALE_AFTER_DAYS + 1)]
    body, _ = frtb_capital.compute(FrtbRequest(portfolio="rates", as_of=DAY))
    assert [m.status for m in body.market] == ["observed", "stale"]
    assert len(body.warnings) == 1


# ── The audit record and its replay ──────────────────────────────────────────


def test_a_run_leaves_a_record_with_its_day_and_no_market_value(client, sink):
    body = run(client)
    [event] = [e for e in sink.events if e.type == "frtb.capital"]
    assert route(event)[0] == "qm.audit.frtb.v1"
    assert event.payload["request"] == {"portfolio": "desk", "as_of": "2026-12-24"}
    assert [r["total"] for r in event.payload["result"]] == [
        c["total"] for c in body["capital"]
    ]
    inputs = event.payload["market_inputs"]
    assert len(inputs) == 10
    for i in inputs:
        assert set(i) == {"name", "source", "as_of", "status", "value_hash"}
        assert i["value_hash"].startswith("sha256:")


def test_the_day_is_recorded_when_none_was_asked(client, store, sink, monkeypatch):
    class Today(date):
        @classmethod
        def today(cls):
            return date(2026, 12, 26)

    monkeypatch.setattr(frtb_capital, "date", Today)
    r = client.post("/api/frtb/capital", json={"portfolio": "rates"})
    assert r.status_code == 200 and r.json()["as_of"] == "2026-12-26"
    [event] = [e for e in sink.events if e.type == "frtb.capital"]
    assert event.payload["request"]["as_of"] == "2026-12-26"


@pytest.mark.parametrize("chains", [[DAY], []])
def test_a_recorded_capital_is_reproduced_after_new_data(client, store, sink, chains):
    """The replay reads the recorded dates, not the last ones: a run of the
    next day gives another figure, the replay the same to the last bit."""
    store.chains = list(chains)
    # A run on the 25th, before that day's data arrives.
    event = recorded(client, sink, as_of="2026-12-25")
    day = store.next_day()
    assert day == date(2026, 12, 25)
    fresh = run(client, as_of="2026-12-25")
    assert fresh["capital"][0]["total"] != event["payload"]["result"][0]["total"]
    result = frtb_record.replay(event)
    assert result.outcome == valuation_replay.ReplayOutcome.REPRODUCED
    assert result.replayed == result.recorded and result.differences == []
    assert result.drifted_inputs == [] and result.as_of == day


def test_the_replay_takes_the_chain_that_was_calibrated(client, store, sink):
    """The chain of the 25th is stored, its volatilities are not computed yet:
    the run is on the 24th's, says so, and is replayed on it."""
    day = store.next_day()
    store.calibrated = [DAY]
    event = recorded(client, sink, portfolio="equity", as_of=day.isoformat())
    dates = {i["name"]: i["as_of"] for i in event["payload"]["market_inputs"]}
    assert dates["implied_vol:MSFT"] == "2026-12-24"
    assert dates["usd_1y_rate"] == "2026-12-25"
    store.calibrated = [DAY, day]
    result = frtb_record.replay(event)
    assert result.outcome == valuation_replay.ReplayOutcome.REPRODUCED


def test_a_proxy_is_replayed_as_a_proxy(client, store, sink):
    """No chain within four days of the run, but one within four days of the
    last close: the replay does not take it."""
    store.chains = [DAY - timedelta(days=2)]
    store.calibrated = store.chains
    asked = DAY + timedelta(days=3)
    event = recorded(client, sink, portfolio="equity", as_of=asked.isoformat())
    names = {i["name"] for i in event["payload"]["market_inputs"]}
    assert "realised_vol:MSFT" in names and "implied_vol:MSFT" not in names
    result = frtb_record.replay(event)
    assert result.outcome == valuation_replay.ReplayOutcome.REPRODUCED


def test_the_rate_of_the_smile_is_an_input(client, store, sink):
    """The curve of a chain's day may be stored after the run."""
    day = store.next_day()
    store.usd_rates = [(DAY, 0.035)]
    event = recorded(client, sink, portfolio="equity", as_of=day.isoformat())
    store.usd_rates.append((day, 0.05))
    result = frtb_record.replay(event)
    assert result.outcome == valuation_replay.ReplayOutcome.REPRODUCED
    store.usd_rates[0] = (DAY, 0.04)
    names = [d.name for d in frtb_record.replay(event).drifted_inputs]
    assert "usd_1y_rate" in names


def test_the_replay_names_a_revised_input(client, store, sink):
    event = recorded(client, sink)
    store.spreads["BB"] = [(DAY, 1.95)]
    result = frtb_record.replay(event)
    assert result.outcome == valuation_replay.ReplayOutcome.DRIFTED_INPUTS
    assert [d.name for d in result.drifted_inputs] == ["credit_spread:BB"]
    assert "BASEL.sensitivities" in {d.name for d in result.differences}


def test_the_replay_tells_a_code_change_from_a_different_result(client, sink):
    event = recorded(client, sink, portfolio="credit")
    payload = event["payload"]
    old = {**event, "payload": {**payload, "code": {"api_sha": "0", "lib_build": "0"}}}
    changed = frtb_record.replay(old)
    assert changed.outcome == valuation_replay.ReplayOutcome.DRIFTED_CODE
    assert changed.differences == []

    result = [dict(r) for r in payload["result"]]
    result[3]["default_risk"] += 1.0
    other = frtb_record.replay({**event, "payload": {**payload, "result": result}})
    assert other.outcome == valuation_replay.ReplayOutcome.NOT_REPRODUCED
    assert [d.name for d in other.differences] == ["UK.default_risk"]


def test_an_event_that_cannot_be_run_again_is_refused(client, sink):
    event = recorded(client, sink, portfolio="rates")
    for change in (
        {"request": {"portfolio": "gone"}},
        {"request": {"portfolio": "rates"}},
        {"result": []},
    ):
        with pytest.raises(valuation_replay.NotAValuation):
            frtb_record.replay({**event, "payload": {**event["payload"], **change}})


def test_the_admin_endpoint_replays_a_capital(client, sink, store, monkeypatch):
    from api.app import auth

    event = recorded(client, sink)

    class FakeStore:
        def get(self, event_id):
            return event if event_id == "f-1" else None

    set_store_for_testing(FakeStore())
    app.dependency_overrides[auth.require_admin] = lambda: "boss"
    try:
        r = client.post("/api/admin/replay/f-1")
        assert r.status_code == 200 and r.json()["outcome"] == "reproduced"
        assert [c["rules"] for c in r.json()["replayed"]] == RULES
        store.spreads["BB"] = []
        assert client.post("/api/admin/replay/f-1").status_code == 503
    finally:
        app.dependency_overrides.pop(auth.require_admin)
        set_store_for_testing(None)
