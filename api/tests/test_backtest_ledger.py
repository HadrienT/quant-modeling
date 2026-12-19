"""The trial ledger (issue #623, quant-backtest ADR-014): every run of a
research family counted, append-only, and the report fed the family's table.

Checked here: the storage itself refuses an update, a delete and an
overwrite, and the hash chain finds an edit made around it; the count
includes failed runs, a closed family takes no trial, and the count never
decreases; the table is the recorded series on the run's periods; the
strategy fingerprint names the run (its script runs bit for bit as the
configuration); and the report, its event and its replay carry the family.
"""

from __future__ import annotations

import sqlite3

import numpy as np
import pytest

from api.app import auth
from api.app.backtest import family, ledger, market, record
from api.app.backtest import schemas as s
from api.app.replay import ReplayOutcome
from api.tests.test_backtest import (  # noqa: F401 -- fixtures
    STRATEGY,
    VALIDATION,
    client,
    sink,
    store,
)

qb = pytest.importorskip("quantbacktest", reason="run scripts/install_quantbacktest.sh")

needs_b14 = pytest.mark.skipif(
    not hasattr(qb, "strategy_report"),
    reason="the installed quantbacktest predates strategy_report() (B14)",
)


def _bearer(username: str) -> dict:
    """A token is honoured only for an account that exists: create it."""
    users = auth._load_users()
    users[username] = auth.UserRecord(username=username, hashed_password="")
    auth._save_users(users)
    return {"Authorization": f"Bearer {auth._create_token(username)}"}


def _days(first: str, n: int) -> np.ndarray:
    days = np.arange(first, "2030-01-01", dtype="datetime64[D]")
    return days[np.is_busday(days)][:n]


def _trial(kind="strategy", dates=None, returns=None, error=None, tag="a"):
    return ledger.NewTrial(
        kind=kind,
        strategy_fingerprint=tag * 64,
        script=f"script {tag}",
        request_hash="h" * 64,
        request={"tag": tag},
        window_start=s.date(2020, 1, 1),
        window_end=s.date(2020, 12, 31),
        dates=dates,
        returns=returns,
        error=error,
    )


@pytest.fixture
def book():
    """The test's ledger (conftest isolates one per test) with a family of
    two trials, one failed."""
    lg = ledger.get_ledger()
    f = lg.open_family("alice", "Momentum", "Does 12-1 momentum pay?")
    rng = np.random.default_rng(1)
    dates = _days("2020-01-02", 50)
    lg.record(
        f.id,
        "alice",
        [_trial(dates=dates, returns=rng.normal(0, 0.01, 50)), _trial(error="boom")],
    )
    return lg, f


# ── Append-only in the storage ───────────────────────────────────────────────


@pytest.mark.parametrize(
    "sql",
    [
        "UPDATE trials SET status = 'completed' WHERE status = 'failed'",
        "UPDATE trials SET error = NULL",
        "DELETE FROM trials",
        "DELETE FROM trials WHERE status = 'failed'",
        "UPDATE families SET name = 'renamed'",
        "DELETE FROM families",
        "UPDATE series SET returns = x'00'",
        "DELETE FROM series",
        "INSERT OR REPLACE INTO families (id, owner, name, question, created_at) "
        "SELECT id, owner, 'renamed', question, created_at FROM families",
        "INSERT OR REPLACE INTO trials SELECT * FROM trials",
    ],
)
def test_the_storage_refuses_every_edit(book, sql):
    """Not only this module: a plain connection to the file, as an operator
    with a SQLite shell would open it, cannot shrink or rewrite the ledger."""
    lg, f = book
    with sqlite3.connect(lg.path) as conn:
        with pytest.raises(sqlite3.DatabaseError, match="append-only"):
            conn.execute(sql)
    assert lg.family(f.id).trials == 2
    assert lg.verify() is None


def test_a_closed_family_is_refused_by_the_storage_too(book):
    lg, f = book
    lg.close_family(f.id, "alice", "done")
    row = lg.trials(f.id)[0]
    with sqlite3.connect(lg.path) as conn:
        with pytest.raises(sqlite3.DatabaseError, match="closed"):
            conn.execute(
                "INSERT INTO trials (family_id, kind, status, strategy_fingerprint, "
                "script, request_hash, request, window_start, window_end, "
                "series_digest, error, owner, created_at, previous_hash, row_hash) "
                "VALUES (?, 'strategy', 'failed', 'x', 'x', 'x', '{}', 'x', 'x', NULL, "
                "'x', 'alice', 'x', ?, 'new')",
                (f.id, row.row_hash),
            )
        # Nor reopened: the closure is a row, and rows are not deleted.
        with pytest.raises(sqlite3.DatabaseError, match="append-only"):
            conn.execute("DELETE FROM family_closures")


def test_the_hash_chain_finds_an_edit_made_around_the_triggers(book):
    lg, f = book
    first, second = lg.trials(f.id)
    assert first.previous_hash == ledger.GENESIS
    assert second.previous_hash == first.row_hash
    with sqlite3.connect(lg.path) as conn:
        conn.execute("DROP TRIGGER trials_no_update")
        conn.execute(
            "UPDATE trials SET error = 'nothing failed' WHERE id = ?", (second.id,)
        )
    assert lg.verify() == second.id


def test_a_rewritten_series_is_found(book):
    lg, f = book
    with sqlite3.connect(lg.path) as conn:
        conn.execute("DROP TRIGGER series_no_update")
        conn.execute("UPDATE series SET returns = zeroblob(length(returns))")
    assert lg.verify() == lg.trials(f.id)[0].id


def test_the_schema_is_migrated_once(book, tmp_path):
    lg, f = book
    again = ledger.TrialLedger(lg.path)  # a second process opening the file
    assert again.family(f.id).trials == 2
    with sqlite3.connect(lg.path) as conn:
        assert conn.execute("PRAGMA user_version").fetchone()[0] == len(
            ledger._MIGRATIONS
        )


def test_a_series_is_stored_once_and_read_back_to_the_bit(book):
    lg, f = book
    t, _ = lg.trials(f.id)
    stored = lg.series([t.series_digest])[t.series_digest]
    again = lg.record(
        f.id, "alice", [_trial(dates=stored.dates, returns=stored.returns)]
    )
    assert lg.trials(f.id)[-1].series_digest == t.series_digest
    assert again == [t.id + 2]
    assert ledger.series_digest(stored.dates, stored.returns) == t.series_digest


# ── Counting ─────────────────────────────────────────────────────────────────


def test_failed_runs_count_and_a_closed_family_takes_no_trial(store, client, sink):
    alice = _bearer("alice")
    r = client.post(
        "/api/backtest/families",
        json={"name": "Min variance caps", "question": "Does the cap matter?"},
        headers=alice,
    )
    assert r.status_code == 201, r.text
    fid = r.json()["id"]
    counts = [r.json()["trials"]]

    def count() -> int:
        body = client.get(f"/api/backtest/families/{fid}", headers=alice).json()
        counts.append(body["trials"])
        return body["trials"]

    ok = client.post(
        f"/api/backtest/strategy?family={fid}", json=STRATEGY, headers=alice
    )
    assert ok.status_code == 200, ok.text
    assert ok.json()["family"]["recorded"] == 1
    assert count() == 1

    # A ticker the store does not have: the run fails, and still counts.
    bad = {**STRATEGY, "tickers": ["AAA", "ZZZ"]}
    failed = client.post(
        f"/api/backtest/strategy?family={fid}", json=bad, headers=alice
    )
    assert failed.status_code == 422
    assert count() == 2
    rows = client.get(f"/api/backtest/families/{fid}/trials", headers=alice).json()
    assert [t["status"] for t in rows] == ["completed", "failed"]
    assert rows[1]["error"] and rows[1]["series_digest"] is None
    # Both name the same strategy: the cap, the method, the calendar agree.
    assert rows[0]["strategy_fingerprint"] == rows[1]["strategy_fingerprint"]

    # A grid of four configurations: four trials.
    grid = client.post(
        f"/api/backtest/validation?family={fid}", json=VALIDATION, headers=alice
    )
    assert grid.status_code == 200, grid.text
    assert len(grid.json()["family"]["trial_ids"]) == len(VALIDATION["grid"])
    assert count() == 6

    closed = client.post(
        f"/api/backtest/families/{fid}/close",
        json={"reason": "answered"},
        headers=alice,
    )
    assert closed.status_code == 200 and closed.json()["closed"]
    assert closed.json()["trials"] == 6  # closed, never shrunk
    refused = client.post(
        f"/api/backtest/strategy?family={fid}", json=STRATEGY, headers=alice
    )
    assert refused.status_code == 409
    assert "closed" in refused.json()["message"]
    again = client.post(f"/api/backtest/families/{fid}/close", json={}, headers=alice)
    assert again.status_code == 409
    assert count() == 6
    assert counts == sorted(counts)  # never decreases

    # Every completed run has its event, with the family and its rows.
    events = [e.payload for e in sink.events if e.type == "backtest.run"]
    assert [e["family_id"] for e in events] == [fid, fid]
    assert events[0]["trial_ids"] == [rows[0]["id"]]
    assert events[1]["trial_ids"] == grid.json()["family"]["trial_ids"]
    assert ledger.get_ledger().verify() is None


def test_a_family_is_its_owner_s(store, client, sink):
    alice, bob = _bearer("alice"), _bearer("bob")
    fid = client.post(
        "/api/backtest/families", json={"name": "Mine"}, headers=alice
    ).json()["id"]
    assert client.get(f"/api/backtest/families/{fid}", headers=bob).status_code == 404
    assert [
        f["id"] for f in client.get("/api/backtest/families", headers=bob).json()
    ] == []
    r = client.post(f"/api/backtest/strategy?family={fid}", json=STRATEGY, headers=bob)
    assert r.status_code == 404
    r = client.post(f"/api/backtest/strategy?family={fid}", json=STRATEGY)
    assert r.status_code == 401
    assert client.post("/api/backtest/families", json={"name": "x"}).status_code == 401
    # Refused before running: nothing recorded, nothing emitted.
    assert ledger.get_ledger().family(fid).trials == 0
    assert [e for e in sink.events if e.type == "backtest.run"] == []
    # Without a family, a run needs no account and records nothing.
    plain = client.post("/api/backtest/strategy", json=STRATEGY)
    assert plain.status_code == 200 and plain.json()["family"] is None


def test_the_ledger_never_names_the_account_and_forgets_it_with_it(store, client, sink):
    """GDPR art. 15 and 17 against ADR-014: the export carries the families
    and their rows; the erasure removes the key that ties them to the
    account, and removes no row."""
    alice = _bearer("alice")
    fid = client.post(
        "/api/backtest/families", json={"name": "Mine"}, headers=alice
    ).json()["id"]
    bad = {**STRATEGY, "tickers": ["AAA", "ZZZ"]}
    client.post(f"/api/backtest/strategy?family={fid}", json=bad, headers=alice)
    with sqlite3.connect(ledger.get_ledger().path) as conn:
        dump = "\n".join(conn.iterdump())
    assert "alice" not in dump
    exported = client.get("/api/auth/me/export", headers=alice).json()
    (f,) = exported["research_families"]
    assert f["family"]["id"] == fid and len(f["trials"]) == 1

    assert client.delete("/api/auth/me", headers=alice).status_code == 204
    again = _bearer("alice")  # a new account under the same name
    assert client.get("/api/backtest/families", headers=again).json() == []
    assert client.get(f"/api/backtest/families/{fid}", headers=again).status_code == 404
    assert ledger.get_ledger().family(fid).trials == 1  # nothing removed


def test_the_default_family_is_opened_once_and_replaced_once_closed(
    store, client, sink
):
    """Issue #736: the page asks for the account's default family on
    sign-in, so that every signed-in run is counted. The same family on
    every call; a new one after the user closes it; never one opened by a
    listing; one per account."""
    alice, bob = _bearer("alice"), _bearer("bob")
    assert client.post("/api/backtest/families/default").status_code == 401
    # Listing opens nothing, and creates no owner key either.
    assert client.get("/api/backtest/families", headers=alice).json() == []
    assert family.owner_key("alice", create=False) is None

    first = client.post("/api/backtest/families/default", headers=alice)
    assert first.status_code == 200, first.text
    fid = first.json()["id"]
    assert first.json()["default"] and first.json()["name"] == family.DEFAULT_NAME
    again = client.post("/api/backtest/families/default", headers=alice).json()
    assert again["id"] == fid
    other = client.post(
        "/api/backtest/families", json={"name": "Momentum"}, headers=alice
    ).json()
    assert not other["default"]
    listed = client.get("/api/backtest/families", headers=alice).json()
    assert [(f["id"], f["default"]) for f in listed] == [
        (fid, True),
        (other["id"], False),
    ]
    assert client.get(f"/api/backtest/families/{fid}", headers=alice).json()["default"]
    bobs = client.post("/api/backtest/families/default", headers=bob).json()["id"]
    assert bobs != fid

    # A run in it is counted.
    ok = client.post(
        f"/api/backtest/strategy?family={fid}", json=STRATEGY, headers=alice
    )
    assert ok.status_code == 200 and ok.json()["family"]["recorded"] == 1

    closed = client.post(
        f"/api/backtest/families/{fid}/close", json={"reason": "done"}, headers=alice
    ).json()
    assert closed["closed"] and closed["default"]
    replaced = client.post("/api/backtest/families/default", headers=alice).json()
    assert replaced["id"] not in (fid, other["id"]) and not replaced["closed"]
    assert replaced["default"] and replaced["trials"] == 0
    flags = {
        f["id"]: f["default"]
        for f in client.get("/api/backtest/families", headers=alice).json()
    }
    assert flags == {fid: False, other["id"]: False, replaced["id"]: True}
    assert ledger.get_ledger().family(fid).trials == 1  # closed, never shrunk

    # The export marks it; deleting the account forgets the pointer too.
    exported = client.get("/api/auth/me/export", headers=alice).json()
    assert [f["family"]["default"] for f in exported["research_families"]] == [
        False,
        False,
        True,
    ]
    assert client.delete("/api/auth/me", headers=alice).status_code == 204
    assert family.default_family_id("alice") is None
    fresh = client.post("/api/backtest/families/default", headers=_bearer("alice"))
    assert fresh.json()["id"] != replaced["id"] and fresh.json()["trials"] == 0


def test_concurrent_calls_open_one_default_family(store):
    from concurrent.futures import ThreadPoolExecutor

    _bearer("alice")
    book = ledger.get_ledger()
    with ThreadPoolExecutor(8) as pool:
        ids = set(pool.map(lambda _: family.default_family("alice", book).id, range(8)))
    assert len(ids) == 1
    assert len(book.families(family.owner_key("alice"))) == 1


# ── The table of trials ──────────────────────────────────────────────────────


def test_the_table_is_each_trial_on_the_run_s_periods():
    lg = ledger.get_ledger()
    f = lg.open_family("alice", "Windows", "")
    rng = np.random.default_rng(2)
    long_dates = _days("2020-01-02", 300)
    run_dates = long_dates[100:250]
    longer = rng.normal(0, 0.01, 300)  # covers the run: cut to its periods
    shorter = rng.normal(0, 0.01, 100)  # ends before the run: left out
    own = rng.normal(0, 0.01, 150)
    ids = lg.record(
        f.id,
        "alice",
        [
            _trial(dates=long_dates, returns=longer, tag="b"),
            _trial(dates=long_dates[:100], returns=shorter, tag="c"),
            _trial(error="no data", tag="d"),
            _trial(dates=run_dates, returns=own, tag="e"),
            # The same series again (the same request run twice): one test.
            _trial(dates=run_dates, returns=own.copy(), tag="e"),
        ],
    )
    t = family.table(lg, f.id, ids[-1], ids[-1], run_dates)
    assert t.returns.shape == (150, 2)
    assert np.array_equal(t.returns[:, 0], longer[100:250])
    assert np.array_equal(t.returns[:, t.chosen], own)
    assert (t.chosen, t.not_aligned, t.duplicates, t.failed, t.recorded) == (
        1,
        1,
        1,
        1,
        5,
    )
    # The run on another window: not a column, one trial for N (issue #739).
    assert t.other_trials == 1
    # The ledger as it was: up to the fourth row, the fifth is not read.
    earlier = family.table(lg, f.id, ids[3], ids[3], run_dates)
    assert earlier.recorded == 4 and earlier.duplicates == 0
    words = family.note(t, lg.family(f.id))
    assert "5 run(s) recorded" in words and "2 distinct trial(s)" in words
    assert "1 failed run(s)" in words and "equal to the bit" in words
    assert "1 distinct trial(s), counted in N" in words and "not in V" in words
    # What N is, what it leaves out, and what stays on the columns (#767).
    assert "N = 3 trial(s)" in words
    assert "1 failed run(s), not counted in N" in words
    assert "effective number of trials (ONC" in words
    assert "estimated on the 2 column(s) only" in words


def test_the_same_strategy_to_a_later_end_date_is_one_more_trial():
    """Issue #767, decision 3. From one start date, a run to a later end
    equals the shorter run to the bit on the shorter's periods: one column,
    but two windows were tried, whichever of the two the report is on."""
    lg = ledger.get_ledger()
    f = lg.open_family("alice", "End dates", "")
    dates = _days("2020-01-02", 300)
    returns = np.random.default_rng(3).normal(0, 0.01, 300)
    short, long = slice(0, 200), slice(0, 300)
    ids = lg.record(
        f.id,
        "alice",
        [
            _trial(dates=dates[long], returns=returns[long]),
            _trial(dates=dates[short], returns=returns[short]),
            # The shorter window again: the same trial, not a third.
            _trial(dates=dates[short], returns=returns[short].copy()),
        ],
    )
    on_short = family.table(lg, f.id, ids[-1], ids[-1], dates[short])
    on_long = family.table(lg, f.id, ids[-1], ids[0], dates[long])
    for t in (on_short, on_long):
        assert t.returns.shape[1] == 1 and t.other_trials == 1
        assert t.recorded == t.returns.shape[1] + t.not_aligned + t.duplicates
    assert (on_short.duplicates, on_short.not_aligned) == (2, 0)
    assert (on_long.duplicates, on_long.not_aligned) == (0, 2)


# ── The strategy's identity ──────────────────────────────────────────────────


def _market():
    rng = np.random.default_rng(0)
    dates = _days("2020-01-02", 520)
    close = 100.0 * np.cumprod(1.0 + rng.normal(0.002, 0.01, (520, 5)), axis=0)
    return dates, close, np.full(520, 1e-4)


@pytest.mark.parametrize(
    "config",
    [
        dict(
            method="minimum_variance", lookback=60, rebalance="monthly", max_weight=0.5
        ),
        dict(method="maximum_sharpe", lookback=80, rebalance=21, max_weight=0.33),
        dict(method="risk_parity", lookback=60, rebalance="monthly"),
        dict(method="equal_weight", lookback=60, rebalance=10),
    ],
)
@pytest.mark.parametrize("universe", ["chosen", "sp500"])
def test_the_fingerprinted_script_is_the_configuration_bit_for_bit(config, universe):
    """B11 §7: a script whose portfolio is a built-in method runs as
    run_allocation. The fingerprint the ledger keeps therefore names the
    run the route made, not a neighbour of it."""
    dates, close, cash = _market()
    tickers = [] if universe == "sp500" else ["A", "B", "C", "D", "E"]
    window = s._Window(
        tickers=tickers,
        universe=universe,
        start="2020-06-01",
        end="2021-12-31",
        initial_capital=1e6,
        proportional_cost_bps=2.5,
        timing="next_open",
    )
    c = s.Configuration(**config)
    member = np.ones(close.shape, dtype=bool)
    member[:200, 4] = False  # joins the index later
    scripted = qb.run_strategy(
        family.script(c, window),
        dates,
        close,
        open=close * 1.001,
        initial_capital=1e6,
        cash_rate=cash,
        start_index=100,
        universes={family.SP500_UNIVERSE: member},
    )
    built_in = qb.run_allocation(
        dates,
        close,
        open=close * 1.001,
        method=c.method,
        lookback=c.lookback,
        rebalance=c.rebalance,
        initial_capital=1e6,
        proportional_cost=2.5e-4,
        max_weight=c.max_weight,
        timing="next_open",
        cash_rate=cash,
        start_index=100,
        **({"universe": member} if universe == "sp500" else {}),
    )
    assert np.array_equal(scripted["strategy"]["value"], built_in["strategy"]["value"])
    assert scripted["fingerprint"] == family.fingerprint(family.script(c, window))


def test_the_fingerprint_moves_with_the_strategy_not_with_the_window():
    window = s._Window(
        tickers=["A", "B"],
        start="2020-06-01",
        end="2021-12-31",
        initial_capital=1e6,
        proportional_cost_bps=5,
    )
    c = s.Configuration(
        method="minimum_variance", lookback=60, rebalance="monthly", max_weight=0.5
    )
    base = family.fingerprint(family.script(c, window))
    later = window.model_copy(update={"start": s.date(2021, 1, 4)})
    assert family.fingerprint(family.script(c, later)) == base
    capped = c.model_copy(update={"max_weight": 0.4})
    assert family.fingerprint(family.script(capped, window)) != base
    dearer = window.model_copy(update={"proportional_cost_bps": 10})
    assert family.fingerprint(family.script(c, dearer)) != base


def test_two_ticker_lists_are_one_strategy_and_two_experiments(store, client, sink):
    """Issue #765: the script on `universe all` does not name its tickers, so
    the strategy fingerprint cannot tell two baskets apart; the trial
    fingerprint does. The strategy fingerprint stays the wheel's: it is what
    quant-trading recomputes on registration."""
    alice = _bearer("alice")
    fid = client.post(
        "/api/backtest/families", json={"name": "Baskets"}, headers=alice
    ).json()["id"]
    first = STRATEGY["tickers"]
    baskets = [first, first[:2], list(reversed(first)), first]
    for k, tickers in enumerate(baskets):
        # The last differs by its window only: the same experiment's name.
        start = "2018-01-02" if k == 3 else STRATEGY["start"]
        r = client.post(
            f"/api/backtest/strategy?family={fid}",
            json={**STRATEGY, "tickers": tickers, "start": start},
            headers=alice,
        )
        assert r.status_code == 200, r.text
    rows = client.get(f"/api/backtest/families/{fid}/trials", headers=alice).json()
    assert len({t["strategy_fingerprint"] for t in rows}) == 1
    assert (
        rows[0]["strategy_fingerprint"]
        == qb.validate_strategy(rows[0]["script"])["fingerprint"]
    )
    names = [t["trial_fingerprint"] for t in rows]
    assert names[0] == names[2] == names[3] != names[1]
    assert all(len(n) == 64 for n in names)
    assert [t["tickers"] for t in rows] == [sorted(b) for b in baskets]
    assert ledger.get_ledger().verify() is None


def test_the_trial_fingerprint_of_a_named_universe_is_the_strategy_s():
    for request in ({"universe": "sp500", "tickers": []}, {}):
        assert family.trial_fingerprint("a" * 64, request) == "a" * 64


# ── The report ───────────────────────────────────────────────────────────────


def test_a_run_shown_without_recording_writes_no_row(store, client, sink):
    """Issue #764: a page load or a family switch shows a run; only an
    explicit one is a trial."""
    alice = _bearer("alice")
    fid = client.post(
        "/api/backtest/families", json={"name": "Reading"}, headers=alice
    ).json()["id"]

    def post(req=STRATEGY, route="strategy", query="&record=false"):
        return client.post(
            f"/api/backtest/{route}?family={fid}{query}", json=req, headers=alice
        )

    def rows() -> int:
        return ledger.get_ledger().family(fid).trials

    shown = post()
    assert shown.status_code == 200, shown.text
    assert shown.json()["family"]["trial_ids"] == []  # not a trial yet
    assert shown.json()["family"]["added"] is False
    failed = post({**STRATEGY, "tickers": ["AAA", "ZZZ"]})
    assert failed.status_code == 422
    assert rows() == 0  # nor does a failure leave one

    ran = post(query="").json()
    assert ran["family"]["added"] is True and rows() == 1
    again = post().json()["family"]
    assert again["trial_ids"] == ran["family"]["trial_ids"]  # that trial
    # Another request is not that trial, whatever the strategy.
    assert post({**STRATEGY, "seed": 12}).json()["family"]["trial_ids"] == []
    # Nor is the same request on revised data.
    store.close[-50:, 0] *= 1.01
    market._markets._store.clear()
    assert post().json()["family"]["trial_ids"] == []
    assert rows() == 1
    events = [e.payload for e in sink.events if e.type == "backtest.run"]
    assert [len(e["trial_ids"]) for e in events] == [0, 1, 0, 0, 0]

    # A closed family can still be read against, and takes no trial.
    client.post(f"/api/backtest/families/{fid}/close", json={}, headers=alice)
    assert post().status_code == 200
    assert post(query="").status_code == 409


@needs_b14
def test_a_report_on_an_earlier_trial_counts_every_trial_since(store, client, sink):
    """Issue #764: opening the report writes nothing, and its N is the search
    as it stands; its replay reads the same rows after later trials."""
    alice = _bearer("alice")
    fid = client.post(
        "/api/backtest/families", json={"name": "Opened"}, headers=alice
    ).json()["id"]

    def post(route, req, query=""):
        r = client.post(
            f"/api/backtest/{route}?family={fid}{query}", json=req, headers=alice
        )
        assert r.status_code == 200, r.text
        return r.json()

    outside = post("report", STRATEGY, "&record=false")
    assert outside["family"] is None and outside["trials"] == 1
    assert ledger.get_ledger().family(fid).trials == 0

    (trial_id,) = post("strategy", STRATEGY)["family"]["trial_ids"]
    post("validation", VALIDATION)
    body = post("report", STRATEGY, "&record=false")
    trials = body["family"]
    n = len(VALIDATION["grid"])
    assert trials["trial_ids"] == [trial_id] and trials["added"] is False
    assert trials["up_to"] == trial_id + n and trials["recorded"] == 1 + n
    assert trials["columns"] == 1 + n and trials["chosen_trial"] == 0
    assert ledger.get_ledger().family(fid).trials == 1 + n

    # A report that records itself counts the same trials: the same figures.
    *_, event = [e for e in sink.events if e.type == "backtest.run"]
    assert event.payload["trial_ids"] == []
    assert event.payload["chosen_trial_id"] == trial_id
    assert event.payload["ledger_up_to"] == trial_id + n
    added = post("report", STRATEGY)
    validation = [
        next(x for x in b["sections"] if x["name"] == "validation")["figures"]
        for b in (body, added)
    ]
    assert validation[0] == validation[1]

    post("strategy", {**STRATEGY, "lookback": 60})  # must not reach the replay
    market._markets._store.clear()
    replayed = record.replay(event.model_dump(mode="json"))
    assert replayed.outcome == ReplayOutcome.REPRODUCED, replayed.drifted_inputs


@needs_b14
def test_the_report_receives_every_trial_of_the_family(store, client, sink):
    alice = _bearer("alice")
    fid = client.post(
        "/api/backtest/families", json={"name": "Allocation methods"}, headers=alice
    ).json()["id"]

    first = client.post(
        f"/api/backtest/report?family={fid}", json=STRATEGY, headers=alice
    )
    assert first.status_code == 200, first.text
    one = first.json()
    assert one["trials"] == 1 and one["family"]["columns"] == 1
    assert "one trial" in one["family"]["note"]
    validation = next(x for x in one["sections"] if x["name"] == "validation")
    assert validation["figures"] == {}  # omitted, never computed as if corrected

    # The strategy route on the same request: the same series, one test.
    same = client.post(
        f"/api/backtest/strategy?family={fid}", json=STRATEGY, headers=alice
    )
    assert same.status_code == 200
    grid = client.post(
        f"/api/backtest/validation?family={fid}", json=VALIDATION, headers=alice
    )
    assert grid.status_code == 200, grid.text

    r = client.post(f"/api/backtest/report?family={fid}", json=STRATEGY, headers=alice)
    assert r.status_code == 200, r.text
    body = r.json()
    trials = body["family"]
    assert trials["recorded"] == 1 + 1 + len(VALIDATION["grid"]) + 1
    # The three runs of STRATEGY are one column; the grid's four columns
    # differ from it (none has the cap of 0.5 with a 120-day window).
    assert trials["duplicates"] == 2
    assert body["trials"] == trials["columns"] == 1 + len(VALIDATION["grid"])
    assert trials["chosen_trial"] == 0
    validation = next(x for x in body["sections"] if x["name"] == "validation")
    for name in ("reality_check_p_value", "spa_p_value", "minimum_backtest_length"):
        assert name in validation["figures"], name
    assert (
        len(validation["tables"]["trials"]["values"]["sharpe_ratio"]) == body["trials"]
    )

    # The event carries the family and its row; the table entered the data
    # fingerprint, and the replay reads the ledger as it was.
    *_, event = [e for e in sink.events if e.type == "backtest.run"]
    payload = event.payload
    assert payload["family_id"] == fid and payload["trial_ids"] == trials["trial_ids"]
    assert "trials" in payload["fingerprints"]
    assert payload["data_fingerprint"] == body["data_fingerprint"]
    later = client.post(
        f"/api/backtest/strategy?family={fid}",
        json={**STRATEGY, "lookback": 60},
        headers=alice,
    )
    assert later.status_code == 200  # a later trial must not reach the replay
    market._markets._store.clear()
    replayed = record.replay(event.model_dump(mode="json"))
    assert replayed.outcome == ReplayOutcome.REPRODUCED, replayed.differences
    assert ledger.get_ledger().family(fid).trials == trials["recorded"] + 1
