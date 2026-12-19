"""The strategy report route (issue #624, quant-backtest B14, ADR-016).

Two engines: the pinned wheel may predate B14, and then the route must say so
(501, the universe's flag off) rather than fail; with a B14 wheel
(`PYTHONPATH` to a build of quant-backtest main) the report is reshaped
without losing a figure, an interval, a band or an omission, and its
`backtest.run` event carries the data fingerprint the report shows.
"""

from __future__ import annotations

import math

import pytest

from api.app.backtest import market, record, report
from api.app.backtest import schemas as s
from api.app.replay import NotAValuation, ReplayOutcome
from api.tests.test_backtest import (  # noqa: F401 -- fixtures
    STRATEGY,
    client,
    sink,
    store,
)

qb = pytest.importorskip("quantbacktest", reason="run scripts/install_quantbacktest.sh")

needs_b14 = pytest.mark.skipif(
    not hasattr(qb, "strategy_report"),
    reason="the installed quantbacktest predates strategy_report() (B14)",
)

SECTIONS = [
    "identity",
    "headline",
    "wealth",
    "drawdowns",
    "rolling",
    "calendar",
    "distribution",
    "smoothing",
    "manipulation_proof",
    "exposure",
    "attribution",
    "costs",
    "crises",
    "validation",
    "data_quality",
]


# ── A wheel without the report ───────────────────────────────────────────────


@pytest.fixture
def without_report(monkeypatch):
    monkeypatch.delattr(qb, "strategy_report", raising=False)


def test_an_engine_without_the_report_answers_501(store, client, sink, without_report):
    r = client.post("/api/backtest/report", json=STRATEGY)
    assert r.status_code == 501
    assert r.json()["code"] == "report_unavailable"
    assert "no strategy report" in r.json()["message"]
    assert qb.build_info()["git_sha"][:12] in r.json()["message"]
    # Nothing ran, nothing is recorded.
    assert [e for e in sink.events if e.type == "backtest.run"] == []


def test_the_universe_says_whether_the_report_exists(without_report):
    assert report.available() is False


def test_a_recorded_report_is_not_replayed_on_an_engine_without_it(without_report):
    event = {
        "event_id": "e",
        "payload": {"kind": "report", "request": STRATEGY, "engine": {}},
    }
    with pytest.raises(NotAValuation, match="no strategy report"):
        record.replay(event)


# ── A B14 wheel ──────────────────────────────────────────────────────────────


@pytest.fixture
def recorded(store, client, sink):
    r = client.post("/api/backtest/report", json=STRATEGY)
    assert r.status_code == 200, r.text
    (event,) = [e for e in sink.events if e.type == "backtest.run"]
    return r.json(), event.model_dump(mode="json")


@needs_b14
def test_every_section_in_the_engine_s_order(recorded):
    body, _ = recorded
    assert [x["name"] for x in body["sections"]] == SECTIONS
    assert body["trials"] == 1


@needs_b14
def test_no_figure_without_its_interval_method_and_convention(recorded):
    body, _ = recorded
    count = 0
    for section in body["sections"]:
        for name, m in section["figures"].items():
            count += 1
            assert m["method"] and m["convention"], name
            if m["value"] is not None:
                assert m["lower"] is not None and m["upper"] is not None, name
                assert m["lower"] <= m["value"] + 1e-12 <= m["upper"] + 2e-12, name
    assert count > 40


@needs_b14
def test_every_omission_is_listed_with_its_reason(recorded):
    body, _ = recorded
    listed = {
        f"{x['name']}.{n}": why
        for x in body["sections"]
        for n, why in x["omitted"].items()
    }
    assert listed == body["omitted"]
    assert all(why.strip() for why in listed.values())
    # One trial: validation is omitted, never computed as if corrected.
    validation = next(x for x in body["sections"] if x["name"] == "validation")
    assert validation["figures"] == {} and validation["omitted"]


@needs_b14
def test_charts_keep_their_bands_and_their_dates(recorded):
    body, _ = recorded
    by_name = {x["name"]: x for x in body["sections"]}
    rolling = by_name["rolling"]["charts"]["sharpe_ratio"]
    assert rolling["x_unit"] == "date"
    assert len(rolling["x"]) == len(rolling["y"]) == len(rolling["lower"])
    s.date.fromisoformat(rolling["x"][0])
    # The underwater curve still ends on the current drawdown and bottoms at
    # the maximum one: the reshaping lost no point (B14 §3).
    dd = by_name["drawdowns"]
    underwater = [y for y in dd["charts"]["underwater"]["y"] if y is not None]
    assert underwater[-1] == dd["figures"]["current_drawdown"]["value"]
    assert min(underwater) == dd["figures"]["max_drawdown"]["value"]
    # Weights are named by ticker, not by column.
    assert any(k.endswith("AAA") for k in by_name["exposure"]["charts"])


@needs_b14
def test_tables_by_column_with_empty_cells_as_null(recorded):
    body, _ = recorded
    by_name = {x["name"]: x for x in body["sections"]}
    monthly = by_name["calendar"]["tables"]["monthly"]
    lengths = {len(v) for v in monthly["values"].values()}
    assert len(lengths) == 1
    # The run opens in June 2016: January to May of its first year are empty.
    assert monthly["values"]["jan"][0] is None
    for v in monthly["values"]["dec"]:
        assert v is None or math.isfinite(v)


@needs_b14
def test_the_event_carries_the_fingerprint_the_report_shows(recorded):
    body, event = recorded
    payload = event["payload"]
    assert payload["kind"] == "report"
    fingerprint = body["data_fingerprint"]
    assert len(fingerprint) == 64
    assert payload["data_fingerprint"] == fingerprint
    assert body["identity"]["data_fingerprint"] == fingerprint
    assert report.data_fingerprint(payload["fingerprints"]) == fingerprint
    assert body["identity"]["build_info"]["git_sha"] == payload["engine"]["git_sha"]
    assert payload["headline"]["sharpe_ratio"] is not None


@needs_b14
def test_the_report_names_its_strategy_by_its_script(recorded):
    """Issue #768: a configuration has no script of its own, and the frozen
    report named it by its settings only."""
    body, _ = recorded
    script = body["identity"]["script"]
    checked = qb.validate_strategy(script["text"])
    assert checked["ok"], checked["errors"]
    assert script["fingerprint"] == checked["fingerprint"]
    assert script["read_back"] == checked["read_back"]
    assert "minimum_variance(window=120d, max_weight=50%)" in script["text"]
    assert "identity.script" not in body["omitted"]


@needs_b14
def test_a_recorded_report_replays_to_the_bit(recorded):
    _, event = recorded
    market._markets._store.clear()
    result = record.replay(event)
    assert result.outcome == ReplayOutcome.REPRODUCED
    assert result.replayed_headline == result.recorded_headline
