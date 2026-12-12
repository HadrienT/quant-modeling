"""A library product's schedule, given by explicit dates or by a regular
interval (blueprint/wp/36-term-sheet-schedules.md, lot 1).

A template of `product_library/` is a list of events, each headed by a line
at the start of a line:

    2027-01-04                              one date
    2027-03-04  2027-06-04  2027-09-06      a list of dates, one body
    schedule(2027-02-04, 2027-12-04, 1M, US, F)   a regular interval

The first event is the product's **start** (its levels struck there), the
last its **end**. In between, a **schedule** (a `schedule()` line or a list
of dates) repeats one body on every date, and a **written date** holds a
body of its own (an autocall's yearly call dates, each with its coupon).

A term sheet may then give, on top of the template's terms:

- `end`: the last date, the dates in between stretched in proportion
  (product_templates.stretch), as the maturity in years already does;
- `observation_frequency`: the tenor of every schedule() line ("1W", "1M");
- `observation_dates`: the dates of the template's one schedule, written
  out (they replace the schedule() line or the list);
- `event_dates`: the written dates, one for one, in order.

`apply` writes these into a script whose dates are already absolute (moved
to their start). Every date it is given lies strictly between the start and
the end; a malformed schedule is a ValueError, which the API answers 422.
"""

from __future__ import annotations

import calendar
import re
from dataclasses import dataclass
from datetime import date, timedelta
from typing import List, Optional, Tuple

_ISO = r"\d{4}-\d{2}-\d{2}"
_DATES_LINE = re.compile(rf"^({_ISO})((?:[ \t]+{_ISO})*)[ \t]*$")
_SCHEDULE_LINE = re.compile(
    rf"^schedule\(({_ISO}), ({_ISO}), (\w+), (\w+), (\w+)\)[ \t]*$"
)
_TENOR = re.compile(r"^[1-9]\d{0,2}[DWMY]$")


@dataclass(frozen=True)
class Schedule:
    """What a term sheet says of the dates, beyond the template's own."""

    end: Optional[date] = None
    observation_frequency: Optional[str] = None
    observation_dates: Tuple[date, ...] = ()
    event_dates: Tuple[date, ...] = ()

    def is_empty(self) -> bool:
        return (
            self.end is None
            and self.observation_frequency is None
            and not self.observation_dates
            and not self.event_dates
        )


@dataclass(frozen=True)
class Event:
    line: int  # index in script.splitlines()
    kind: str  # "date", "dates" or "schedule"
    dates: Tuple[date, ...]  # the date, the list, or (first, last) of a schedule
    tenor: Optional[str] = None


@dataclass(frozen=True)
class Layout:
    """The dates a template is made of, by role."""

    start: date
    end: date
    schedules: Tuple[Event, ...]  # schedule() lines and lists of dates in between
    written: Tuple[Event, ...]  # single dates in between

    @property
    def frequency(self) -> Optional[str]:
        """The tenor of the schedule() lines, when they all share one."""
        tenors = {e.tenor for e in self.schedules if e.kind == "schedule"}
        return tenors.pop() if len(tenors) == 1 else None


def events(script: str) -> List[Event]:
    out: List[Event] = []
    for i, line in enumerate(script.splitlines()):
        if (m := _DATES_LINE.match(line)) is not None:
            ds = tuple(date.fromisoformat(d) for d in re.findall(_ISO, line))
            out.append(Event(i, "date" if len(ds) == 1 else "dates", ds))
        elif (m := _SCHEDULE_LINE.match(line)) is not None:
            first, last, tenor = m.group(1), m.group(2), m.group(3)
            out.append(
                Event(
                    i,
                    "schedule",
                    (date.fromisoformat(first), date.fromisoformat(last)),
                    tenor,
                )
            )
    return out


def layout(script: str) -> Layout:
    ev = events(script)
    if len(ev) < 2 or ev[0].kind != "date" or ev[-1].kind != "date":
        raise ValueError(
            "a library script starts and ends on a single date (its start and its end)"
        )
    middle = ev[1:-1]
    return Layout(
        start=ev[0].dates[0],
        end=ev[-1].dates[0],
        schedules=tuple(e for e in middle if e.kind != "date"),
        written=tuple(e for e in middle if e.kind == "date"),
    )


def check(lay: Layout, s: Schedule, slug: str) -> None:
    """The schedule fits the template: what it replaces exists in it."""
    if s.observation_frequency is not None and s.observation_dates:
        raise ValueError(
            "give the observations either as a frequency or as dates, not both"
        )
    if s.observation_frequency is not None:
        if not _TENOR.match(s.observation_frequency):
            raise ValueError(
                f"observation_frequency '{s.observation_frequency}' is not a tenor "
                "such as 1D, 1W, 2W, 1M, 3M, 6M or 1Y"
            )
        if not any(e.kind == "schedule" for e in lay.schedules):
            raise ValueError(
                f"'{slug}' observes on no regular interval: it has no frequency to set"
            )
    if s.observation_dates and len(lay.schedules) != 1:
        raise ValueError(
            f"'{slug}' has {len(lay.schedules)} observation schedules; "
            "observation_dates replaces exactly one"
            if lay.schedules
            else f"'{slug}' has no observation schedule to give dates for"
        )
    if s.event_dates and len(s.event_dates) != len(lay.written):
        raise ValueError(
            f"'{slug}' has {len(lay.written)} dated events between its start and "
            f"its end; event_dates gives {len(s.event_dates)}"
        )


def _inside(ds: Tuple[date, ...], start: date, end: date, what: str) -> None:
    for d in ds:
        if not start < d < end:
            raise ValueError(
                f"{what}: {d} is not strictly between the start {start} and the end {end}"
            )


def apply(script: str, s: Schedule, slug: str, part: bool = False) -> str:
    """The script with the schedule written in. Its dates are absolute
    (already moved to the start); `end`, when given, is already where the
    stretch put the last date, and is set here to the day.

    `part`: one of the product's signed parts (product_templates.render_parts),
    checked against the product already; a part without observations or
    written dates (a sure payment) takes the end alone."""
    if s.is_empty():
        return script
    lay = layout(script)
    if part:
        s = Schedule(
            end=s.end,
            observation_frequency=s.observation_frequency if lay.schedules else None,
            observation_dates=s.observation_dates if lay.schedules else (),
            event_dates=s.event_dates if lay.written else (),
        )
    check(lay, s, slug)
    lines = script.splitlines()
    end = s.end or lay.end
    if s.end is not None:
        if not s.end > lay.start:
            raise ValueError(f"the end {s.end} is not after the start {lay.start}")
        last = events(script)[-1]
        lines[last.line] = s.end.isoformat()
    if s.observation_frequency is not None:
        for e in lay.schedules:
            if e.kind == "schedule":
                lines[e.line] = re.sub(
                    r"^(schedule\([^,]+, [^,]+, )\w+",
                    lambda m: m.group(1) + s.observation_frequency,
                    lines[e.line],
                )
    if s.observation_dates:
        ds = tuple(sorted(set(s.observation_dates)))
        _inside(ds, lay.start, end, "observation_dates")
        lines[lay.schedules[0].line] = "  ".join(d.isoformat() for d in ds)
    if s.event_dates:
        ds = tuple(s.event_dates)
        if any(b <= a for a, b in zip(ds, ds[1:])):
            raise ValueError("event_dates must be strictly increasing")
        _inside(ds, lay.start, end, "event_dates")
        for e, d in zip(lay.written, ds):
            lines[e.line] = d.isoformat()
    # every schedule() must still lie inside (start, end): a frequency or an
    # end that leaves one outside is refused, not clipped
    for e in events("\n".join(lines)):
        if e.kind == "schedule" and not (lay.start < e.dates[0] <= e.dates[1] < end):
            raise ValueError(
                f"the observation interval {e.dates[0]} to {e.dates[1]} does not lie "
                f"between the start {lay.start} and the end {end}"
            )
    return "\n".join(lines) + ("\n" if script.endswith("\n") else "")


def _back(d: date, tenor: str, k: int) -> date:
    """`d` less k tenors, as the C++ Schedule steps back from its
    termination date (market/schedule.cpp, raw_backward): from the anchor,
    the day clamped to the month's length."""
    n, unit = int(tenor[:-1]) * k, tenor[-1]
    if unit == "D":
        return d - timedelta(days=n)
    if unit == "W":
        return d - timedelta(weeks=n)
    months = d.year * 12 + d.month - 1 - n * (12 if unit == "Y" else 1)
    y, m = divmod(months, 12)
    return date(y, m + 1, min(d.day, calendar.monthrange(y, m + 1)[1]))


#: a tenor's length in days, on average
_TENOR_DAYS = {"D": 1.0, "W": 7.0, "M": 30.44, "Y": 365.25}


def _generated(line: str, first: date) -> List[date]:
    """The dates a schedule() line generates (the C++ Schedule: business days
    adjusted, holidays included)."""
    import quantmodeling as qm

    seen = qm.validate_script(
        line.strip() + "\n    x = 1\n", (first - timedelta(days=1)).isoformat()
    )["events"]
    return [date.fromisoformat(x["date"]) for x in seen]


def snap(script: str) -> str:
    """Every schedule() that would observe twice, days apart, moved onto
    its grid. The C++ generates the dates backward from the last one, then
    adds the first: a first date off that grid -- where a stretch of the
    product's length or a new frequency leaves it -- makes a stub, a first
    period shorter than 80 % of a tenor (a three-year quarterly autocall
    observed on two consecutive days; a February under a monthly tenor is
    not one). Its first date then moves
    to the nearest grid date after the event before it; a schedule with no
    stub is left as it is."""
    lines = script.splitlines()
    before = date.min
    for e in events(script):
        if e.kind == "schedule":
            first, last = e.dates
            short = 0.8 * int(e.tenor[:-1]) * _TENOR_DAYS[e.tenor[-1]]
            ds = _generated(lines[e.line], first)
            if len(ds) > 2 and (ds[1] - ds[0]).days < short:
                grid, k = [], 1
                while (g := _back(last, e.tenor, k)) > before:
                    grid.append(g)
                    if g < first:
                        break
                    k += 1
                if grid:
                    best = min(grid, key=lambda g: abs((g - first).days))
                    lines[e.line] = lines[e.line].replace(
                        first.isoformat(), best.isoformat(), 1
                    )
        before = e.dates[-1]
    return "\n".join(lines) + ("\n" if script.endswith("\n") else "")


def describe(script: str) -> dict:
    """The template's dates by role, for the site's form."""
    lay = layout(script)
    return {
        "observation_schedules": len(lay.schedules),
        "observation_frequency": lay.frequency,
        "event_dates": len(lay.written),
    }
