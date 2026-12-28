"""The trial ledger's rows stated to the audit trail (issue #856;
quant-platform contract §7, ADR-023): `backtest.trial`.

Every event goes to a fake producer or to memory: Kafka's `dataplatform`
network is production, and nothing here may reach it. The platform's own rules
for this payload are SQL (its migration `0008_trial_ledger_check.sql`);
`well_formed` below is that view's predicate, term by term.
"""

from __future__ import annotations

import json
import re
import sqlite3
import threading
import time
import tracemalloc
from pathlib import Path

import jsonschema
import numpy as np
import pytest
from opentelemetry import trace
from opentelemetry.sdk.trace import TracerProvider

from api.app.audit import sinks
from api.app.audit.sinks import InMemorySink, SpoolSink
from api.app.backtest import ledger, resend, statements
from api.app.request_context import reset_request_context, set_request_context
from api.tests.test_backtest import (  # noqa: F401 -- fixtures
    STRATEGY,
    client,
    sink,
    store,
)
from api.tests.test_backtest_ledger import _bearer, _days, _trial, book  # noqa: F401
from api.tests.test_observability import (  # noqa: F401 -- fixtures
    ENVELOPE_SCHEMA,
    _event,
    _spooled,
    kafka,
)

FIELDS = {
    "reason",
    "trial_id",
    "family_id",
    "kind",
    "status",
    "recorded_at",
    "previous_hash",
    "row_hash",
}
HASH = re.compile(r"[0-9a-f]{64}")


def well_formed(p: dict) -> bool:
    """`audit.v_trial_ledger_events.well_formed`, migration 0008."""
    broken = p.get("first_broken_id")
    return (
        p["reason"] in ("recorded", "head", "resent")
        and type(p["trial_id"]) is int
        and p["trial_id"] > 0
        and p["status"] in ("completed", "failed")
        and (bool(p["family_id"]) or (p["status"] == "failed"))
        and bool(HASH.fullmatch(p["previous_hash"]))
        and bool(HASH.fullmatch(p["row_hash"]))
        and (broken is None or (type(broken) is int and broken >= 0))
        and (p["reason"] != "head" or "first_broken_id" in p)
    )


def _stated(memory: InMemorySink) -> list[tuple[str, int]]:
    return [
        (e.payload["reason"], e.payload["trial_id"])
        for e in memory.events
        if e.type == "backtest.trial"
    ]


def _run(tag: str, n: int = 20):
    rng = np.random.default_rng(ord(tag[0]))
    return _trial(dates=_days("2020-01-02", n), returns=rng.normal(0, 0.01, n), tag=tag)


def _add(lg, f, *runs) -> list[int]:
    return lg.record(f.id, "alice", list(runs))


def _edit(lg, *sql: str) -> None:
    """Around the triggers, as someone who rebuilt the file would."""
    with sqlite3.connect(lg.path) as conn:
        names = conn.execute("SELECT name FROM sqlite_master WHERE type = 'trigger'")
        for (name,) in names.fetchall():
            conn.execute(f"DROP TRIGGER {name}")
        for statement in sql:
            conn.execute(statement)


@pytest.fixture
def empty(sink):  # noqa: F811
    lg = ledger.get_ledger()
    return lg, lg.open_family("alice", "Momentum", "Does 12-1 momentum pay?")


# ── The events ───────────────────────────────────────────────────────────────


def test_each_row_is_stated_once_committed_in_order_and_names_nobody(empty, sink):
    lg, f = empty
    trace.set_tracer_provider(TracerProvider())  # a no-op if one is set already
    set_request_context(request_id="req_1", ip_hash="ip-secret", username="alice")
    try:
        with trace.get_tracer("t").start_as_current_span("request"):
            ids = _add(lg, f, _run("a"), _trial(error="boom", tag="b"), _run("c"))
            lg.statements.head()
    finally:
        reset_request_context()
    assert _stated(sink) == [("recorded", i) for i in ids] + [("head", ids[-1])]

    rows = {t.id: t for t in lg.trials(f.id)}
    for event in sink.events:
        sent = json.loads(event.model_dump_json())
        jsonschema.validate(sent, ENVELOPE_SCHEMA)
        for name in ("username", "request_id", "trace_id"):
            assert sent[name] is None, name
        p, row = sent["payload"], rows[sent["payload"]["trial_id"]]
        assert well_formed(p), p
        assert p.keys() - {"first_broken_id"} == FIELDS
        # Only a head says whether the ledger verified: null is a claim.
        assert ("first_broken_id" in p) == (p["reason"] == "head")
        assert p["previous_hash"] == row.previous_hash and p["row_hash"] == row.row_hash
        assert (p["kind"], p["status"]) == (row.kind, row.status)
        assert p["recorded_at"] == row.created_at
        assert p["family_id"] == (f.id if row.status == "completed" else None)
        text = json.dumps(sent)
        for secret in ("alice", "boom", "script", "ip-secret", row.request_hash):
            assert secret not in text


def test_a_head_on_a_failed_row_does_not_state_its_family(empty, sink):
    """The last row is stated twice a day: a failed one must not be tied to an
    account by its head either (ADR-023 §3)."""
    lg, f = empty
    _add(lg, f, _run("a"), _trial(error="boom", tag="b"))
    lg.statements.head()
    head = sink.events[-1].payload
    assert (head["reason"], head["trial_id"], head["status"]) == ("head", 2, "failed")
    assert head["family_id"] is None and well_formed(head)
    assert f.id not in json.dumps(head)


def test_a_run_made_on_the_site_is_stated(store, client, sink):  # noqa: F811
    """Through the real route: a completed run, then a failed one."""
    alice = _bearer("alice")
    fid = client.post(
        "/api/backtest/families", json={"name": "Mine"}, headers=alice
    ).json()["id"]
    url = f"/api/backtest/strategy?family={fid}"
    assert client.post(url, json=STRATEGY, headers=alice).status_code == 200
    bad = {**STRATEGY, "tickers": ["AAA", "ZZZ"]}
    assert client.post(url, json=bad, headers=alice).status_code == 422
    events = [e for e in sink.events if e.type == "backtest.trial"]
    assert [(e.payload["status"], e.payload["family_id"]) for e in events] == [
        ("completed", fid),
        ("failed", None),
    ]
    assert {(e.username, e.request_id, e.trace_id) for e in events} == {
        (None, None, None)
    }
    # The run's own event still names the account.
    assert [e.username for e in sink.events if e.type == "backtest.run"] == ["alice"]


def test_the_topic_has_one_key_per_ledger(book, kafka):  # noqa: F811
    transport, producer, _ = kafka
    sinks.set_sink_for_testing(transport)
    lg, _f = book
    lg.statements.head()
    producer.poll(0)
    assert {(t, k) for t, k, _ in producer.sent} == {
        ("qm.audit.trial.v1", b"quant-modeling-api")
    }


def test_a_malformed_row_is_stated_as_it_is(empty, sink):
    """The platform reports it (`malformed_event`); hiding it would hide the
    edit."""
    lg, f = empty
    _add(lg, f, _run("a"))
    _edit(lg, "UPDATE trials SET row_hash = 'not a hash'")
    lg.statements.head()
    head = sink.events[-1].payload
    assert head["row_hash"] == "not a hash" and head["first_broken_id"] == 1
    assert not well_formed(head)


# ── A statement never costs a run ────────────────────────────────────────────


def test_a_run_is_recorded_when_its_statement_fails(empty, monkeypatch, caplog):
    lg, f = empty

    def broken(*_args, **_kwargs):
        raise RuntimeError("no transport")

    monkeypatch.setattr(statements, "emit", broken)
    assert _add(lg, f, _run("a")) == [1]
    assert lg.family(f.id).trials == 1


def test_a_run_is_stated_when_the_cursor_cannot_be_written(empty, sink):
    lg, f = empty
    lg.statements._path = lg.path / "not-a-directory" / "cursor.json"
    assert _add(lg, f, _run("a")) == [1]
    assert _stated(sink) == [("recorded", 1)]


def test_the_statement_leaves_outside_the_ledger_s_transaction(empty):
    """A slow transport must not hold up another writer."""
    lg, f = empty
    free = []

    class Slow(InMemorySink):
        def publish(self, event, on_settled=None):
            conn = sqlite3.connect(lg.path, timeout=0, isolation_level=None)
            conn.execute("BEGIN IMMEDIATE")  # raises if a transaction is open
            conn.execute("ROLLBACK")
            conn.close()
            free.append(not lg._lock.locked())
            super().publish(event, on_settled)

    sinks.set_sink_for_testing(Slow())
    _add(lg, f, _run("a"), _run("b"))
    assert free == [True, True]


def test_runs_that_finish_together_are_stated_in_order_and_once(empty, sink):
    lg, f = empty
    threads = [
        threading.Thread(target=_add, args=(lg, f, _run(t), _run(t.upper())))
        for t in "abcdefgh"
    ]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    ids = [i for _, i in _stated(sink)]
    assert ids == list(range(1, 17))


# ── The cursor: a statement is late, not lost ────────────────────────────────


def _restart(lg) -> ledger.TrialLedger:
    return ledger.TrialLedger(lg.path)


def test_rows_committed_before_a_crash_are_stated_at_the_next_start(
    empty, sink, monkeypatch
):
    lg, f = empty
    _add(lg, f, _run("a"))
    with monkeypatch.context() as m:  # killed between the commit and the event
        m.setattr(lg.statements, "recorded", lambda _first: None)
        _add(lg, f, _run("b"), _trial(error="boom", tag="c"))
    sink.events.clear()
    _restart(lg).statements.head()
    assert _stated(sink) == [("resent", 2), ("resent", 3), ("head", 3)]
    sink.events.clear()
    _restart(lg).statements.head()  # they are safe now
    assert _stated(sink) == [("head", 3)]


def test_a_run_before_the_first_head_states_what_the_crash_left(
    empty, sink, monkeypatch
):
    lg, f = empty
    _add(lg, f, _run("a"))
    with monkeypatch.context() as m:
        m.setattr(lg.statements, "recorded", lambda _first: None)
        _add(lg, f, _run("b"))
    sink.events.clear()
    _add(_restart(lg), f, _run("c"))
    assert _stated(sink) == [("resent", 2), ("recorded", 3)]


def test_only_an_acknowledged_row_moves_the_cursor(empty, kafka):
    transport, producer, spool = kafka
    sinks.set_sink_for_testing(transport)
    lg, f = empty
    _add(lg, f, _run("a"))
    producer.poll(0)  # row 1 acknowledged
    _add(lg, f, _run("b"))  # killed with row 2 in librdkafka's queue
    producer.pending.clear()
    producer.sent.clear()
    lg = _restart(lg)
    lg.statements.head()
    producer.poll(0)
    sent = [json.loads(v)["payload"] for _t, _k, v in producer.sent]
    assert [(p["reason"], p["trial_id"]) for p in sent] == [("resent", 2), ("head", 2)]

    # A failed delivery is spooled, and sent from there: safe as well.
    producer.sent.clear()
    producer.fail_delivery = True
    _add(lg, f, _run("c"))
    producer.poll(0)
    assert [e["payload"]["trial_id"] for e in _spooled(spool)] == [3]
    producer.fail_delivery = False
    _restart(lg).statements.head()
    producer.poll(0)
    assert [json.loads(v)["payload"]["reason"] for _t, _k, v in producer.sent] == [
        "head"
    ]


def test_a_dropped_row_holds_the_cursor_and_is_stated_again_the_same_day(empty):
    lg, f = empty

    class Dropping(InMemorySink):
        drop = 2

        def publish(self, event, on_settled=None):
            kept = event.payload["trial_id"] != self.drop
            if kept:
                self.events.append(event)
            if on_settled is not None:
                on_settled(kept)

    memory = Dropping()
    sinks.set_sink_for_testing(memory)
    _add(lg, f, _run("a"), _run("b"), _run("c"))
    assert _stated(memory) == [("recorded", 1), ("recorded", 3)]
    assert json.loads(lg.statements._path.read_text())["trial_id"] == 1
    memory.drop = 0
    memory.events.clear()
    lg.statements.head()  # no restart needed
    assert _stated(memory) == [("resent", 2), ("resent", 3), ("head", 3)]
    assert json.loads(lg.statements._path.read_text())["trial_id"] == 3
    _add(lg, f, _run("d"))
    assert _stated(memory)[-1] == ("recorded", 4)


def test_a_spool_that_cannot_be_written_does_not_count_as_safe(
    empty, monkeypatch, tmp_path
):
    lg, f = empty
    spool = SpoolSink(tmp_path / "spool")
    sinks.set_sink_for_testing(spool)
    monkeypatch.setattr(spool, "_path", lambda: tmp_path / "gone" / "x.jsonl")
    _add(lg, f, _run("a"))
    assert json.loads(lg.statements._path.read_text())["trial_id"] == 0


def test_a_failing_callback_stops_neither_the_caller_nor_kafka_s_thread(
    kafka,  # noqa: F811
):
    """`KafkaSink._run` polls without a guard: an exception out of a delivery
    callback would end the thread that sends every event."""
    transport, producer, _ = kafka
    event = _event()

    def broken(_kept):
        raise RuntimeError("a bug in the callback")

    transport.publish(event, broken)
    producer.poll(0)
    producer.queue_full = True
    transport.publish(event, broken)
    assert len(producer.sent) == 1


@pytest.mark.parametrize(
    "cursor",
    [
        None,
        "",
        "{}",
        '{"trial_id": 1, "row_hash": "x"}',
        '{"trial_id": Infinity, "row_hash": "x"}',
        '{"trial_id": 1000000000000000000000, "row_hash": "x"}',  # not an int64
    ],
)
def test_without_a_usable_cursor_nothing_old_is_stated(empty, sink, cursor):
    """The first start of this code on production's ledger, or a cursor lost:
    the head commits to every row before it (contract §7, no backfill)."""
    lg, f = empty
    _add(lg, f, _run("a"), _run("b"))
    path = lg.statements._path
    path.unlink()
    if cursor is not None:
        path.write_text(cursor)
    sink.events.clear()
    again = _restart(lg)
    again.statements.head()
    assert _stated(sink) == [("head", 2)]
    # From there on the cursor covers a crash, before any new row is sent.
    assert json.loads(path.read_text())["trial_id"] == 2


def test_an_empty_ledger_has_no_last_row_to_state(empty, sink):
    lg, _f = empty
    lg.statements.head()
    assert _stated(sink) == []


def test_rows_added_after_a_cut_are_stated(empty, sink):
    """The file cut under a running API, its ids used again: the new rows are
    stated, so that they contradict the first statements."""
    lg, f = empty
    _add(lg, f, _run("a"), _run("b"), _run("c"))
    first = {e.payload["trial_id"]: e.payload["row_hash"] for e in sink.events}
    _edit(
        lg,
        "DELETE FROM trials WHERE id > 1",
        "UPDATE sqlite_sequence SET seq = 1 WHERE name = 'trials'",
    )
    sink.events.clear()
    _add(lg, f, _run("d"), _run("e"), _run("f"))
    assert _stated(sink) == [("recorded", 2), ("recorded", 3), ("recorded", 4)]
    assert sink.events[0].payload["row_hash"] != first[2]


# ── verify(), which a head answers for ───────────────────────────────────────


def _head(lg, memory) -> dict:
    lg.statements.head()
    return memory.events[-1].payload


def test_a_missing_series_is_reported_deleted_or_never_there(empty, sink):
    """Deleting a damaged series used to make the ledger verify again."""
    lg, f = empty
    _add(lg, f, _run("a"), _run("b"), _run("c"))
    digest = lg.trials(f.id)[1].series_digest
    assert _head(lg, sink)["first_broken_id"] is None
    _edit(lg, f"UPDATE series SET returns = x'00' WHERE digest = '{digest}'")
    assert lg.verify() == 2  # truncated: an answer, not an exception
    _edit(lg, f"DELETE FROM series WHERE digest = '{digest}'")
    assert lg.verify() == 2
    assert _head(lg, sink)["first_broken_id"] == 2


@pytest.mark.parametrize(
    "sql, broken",
    [
        ("UPDATE trials SET script = CAST(x'ff' AS TEXT) WHERE id = 2", 2),
        ("UPDATE trials SET script = x'ff' WHERE id = 2", 2),
        ("UPDATE trials SET previous_hash = row_hash WHERE id = 3", 3),
        ("DELETE FROM trials WHERE id = 1", 2),
        ("DELETE FROM series", 1),
        ("INSERT INTO series VALUES ('orphan', 1, x'00', x'00')", 0),
    ],
)
def test_verify_names_the_first_row_that_does_not_hold(empty, sql, broken):
    lg, f = empty
    _add(lg, f, _run("a"), _run("b"), _run("c"))
    _edit(lg, sql)
    assert lg.verify() == broken


def test_the_first_fault_is_named_whether_a_hash_or_a_series(empty):
    lg, f = empty
    _add(lg, f, _run("a"), _run("b"), _run("c"))
    digest = lg.trials(f.id)[0].series_digest
    _edit(
        lg,
        "UPDATE trials SET script = 'x' WHERE id = 3",
        f"DELETE FROM series WHERE digest = '{digest}'",
        "INSERT INTO series VALUES ('orphan', 1, x'00', x'00')",
    )
    assert lg.verify() == 1


def test_a_row_recorded_during_the_check_is_checked_too(empty, sink):
    """The head states the last row, so its answer must cover it."""
    lg, f = empty
    _add(lg, f, _run("a"))
    before = lg.check()
    _add(lg, f, _run("b"))
    after = lg.check(after=before)
    assert after.last.id == 2 and after.first_broken_id is None
    _edit(lg, "DELETE FROM series")
    assert lg.check(after=before).first_broken_id == 2
    broken = ledger.Checked(before.last, 1)  # a fault found before stays
    assert lg.check(after=broken).first_broken_id == 1


def test_the_check_holds_one_series_at_a_time(empty):
    lg, f = empty
    n, periods = 24, 20_000  # 320 kB a series, 7.7 MB in all
    dates = np.arange(periods).astype("datetime64[D]")
    rng = np.random.default_rng(0)
    for _ in range(n):
        _add(lg, f, _trial(dates=dates, returns=rng.normal(size=periods)))
    tracemalloc.start()
    try:
        assert lg.verify() is None
        peak = tracemalloc.get_traced_memory()[1]
    finally:
        tracemalloc.stop()
    # A series, its copies as arrays and as the digest's input: 4 to 5 times
    # its 320 kB. All of them at once would be at least 24 times.
    assert peak < 8 * 16 * periods


# ── At each start, then at least once a day ──────────────────────────────────


def test_the_head_is_stated_off_the_event_loop_at_start_and_again(
    empty, sink, monkeypatch
):
    lg, f = empty
    _add(lg, f, _run("a"))
    sink.events.clear()
    assert statements.HEAD_EVERY_S <= 24 * 3600 / 2
    monkeypatch.setattr(statements, "HEAD_EVERY_S", 0.01)
    gate, threads = threading.Event(), []
    check = lg.check

    def slow(after=None):
        threads.append(threading.current_thread().name)
        assert gate.wait(10)
        return check(after)

    monkeypatch.setattr(lg, "check", slow)
    statements.start()  # returns while the check is still blocked
    assert _stated(sink) == []
    gate.set()
    try:
        deadline = time.monotonic() + 10
        while len(_stated(sink)) < 2 and time.monotonic() < deadline:
            time.sleep(0.01)
    finally:
        statements.stop()
    assert _stated(sink)[:2] == [("head", 1)] * 2
    assert set(threads) == {"trial-ledger-statements"}
    count = len(_stated(sink))
    time.sleep(0.05)
    assert len(_stated(sink)) == count  # stopped


def test_a_failed_check_states_nothing_and_is_tried_again(empty, sink, monkeypatch):
    """No head rather than one that claims a ledger nobody could read."""
    lg, f = empty
    _add(lg, f, _run("a"))
    sink.events.clear()
    monkeypatch.setattr(statements, "RETRY_S", 0.01)
    check, calls = lg.check, []

    def flaky(after=None):
        calls.append(after)
        if len(calls) == 1:
            raise sqlite3.DatabaseError("database disk image is malformed")
        return check(after)

    monkeypatch.setattr(lg, "check", flaky)
    statements.start()
    try:
        deadline = time.monotonic() + 10
        while not _stated(sink) and time.monotonic() < deadline:
            time.sleep(0.01)
    finally:
        statements.stop()
    assert _stated(sink) == [("head", 1)] and len(calls) >= 3


# ── The command that sends rows again ────────────────────────────────────────


@pytest.fixture
def command(empty, kafka, monkeypatch):  # noqa: F811
    transport, producer, spool = kafka
    lg, f = empty
    _add(lg, f, _run("a"), _trial(error="boom", tag="b"), _run("c"))
    monkeypatch.setenv("QM_TRIAL_LEDGER", str(lg.path))
    monkeypatch.setenv("QM_AUDIT_SPOOL_DIR", str(spool.directory))

    def forbidden(*_args, **_kwargs):
        raise AssertionError("the command must not open a transport")

    monkeypatch.setattr(sinks, "KafkaSink", forbidden)
    return lg, transport, producer, spool


def test_resend_leaves_the_rows_to_the_api(command, capsys):
    lg, transport, producer, spool = command
    _edit(lg, "UPDATE trials SET script = 'edited' WHERE id = 3")
    assert resend.main(["1", "2-3"]) == 0
    waiting = _spooled(spool)
    assert [e["payload"]["trial_id"] for e in waiting] == [1, 2, 3]
    assert not list(spool.directory.glob("*.tmp"))
    for event in waiting:
        jsonschema.validate(event, ENVELOPE_SCHEMA)
        p = event["payload"]
        assert well_formed(p) and p["reason"] == "resent"
        assert event["username"] is None and event["request_id"] is None
        # Read, not computed: the edited row keeps the hash it was stated with.
        assert p["row_hash"] == lg.link(p["trial_id"]).row_hash
    assert waiting[1]["payload"]["family_id"] is None
    assert transport.republish_spool() == 3
    producer.poll(0)
    assert [t for t, _k, _v in producer.sent] == ["qm.audit.trial.v1"] * 3
    assert _spooled(spool) == []


def test_dropped_off_events_appear_only_once_whole(tmp_path, monkeypatch):
    """The API claims every `*.jsonl*` it sees, and deletes it once sent: a
    file still being written would lose its end."""
    spool = SpoolSink(tmp_path)
    write, during = Path.write_text, []

    def watched(path, text, **kwargs):
        half = len(text) // 2
        write(path, text[:half], **kwargs)
        during.extend(p.name for p in tmp_path.glob("*.jsonl*"))
        return write(path, text, **kwargs)

    monkeypatch.setattr(Path, "write_text", watched)
    events = [_event(), _event()]
    left = spool.drop_off(events)
    assert during == [] and spool.claim()[0].name.startswith(left.name)
    assert [e["event_id"] for e in _spooled(spool)] == [e.event_id for e in events]


@pytest.mark.parametrize("argv, code", [(["9"], 1), (["1", "9"], 1), ([], 2)])
def test_resend_sends_all_the_rows_asked_or_none(command, argv, code):
    *_, spool = command
    assert resend.main(argv) == code
    assert _spooled(spool) == []


@pytest.mark.parametrize("word", ["x", "3-1", "0", "-1", "1-x"])
def test_resend_refuses_what_is_not_a_row(command, word):
    *_, spool = command
    assert resend.main([word]) == 2 and _spooled(spool) == []


def test_resend_does_not_create_a_ledger(command, monkeypatch, tmp_path):
    missing = tmp_path / "none" / "trial_ledger.sqlite3"
    monkeypatch.setenv("QM_TRIAL_LEDGER", str(missing))
    assert resend.main(["1"]) == 1 and not missing.parent.exists()


# ── A development API never reaches the platform ─────────────────────────────


@pytest.mark.parametrize("allowed", [None, "", "0", "true"])
def test_kafka_is_refused_outside_the_production_stack(
    monkeypatch, tmp_path, capsys, allowed
):
    """A second ledger under production's name could never be corrected: the
    transport alone, set in a shell or a .env, is not enough."""
    made = []
    monkeypatch.setattr(sinks, "KafkaSink", lambda *a, **k: made.append(a))
    monkeypatch.setenv("QM_AUDIT_SINK", "kafka")
    monkeypatch.setenv("QM_AUDIT_SPOOL_DIR", str(tmp_path / "spool"))
    if allowed is None:
        monkeypatch.delenv(sinks.KAFKA_ALLOWED, raising=False)
    else:
        monkeypatch.setenv(sinks.KAFKA_ALLOWED, allowed)
    sinks.reset_sink_for_testing()
    try:
        assert isinstance(sinks.get_sink(), SpoolSink) and made == []
    finally:
        sinks.reset_sink_for_testing()
    assert sinks.KAFKA_ALLOWED in capsys.readouterr().err


def test_kafka_is_used_by_the_production_stack(monkeypatch, tmp_path):
    made = []
    monkeypatch.setattr(sinks, "KafkaSink", lambda *a, **k: made.append(a) or "kafka")
    monkeypatch.setenv("QM_AUDIT_SINK", "kafka")
    monkeypatch.setenv("QM_AUDIT_SPOOL_DIR", str(tmp_path / "spool"))
    monkeypatch.setenv(sinks.KAFKA_ALLOWED, "1")
    sinks.reset_sink_for_testing()
    try:
        assert sinks.get_sink() == "kafka" and len(made) == 1
    finally:
        sinks.reset_sink_for_testing()


def test_only_the_production_stack_allows_kafka():
    root = Path(__file__).resolve().parents[2]
    name = sinks.KAFKA_ALLOWED

    def settings(file: str) -> list[str]:
        lines = (root / file).read_text().splitlines()
        return [x.strip() for x in lines if name in x and x.strip()[0] != "#"]

    # Written out: `${...}` would let the shared .env switch it.
    assert settings("docker-compose.prod.yml") == [f"- {name}=1"]
    for file in ("docker-compose.yml", ".env.placeholder", "scripts/run_api.sh"):
        assert settings(file) == [], file
