"""States given rows of the trial ledger again (issue #856).

    docker exec quant-modeling python -m api.app.backtest.resend 41 43-45

For a `missing_event` or `run_cites_unknown_row` finding of quant-platform's
trial ledger check, when the event is not in the spool either. The rows are
read from the ledger as they are, no hash is computed again: a row changed
since cannot pass for the one that was lost.

This process speaks to no broker. It leaves the events in the spool, whole,
and the running API sends them within about 30 seconds (or at its next start).
With `QM_AUDIT_SINK=spool` they wait there, as every event does.
"""

from __future__ import annotations

import sys
from typing import Optional

from ..audit.envelope import Event
from ..audit.sinks import SpoolSink, spool_dir
from . import ledger as lg
from .statements import payload


def _ids(words: list[str]) -> list[int]:
    out: set[int] = set()
    for word in words:
        first, _, last = word.partition("-")
        numbers = range(int(first), int(last or first) + 1)
        if not numbers or numbers[0] < 1:
            raise ValueError(word)
        out.update(numbers)
    return sorted(out)


def main(argv: Optional[list[str]] = None) -> int:
    words = sys.argv[1:] if argv is None else argv
    try:
        ids = _ids(words)
    except ValueError:
        ids = []
    if not ids:
        print("usage: python -m api.app.backtest.resend ROW [ROW | FIRST-LAST ...]")
        return 2
    path = lg.default_path()
    if not path.exists():  # opening it would create an empty one
        print(f"no trial ledger at {path}")
        return 1
    ledger = lg.TrialLedger(path)
    rows = [ledger.link(i) for i in ids]
    unknown = [i for i, row in zip(ids, rows) if row is None]
    if unknown:
        print(f"nothing sent: not in the ledger: {unknown}")
        return 1
    events = [
        Event.create("backtest.trial", payload(row, "resent")) for row in rows if row
    ]
    left = SpoolSink(spool_dir()).drop_off(events)
    print(f"{len(events)} row(s) left in {left}, sent once the API's sink is kafka")
    return 0


if __name__ == "__main__":
    sys.exit(main())
