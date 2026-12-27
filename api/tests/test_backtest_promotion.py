"""Promotion of a validated strategy to quant-trading (issue #625, ADR-012).

Checked here: the package has the fields of `quant-trading.promotion.v1`
(quant-trading docs/contract.md §3.5) and passes the registration checks
quant-trading makes (the same fingerprint from `validate_strategy` with the
package's account, the build's sha clean, `report_sha256` recomputed from
the report it carries); a strategy that misses a criterion is refused with
that criterion named; the report counted every trial of the family and
reproduces; and the promotion records nothing in the ledger.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
from dataclasses import replace
from pathlib import Path

import pytest

from api.app.backtest import ledger, market, promotion
from api.tests.test_backtest import (  # noqa: F401 -- fixtures
    STRATEGY,
    VALIDATION,
    client,
    sink,
    store,
)
from api.tests.test_backtest_ledger import _bearer

qb = pytest.importorskip("quantbacktest", reason="run scripts/install_quantbacktest.sh")

pytestmark = pytest.mark.skipif(
    not hasattr(qb, "strategy_report"),
    reason="the installed quantbacktest predates strategy_report() (B14)",
)

REQUIRED = {"format", "fingerprint", "script", "account", "quantbacktest"}


def _family(client, headers, name="Allocation methods") -> str:
    r = client.post("/api/backtest/families", json={"name": name}, headers=headers)
    assert r.status_code == 201, r.text
    return r.json()["id"]


def _report(client, headers, fid) -> int:
    r = client.post(
        f"/api/backtest/report?family={fid}", json=STRATEGY, headers=headers
    )
    assert r.status_code == 200, r.text
    (trial_id,) = r.json()["family"]["trial_ids"]
    return trial_id


def _searched(client, headers) -> tuple[str, int]:
    """A family of a validation grid, then the report of one strategy."""
    fid = _family(client, headers)
    grid = client.post(
        f"/api/backtest/validation?family={fid}", json=VALIDATION, headers=headers
    )
    assert grid.status_code == 200, grid.text
    return fid, _report(client, headers, fid)


def _promote(client, headers, fid, trial_id):
    return client.post(
        f"/api/backtest/families/{fid}/trials/{trial_id}/promotion", headers=headers
    )


def _checks(body) -> dict:
    return {c["key"]: c for c in body["checks"]}


#: A promotion as this route answers it, on the synthetic market of these
#: tests, without the report's charts: what the page's test saves
#: (`promote.integration.test.tsx`).
#: Rewritten by `UPDATE_PROMOTION_FIXTURE=1 pytest` on this file, then by
#: `npx prettier --write` on the fixture, which the CI checks.
FIXTURE = (
    Path(__file__).resolve().parents[2]
    / "web/src/shared/test/backtest-promotion.fixture.json"
)


def _digests(text: str) -> tuple[str, str]:
    """The SHA-256 of a saved package and of the bytes of its `report`
    field, with nothing parsed: keys are sorted, so `report` ends where
    `report_sha256` begins."""
    start = text.index(',"report":') + len(',"report":')
    report = text[start : text.rindex(',"report_sha256":')]
    return (
        hashlib.sha256(text.encode("utf-8")).hexdigest(),
        hashlib.sha256(report.encode("utf-8")).hexdigest(),
    )


def _write_fixture(body: dict) -> None:
    package = body["package"]
    for section in package["report"]["sections"]:
        section["charts"] = type(section["charts"])()
    sha = hashlib.sha256(promotion.canonical_json(package["report"])).hexdigest()
    package["report_sha256"] = sha
    text = promotion.canonical_json(package)
    small = {
        **body,
        "package_json": text.decode(),
        "package_sha256": hashlib.sha256(text).hexdigest(),
    }
    FIXTURE.write_text(json.dumps(small, indent=1, ensure_ascii=False) + "\n")


def test_the_page_s_fixture_is_what_the_route_sends():
    """The page's test needs a package this server could have sent: the same
    fields, and its file in canonical form with both digests."""
    body = json.loads(FIXTURE.read_text())
    assert body.keys() == promotion.PromotionResponse.model_fields.keys()
    text = body["package_json"]
    assert _digests(text) == (body["package_sha256"], body["package"]["report_sha256"])
    assert promotion.canonical_json(json.loads(text)).decode() == text


def test_a_criterion_missed_is_named_and_nothing_is_built(store, client, sink):
    alice = _bearer("alice")
    fid, trial_id = _searched(client, alice)
    before = ledger.get_ledger().family(fid).trials

    r = _promote(client, alice, fid, trial_id)
    assert r.status_code == 200, r.text
    body = r.json()
    checks = _checks(body)
    # Random-walk prices: the grid's best in sample is no better than the
    # median out of sample (PBO 0.58), though the run's DSR is high.
    pbo = checks["probability_of_backtest_overfitting"]
    assert (
        not pbo["passed"]
        and pbo["value"] > promotion.CRITERIA.max_probability_of_backtest_overfitting
    )
    assert checks["deflated_sharpe_ratio"]["passed"]
    assert checks["minimum_track_record_length"]["passed"]
    for key in ("every_trial_counted", "reproduced", "engine_build", "script"):
        assert checks[key]["passed"], checks[key]
    assert body["promotable"] is False and body["package"] is None
    assert body["package_json"] is None and body["package_sha256"] is None
    assert "probability of backtest overfitting" in body["refusal"]
    assert "deflated sharpe" not in body["refusal"]
    # The report ran again on the ledger as it was: nothing recorded.
    assert ledger.get_ledger().family(fid).trials == before


def test_the_package_passes_quant_trading_s_registration_checks(
    store, client, sink, monkeypatch
):
    # The thresholds are one constant: relaxed here so that the random-walk
    # market passes, as the maintainer would relax them.
    monkeypatch.setattr(
        promotion,
        "CRITERIA",
        replace(promotion.CRITERIA, max_probability_of_backtest_overfitting=1.0),
    )
    alice = _bearer("alice")
    fid, trial_id = _searched(client, alice)
    r = _promote(client, alice, fid, trial_id)
    assert r.status_code == 200, r.text
    body = r.json()
    assert body["promotable"] is True and body["refusal"] is None
    package = body["package"]
    assert REQUIRED | {"report_sha256"} <= package.keys()
    assert package["format"] == "quant-trading.promotion.v1"
    assert re.fullmatch(r"[0-9a-f]{64}", package["fingerprint"])
    assert len(package["script"].encode()) <= 64 * 1024

    # What `qt strategy register` does with its own wheel (ADR-029 there).
    account = package["account"]
    checked = qb.validate_strategy(package["script"], **account)
    assert checked["ok"] and checked["fingerprint"] == package["fingerprint"]
    info = qb.build_info()
    assert package["quantbacktest"] == {
        "version": info["version"],
        "git_sha": info["git_sha"],
    }
    assert re.fullmatch(r"[0-9a-f]{40}", package["quantbacktest"]["git_sha"])

    # The digests are recomputed from what the package carries.
    report = package["report"]
    assert "compute_ms" not in report
    # The frozen report names the strategy the package promotes (issue #768).
    assert report["identity"]["script"]["text"] == package["script"]
    assert report["identity"]["script"]["fingerprint"] == package["fingerprint"]
    digest = hashlib.sha256(promotion.canonical_json(report)).hexdigest()
    assert package["report_sha256"] == digest
    assert (
        body["package_sha256"]
        == hashlib.sha256(promotion.canonical_json(package)).hexdigest()
    )
    # The file to save has both digests as it is, and holds the package.
    text = body["package_json"]
    assert _digests(text) == (body["package_sha256"], package["report_sha256"])
    assert json.loads(text) == package
    assert re.search(r"[:,\[]0\.0[,}\]]", text), "no number JavaScript would rewrite"
    if os.getenv("UPDATE_PROMOTION_FIXTURE"):
        _write_fixture(body)
    # The extra fields: the family, the window, the criteria met.
    family = package["trial_family"]
    assert family["id"] == fid and family["trial_id"] == trial_id
    assert family["columns"] == report["trials"] == 1 + len(VALIDATION["grid"])
    window = package["data_window"]
    assert window["start"] == STRATEGY["start"] and window["end"] == STRATEGY["end"]
    assert window["data_fingerprint"] == report["data_fingerprint"]
    assert window["years"] == pytest.approx(window["periods"] / 252.0)
    assert (
        package["criteria"]["thresholds"]["max_probability_of_backtest_overfitting"]
        == 1.0
    )
    assert all(c["passed"] for c in package["criteria"]["checks"])
    assert "alice" not in promotion.canonical_json(package).decode()
    assert body["filename"] == f"promotion-{package['fingerprint'][:12]}.json"

    # The same report promoted twice gives the same package.
    again = _promote(client, alice, fid, trial_id).json()
    assert again["package_sha256"] == body["package_sha256"]


def test_one_trial_gives_no_deflated_sharpe_and_is_refused(store, client, sink):
    alice = _bearer("alice")
    fid = _family(client, alice)
    trial_id = _report(client, alice, fid)
    body = _promote(client, alice, fid, trial_id).json()
    checks = _checks(body)
    for key in ("deflated_sharpe_ratio", "probability_of_backtest_overfitting"):
        assert not checks[key]["passed"] and checks[key]["value"] is None
        assert checks[key]["detail"].startswith("not computed: one trial")
    assert body["promotable"] is False


def test_a_report_that_did_not_count_later_trials_is_refused(store, client, sink):
    alice = _bearer("alice")
    fid, trial_id = _searched(client, alice)
    later = client.post(
        f"/api/backtest/strategy?family={fid}",
        json={**STRATEGY, "lookback": 60},
        headers=alice,
    )
    assert later.status_code == 200
    body = _promote(client, alice, fid, trial_id).json()
    counted = _checks(body)["every_trial_counted"]
    assert not counted["passed"] and counted["value"] == 1
    assert "every trial counted" in body["refusal"]


def test_a_report_on_revised_data_does_not_reproduce(store, client, sink):
    alice = _bearer("alice")
    fid, trial_id = _searched(client, alice)
    store.close[-50:, 0] *= 1.01  # a revision of the last quotes of AAA
    market._markets._store.clear()
    body = _promote(client, alice, fid, trial_id).json()
    assert not _checks(body)["reproduced"]["passed"]
    assert body["promotable"] is False


@pytest.mark.parametrize(
    "sha,clean",
    [
        ("ebba5aaa2f6d3483a787aff029442d82498c0d65", True),
        ("ebba5aaa2f6d3483a787aff029442d82498c0d65-dirty", False),
        ("unknown", False),
        ("EBBA5AAA2F6D3483A787AFF029442D82498C0D65", False),
        ("ebba5aa", False),
    ],
)
def test_only_a_clean_build_is_named(sha, clean):
    assert promotion.build_check({"version": "0.1.0", "git_sha": sha}).passed is clean
    assert not promotion.build_check({"version": "dev", "git_sha": sha}).passed


def test_a_script_quant_trading_would_refuse_is_refused():
    text = (
        'strategy "ew"\nuniverse all\nschedule rebalance monthly, execute '
        "next_close\nportfolio equal_weight(window=60d)\ncosts proportional(5bp)\n"
    )
    checked = qb.validate_strategy(text)
    assert checked["ok"], checked["errors"]
    assert promotion.script_check(text, checked["fingerprint"]).passed
    assert not promotion.script_check(text, "0" * 64).passed
    assert not promotion.script_check("strategy", checked["fingerprint"]).passed
    huge = text + "\n" + "# " + "x" * promotion.MAX_SCRIPT_BYTES
    assert not promotion.script_check(huge, checked["fingerprint"]).passed


def test_only_the_owner_promotes_and_only_a_report(store, client, sink):
    alice, bob = _bearer("alice"), _bearer("bob")
    fid = _family(client, alice)
    run = client.post(
        f"/api/backtest/strategy?family={fid}", json=STRATEGY, headers=alice
    )
    (strategy_trial,) = run.json()["family"]["trial_ids"]
    grid = client.post(
        f"/api/backtest/validation?family={fid}", json=VALIDATION, headers=alice
    )
    grid_trial = grid.json()["family"]["trial_ids"][0]

    assert _promote(client, {}, fid, strategy_trial).status_code == 401
    assert _promote(client, bob, fid, strategy_trial).status_code == 404
    assert _promote(client, alice, fid, 999).status_code == 404
    # A grid's column holds no request a report can be made of.
    refused = _promote(client, alice, fid, grid_trial)
    assert refused.status_code == 422
    assert "strategy report" in refused.json()["message"]


def test_a_report_on_an_earlier_trial_is_promoted_from_what_it_counted(
    store, client, sink
):
    """Issue #764: the page's report adds no row; it names the Run's trial
    and the last row it counted, and is promoted from both."""
    alice = _bearer("alice")
    fid = _family(client, alice)
    run = client.post(
        f"/api/backtest/strategy?family={fid}", json=STRATEGY, headers=alice
    )
    (trial_id,) = run.json()["family"]["trial_ids"]
    client.post(
        f"/api/backtest/validation?family={fid}", json=VALIDATION, headers=alice
    )
    shown = client.post(
        f"/api/backtest/report?family={fid}&record=false", json=STRATEGY, headers=alice
    ).json()
    assert shown["family"]["trial_ids"] == [trial_id]
    up_to = shown["family"]["up_to"]
    assert up_to == trial_id + len(VALIDATION["grid"])

    def promote(query: str) -> dict:
        r = client.post(
            f"/api/backtest/families/{fid}/trials/{trial_id}/promotion{query}",
            headers=alice,
        )
        return r.status_code, r.json()

    status, body = promote(f"?up_to={up_to}")
    assert status == 200
    checks = _checks(body)
    assert checks["every_trial_counted"]["passed"] and checks["reproduced"]["passed"]
    figures = next(x for x in shown["sections"] if x["name"] == "validation")["figures"]
    assert (
        checks["deflated_sharpe_ratio"]["value"]
        == figures["deflated_sharpe_ratio"]["value"]
    )
    # Without `up_to`, the report is the one of the trial's own row: the grid
    # came after it, so the promotion is refused, never undercounted.
    _, stale = promote("")
    counted = _checks(stale)["every_trial_counted"]
    assert not counted["passed"] and counted["value"] == len(VALIDATION["grid"])
    assert promote(f"?up_to={up_to + 1}")[0] == 422  # not a row of the family
