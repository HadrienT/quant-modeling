"""The validation's deflated Sharpe ratio in a research family (issue #737):
N and the variance of the trials' Sharpe ratios come from the family's trial
ledger, not from the audit-trail journal.

Bailey and López de Prado (2014, eq. 2; kbase
`bailey-lopezdeprado-2014-deflated-sharpe-ratio`) deflate the best Sharpe
ratio by SR_0 = sqrt(V[{SR_n}]) ((1 - γ) Z⁻¹[1 - 1/N] + γ Z⁻¹[1 - 1/(N e)]),
N the number of trials and V the variance of their Sharpe ratios on the same
sample. Checked here: the table is the grid's columns and the family's
earlier trials on the grid's dates, read from the ledger without the audit
reader; failed runs and repeated runs are counted apart; a run on another
window has no column but adds to N, not to V (issue #739); a closed family refuses the run; the replay reads the ledger as it
was; a strategy script run in the family is one more trial, under the
fingerprint its configuration has.
"""

from __future__ import annotations

import math
from statistics import NormalDist

import numpy as np
import pytest

from api.app.backtest import family, ledger, market, record
from api.app.replay import ReplayOutcome
from api.tests.test_backtest import (  # noqa: F401 -- fixtures
    STRATEGY,
    VALIDATION,
    Journal,
    client,
    sink,
    store,
)
from api.tests.test_backtest_ledger import _bearer
from api.tests.test_backtest_script import SCRIPT

qb = pytest.importorskip("quantbacktest", reason="run scripts/install_quantbacktest.sh")


@pytest.fixture
def no_journal():
    """An audit store that records being asked: in a family it must not be."""
    from api.app.audit import store as audit_store

    j = Journal([{"kind": "strategy", "request": {**STRATEGY, "lookback": 90}}])
    audit_store.set_store_for_testing(j)
    yield j
    audit_store.set_store_for_testing(None)


def _family(client, headers, name="Minimum variance windows") -> str:
    r = client.post("/api/backtest/families", json={"name": name}, headers=headers)
    assert r.status_code == 201, r.text
    return r.json()["id"]


def _column(family_id: str, trial_id: int, dates: list[str]) -> np.ndarray:
    """A trial's recorded returns on the given dates, read from the ledger."""
    lg = ledger.get_ledger()
    (t,) = [t for t in lg.trials(family_id) if t.id == trial_id]
    series = lg.series([t.series_digest])[t.series_digest]
    days = np.asarray(dates, dtype="datetime64[D]")
    rows = np.searchsorted(series.dates, days)
    assert np.array_equal(series.dates[rows], days)
    return series.returns[rows]


def test_the_family_s_earlier_trials_are_counted_from_the_ledger(
    store, client, sink, no_journal
):
    alice = _bearer("alice")
    fid = _family(client, alice)
    # Four earlier runs: one completed on the grid's window, one failed, two
    # on a later window that does not cover the grid's dates (the same
    # request twice: one trial).
    ok = client.post(
        f"/api/backtest/strategy?family={fid}", json=STRATEGY, headers=alice
    )
    assert ok.status_code == 200, ok.text
    (strategy_id,) = ok.json()["family"]["trial_ids"]
    bad = client.post(
        f"/api/backtest/strategy?family={fid}",
        json={**STRATEGY, "tickers": ["AAA", "ZZZ"]},
        headers=alice,
    )
    assert bad.status_code == 422
    for _ in range(2):
        later = client.post(
            f"/api/backtest/strategy?family={fid}",
            json={**STRATEGY, "start": "2018-01-02"},
            headers=alice,
        )
        assert later.status_code == 200, later.text

    r = client.post(
        f"/api/backtest/validation?family={fid}", json=VALIDATION, headers=alice
    )
    assert r.status_code == 200, r.text
    body = r.json()
    d = body["deflated_sharpe"]
    n_grid = len(VALIDATION["grid"])
    assert no_journal.asked == []  # the audit trail is not read in a family
    assert d["source"] == "family"
    assert d["journal_trials"] == 0
    assert d["grid_trials"] == n_grid
    assert d["family_trials"] == 1  # the completed run on the grid's window
    # Issue #739: N is the columns plus the trial on another window; V, and
    # so the deviation of the Sharpe ratios, is that of the columns alone.
    assert d["other_trials"] == 1
    assert d["variance_trials"] == n_grid + 1
    assert d["trials"] == n_grid + 1 + 1
    grid_ids = body["family"]["trial_ids"]
    assert d["ledger"] == {
        "family_id": fid,
        "recorded": 4 + n_grid,  # the failed run is a row of the family
        "failed": 1,
        "not_aligned": 2,
        "other_trials": 1,
        "duplicates": 0,
        "up_to": grid_ids[-1],
    }
    assert "trial ledger" in d["journal"] and "1 failed run" in d["journal"]
    assert f"N = {n_grid + 2} trial(s)" in d["journal"]
    assert "1 on another window" in d["journal"]
    assert f"estimated on the {n_grid + 1} column(s) alone" in d["journal"]
    assert "trials" in body["data"]["fingerprints"]
    assert "journal" not in body["data"]["fingerprints"]

    # The oracle: the grid's recorded columns and the strategy's series cut to
    # the grid's dates, handed to the engine as one table.
    table = np.column_stack(
        [_column(fid, i, body["dates"]) for i in grid_ids]
        + [_column(fid, strategy_id, body["dates"])]
    )
    expected = qb.deflated_sharpe(table, other_trials=1)
    assert expected["columns"] == n_grid + 1 and expected["other_trials"] == 1
    assert d["trials"] == expected["trials"]
    aligned = qb.deflated_sharpe(table)
    assert d["sharpe_deviation"] == aligned["sharpe_deviation"]  # V unchanged
    assert d["expected_maximum"] > aligned["expected_maximum"]  # N raised
    assert d["sharpe"] == expected["sharpe"]
    assert d["sharpe_deviation"] == expected["sharpe_deviation"]
    assert d["expected_maximum"] == expected["expected_maximum"]
    assert d["deflated_sharpe_ratio"] == expected["deflated_sharpe_ratio"]
    best = int(expected["best"])
    if best < n_grid:
        assert d["best"] == best
        assert d["best_description"] == body["descriptions"][best]
    else:
        assert d["best"] is None
        assert f"trial #{strategy_id}" in d["best_description"]

    # SR_0 is Bailey and López de Prado's eq. 2 on this N and this V. The
    # engine's normal quantile (bisection on the distribution function, to
    # the double) against Python's: 4.4e-16 relative measured here, so a
    # bound of 1e-14 leaves only rounding.
    z = NormalDist().inv_cdf
    gamma = 0.5772156649015329
    n = d["trials"]
    sr0 = d["sharpe_deviation"] * (
        (1 - gamma) * z(1 - 1 / n) + gamma * z(1 - 1 / (n * math.e))
    )
    assert d["expected_maximum"] == pytest.approx(sr0, rel=1e-14)


def test_a_grid_run_again_is_one_test_not_twice_as_many(store, client, sink):
    alice = _bearer("alice")
    fid = _family(client, alice)
    first = client.post(
        f"/api/backtest/validation?family={fid}", json=VALIDATION, headers=alice
    ).json()["deflated_sharpe"]
    again = client.post(
        f"/api/backtest/validation?family={fid}", json=VALIDATION, headers=alice
    )
    assert again.status_code == 200, again.text
    d = again.json()["deflated_sharpe"]
    # Every column of the second grid equals the first's to the bit: the
    # same N, the same V, the same figures; the rows are counted all the same.
    assert d["trials"] == first["trials"] == len(VALIDATION["grid"])
    assert d["ledger"]["duplicates"] == len(VALIDATION["grid"])
    assert d["ledger"]["recorded"] == 2 * len(VALIDATION["grid"])
    assert d["grid_trials"] == len(VALIDATION["grid"]) and d["family_trials"] == 0
    assert d["deflated_sharpe_ratio"] == first["deflated_sharpe_ratio"]
    assert d["best"] == first["best"]


def test_a_closed_family_takes_no_grid_and_its_validation_replays(store, client, sink):
    alice = _bearer("alice")
    fid = _family(client, alice)
    assert (
        client.post(
            f"/api/backtest/strategy?family={fid}", json=STRATEGY, headers=alice
        ).status_code
        == 200
    )
    grid = client.post(
        f"/api/backtest/validation?family={fid}", json=VALIDATION, headers=alice
    )
    assert grid.status_code == 200, grid.text
    *_, event = [e for e in sink.events if e.type == "backtest.run"]
    assert event.payload["kind"] == "validation"

    # A later trial must not reach the replay: it reads the ledger up to the
    # grid's last row.
    later = client.post(
        f"/api/backtest/strategy?family={fid}",
        json={**STRATEGY, "lookback": 60},
        headers=alice,
    )
    assert later.status_code == 200
    closed = client.post(
        f"/api/backtest/families/{fid}/close", json={"reason": "done"}, headers=alice
    )
    assert closed.status_code == 200
    recorded = ledger.get_ledger().family(fid).trials
    refused = client.post(
        f"/api/backtest/validation?family={fid}", json=VALIDATION, headers=alice
    )
    assert refused.status_code == 409
    assert ledger.get_ledger().family(fid).trials == recorded  # nothing recorded

    market._markets._store.clear()
    replayed = record.replay(event.model_dump(mode="json"))
    assert replayed.outcome == ReplayOutcome.REPRODUCED, replayed.differences
    assert replayed.recorded_headline["trials"] == len(VALIDATION["grid"]) + 1


def test_the_replay_of_a_validation_before_739_says_why_n_moved(store, client, sink):
    """Issue #767, decision 4. An event recorded before #739 carries the N of
    the columns alone, and the deflated Sharpe ratio on it."""
    alice = _bearer("alice")
    fid = _family(client, alice)
    later = client.post(
        f"/api/backtest/strategy?family={fid}",
        json={**STRATEGY, "start": "2018-01-02"},
        headers=alice,
    )
    assert later.status_code == 200, later.text
    grid = client.post(
        f"/api/backtest/validation?family={fid}", json=VALIDATION, headers=alice
    )
    assert grid.status_code == 200, grid.text
    *_, event = [e for e in sink.events if e.type == "backtest.run"]
    event = event.model_dump(mode="json")

    today = record.replay(event)
    assert today.outcome == ReplayOutcome.REPRODUCED and today.explanation is None

    n = len(VALIDATION["grid"])
    body = grid.json()
    table = np.column_stack(
        [_column(fid, i, body["dates"]) for i in body["family"]["trial_ids"]]
    )
    before = qb.deflated_sharpe(table)
    assert before["trials"] == n
    event["payload"]["headline"]["trials"] = float(n)
    event["payload"]["headline"]["deflated_sharpe_ratio"] = before[
        "deflated_sharpe_ratio"
    ]
    replayed = record.replay(event)
    assert replayed.outcome == ReplayOutcome.NOT_REPRODUCED
    assert f"went from {n} to {n + 1}" in replayed.explanation
    assert "1 trial(s) of the family on other windows" in replayed.explanation
    assert "#739" in replayed.explanation


def test_without_a_family_the_response_says_what_was_counted(store, client):
    r = client.post("/api/backtest/validation", json=VALIDATION)
    assert r.status_code == 200, r.text
    d = r.json()["deflated_sharpe"]
    assert d["source"] == "journal" and d["ledger"] is None
    assert d["grid_trials"] == len(VALIDATION["grid"]) and d["family_trials"] == 0
    assert "no research family" in d["journal"]


def test_a_script_run_is_a_trial_of_the_family(store, client, sink):
    alice = _bearer("alice")
    fid = _family(client, alice)
    by_fields = client.post(
        f"/api/backtest/strategy?family={fid}", json=STRATEGY, headers=alice
    )
    assert by_fields.status_code == 200
    by_script = client.post(
        f"/api/backtest/script?family={fid}", json=SCRIPT, headers=alice
    )
    assert by_script.status_code == 200, by_script.text
    assert len(by_script.json()["family"]["trial_ids"]) == 1

    # A valid script that fails on the data is a failed trial; a script the
    # engine does not parse names no strategy and is not recorded.
    failed = client.post(
        f"/api/backtest/script?family={fid}",
        json={**SCRIPT, "tickers": ["AAA", "ZZZ"]},
        headers=alice,
    )
    assert failed.status_code == 422
    invalid = client.post(
        f"/api/backtest/script?family={fid}",
        json={**SCRIPT, "script": SCRIPT["script"].replace("monthly", "fortnightly")},
        headers=alice,
    )
    assert invalid.status_code == 422
    rows = client.get(f"/api/backtest/families/{fid}/trials", headers=alice).json()
    assert [(t["kind"], t["status"]) for t in rows] == [
        ("strategy", "completed"),
        ("script", "completed"),
        ("script", "failed"),
    ]
    # The script is the configuration's: one strategy, one fingerprint, and
    # the same returns to the bit (B11 §7).
    assert len({t["strategy_fingerprint"] for t in rows}) == 1
    assert rows[0]["series_digest"] == rows[1]["series_digest"]
    events = [e.payload for e in sink.events if e.type == "backtest.run"]
    assert events[-1]["kind"] == "script" and events[-1]["family_id"] == fid

    # The validation counts it, once: equal to the strategy run's column.
    d = client.post(
        f"/api/backtest/validation?family={fid}", json=VALIDATION, headers=alice
    ).json()["deflated_sharpe"]
    assert d["family_trials"] == 1
    assert d["ledger"]["duplicates"] == 1 and d["ledger"]["failed"] == 1
    assert d["trials"] == len(VALIDATION["grid"]) + 1


def test_the_title_is_the_script_s(store):
    assert family.title('strategy "Minimum variance"\nuniverse all\n') == (
        "Minimum variance"
    )
    assert family.title("universe all\n") == "universe all"


def test_the_report_counts_a_trial_on_another_window_in_n(store, client, sink):
    """Issue #739 on the report: a run of the family on a window that does
    not cover the report's periods is handed to `strategy_report` as
    `other_trials`, so the validation section's N (`trials`, the expected
    maximum Sharpe ratio, the deflated Sharpe ratio) counts it while V stays
    that of the table's columns."""
    if not hasattr(qb, "strategy_report"):
        pytest.skip("the installed wheel has no strategy_report()")
    alice = _bearer("alice")
    fid = _family(client, alice, name="Report windows")
    later = client.post(
        f"/api/backtest/strategy?family={fid}",
        json={**STRATEGY, "start": "2018-01-02"},
        headers=alice,
    )
    assert later.status_code == 200, later.text
    grid = client.post(
        f"/api/backtest/validation?family={fid}", json=VALIDATION, headers=alice
    )
    assert grid.status_code == 200, grid.text
    r = client.post(f"/api/backtest/report?family={fid}", json=STRATEGY, headers=alice)
    assert r.status_code == 200, r.text
    body = r.json()
    trials = body["family"]
    assert trials["not_aligned"] == 1 and trials["other_trials"] == 1
    assert "counted in N" in trials["note"] and "not in V" in trials["note"]
    columns = trials["columns"]
    assert body["trials"] == columns
    validation = next(x for x in body["sections"] if x["name"] == "validation")
    figures = validation["figures"]
    assert figures["trials"]["value"] == columns + 1
    assert "1 trial on other windows" in figures["trials"]["convention"]
    # The Harvey-Liu haircut is on the same N (issue #767).
    for how in ("bonferroni", "holm", "bhy"):
        haircut = figures[f"haircut_sharpe_ratio_{how}"]
        assert f"{columns + 1} tests" in haircut["method"]
    assert "not in the dispersion" in figures["expected_maximum_sharpe"]["method"]
