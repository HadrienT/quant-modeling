"""The same option strategy started on each day of one of its cycles.

A strategy that renews an option at its expiry trades on the days its first day
leads to: two days later, every strike and every expiry of the run is another.
This runs the request from each of these days and measures all of them over the
same closes, from the last start to the end, so that only the calendar differs.

The days are the closes of one cycle, from the run's first day: past it, a start
falls back on a calendar already run. They are neither a sample nor independent,
and their range is not a confidence interval. They are not trials of a research
family either: nothing is chosen among them (a run asked on one of these days is
one, as any run).

The data are read once, for the first start, which has all the others need.
"""

from __future__ import annotations

import time
from dataclasses import replace
from datetime import date
from statistics import median
from typing import Any, Callable, Optional

import numpy as np
import quantbacktest as qb
from pydantic import BaseModel, Field

from ..tasks import Cancelled, Task
from . import schemas as s
from .hedging import UserError
from .options import (
    OptionInputs,
    OptionStrategyRequest,
    SourceSpan,
    holds_underlying,
    read,
    run_option_script,
)

#: Starts run at most, spread over the cycle when it has more closes.
MAX_STARTS = 25
#: The cycles a window must hold: one goes to the starts, and a growth over
#: fewer than three others would say little.
MIN_CYCLES = 4


class OptionStartsData(BaseModel):
    root: str
    sources: list[SourceSpan]
    fingerprints: dict[str, str]


class OptionStartsResponse(BaseModel):
    starts: list[date] = Field(
        ..., description="The first day of each run; the first is the request's."
    )
    growth: list[float] = Field(
        ...,
        description="The growth of each run's equity from `measured_from` to "
        "`measured_to`, as a fraction.",
    )
    measured_from: date = Field(..., description="The last start.")
    measured_to: date
    cycle: int = Field(
        ..., description="The median number of closes between two openings."
    )
    lowest: float
    median: float
    highest: float
    data: OptionStartsData
    engine: s.EngineBuild
    compute_ms: float


def from_close(inputs: OptionInputs, t: int) -> OptionInputs:
    """`inputs` from their close `t` on: views, the chain is not copied."""
    day = inputs.underlying["dates"][t]

    def rest(table: dict) -> dict:
        # The readers give both tables in the order of the days.
        at = int(np.searchsorted(table["date"], day))
        return {k: v[at:] for k, v in table.items()}

    return replace(
        inputs,
        underlying={k: v[t:] for k, v in inputs.underlying.items()},
        chain=rest(inputs.chain),
        terms=rest(inputs.terms),
    )


def _cycle(raw: dict) -> int:
    """The median number of closes between two openings of a run."""
    j = raw["journal"]
    opened = sorted({d for d, e in zip(j["date"], j["event"]) if e == "opened"})
    at = np.searchsorted(raw["dates"], np.array(opened, dtype="datetime64[D]"))
    if len(at) < MIN_CYCLES:
        raise UserError(
            f"This run opens an option on {len(at)} day(s): at least {MIN_CYCLES} are "
            "needed to compare start days. Ask for a longer period."
        )
    return int(median(np.diff(at).tolist()))


def run_option_starts(
    req: OptionStrategyRequest, task: Optional[Task] = None
) -> OptionStartsResponse:
    """A pure function of its request and the stored data, as the run it
    completes."""
    from .engine import build

    started = time.perf_counter()
    report = task.report if task is not None else (lambda *_a, **_k: False)
    covered = holds_underlying(req)
    report(0.0, f"Reading the {req.root} chains")
    sources, inputs = read(req, covered)
    days = [d.astype(object) for d in inputs.underlying["dates"]]

    def run(t: int, step: str, done: Callable[[float], float]) -> Any:
        report(done(0.0), step)
        try:
            return run_option_script(
                req.script,
                from_close(inputs, t),
                progress=lambda f: report(done(float(f)), step),
                cancel=lambda: bool(task and task.cancel_requested),
            )
        except qb.Cancelled as exc:
            raise Cancelled() from exc
        except qb.Error as exc:
            raise UserError(f"Started on {days[t]}: {exc}") from exc

    first = run(0, "Running from the first day", lambda f: 0.1 + 0.05 * f)
    cycle = _cycle(first)
    if cycle < 2:
        raise UserError(
            "This strategy opens an option at every close: its first day does not "
            "set its calendar."
        )
    if len(days) < MIN_CYCLES * cycle:
        raise UserError(
            f"The period has {len(days)} closes and the strategy renews its option every "
            f"{cycle}: at least {MIN_CYCLES * cycle} are needed to compare start days."
        )
    at = np.unique(
        np.linspace(0, cycle - 1, min(cycle, MAX_STARTS)).round().astype(int)
    ).tolist()
    last, n = at[-1], len(at)
    growth = []
    for i, t in enumerate(at):
        raw = (
            first
            if t == 0
            else run(
                t,
                f"First day {i + 1} of {n}",
                lambda f, i=i: 0.15 + 0.85 * (i - 1 + f) / (n - 1),
            )
        )
        equity = np.asarray(raw["equity"], dtype=float)
        if equity[last - t] <= 0:
            raise UserError(
                f"Started on {days[t]}, the equity is not positive on {days[last]}: "
                "its growth has no meaning."
            )
        growth.append(float(equity[-1] / equity[last - t] - 1))
    return OptionStartsResponse(
        starts=[days[t] for t in at],
        growth=growth,
        measured_from=days[last],
        measured_to=days[-1],
        cycle=cycle,
        lowest=min(growth),
        median=median(growth),
        highest=max(growth),
        data=OptionStartsData(
            root=req.root,
            sources=sources,
            fingerprints={"options": inputs.fingerprint},
        ),
        engine=build(),
        compute_ms=(time.perf_counter() - started) * 1e3,
    )
