"""The past fixings of a script: its event dates fixed on the underlying's
stored closes (blueprint/wp/36-term-sheet-schedules.md, D3).

One rule for every caller, the Pricing page and the portfolio's daily marks:
an event takes the last stored close **on or before** its date (a date the
exchange was shut takes the close before it, and is counted as `stale`); a
date with no close on or before it is an explicit error naming the ticker
and the date, with no substitute. The closes come only from the
`data-ingest` database (CLAUDE.md, market data).
"""

from __future__ import annotations

import bisect
from dataclasses import dataclass, field
from datetime import date, timedelta
from typing import Dict, Iterable, List, Optional, Protocol, Tuple


class MissingFixing(ValueError):
    """A past event with no stored close on or before its date."""


class Closes(Protocol):
    def at(self, d: date) -> Optional[Tuple[date, float]]: ...


class OnOrBefore:
    """A dated series with on-or-before lookup."""

    def __init__(self, rows: Iterable[Tuple[date, float]]):
        rows = sorted(rows, key=lambda r: r[0])
        self.dates = [d for d, _ in rows]
        self.values = [v for _, v in rows]

    def at(self, d: date) -> Optional[Tuple[date, float]]:
        i = bisect.bisect_right(self.dates, d) - 1
        return (self.dates[i], self.values[i]) if i >= 0 else None

    def __bool__(self) -> bool:
        return bool(self.dates)


@dataclass
class Fixed:
    """The fixings of a script's past events."""

    #: ISO date -> [close], as qm.price_script's historical_fixings
    fixings: Dict[str, List[float]] = field(default_factory=dict)
    #: (event date, close) in date order
    done: List[Tuple[date, float]] = field(default_factory=list)
    #: events that took an earlier day's close (their date had none)
    stale: int = 0


def from_closes(
    dates: Iterable[date], until: date, closes: Closes, ticker: str
) -> Fixed:
    """The events of `dates` on or before `until`, each fixed on the last
    close on or before it."""
    out = Fixed()
    for d in sorted(set(dates)):
        if d > until:
            break
        got = closes.at(d)
        if got is None:
            raise MissingFixing(
                f"no stored close for {ticker} on or before the fixing of "
                f"{d.isoformat()}"
            )
        out.stale += got[0] != d
        out.fixings[d.isoformat()] = [float(got[1])]
        out.done.append((d, float(got[1])))
    return out


def stored(ticker: str, since: date) -> OnOrBefore:
    """The ticker's stored closes from `since` on (the database's)."""
    from . import db

    return OnOrBefore(db.price_history(ticker, since))


def close_on(ticker: str, day: date) -> Optional[float]:
    """The stored close of `day`, or of the last day before it with one
    (a week back at most): the level a product struck that day reads."""
    got = stored(ticker, day - timedelta(days=10)).at(day)
    return None if got is None else float(got[1])
