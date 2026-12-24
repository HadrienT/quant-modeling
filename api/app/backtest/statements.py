"""The trial ledger's rows, stated to the audit trail: `backtest.trial`
(issue #856; quant-platform contract §7 and its ADR-023).

The ledger's hash chain (`ledger.py`) finds an edit that forgets the hashes,
not a file rewritten with its chain. A hash copied where this service cannot
change it does, and a row's hash covers every row before it. So a row is
stated when it is recorded, and the last one again at each start and twice a
day, with what `verify()` answers. The platform compares the statements.

**The ledger is its own outbox.** Its rows are durable and in order; what is
missing to resend a statement lost in a crash is how far they went. That is
the *cursor*, `<ledger>.stated.json` beside the file: the last row up to which
every statement is safe, acknowledged by Kafka or written to the spool. Each
pass states the rows after it. A row stated twice is one row for the platform,
so a doubt is always settled by stating it again. Without a usable cursor (the
first start of this code, a file lost) nothing older is stated: the next head
commits to all of it.

Order: one pass at a time, each stating the rows from the last one on, so the
rows leave in the ledger's order even when two runs finish together. A pass
runs after the ledger's commit, outside its transaction, and never raises: a
row it could not state waits for the next pass.

Several API processes on one ledger would each state heads, and might state a
row twice: more events, no contradiction. Production runs one.
"""

from __future__ import annotations

import json
import os
import threading
from collections import deque
from typing import TYPE_CHECKING, Any, Optional

from ..audit import emit
from ..audit.payloads import TrialPayload
from ..logging_utils import get_logger

if TYPE_CHECKING:
    from .ledger import Link, TrialLedger

#: The contract asks for a head at least every 24 hours: at half of that, one
#: missed pass does not break it.
HEAD_EVERY_S = 12 * 3600.0
#: After a pass that failed (a locked or unreadable file).
RETRY_S = 15 * 60.0

#: Before the first row: the place of a cursor on an empty ledger.
_START = (0, "0" * 64)


def payload(row: Link, reason: str, first_broken_id: Optional[int] = None):
    return TrialPayload(
        reason=reason,
        trial_id=row.id,
        family_id=row.family_id if row.status == "completed" else None,
        kind=row.kind,
        status=row.status,
        recorded_at=row.created_at,
        previous_hash=row.previous_hash,
        row_hash=row.row_hash,
        first_broken_id=first_broken_id,
    )


class Statements:
    """What one ledger has stated. A row is known by its id and its hash: the
    ids of a file cut short are used again."""

    def __init__(self, ledger: TrialLedger) -> None:
        self._ledger = ledger
        self._path = ledger.path.with_name(f"{ledger.path.stem}.stated.json")
        #: One pass at a time. The delivery callbacks do not take it: Kafka's
        #: run in another thread, the spool's inside the pass.
        self._pass = threading.Lock()
        #: The last row handed to the transport; None until the first pass.
        self._handed: Optional[tuple[int, str]] = None
        #: Rows up to this one are stated as `resent`, the next as `recorded`.
        self._resent_up_to = 0
        self._cursor_lock = threading.Lock()
        self._cursor = _START
        self._waiting: deque[tuple[int, str]] = deque()  # handed, in order
        self._safe: set[tuple[int, str]] = set()  # those of them that are safe

    # ── Passes ───────────────────────────────────────────────────────────────

    def recorded(self, first_id: int) -> None:
        """States the rows just committed, from `first_id` on."""
        try:
            with self._pass:
                self._state_new(before=first_id - 1)
        except Exception:  # noqa: BLE001 -- the run stands without its statement
            get_logger().exception("trial ledger: rows not stated yet")

    def head(self, stopping: Optional[threading.Event] = None) -> None:
        """Checks the ledger, then states its last row. Raises when the file
        cannot be read: no head is then the truth, the platform sees silence."""
        checked = self._ledger.check()  # seconds on a long ledger: outside the lock
        with self._pass:
            if stopping is not None and stopping.is_set():
                return
            try:
                self._state_again()
                last = self._ledger.last_link()
                self._state_new(before=last.id if last else 0)
            except Exception:  # noqa: BLE001 -- a damaged row must not hide the head
                get_logger().exception("trial ledger: rows not stated yet")
            checked = self._ledger.check(after=checked)  # rows added meanwhile
            if checked.first_broken_id is not None:
                get_logger().error(
                    "trial ledger: it does not verify, first at row %d",
                    checked.first_broken_id,
                )
            if checked.last is not None:
                emit(
                    "backtest.trial",
                    payload(checked.last, "head", checked.first_broken_id),
                    anonymous=True,
                )

    def _state_again(self) -> None:
        """Back to the cursor, when statements were handed over and never
        known to be safe."""
        with self._cursor_lock:
            if self._waiting:
                assert self._handed is not None
                self._resent_up_to = self._handed[0]
                self._handed = self._cursor
                self._waiting.clear()
                self._safe.clear()

    def _state_new(self, before: int) -> None:
        """States every row after the last one handed over. `before`: where to
        begin when that is not known."""
        if self._handed is None:
            self._begin_at(self._read_cursor(), before)
        elif not self._holds(self._handed):
            get_logger().error(
                "trial ledger: row %d is no longer the one stated", self._handed[0]
            )
            self._begin_at(None, before)
        assert self._handed is not None
        for row in self._ledger.links(after=self._handed[0]):
            key = (row.id, row.row_hash)
            reason = "resent" if row.id <= self._resent_up_to else "recorded"
            with self._cursor_lock:
                self._waiting.append(key)
            self._handed = key
            emit(
                "backtest.trial",
                payload(row, reason),
                anonymous=True,
                on_settled=lambda kept, key=key: self._settle(key, kept),
            )

    def _begin_at(self, cursor: Optional[tuple[int, str]], before: int) -> None:
        self._resent_up_to = before
        if cursor is None:
            row = self._ledger.last_link(up_to=before)
            cursor = (row.id, row.row_hash) if row else _START
        self._handed = cursor
        with self._cursor_lock:
            self._waiting.clear()
            self._safe.clear()
            self._cursor = cursor
            self._write_cursor()

    def _holds(self, key: tuple[int, str]) -> bool:
        if key == _START:
            return True
        row = self._ledger.link(key[0])
        return row is not None and row.row_hash == key[1]

    # ── The cursor ───────────────────────────────────────────────────────────

    def _settle(self, key: tuple[int, str], kept: bool) -> None:
        """A statement's fate, told by the transport. The cursor passes a row
        only when it and all those before it are safe: a dropped one holds it
        back, until the next head states it again."""
        with self._cursor_lock:
            if not kept or key not in self._waiting:
                return
            self._safe.add(key)
            moved = False
            while self._waiting and self._waiting[0] in self._safe:
                self._cursor, moved = self._waiting.popleft(), True
                self._safe.remove(self._cursor)
            if moved:
                self._write_cursor()

    def _write_cursor(self) -> None:
        partial = self._path.with_suffix(".tmp")
        try:
            partial.write_text(
                json.dumps({"trial_id": self._cursor[0], "row_hash": self._cursor[1]})
            )
            os.replace(partial, self._path)
        except OSError as exc:  # rows are then stated twice, never skipped
            get_logger().error("trial ledger: cursor not written: %s", exc)

    def _read_cursor(self) -> Optional[tuple[int, str]]:
        """None when there is none, or when it names a row this ledger does not
        hold: the file was cut or replaced, and what it says is stated as it
        is, for the platform to contradict."""
        try:
            stored: Any = json.loads(self._path.read_text())
            key = (int(stored["trial_id"]), str(stored["row_hash"]))
            holds = self._holds(key)
        except FileNotFoundError:
            return None
        except (OSError, ValueError, KeyError, TypeError, OverflowError) as exc:
            get_logger().error("trial ledger: unreadable cursor: %s", exc)
            return None
        if holds:
            return key
        get_logger().error("trial ledger: the cursor's row %d is not in it", key[0])
        return None


# ── The thread ───────────────────────────────────────────────────────────────

_stop = threading.Event()
_thread: Optional[threading.Thread] = None


def _run(stopping: threading.Event) -> None:
    from .ledger import get_ledger

    while not stopping.is_set():
        wait = HEAD_EVERY_S
        try:
            get_ledger().statements.head(stopping)
        except Exception:  # noqa: BLE001 -- the thread must survive
            get_logger().exception("trial ledger: its last row was not stated")
            wait = RETRY_S
        stopping.wait(wait)


def start() -> None:
    global _stop, _thread
    if _thread is not None and _thread.is_alive():
        return
    _stop = threading.Event()  # its own, so that an old thread stays stopped
    _thread = threading.Thread(
        target=_run, args=(_stop,), name="trial-ledger-statements", daemon=True
    )
    _thread.start()


def stop() -> None:
    global _thread
    _stop.set()
    if _thread is not None:
        _thread.join(timeout=5)
        _thread = None
