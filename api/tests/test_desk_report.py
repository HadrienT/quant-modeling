"""The exotic desk's evening report (scripts/desk_report.py, api/app/desk.py, WP 40
section 16), on closes made here: no database, no market data."""

import importlib.util
import json
import sys
from datetime import date, datetime, time, timedelta, timezone
from pathlib import Path

import pytest
from fastapi.testclient import TestClient

from api.app import desk as served
from api.app.main import app
from test_pnl_autocall_ladder_real import ladder, world

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "desk_report.py"
spec = importlib.util.spec_from_file_location("desk_report", SCRIPT)
job = importlib.util.module_from_spec(spec)
sys.modules["desk_report"] = job
spec.loader.exec_module(job)

NOW = datetime(2021, 12, 1, 12, tzinfo=timezone.utc)


def build(sessions, days, calendar):
    return job.build(sessions, days, calendar, 4, NOW)


@pytest.fixture(scope="module")
def built(tmp_path_factory):
    """Notes of six months, on three pillars, a close every two weeks: the report of the
    last but one close, then of the last."""
    patch = pytest.MonkeyPatch()
    patch.setattr(ladder, "PILLARS", (0.25, 1.0, 2.0))
    patch.setattr(ladder, "PERIODS", 2)
    patch.setattr(ladder, "MONTHS", 3)
    patch.setattr(job, "MIN_TEST_DAYS", 10)
    patch.setenv("QM_DATA_DIR", str(tmp_path_factory.mktemp("data")))
    sessions, days = world(9, 10, seed=3)
    # The sessions to come are known, those of the world then every weekday.
    known = {d: x.as_of for d, x in days.items()}
    calendar = job.calendar(known, sessions[-1])
    counts, run, write = [], {}, job.Kept.write
    replay = ladder.replay

    def counted(self, *a):
        counts[-1] += 1
        write(self, *a)

    def remembered(*a):
        run.update(replay(*a))
        return run

    patch.setattr(job.Kept, "write", counted)
    patch.setattr(ladder, "replay", remembered)
    counts.append(0)
    before = build(sessions[:-1], days, calendar)
    counts.append(0)
    after = build(sessions, days, calendar)
    yield dict(
        sessions=sessions,
        days=days,
        calendar=calendar,
        before=before,
        after=after,
        counts=counts,
        run=dict(run),
    )
    patch.undo()


def test_the_lines_of_a_day_add_up(built):
    out, run = built["after"], built["run"]
    assert [b.key for b in out.books] == ["vega", "spot"]
    for b in out.books:
        assert len(b.days) == len(run["pairs"]) and not b.holes
        for i, d in enumerate(b.days):
            terms = d.terms.model_dump()
            assert sum(terms.values()) == d.explained
            assert d.explained + d.unexplained == d.actual
            accounts = [a[b.key] for a in run["accounts"] if i in a[b.key].daily]
            assert d.notes == len(accounts) and d.notes_left_out == 0
            actual = sum(a.daily[i][0] for a in accounts)
            assert d.actual == pytest.approx(1e4 * actual, abs=1)
            explained = sum(a.daily[i][1] for a in accounts)
            assert d.explained == pytest.approx(1e4 * explained, abs=7)
        assert b.costs == pytest.approx(sum(d.costs for d in b.days), abs=len(b.days))
        assert b.test.days == len(b.days) and 0 < b.test.unexplained_share < 1
    vega, spot = out.books
    assert vega.costs > spot.costs > 0
    assert any(d.terms.event for d in vega.days)


def test_the_costs_are_those_of_the_accounts(built):
    """Before interest. A note alive keeps its hedge: nothing is paid to close it."""
    run = built["run"]
    for n, accounts in zip(run["notes"], run["accounts"]):
        a = accounts["vega"]
        paid = sum(a.spent.values())
        if n.last is None:
            assert paid < 0.995 * a.costs
        else:
            assert paid == pytest.approx(a.costs, rel=0.02)


def test_the_notes_alive_and_ended_are_all_the_notes(built):
    out, run = built["after"], built["run"]
    assert out.ended and out.notes
    assert len(out.notes) + len(out.ended) == len(run["notes"])
    assert (out.started, out.last) == (built["sessions"][0], built["sessions"][-1])
    for n in out.notes:
        assert out.last < n.next_observation <= n.ends
        assert 1 <= n.observations_left <= 2 and 50 < n.level < 150
    for e in out.ended:
        assert e.recalled == (e.paid > 100)
        assert set(e.final_cash) == {"vega", "spot"}


def test_a_new_close_costs_one_day(built):
    assert built["counts"] == [len(built["sessions"]) - 2, 1]
    for a, b in zip(built["before"].books, built["after"].books):
        assert a.days == b.days[:-1]


def test_a_changed_library_computes_every_day_again(built):
    """What is kept is not trusted: the last day is computed again each time."""
    folder = job.desk.folder() / "days"
    last = folder / f"{built['sessions'][-1]}.json"
    was, count = last.read_text(), len(built["sessions"]) - 1
    kept = json.loads(was)
    one = next(iter(kept["answer"]["notes"].values()))
    one["delta"] *= 1 + 1e-6
    last.write_text(json.dumps(kept))
    built["counts"].append(0)
    again = build(built["sessions"], built["days"], built["calendar"])
    assert built["counts"][-1] == count and last.read_text() == was
    assert again == built["after"]
    # A change that only an observation shows is seen too.
    seen = {i for n in built["run"]["notes"] for i in n.observed}
    event = folder / f"{built['run']['pairs'][max(seen)].b.date}.json"
    text = event.read_text()
    kept = json.loads(text)
    one = next(iter(kept["answer"]["notes"].values()))
    one["delta"] *= 1 + 1e-6
    event.write_text(json.dumps(kept))
    built["counts"].append(0)
    build(built["sessions"], built["days"], built["calendar"])
    assert built["counts"][-1] == count and event.read_text() == text
    # A file cut short is a day to compute, not a failure.
    last.write_text(was[: len(was) // 2])
    built["counts"].append(0)
    assert build(built["sessions"], built["days"], built["calendar"]) == again
    assert built["counts"][-1] == 1


def test_a_session_without_a_mark_is_a_hole_that_says_why(built):
    run, sessions = dict(built["run"]), built["sessions"]
    pairs = run["pairs"]
    costs = [d.costs for d in built["after"].books[0].days]
    i, j = next(i for i in range(1, 5) if costs[i]), 5
    accounts = [
        {h: ladder.Account(**{**vars(a), "daily": dict(a.daily)}) for h, a in x.items()}
        for x in run["accounts"]
    ]
    for x in accounts:
        x["vega"].daily.pop(i, None)
    accounts[0]["vega"].daily.pop(j)
    run["unissued"] = 2
    run |= {"accounts": accounts, "misfits": [pairs[i].b.date.isoformat()]}
    # And a session the closes do not have.
    missing = sessions[7] + timedelta(days=1)
    after = sessions[-1] + timedelta(days=1)  # the latest close, unusable
    out = job.report(run, sorted([*sessions, missing, after]), NOW)
    assert out.last == sessions[-1] and out.not_sold == 2
    vega, spot = out.books
    assert [(h.date, h.reason) for h in vega.holes] == [
        (pairs[i].b.date, "poor_fit"),
        (missing, "no_quotes"),
        (after, "no_quotes"),
    ]
    assert [h.reason for h in spot.holes] == ["no_quotes"] * 2
    # The hedge of that session is paid, whether its P&L is known or not.
    assert vega.holes[0].costs == built["after"].books[0].days[i].costs > 0
    assert vega.holes[1].costs == 0
    left = {d.date: d.notes_left_out for d in vega.days if d.notes_left_out}
    assert left == {pairs[j].b.date: 1}


def test_the_sessions_to_come():
    at = datetime(2027, 7, 2, 17, tzinfo=timezone.utc)
    close = job.calendar({date(2027, 7, 2): at}, date(2027, 7, 5))
    assert close(date(2027, 7, 1)) == at  # a day without a session
    # Past the calendar: a weekday, 16:00 New York, summer then winter.
    assert close(date(2027, 7, 3)) == datetime(2027, 7, 6, 20, tzinfo=timezone.utc)
    assert close(date(2028, 1, 1)) == datetime(2028, 1, 3, 21, tzinfo=timezone.utc)
    assert job.calendar({}, None)(date(2027, 7, 3)).date() == date(2027, 7, 5)


def test_an_observation_gone_by_without_a_close_waits_for_the_next(built):
    pairs = built["run"]["pairs"]
    last = pairs[-1].b

    def close(d):  # the observation's session came and was not stored
        return datetime.combine(d, time(21), timezone.utc)

    first = pairs[0].a.date
    due = ladder.add_months(first, 3)
    short = [p for p in pairs if p.b.date < due]
    gone = short[:-1] + [
        ladder.Pair(**{**vars(short[-1]), "b": ladder.real.Day(due, close(due), {})})
    ]
    assert last.date > due
    n = ladder.issue(short, close)[0]
    assert n.dates[0] == close(due) and not n.observed
    late = ladder.issue(gone, lambda d: close(d) - timedelta(hours=1))[0]
    assert late.observed == [len(gone) - 1]


@pytest.fixture
def client(tmp_path, monkeypatch):
    monkeypatch.setenv("QM_DATA_DIR", str(tmp_path))
    return TestClient(app)


def test_the_site_serves_the_report_and_says_when_it_is_late(built, client):
    none = client.get("/api/desk/report")
    assert none.status_code == 503 and "not written yet" in none.json()["message"]
    report = served.DeskReport(**built["after"].model_dump())
    served.save(report)
    got = client.get("/api/desk/report").json()
    assert got["late"] and got["books"][0]["key"] == "vega"
    last = datetime.combine(report.last, time(12), timezone.utc)
    for written, now, late in (
        (1, 1, None),
        (1, 5, None),  # a long weekend
        (1, 6, "has not run"),
        (6, 6, "have not reached"),
    ):
        r = report.model_copy(update={"written_at": last + timedelta(days=written)})
        why = served.late(r, last + timedelta(days=now))
        assert (late is None and why is None) or late in why


def test_a_file_of_another_format_is_an_error(client):
    served.folder().mkdir()
    served.path().write_text('{"format": "quant-modeling.desk.v0"}')
    r = client.get("/api/desk/report")
    assert r.status_code == 503 and "format" in r.json()["message"]
