"""The trial ledger: every backtest run of a research family, append-only
(issue #623; quant-backtest ADR-014).

Why it exists. An honest deflated Sharpe ratio, reality check or haircut
needs **every** trial made on a research question (Bailey, Borwein, López de
Prado and Zhu 2014; Harvey, Liu and Zhu 2016). The engine is a pure function
and cannot keep that count; this repository runs the backtests, so it keeps
it, and `strategy_report(..., trials=...)` receives exactly what was
recorded here.

Where. This repository's own state lives on its data volume (`QM_DATA_DIR`,
`storage.py`); a key/value store of JSON files cannot refuse an overwrite, so
the ledger is a SQLite file beside it (`<QM_DATA_DIR>/backtest/
trial_ledger.sqlite3`, or `QM_TRIAL_LEDGER`). It never goes to the
data-ingest Postgres, which this repository only reads.

Append-only, twice:

- in the code: this module has no update and no delete;
- in the storage: triggers refuse every UPDATE and DELETE, and an INSERT
  that would overwrite a row (`INSERT OR REPLACE`), on every table; a trial
  of a closed family is refused by a trigger too. A trial row also carries
  the SHA-256 of the previous row and of itself (a hash chain), so that an
  edit made around the triggers (the file rewritten, a table dropped and
  rebuilt) is found by `verify()`.

Stated outside. A chain kept beside its data can be computed again by whoever
edits the file, so each row's hash is also sent to the audit trail when it is
recorded, and the last row again every day (`statements.py`, issue #856).

Owners. A family's `owner` is not the username but a random key the
account holds (`family.owner_key`, in the account's store): deleting the
account deletes that key, and the rows it leaves can no longer be tied to
anyone, while none of them is removed (GDPR art. 17 against ADR-014).

Tables (schema version 1, `PRAGMA user_version`; `_MIGRATIONS` holds one
script per version and runs the missing ones on open):

  families         a research question opened by a user
  family_closures  one row per closed family: closed is a row, not a flag
  series           a trial's return series, content-addressed (its
                   `qb.fingerprint` of dates and returns), stored once
  trials           one row per run, failed runs included
"""

from __future__ import annotations

import hashlib
import json
import os
import sqlite3
import threading
import uuid
from contextlib import contextmanager
from dataclasses import dataclass
from datetime import date, datetime, timezone
from pathlib import Path
from typing import Any, Iterator, Optional

import numpy as np
import quantbacktest as qb

from .statements import Statements

GENESIS = "0" * 64


class LedgerError(RuntimeError):
    """A request the ledger refuses (unknown or closed family, not its
    owner): the message is meant to be shown as it is."""


class UnknownFamily(LedgerError):
    pass


class ClosedFamily(LedgerError):
    pass


class NotOwner(LedgerError):
    pass


# ── Schema ───────────────────────────────────────────────────────────────────


def _append_only(table: str, key: Optional[str]) -> str:
    """Triggers that make `table` append-only in the storage itself."""
    out = f"""
CREATE TRIGGER {table}_no_update BEFORE UPDATE ON {table}
BEGIN SELECT RAISE(ABORT, 'trial ledger: {table} is append-only (no UPDATE)'); END;
CREATE TRIGGER {table}_no_delete BEFORE DELETE ON {table}
BEGIN SELECT RAISE(ABORT, 'trial ledger: {table} is append-only (no DELETE)'); END;
"""
    if key is not None:
        # INSERT OR REPLACE deletes the old row without firing a DELETE
        # trigger (unless recursive_triggers is on): refuse the insert first.
        out += f"""
CREATE TRIGGER {table}_no_replace BEFORE INSERT ON {table}
WHEN NEW.{key} IS NOT NULL AND EXISTS (SELECT 1 FROM {table} WHERE {key} = NEW.{key})
BEGIN SELECT RAISE(ABORT, 'trial ledger: {table} is append-only (row exists)'); END;
"""
    return out


_V1 = (
    """
CREATE TABLE families (
    id          TEXT PRIMARY KEY,
    owner       TEXT NOT NULL,
    name        TEXT NOT NULL,
    question    TEXT NOT NULL,
    created_at  TEXT NOT NULL
);
CREATE TABLE family_closures (
    family_id   TEXT PRIMARY KEY REFERENCES families(id),
    closed_at   TEXT NOT NULL,
    reason      TEXT NOT NULL
);
CREATE TABLE series (
    digest      TEXT PRIMARY KEY,
    periods     INTEGER NOT NULL,
    dates       BLOB NOT NULL,   -- int64 days since 1970-01-01, little-endian
    returns     BLOB NOT NULL    -- float64, little-endian, bit for bit
);
CREATE TABLE trials (
    id                   INTEGER PRIMARY KEY AUTOINCREMENT,
    family_id            TEXT NOT NULL REFERENCES families(id),
    kind                 TEXT NOT NULL,
    status               TEXT NOT NULL CHECK (status IN ('completed', 'failed')),
    strategy_fingerprint TEXT NOT NULL,
    script               TEXT NOT NULL,
    request_hash         TEXT NOT NULL,
    request              TEXT NOT NULL,
    window_start         TEXT NOT NULL,
    window_end           TEXT NOT NULL,
    series_digest        TEXT REFERENCES series(digest),
    error                TEXT,
    owner                TEXT NOT NULL,
    created_at           TEXT NOT NULL,
    previous_hash        TEXT NOT NULL,
    row_hash             TEXT NOT NULL UNIQUE,
    CHECK ((status = 'completed') = (series_digest IS NOT NULL))
);
CREATE INDEX trials_by_family ON trials (family_id, id);

CREATE TRIGGER trials_known_family BEFORE INSERT ON trials
WHEN NOT EXISTS (SELECT 1 FROM families WHERE id = NEW.family_id)
BEGIN SELECT RAISE(ABORT, 'trial ledger: no such family'); END;
CREATE TRIGGER trials_open_family BEFORE INSERT ON trials
WHEN EXISTS (SELECT 1 FROM family_closures WHERE family_id = NEW.family_id)
BEGIN SELECT RAISE(ABORT, 'trial ledger: the family is closed'); END;
CREATE TRIGGER trials_known_series BEFORE INSERT ON trials
WHEN NEW.series_digest IS NOT NULL
 AND NOT EXISTS (SELECT 1 FROM series WHERE digest = NEW.series_digest)
BEGIN SELECT RAISE(ABORT, 'trial ledger: no such series'); END;
CREATE TRIGGER closures_known_family BEFORE INSERT ON family_closures
WHEN NOT EXISTS (SELECT 1 FROM families WHERE id = NEW.family_id)
BEGIN SELECT RAISE(ABORT, 'trial ledger: no such family'); END;
"""
    + _append_only("families", "id")
    + _append_only("family_closures", "family_id")
    + _append_only("trials", "id")
    # A series is content-addressed: the same key is the same content, so a
    # second insert is skipped rather than refused.
    + """
CREATE TRIGGER series_no_update BEFORE UPDATE ON series
BEGIN SELECT RAISE(ABORT, 'trial ledger: series is append-only (no UPDATE)'); END;
CREATE TRIGGER series_no_delete BEFORE DELETE ON series
BEGIN SELECT RAISE(ABORT, 'trial ledger: series is append-only (no DELETE)'); END;
CREATE TRIGGER series_once BEFORE INSERT ON series
WHEN EXISTS (SELECT 1 FROM series WHERE digest = NEW.digest)
BEGIN SELECT RAISE(IGNORE); END;
"""
)

#: One script per schema version, in order: version n is `_MIGRATIONS[n-1]`.
_MIGRATIONS: tuple[str, ...] = (_V1,)


# ── Records ──────────────────────────────────────────────────────────────────


@dataclass(frozen=True)
class Family:
    id: str
    owner: str
    name: str
    question: str
    created_at: str
    closed_at: Optional[str]
    close_reason: Optional[str]
    trials: int
    failed: int

    @property
    def closed(self) -> bool:
        return self.closed_at is not None


@dataclass(frozen=True)
class Trial:
    id: int
    family_id: str
    kind: str
    status: str
    strategy_fingerprint: str
    script: str
    request_hash: str
    request: dict[str, Any]
    window_start: str
    window_end: str
    series_digest: Optional[str]
    error: Optional[str]
    owner: str
    created_at: str
    previous_hash: str
    row_hash: str


@dataclass(frozen=True)
class Link:
    """What a row states of itself outside the ledger (`statements.py`): no
    owner, script, request nor error."""

    id: int
    family_id: str
    kind: str
    status: str
    created_at: str
    previous_hash: str
    row_hash: str


_LINK = "id, family_id, kind, status, created_at, previous_hash, row_hash"


@dataclass(frozen=True)
class Checked:
    """What `TrialLedger.check()` found, up to the row `last`."""

    last: Optional[Link]
    first_broken_id: Optional[int]


@dataclass(frozen=True)
class Series:
    digest: str
    dates: np.ndarray  # datetime64[D]
    returns: np.ndarray  # float64


@dataclass(frozen=True)
class NewTrial:
    """What a run hands the ledger. `returns` is None for a failed run."""

    kind: str
    strategy_fingerprint: str
    script: str
    request_hash: str
    request: dict[str, Any]
    window_start: date
    window_end: date
    dates: Optional[np.ndarray] = None
    returns: Optional[np.ndarray] = None
    error: Optional[str] = None


_HASHED = (
    "family_id",
    "kind",
    "status",
    "strategy_fingerprint",
    "script",
    "request_hash",
    "request",
    "window_start",
    "window_end",
    "series_digest",
    "error",
    "owner",
    "created_at",
    "previous_hash",
)


def _row_hash(fields: dict[str, Any]) -> str:
    canonical = json.dumps(
        {k: fields[k] for k in _HASHED}, sort_keys=True, separators=(",", ":")
    )
    return hashlib.sha256(canonical.encode()).hexdigest()


def _intact(row: sqlite3.Row, previous: str) -> bool:
    try:
        return row["previous_hash"] == previous and row["row_hash"] == _row_hash(
            {k: row[k] for k in _HASHED}
        )
    except TypeError:  # a column rewritten as bytes
        return False


def _series_intact(row: Optional[sqlite3.Row]) -> bool:
    """False for a series that is gone, too: deleting a damaged one must not
    make the ledger look whole again."""
    if row is None:
        return False
    try:
        dates = np.frombuffer(row["dates"], dtype="<i8").astype("datetime64[D]")
        returns = np.frombuffer(row["returns"], dtype="<f8")
    except (TypeError, ValueError):  # truncated, or no longer bytes
        return False
    return series_digest(dates, returns) == row["digest"]


def series_digest(dates: np.ndarray, returns: np.ndarray) -> str:
    """The engine's fingerprint (SHA-256 of type, shape and bytes) of the
    dates and the returns: equal digests, equal series to the bit."""
    return qb.fingerprint(
        np.asarray(dates, dtype="datetime64[D]").astype(np.int64),
        np.asarray(returns, dtype=np.float64),
    )


def _now() -> str:
    return datetime.now(timezone.utc).isoformat(timespec="microseconds")


# ── The store ────────────────────────────────────────────────────────────────


class TrialLedger:
    def __init__(self, path: str | os.PathLike) -> None:
        self._path = Path(path)
        self._path.parent.mkdir(parents=True, exist_ok=True)
        self._lock = threading.Lock()
        self._migrate()
        self.statements = Statements(self)

    @property
    def path(self) -> Path:
        return self._path

    def _connect(self) -> sqlite3.Connection:
        conn = sqlite3.connect(self._path, timeout=10.0, isolation_level=None)
        conn.row_factory = sqlite3.Row
        conn.execute("PRAGMA foreign_keys = ON")
        conn.execute("PRAGMA busy_timeout = 10000")
        return conn

    @contextmanager
    def _write(self) -> Iterator[sqlite3.Connection]:
        """A write transaction: BEGIN IMMEDIATE takes the write lock first, so
        that reading the last row hash and appending after it is atomic even
        between processes."""
        conn = self._connect()
        try:
            conn.execute("BEGIN IMMEDIATE")
            yield conn
            conn.execute("COMMIT")
        except BaseException:
            conn.execute("ROLLBACK")
            raise
        finally:
            conn.close()

    def _migrate(self) -> None:
        with self._lock:
            conn = self._connect()
            try:
                conn.execute("PRAGMA journal_mode = WAL")
                conn.execute("BEGIN IMMEDIATE")
                version = conn.execute("PRAGMA user_version").fetchone()[0]
                if version > len(_MIGRATIONS):
                    conn.execute("ROLLBACK")
                    raise RuntimeError(
                        f"the trial ledger {self._path} has schema version "
                        f"{version}, newer than this code's {len(_MIGRATIONS)}"
                    )
                for n in range(version, len(_MIGRATIONS)):
                    for statement in _statements(_MIGRATIONS[n]):
                        conn.execute(statement)
                    conn.execute(f"PRAGMA user_version = {n + 1}")
                conn.execute("COMMIT")
            except sqlite3.Error:
                conn.execute("ROLLBACK")
                raise
            finally:
                conn.close()

    # ── Families ─────────────────────────────────────────────────────────────

    def open_family(self, owner: str, name: str, question: str) -> Family:
        family_id = uuid.uuid4().hex
        with self._lock:
            with self._write() as conn:
                conn.execute(
                    "INSERT INTO families (id, owner, name, question, created_at) "
                    "VALUES (?, ?, ?, ?, ?)",
                    (family_id, owner, name, question, _now()),
                )
        return self.family(family_id)

    def family(self, family_id: str) -> Family:
        conn = self._connect()
        try:
            row = conn.execute(_FAMILY_SQL + " WHERE f.id = ?", (family_id,)).fetchone()
        finally:
            conn.close()
        if row is None:
            raise UnknownFamily(f"No research family {family_id!r}.")
        return _family(row)

    def owned_family(self, family_id: str, owner: str) -> Family:
        """The family, if `owner` opened it: someone else's family is
        reported as unknown, as a portfolio is."""
        family = self.family(family_id)
        if family.owner != owner:
            raise UnknownFamily(f"No research family {family_id!r}.")
        return family

    def families(self, owner: str) -> list[Family]:
        conn = self._connect()
        try:
            rows = conn.execute(
                _FAMILY_SQL + " WHERE f.owner = ? ORDER BY f.created_at", (owner,)
            ).fetchall()
        finally:
            conn.close()
        return [_family(r) for r in rows]

    def close_family(self, family_id: str, owner: str, reason: str) -> Family:
        family = self.owned_family(family_id, owner)
        if family.closed:
            raise ClosedFamily(
                f"The research family {family.name!r} was closed on {family.closed_at}."
            )
        with self._lock:
            with self._write() as conn:
                conn.execute(
                    "INSERT INTO family_closures (family_id, closed_at, reason) "
                    "VALUES (?, ?, ?)",
                    (family_id, _now(), reason),
                )
        return self.family(family_id)

    # ── Trials ───────────────────────────────────────────────────────────────

    def record(self, family_id: str, owner: str, runs: list[NewTrial]) -> list[int]:
        """Append one row per run, in one transaction: a validation grid is
        recorded whole or not at all. Returns the new rows' ids. Once they are
        committed, each is stated to the audit trail; that never raises."""
        family = self.owned_family(family_id, owner)
        if family.closed:
            raise ClosedFamily(
                f"The research family {family.name!r} is closed: it takes no "
                "new trial. Open another family for a new question."
            )
        ids: list[int] = []
        with self._lock:
            with self._write() as conn:
                last = conn.execute(
                    "SELECT row_hash FROM trials ORDER BY id DESC LIMIT 1"
                ).fetchone()
                previous = last[0] if last else GENESIS
                for run in runs:
                    digest = None
                    if run.returns is not None:
                        dates = np.asarray(run.dates, dtype="datetime64[D]")
                        returns = np.asarray(run.returns, dtype=np.float64)
                        if dates.shape != returns.shape or dates.ndim != 1:
                            raise ValueError("a trial's dates and returns differ")
                        digest = series_digest(dates, returns)
                        conn.execute(
                            "INSERT INTO series (digest, periods, dates, returns) "
                            "VALUES (?, ?, ?, ?)",
                            (
                                digest,
                                len(returns),
                                dates.astype("<i8").tobytes(),
                                returns.astype("<f8").tobytes(),
                            ),
                        )
                    fields = dict(
                        family_id=family_id,
                        kind=run.kind,
                        status="completed" if digest else "failed",
                        strategy_fingerprint=run.strategy_fingerprint,
                        script=run.script,
                        request_hash=run.request_hash,
                        request=json.dumps(run.request, sort_keys=True),
                        window_start=run.window_start.isoformat(),
                        window_end=run.window_end.isoformat(),
                        series_digest=digest,
                        error=run.error,
                        owner=owner,
                        created_at=_now(),
                        previous_hash=previous,
                    )
                    fields["row_hash"] = previous = _row_hash(fields)
                    cursor = conn.execute(
                        f"INSERT INTO trials ({', '.join(fields)}) "
                        f"VALUES ({', '.join('?' for _ in fields)})",
                        tuple(fields.values()),
                    )
                    ids.append(int(cursor.lastrowid))
        if ids:
            self.statements.recorded(ids[0])
        return ids

    def trials(self, family_id: str, up_to: Optional[int] = None) -> list[Trial]:
        """The family's trials in the order they were made; `up_to`: only
        those recorded up to that row (a replay sees the ledger as it was)."""
        sql = "SELECT * FROM trials WHERE family_id = ?"
        args: tuple = (family_id,)
        if up_to is not None:
            sql += " AND id <= ?"
            args += (up_to,)
        conn = self._connect()
        try:
            rows = conn.execute(sql + " ORDER BY id", args).fetchall()
        finally:
            conn.close()
        return [_trial(r) for r in rows]

    def series(self, digests: list[str]) -> dict[str, Series]:
        if not digests:
            return {}
        conn = self._connect()
        try:
            rows = conn.execute(
                "SELECT digest, dates, returns FROM series WHERE digest IN "
                f"({', '.join('?' for _ in digests)})",
                tuple(digests),
            ).fetchall()
        finally:
            conn.close()
        return {
            r["digest"]: Series(
                digest=r["digest"],
                dates=np.frombuffer(r["dates"], dtype="<i8").astype("datetime64[D]"),
                returns=np.frombuffer(r["returns"], dtype="<f8").copy(),
            )
            for r in rows
        }

    # ── What is stated outside (`statements.py`) ─────────────────────────────

    def links(self, after: int) -> list[Link]:
        """The rows recorded after row `after`, in order."""
        return self._links("WHERE id > ? ORDER BY id", (after,))

    def link(self, trial_id: int) -> Optional[Link]:
        return next(iter(self._links("WHERE id = ?", (trial_id,))), None)

    def last_link(self, up_to: Optional[int] = None) -> Optional[Link]:
        """The last row, or the last one not after row `up_to`."""
        where, args = ("", ()) if up_to is None else ("WHERE id <= ? ", (up_to,))
        return next(iter(self._links(f"{where}ORDER BY id DESC LIMIT 1", args)), None)

    def _links(self, where: str, args: tuple) -> list[Link]:
        conn = self._connect()
        try:
            rows = conn.execute(f"SELECT {_LINK} FROM trials {where}", args).fetchall()
        finally:
            conn.close()
        return [Link(*r) for r in rows]

    def verify(self) -> Optional[int]:
        """The id of the first trial that does not hold: its hash, its link to
        the row before, or its stored series, damaged or missing. 0 when the
        only fault is a damaged series no trial uses; None when all holds."""
        return self.check().first_broken_id

    def check(self, after: Optional[Checked] = None) -> Checked:
        """`verify()`, with the last row it covers. `after`: only the rows
        recorded since that check. Rows and series are read one at a time, in
        one read transaction, which in WAL mode holds up no writer."""
        last = after.last if after else None
        broken = after.first_broken_id if after else None
        bad = [broken] if broken else []
        conn = self._connect()
        # A byte that is no longer text must be a broken row, not an error.
        conn.text_factory = lambda raw: raw.decode("utf-8", "replace")
        try:
            conn.execute("BEGIN")
            holder: dict[str, int] = {}  # series → the first trial that has it
            chain_holds = True
            for row in conn.execute(
                "SELECT * FROM trials WHERE id > ? ORDER BY id",
                (last.id if last else -(2**63),),
            ):
                if chain_holds and not _intact(row, last.row_hash if last else GENESIS):
                    chain_holds = False
                    bad.append(int(row["id"]))
                if row["series_digest"] is not None:
                    holder.setdefault(row["series_digest"], int(row["id"]))
                last = Link(*(row[k] for k in _LINK.split(", ")))
            unused: list[str] = []
            if after is None:
                stored = conn.execute("SELECT digest FROM series").fetchall()
                unused = [r["digest"] for r in stored if r["digest"] not in holder]
            for digest in [*holder, *unused]:
                series = conn.execute(
                    "SELECT digest, dates, returns FROM series WHERE digest = ?",
                    (digest,),
                ).fetchone()
                if not _series_intact(series):
                    if digest in holder:
                        bad.append(holder[digest])
                    else:
                        broken = 0
        finally:
            conn.close()
        return Checked(last, min(bad) if bad else broken)


_FAMILY_SQL = """
SELECT f.id, f.owner, f.name, f.question, f.created_at,
       c.closed_at, c.reason AS close_reason,
       (SELECT COUNT(*) FROM trials t WHERE t.family_id = f.id) AS trials,
       (SELECT COUNT(*) FROM trials t
         WHERE t.family_id = f.id AND t.status = 'failed') AS failed
FROM families f LEFT JOIN family_closures c ON c.family_id = f.id
"""


def _family(row: sqlite3.Row) -> Family:
    return Family(**{k: row[k] for k in row.keys()})


def _trial(row: sqlite3.Row) -> Trial:
    fields = {k: row[k] for k in row.keys()}
    fields["request"] = json.loads(fields["request"])
    return Trial(**fields)


def _statements(script: str) -> list[str]:
    """A migration script split into statements, triggers kept whole."""
    out, buffer = [], ""
    for line in script.splitlines(keepends=True):
        buffer += line
        if sqlite3.complete_statement(buffer):
            if buffer.strip():
                out.append(buffer.strip())
            buffer = ""
    if buffer.strip():
        raise ValueError(f"incomplete statement in a migration: {buffer!r}")
    return out


# ── The instance ─────────────────────────────────────────────────────────────

_INSTANCE: Optional[TrialLedger] = None
_INSTANCE_LOCK = threading.Lock()


def default_path() -> Path:
    explicit = os.getenv("QM_TRIAL_LEDGER")
    if explicit:
        return Path(explicit)
    return (
        Path(os.getenv("QM_DATA_DIR", "./data")) / "backtest" / "trial_ledger.sqlite3"
    )


def get_ledger() -> TrialLedger:
    global _INSTANCE
    with _INSTANCE_LOCK:
        if _INSTANCE is None:
            _INSTANCE = TrialLedger(default_path())
        return _INSTANCE


def set_ledger_for_testing(ledger: Optional[TrialLedger]) -> None:
    global _INSTANCE
    _INSTANCE = ledger
