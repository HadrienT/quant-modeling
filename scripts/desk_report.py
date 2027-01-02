#!/usr/bin/env python3
"""The exotic desk's evening report (WP 40, section 16): the ladder of autocallables
replayed up to the last stored close, and its P&L of the last 250 sessions by cause,
written where the site's `/desk` page reads it (api/app/desk.py).

The ladder, its hedges, its marks and its checks are those of
`pnl_autocall_ladder_real.py`, imported from it. What is the desk's own:

- it starts in January 2024, ThetaData's first whole year, so that one source marks it
  throughout, and its ladder is full from January 2026;
- two hedges: the forward alone, and the forward with one option. Section 15 tells no
  hedge with options apart from the forward alone, so both are shown;
- the observation dates to come are sessions of the NYSE as far as its stored calendar
  goes, a year ahead, then weekdays: one that proves a holiday moves to the next
  session, and the coupon of its note, with its past P&L, moves a little with it;
- a note is for $1,000,000. Amounts are whole dollars, and no quote, price or vol of a
  contract is in the report.

A day takes some 20 seconds of one core for a full ladder, so the days are kept (`<data>/desk/days`),
each under a fingerprint of all it was computed from: a close that is reloaded, or a note whose
terms change, is computed again. The library itself is not in the fingerprint: at each
run the last day kept is computed again, and the last one with an observation (it
goes through other code), and if one differs they all are.

Read only on the database, four connections at most. From the repository root, or in the
production image (deploy/RUNBOOK.md, "The exotic desk's report"):

    PGHOST=... QM_DATA_DIR=... nice -n 15 python scripts/desk_report.py --workers 8
"""

from __future__ import annotations

import argparse
import fcntl
import hashlib
import json
import math
import sys
from collections.abc import Callable
from concurrent.futures import ProcessPoolExecutor
from datetime import date, datetime, time, timedelta, timezone
from pathlib import Path
from zoneinfo import ZoneInfo

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(ROOT / "api"))

import pnl_autocall_ladder_real as ladder  # noqa: E402
from app import desk  # noqa: E402

STARTED = 2024
HEDGES: tuple[desk.BookKey, ...] = ("vega", "spot")
NOTE = 1_000_000  # dollars
SHOWN = 250  # sessions: the sample of MAR32
MIN_TEST_DAYS = 60
NEW_YORK = ZoneInfo("America/New_York")
SAME = 1e-9  # of a figure, between two computations of one day


# ── The days kept ────────────────────────────────────────────────────────────


def plain(x):
    """numpy's arrays and numbers, as JSON takes them."""
    return x.tolist()


def fingerprint(i: int) -> str:
    """All that `_explain` reads for the pair."""
    p = ladder.PAIRS[i]
    live = [n for n in ladder.NOTES if n.first <= i and (n.last is None or i <= n.last)]
    read = {
        "market": [p.open, p.close, p.elapsed],
        "notes": [n.request(i, ladder.PAIRS) for n in live],
        "after": [n.request(i + 1, ladder.PAIRS) for n in live if n.last != i],
        "ends": [[n.key, n.paid] for n in live if n.last == i],
        "checks": [ladder.FIT_LIMIT, ladder.SHIFT, ladder.BEND_LIMIT]
        + [ladder.VEGA_LIMIT, ladder.VEGA_FLOOR],
    }
    text = json.dumps(read, sort_keys=True, default=plain)
    return hashlib.sha256(text.encode()).hexdigest()


def same(a, b) -> bool:
    """Two answers, figure by figure, NaN equal to itself."""
    if isinstance(a, dict):
        return a.keys() == b.keys() and all(same(a[k], b[k]) for k in a)
    if isinstance(a, list):
        return len(a) == len(b) and all(map(same, a, b))
    if isinstance(a, float) and isinstance(b, float):
        if math.isnan(a) or math.isnan(b):
            return math.isnan(a) and math.isnan(b)
        return math.isclose(a, b, rel_tol=SAME, abs_tol=SAME)
    return a == b


class Kept:
    """`ladder._explain` of every pair, from the disk when it is there."""

    def __init__(self, folder: Path) -> None:
        self.folder = folder
        self.computed = 0

    def file(self, i: int) -> Path:
        return self.folder / f"{ladder.PAIRS[i].b.date}.json"

    def read(self, i: int, key: str) -> dict | None:
        try:
            kept = json.loads(self.file(i).read_text())
        except (FileNotFoundError, ValueError):  # a write cut short
            return None
        return kept["answer"] if kept.get("key") == key else None

    def write(self, i: int, key: str, answer: dict) -> None:
        draft = self.file(i).with_suffix(".tmp")
        draft.write_text(json.dumps({"key": key, "answer": answer}))
        draft.replace(self.file(i))

    def __call__(self, each: Callable) -> list[tuple[int, ladder.Explained]]:
        self.folder.mkdir(parents=True, exist_ok=True)
        keys = [fingerprint(i) for i in range(len(ladder.PAIRS))]
        kept = {i: a for i, k in enumerate(keys) if (a := self.read(i, k)) is not None}
        # A day without a note says nothing of the library.
        full = [i for i, a in kept.items() if a["notes"]]
        seen = {i for n in ladder.NOTES for i in n.observed}
        checked = {max(x) for x in (full, seen.intersection(full)) if x}
        again = each(ladder._explain, sorted(checked))
        if not all(same(self.answer(x), kept[i]) for i, x in again):
            print("the library changed: every day is computed again", flush=True)
            kept = {}
        due = [i for i in range(len(keys)) if i not in kept]
        # By parts, each written: a run that is stopped resumes.
        for k in range(0, len(due), 32):
            for i, x in each(ladder._explain, due[k : k + 32]):
                kept[i] = self.answer(x)
                self.write(i, keys[i], kept[i])
        self.computed = len(due)
        return [(i, self.explained(kept[i])) for i in range(len(keys))]

    @staticmethod
    def answer(x: ladder.Explained) -> dict:
        return json.loads(json.dumps(vars(x), default=plain))

    @staticmethod
    def explained(a: dict) -> ladder.Explained:
        return ladder.Explained(**{**a, "fits": tuple(a["fits"])})


# ── The sessions to come ─────────────────────────────────────────────────────


def calendar(closes: dict[date, datetime], last: date | None) -> ladder.Calendar:
    """The close of the first session on or after a date: the stored calendar's up to
    its last day, then 16:00 New York on a weekday."""

    def close(d: date) -> datetime:
        while last is not None and d <= last:
            if d in closes:
                return closes[d]
            d += timedelta(days=1)
        while d.weekday() > 4:
            d += timedelta(days=1)
        return datetime.combine(d, time(16), NEW_YORK).astimezone(timezone.utc)

    return close


def read_calendar(conn) -> ladder.Calendar:
    last = conn.execute(
        "SELECT last_day FROM refdata.calendar_coverage WHERE exchange = 'NYSE'"
    ).fetchone()
    closes = {
        d: at.astimezone(timezone.utc)
        for d, at in conn.execute(
            "SELECT day, close_at FROM refdata.exchange_sessions "
            "WHERE exchange = 'NYSE' AND day >= %s",
            (date(STARTED, 1, 1),),
        )
    }
    return calendar(closes, last[0] if last else None)


# ── The report ───────────────────────────────────────────────────────────────


def dollars(x: float) -> int:
    return round(float(x) * NOTE / ladder.NOTIONAL)


def one_day(i: int, hedge: str, notes: list, accounts: list) -> desk.DeskDay | None:
    """None: no note can be marked that day."""
    p = ladder.PAIRS[i]
    alive = [
        k
        for k, n in enumerate(notes)
        if n.first <= i and (n.last is None or i <= n.last)
    ]
    marked = [accounts[k][hedge] for k in alive if i in accounts[k][hedge].daily]
    if not marked:
        return None
    actual = dollars(sum(a.daily[i][0] for a in marked))
    event = sum(a.daily[i][1] - a.daily[i][2] for a in marked)
    causes = np.sum([a.terms[i] for a in marked], axis=0)
    terms = {t: dollars(x) for t, x in zip(ladder.TERMS, causes)}
    terms["event"] = dollars(event)
    explained = sum(terms.values())
    return desk.DeskDay(
        date=p.b.date,
        since=p.a.date,
        one_session=p.one_session,
        actual=actual,
        explained=explained,
        unexplained=actual - explained,
        terms=desk.DeskTerms(**terms),
        costs=dollars(sum(accounts[k][hedge].spent[p.b.date] for k in alive)),
        notes=len(alive),
        notes_left_out=len(alive) - len(marked),
        hedge_lines_left_out=sum(a.out[i] for a in marked),
    )


def test_of(days: list[desk.DeskDay]) -> desk.DeskTest | None:
    used = [d for d in days if d.one_session]
    if len(used) < MIN_TEST_DAYS:
        return None
    x = ladder.attributed([d.actual for d in used], [d.explained for d in used])
    return desk.DeskTest(
        days=len(used),
        correlation=x["correlation"],
        min_correlation=ladder.MIN_CORRELATION,
        distance=x["distance"],
        max_distance=ladder.MAX_DISTANCE,
        passed=x["zone"] == "green",
        unexplained_share=x["unexplained"],
    )


def report(run: dict, sessions: list[date], now: datetime) -> desk.DeskReport:
    pairs, notes, accounts = run["pairs"], run["notes"], run["accounts"]
    last = pairs[-1].b
    shown = [d for d in sessions if pairs[0].a.date < d][-SHOWN:]
    at = {p.b.date: i for i, p in enumerate(pairs)}
    why: dict[date, desk.HoleReason] = {
        **{date.fromisoformat(d): "model_refused" for d in run["refused days"]},
        **{date.fromisoformat(d): "poor_fit" for d in run["misfits"]},
    }
    books = []
    for h in HEDGES:
        days, holes = [], []
        for d in shown:
            spent = dollars(sum(a[h].spent[d] for a in accounts))
            if d not in at:
                holes.append(desk.DeskHole(date=d, reason="no_quotes", costs=spent))
            elif (one := one_day(at[d], h, notes, accounts)) is not None:
                days.append(one)
            else:
                reason = why.get(d, "unstable_fit")
                holes.append(desk.DeskHole(date=d, reason=reason, costs=spent))
        costs = sum(a[h].spent[d] for a in accounts for d in shown)
        books.append(
            desk.DeskBook(
                key=h, days=days, holes=holes, test=test_of(days), costs=dollars(costs)
            )
        )
    alive = [n for n in notes if n.last is None]
    over = [(n, a) for n, a in zip(notes, accounts) if n.last is not None]
    return desk.DeskReport(
        format="quant-modeling.desk.v1",
        written_at=now,
        started=pairs[notes[0].first].a.date,
        first=shown[0],
        last=last.date,
        note_notional=NOTE,
        protection=100 * ladder.PROTECTION,
        books=books,
        notes=[note_line(n, pairs) for n in alive],
        ended=[
            desk.DeskEnded(
                issued=pairs[n.first].a.date,
                ended=pairs[n.last].b.date,
                recalled=n.recalled,
                paid=round(n.paid, 2),
                final_cash={h: dollars(a[h].cash - a[h].costs) for h in HEDGES},
            )
            for n, a in over
            if pairs[n.last].b.date >= shown[0]
        ],
        not_sold=run["unissued"],
    )


def note_line(n: ladder.Note, pairs: list) -> desk.DeskNote:
    left = [t for t in n.dates if t > pairs[-1].b.as_of]
    return desk.DeskNote(
        issued=pairs[n.first].a.date,
        ends=n.dates[-1].date(),
        next_observation=left[0].date(),
        observations_left=len(left),
        coupon=round(100 * n.coupon, 2),
        level=round(100 * pairs[-1].b.spot / n.initial, 1),
    )


def build(
    sessions: list[date],
    days: dict,
    closes: ladder.Calendar,
    workers: int,
    now: datetime,
) -> desk.DeskReport:
    kept = Kept(desk.folder() / "days")
    run = ladder.replay(sessions, days, workers, HEDGES, closes, kept)
    print(f"{kept.computed} days computed, of {len(run['pairs'])}", flush=True)
    return report(run, sessions, now)


def main() -> None:
    import psycopg
    from app import db

    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument("--workers", type=int, default=4, help="processes that compute")
    a = ap.parse_args()
    now = datetime.now(timezone.utc)
    sessions, days = [], {}
    with ProcessPoolExecutor(4) as pool:  # the connections: four at most
        for s, d in pool.map(ladder._load, range(STARTED, now.year + 1)):
            sessions += s
            days |= d
    with psycopg.connect(db._dsn()) as conn:
        conn.read_only = True
        closes = read_calendar(conn)
    desk.folder().mkdir(parents=True, exist_ok=True)
    with open(desk.folder() / "lock", "w") as lock:
        # Two runs would write over each other's drafts. Freed when the process ends.
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            sys.exit("another run is writing the report")
        out = build(sessions, days, closes, a.workers, now)
        desk.save(out)
    test = out.books[0].test
    print(
        f"report of {out.last} written: {len(out.notes)} notes alive, "
        f"{len(out.books[0].holes)} sessions of {SHOWN} without a P&L"
        + (f", {test.unexplained_share:.0%} unexplained" if test else ""),
        flush=True,
    )


if __name__ == "__main__":
    main()
