"""`backtest.promotion`: one audit event per promotion request, granted or not
(issue #856; quant-platform contract §2, ADR-024)."""

from __future__ import annotations

import json
from dataclasses import replace

import jsonschema
import pytest

from api.app.audit.payloads import BacktestPromotionPayload
from api.app.audit.sinks import route, set_sink_for_testing
from api.app.backtest import ledger, promotion, report
from api.app.backtest.market import MissingData
from api.tests.test_backtest import (  # noqa: F401 -- fixtures
    STRATEGY,
    VALIDATION,
    client,
    sink,
    store,
)
from api.tests.test_backtest_ledger import _bearer
from api.tests.test_backtest_promotion import (
    _family,
    _promote,
    _report,
    _searched,
    pytestmark,  # noqa: F401 -- skipped on a wheel without the strategy report
)
from api.tests.test_observability import ENVELOPE_SCHEMA


def _events(sink) -> list[dict]:  # noqa: F811
    out = []
    for e in sink.events:
        if e.type != "backtest.promotion":
            continue
        assert route(e) == ("qm.audit.promotion.v1", "alice")
        sent = json.loads(e.model_dump_json())
        jsonschema.validate(sent, ENVELOPE_SCHEMA)
        assert sent["username"] == "alice" and sent["request_id"].startswith("req_")
        assert sent["payload"].keys() == BacktestPromotionPayload.model_fields.keys()
        out.append(sent["payload"])
    return out


def _stated_checks(body) -> list[dict]:
    names = ("key", "kind", "passed", "value", "threshold")
    return [{n: c[n] for n in names} for c in body["checks"]]


NOTHING = {
    "trial_id": None,
    "up_to": None,
    "strategy_fingerprint": None,
    "report_sha256": None,
    "checks": [],
}


def test_a_grant_states_the_digest_quant_trading_copies(
    store, client, sink, monkeypatch  # noqa: F811
):
    monkeypatch.setattr(
        promotion,
        "CRITERIA",
        replace(promotion.CRITERIA, max_probability_of_backtest_overfitting=1.0),
    )
    alice = _bearer("alice")
    fid, trial_id = _searched(client, alice)
    body = _promote(client, alice, fid, trial_id).json()
    assert body["promotable"]
    [event] = _events(sink)
    assert event == {
        "outcome": "granted",
        "reason": None,
        "family_id": fid,
        "trial_id": trial_id,
        "up_to": trial_id,
        "strategy_fingerprint": body["package"]["fingerprint"],
        "report_sha256": body["package"]["report_sha256"],
        "checks": _stated_checks(body),
    }
    text = json.dumps(event)
    family = ledger.get_ledger().family(fid)
    for left_out in (family.name, family.owner, "AAA", 'strategy \\"', "detail"):
        assert left_out not in text
    # Asked again, it is a second request: a second event, the same digest.
    _promote(client, alice, fid, trial_id)
    assert _events(sink) == [event, event]
    ids = [e.event_id for e in sink.events if e.type == "backtest.promotion"]
    assert len(set(ids)) == 2


def test_a_refusal_states_its_checks_and_no_digest(store, client, sink):  # noqa: F811
    alice = _bearer("alice")
    fid = _family(client, alice)
    trial_id = _report(client, alice, fid)
    body = _promote(client, alice, fid, trial_id).json()
    assert not body["promotable"]
    [event] = _events(sink)
    assert event["outcome"] == "refused" and event["reason"] is None
    assert event["report_sha256"] is None
    assert (event["trial_id"], event["up_to"]) == (trial_id, trial_id)
    assert event["checks"] == _stated_checks(body)
    assert len(event["checks"]) == 7
    assert any(c["value"] is None and not c["passed"] for c in event["checks"])


def test_up_to_is_the_row_the_request_named(store, client, sink):  # noqa: F811
    alice = _bearer("alice")
    fid = _family(client, alice)
    trial_id = _report(client, alice, fid)
    client.post(
        f"/api/backtest/strategy?family={fid}",
        json={**STRATEGY, "lookback": 60},
        headers=alice,
    )
    url = f"/api/backtest/families/{fid}/trials/{trial_id}/promotion"
    r = client.post(f"{url}?up_to={trial_id + 1}", headers=alice)
    assert r.status_code == 200
    [event] = _events(sink)
    assert (event["trial_id"], event["up_to"]) == (trial_id, trial_id + 1)


def test_a_report_that_cannot_run_again_leaves_run_failed(
    store, client, sink, monkeypatch  # noqa: F811
):
    alice = _bearer("alice")
    fid = _family(client, alice)
    trial_id = _report(client, alice, fid)

    def missing(*_args, **_kwargs):
        raise MissingData("AAA has no price")

    monkeypatch.setattr(report, "run_report", missing)
    r = _promote(client, alice, fid, trial_id)
    assert r.status_code == 422 and "AAA has no price" in r.json()["message"]
    [event] = _events(sink)
    assert len(event.pop("strategy_fingerprint")) == 64
    assert event == {
        "outcome": "not_judged",
        "reason": "run_failed",
        "family_id": fid,
        "trial_id": trial_id,
        "up_to": trial_id,
        "report_sha256": None,
        "checks": [],
    }


def test_a_row_that_cannot_be_promoted_is_not_named(store, client, sink):  # noqa: F811
    """A grid's column, a failed run, a wrong `up_to`: the event states the
    family only, so it never points at a failed run."""
    alice = _bearer("alice")
    fid = _family(client, alice)
    grid = client.post(
        f"/api/backtest/validation?family={fid}", json=VALIDATION, headers=alice
    ).json()
    bad = {**STRATEGY, "tickers": ["AAA", "ZZZ"]}
    client.post(f"/api/backtest/strategy?family={fid}", json=bad, headers=alice)
    failed = ledger.get_ledger().trials(fid)[-1]
    assert failed.status == "failed"
    good = _report(client, alice, fid)
    url = f"/api/backtest/families/{fid}/trials"
    for path in (
        f"{grid['family']['trial_ids'][0]}/promotion",
        f"{failed.id}/promotion",
        f"{good}/promotion?up_to=9999",
    ):
        assert client.post(f"{url}/{path}", headers=alice).status_code == 422
    expected = {
        "outcome": "not_judged",
        "reason": "not_promotable",
        "family_id": fid,
        **NOTHING,
    }
    assert _events(sink) == [expected] * 3


def test_no_event_before_the_family_is_the_account_s(
    store, client, sink, monkeypatch  # noqa: F811
):
    """Else the trail would hold a family beside an account that does not own
    it, or text typed in a URL."""
    alice, bob, carol = _bearer("alice"), _bearer("bob"), _bearer("carol")
    fid = _family(client, alice)
    trial_id = _report(client, alice, fid)
    _family(client, bob)
    url = f"/api/backtest/families/{fid}/trials"
    asked = [
        (f"{url}/{trial_id}/promotion", {}, 401),
        (f"{url}/{trial_id}/promotion", bob, 404),
        (f"{url}/{trial_id}/promotion", carol, 404),  # no family of her own
        (f"{url}/999/promotion", alice, 404),
        (f"{url}/abc/promotion", bob, 422),
        (f"{url}/{trial_id}/promotion?up_to=0", bob, 422),
        (f"{url}/{trial_id}/promotion?up_to=9999", bob, 404),
        (f"/api/backtest/families/typed/trials/{trial_id}/promotion", alice, 404),
    ]
    for path, headers, status in asked:
        assert client.post(path, headers=headers).status_code == status, path
    monkeypatch.setattr(report, "available", lambda: False)
    assert _promote(client, alice, fid, trial_id).status_code == 501
    assert _events(sink) == []


def test_a_promotion_stands_without_its_event(
    store, client, sink, monkeypatch  # noqa: F811
):
    alice = _bearer("alice")
    fid = _family(client, alice)
    trial_id = _report(client, alice, fid)
    expected = _promote(client, alice, fid, trial_id).json()

    class Broken:
        def publish(self, event, on_settled=None):
            raise RuntimeError("no transport")

        def close(self):
            pass

    set_sink_for_testing(Broken())
    assert _promote(client, alice, fid, trial_id).json() == expected

    def unbuildable(**_kwargs):
        raise ValueError("a payload that does not build")

    monkeypatch.setattr(promotion, "BacktestPromotionPayload", unbuildable)
    assert _promote(client, alice, fid, trial_id).json() == expected


def test_a_figure_the_engine_could_not_compute_is_null_not_nan():
    """Postgres refuses NaN in jsonb: the event would be lost to the DLQ."""
    from api.app.audit.envelope import Event

    check = dict(key="k", kind="criterion", passed=False, threshold=0.05)
    payload = BacktestPromotionPayload(
        outcome="refused",
        family_id="f",
        checks=[{**check, "value": v} for v in (float("nan"), float("inf"), None)],
    )
    sent = json.loads(Event.create("backtest.promotion", payload).model_dump_json())
    assert [c["value"] for c in sent["payload"]["checks"]] == [None] * 3
