"""An option backtest in a research family (issue #1045): it runs as a task and
leaves one row in the trial ledger when the task ends, so that it counts in
the number of trials N of the deflated Sharpe ratio (Bailey and López de
Prado 2014, eq. 2) as a strategy or a script does.

Checked here: the recorded returns compound to the run's result, a book that
loses everything included; what is a trial and what is not (a failure, a
cancellation, a script that does not parse); the family rules of the other
routes; N of a later grid; the audit event, its statement and its replay."""

from __future__ import annotations

import threading
import time
from datetime import date, timedelta
from types import SimpleNamespace

import numpy as np
import pytest
from fastapi.testclient import TestClient

from api.app import db, tasks
from api.app.backtest import family, identity, ledger, options, promotion, record
from api.app.main import app
from api.app.replay import ReplayOutcome
from api.tests import test_backtest as allocation
from api.tests.test_backtest import client, sink  # noqa: F401 -- fixtures
from api.tests.test_backtest_ledger import _bearer
from api.tests.test_backtest_options import (  # noqa: F401 -- store: a fixture
    REQUEST,
    SCRIPT,
    START,
    Store,
    _wait,
    store,
)

qb = pytest.importorskip("quantbacktest", reason="run scripts/install_quantbacktest.sh")

URL = "/api/backtest/options"


def _open(client, headers, name="Put-writes") -> str:
    r = client.post("/api/backtest/families", json={"name": name}, headers=headers)
    assert r.status_code == 201, r.text
    return r.json()["id"]


def _run(client, headers, family_id, **changes) -> dict:
    r = client.post(
        f"{URL}?family={family_id}", json={**REQUEST, **changes}, headers=headers
    )
    assert r.status_code == 202, r.text
    return _wait(client, r.json()["id"])


def _rows(client, headers, family_id) -> list[dict]:
    r = client.get(f"/api/backtest/families/{family_id}/trials", headers=headers)
    return r.json()


def _finished(task_id: str) -> None:
    """The page reads "done" before the audit event leaves: wait for both."""
    deadline = time.time() + 10
    while tasks.get(task_id).finished is None:
        assert time.time() < deadline
        time.sleep(0.01)


# ── The recorded returns ─────────────────────────────────────────────────────


def _returns(equity, initial=100.0):
    days = [START + timedelta(days=k) for k in range(len(equity))]
    return family.option_returns(
        SimpleNamespace(initial_equity=initial),
        SimpleNamespace(dates=days, equity=equity),
    )


def test_the_returns_compound_to_the_run_with_the_first_day_s_costs():
    dates, returns = _returns([99.0, 104.0, 91.0, 96.0])
    assert list(dates) == [
        np.datetime64(START + timedelta(days=k), "D") for k in (1, 2, 3)
    ]
    assert returns[0] == pytest.approx(0.04)
    assert np.prod(1.0 + returns) == pytest.approx(0.96, rel=1e-15)


@pytest.mark.parametrize("low", [0.0, -30.0])
def test_a_book_that_loses_everything_stays_there(low):
    """Its recovery is not a return: it was made on money that was not there."""
    _, returns = _returns([99.0, 80.0, low, 120.0, 130.0])
    assert returns.tolist() == [pytest.approx(-0.2), -1.0, 0.0, 0.0]


def test_a_book_ruined_on_the_first_close_loses_everything():
    _, returns = _returns([-5.0, 20.0, 30.0])
    assert returns.tolist() == [-1.0, 0.0]


# ── A trial of the family ────────────────────────────────────────────────────


def test_an_option_run_is_a_trial_and_replays_recording_nothing(
    store, client, sink  # noqa: F811
):
    alice = _bearer("alice")
    fid = _open(client, alice)
    r = client.post(f"{URL}?family={fid}", json=REQUEST, headers=alice)
    body = _wait(client, r.json()["id"])
    assert body["status"] == "done", body["error"]
    result = body["options"]
    (row,) = _rows(client, alice, fid)
    assert result["family"]["trial_ids"] == [row["id"]]
    assert (result["family"]["recorded"], result["family"]["added"]) == (1, True)
    assert (row["kind"], row["status"], row["script"]) == (
        "options",
        "completed",
        SCRIPT,
    )
    assert (row["window_start"], row["window_end"]) == (
        REQUEST["start"],
        REQUEST["end"],
    )
    # Named by the wheel's fingerprint of the script and the root it traded.
    assert row["strategy_fingerprint"] == qb.validate_strategy(SCRIPT)["fingerprint"]
    assert row["tickers"] == ["SPX"]

    lg = ledger.get_ledger()
    series = lg.series([row["series_digest"]])[row["series_digest"]]
    assert [str(d) for d in series.dates] == result["dates"][1:]
    assert np.prod(1 + series.returns) == pytest.approx(
        result["equity"][-1] / 1e6, rel=1e-12
    )

    _finished(r.json()["id"])
    (event,) = [e for e in sink.events if e.type == "backtest.run"]
    payload = event.model_dump(mode="json")["payload"]
    assert (payload["kind"], payload["family_id"], payload["trial_ids"]) == (
        "options",
        fid,
        [row["id"]],
    )
    (stated,) = [
        e.model_dump(mode="json")["payload"]
        for e in sink.events
        if e.type == "backtest.trial"
    ]
    assert (stated["kind"], stated["row_hash"]) == ("options", row["row_hash"])
    replayed = record.replay(event.model_dump(mode="json"))
    assert replayed.outcome == ReplayOutcome.REPRODUCED
    assert len(_rows(client, alice, fid)) == 1
    assert lg.verify() is None


def test_outside_a_family_nothing_is_recorded(store, client, sink):  # noqa: F811
    r = client.post(URL, json=REQUEST)
    body = _wait(client, r.json()["id"])
    assert body["status"] == "done" and body["options"]["family"] is None
    assert not [e for e in sink.events if e.type == "backtest.trial"]


def test_the_family_rules_are_checked_before_anything_is_queued(
    store, client, monkeypatch  # noqa: F811
):
    alice, bob = _bearer("alice"), _bearer("bob")
    fid = _open(client, alice)
    client.post(
        f"/api/backtest/families/{fid}/close", json={"reason": ""}, headers=alice
    )
    monkeypatch.setattr(tasks, "submit", lambda *a, **k: pytest.fail("queued"))
    url = f"{URL}?family={fid}"
    assert client.post(url, json=REQUEST).status_code == 401
    assert client.post(url, json=REQUEST, headers=bob).status_code == 404
    assert client.post(url, json=REQUEST, headers=alice).status_code == 409


def test_a_failed_run_is_a_trial_and_an_unparsed_script_is_not(
    store, client, monkeypatch  # noqa: F811
):
    alice = _bearer("alice")
    fid = _open(client, alice)
    assert _run(client, alice, fid, script="strategy")["status"] == "failed"
    assert _rows(client, alice, fid) == []
    monkeypatch.setattr(db, "option_history_terms", lambda *a: [])
    body = _run(client, alice, fid)
    assert body["status"] == "failed"
    (row,) = _rows(client, alice, fid)
    assert (row["status"], row["error"]) == ("failed", body["error"])
    assert row["series_digest"] is None


def test_a_run_cancelled_half_way_is_a_trial_and_a_queued_one_is_not(
    store, client, monkeypatch  # noqa: F811
):
    alice = _bearer("alice")
    fid = _open(client, alice)
    reading, go_on = threading.Event(), threading.Event()

    def terms(*args):
        reading.set()
        assert go_on.wait(30)
        return store.terms(*args)

    monkeypatch.setattr(db, "option_history_terms", terms)
    url = f"{URL}?family={fid}"
    running = client.post(url, json=REQUEST, headers=alice).json()["id"]
    assert reading.wait(30)
    queued = client.post(url, json=REQUEST, headers=alice).json()["id"]
    for task_id in (queued, running):
        client.delete(f"/api/backtest/tasks/{task_id}")
    go_on.set()
    assert _wait(client, running)["status"] == "cancelled"
    assert _wait(client, queued)["status"] == "cancelled"
    (row,) = _rows(client, alice, fid)
    assert row["status"] == "failed" and "Cancelled" in row["error"]


@pytest.mark.parametrize("when", ["waiting", "running"])
def test_a_family_closed_meanwhile_refuses_the_run(monkeypatch, when):
    lg = ledger.get_ledger()
    owned = lg.open_family("alice-key", "Closed meanwhile", "")
    ran = []

    def close(*_a):
        lg.close_family(owned.id, "alice-key", "")

    def run(req, task):
        ran.append(req)
        close()
        return SimpleNamespace(
            dates=[START, START + timedelta(days=1)], equity=[1e6, 1e6]
        )

    monkeypatch.setattr(options, "run_option_strategy", run)
    if when == "waiting":
        close()
    with pytest.raises(options.UserError, match="takes no new trial"):
        family.run_options(options.OptionStrategyRequest(**REQUEST), owned)
    assert len(ran) == (when == "running")
    assert lg.trials(owned.id) == []


def test_a_failure_in_a_family_closed_meanwhile_keeps_its_own_error(monkeypatch):
    lg = ledger.get_ledger()
    owned = lg.open_family("alice-key", "Closed meanwhile", "")

    def run(req, task):
        lg.close_family(owned.id, "alice-key", "")
        raise options.UserError("no whole contract")

    monkeypatch.setattr(options, "run_option_strategy", run)
    with pytest.raises(options.UserError, match="no whole contract"):
        family.run_options(options.OptionStrategyRequest(**REQUEST), owned)


def test_the_task_follows_a_run_outside_any_family(monkeypatch):
    """Its progress and its cancellation go through it."""
    given = []
    monkeypatch.setattr(options, "run_option_strategy", lambda r, t: given.append(t))
    task = tasks.Task(id="t", kind="options")
    family.run_options(options.OptionStrategyRequest(**REQUEST), None, task)
    assert given == [task]


def test_the_two_roots_are_two_experiments_under_one_script():
    spx, spxw = ({"root": r, "script": SCRIPT} for r in ("SPX", "SPXW"))
    assert identity.universe_tickers(spxw) == ["SPXW"]
    assert identity.trial_fingerprint("f", spx) != identity.trial_fingerprint("f", spxw)


def test_an_option_trial_is_not_promotable(store, client):  # noqa: F811
    alice = _bearer("alice")
    fid = _open(client, alice)
    assert _run(client, alice, fid)["status"] == "done"
    (row,) = _rows(client, alice, fid)
    with pytest.raises(promotion.NotPromotable, match="options run"):
        promotion.promote(fid, row["id"], family.owner_key("alice"), None)


# ── What it weighs in the corrected Sharpe ratio ─────────────────────────────


def _patch_options(patch, fake) -> None:
    patch.setattr(db, "index_closes", fake.closes)
    patch.setattr(
        db,
        "option_history_coverage",
        lambda: [("thetadata", "^SPX", date(2023, 6, 1), date(2026, 12, 30))],
    )
    patch.setattr(db, "option_history_terms", fake.terms)
    patch.setattr(db, "option_history_quotes", fake.quotes)
    patch.setattr(db, "final_settlements", fake.settlements)
    patch.setattr(
        db,
        "fred_first_vintage",
        lambda s, a, b: [(a + timedelta(days=k), 3.0) for k in range((b - a).days + 1)],
    )


def test_option_trials_raise_n_of_a_later_grid(client, sink, monkeypatch):  # noqa: F811
    """Two variants tried on another window than the grid's: each is one more
    trial in N, none in V (issue #739), so the deflated Sharpe ratio falls."""
    alice = _bearer("alice")
    plain, searched = _open(client, alice, "Plain"), _open(client, alice, "Searched")
    fake = Store()
    with monkeypatch.context() as patch:
        _patch_options(patch, fake)
        for fill in ("50%", "100%"):
            script = SCRIPT.replace("half_spread=50%", f"half_spread={fill}")
            body = _run(client, alice, searched, script=script)
            assert body["status"] == "done", body["error"]
        # The same run again is the same trial.
        assert _run(client, alice, searched, script=script)["status"] == "done"

    market = allocation.Store()
    for name, read in dict(
        raw_daily_bars=market.bars,
        dividends=market.dividends,
        splits=lambda tickers, start, end: [],
        sp500_delistings=market.delistings,
        fred_first_vintage=market.fred,
        french_first_vintage=market.french,
        french_vintages=market.french_vintages,
    ).items():
        monkeypatch.setattr(db, name, read)
    allocation.market._markets._store.clear()

    def grid(fid):
        r = client.post(
            f"/api/backtest/validation?family={fid}",
            json=allocation.VALIDATION,
            headers=alice,
        )
        assert r.status_code == 200, r.text
        return r.json()["deflated_sharpe"]

    before, after = grid(plain), grid(searched)
    allocation.market._markets._store.clear()
    assert (before["other_trials"], after["other_trials"]) == (0, 2)
    assert after["trials"] == before["trials"] + 2
    assert after["variance_trials"] == before["variance_trials"]
    assert after["expected_maximum"] > before["expected_maximum"]
    assert after["deflated_sharpe_ratio"] < before["deflated_sharpe_ratio"]


def test_option_trials_on_one_window_are_columns_of_one_table(
    store, client  # noqa: F811
):
    alice = _bearer("alice")
    fid = _open(client, alice)
    for fill in ("50%", "100%"):
        script = SCRIPT.replace("half_spread=50%", f"half_spread={fill}")
        body = _run(client, alice, fid, script=script)
    lg = ledger.get_ledger()
    last = body["options"]["family"]["trial_ids"][0]
    dates = np.array(body["options"]["dates"][1:], dtype="datetime64[D]")
    t = family.table(lg, fid, last, last, dates)
    assert (t.returns.shape[1], t.chosen, t.not_aligned) == (2, 1, 0)
    assert t.tickers == (("SPX",), ("SPX",))
