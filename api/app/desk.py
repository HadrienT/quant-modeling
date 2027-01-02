"""The evening report of the exotic desk (WP 40 section 16), for the `/desk` page.

A simulated desk sells one autocallable a month on the S&P 500 and hedges the
ladder on stored closes. `scripts/desk_report.py` replays it after each close, outside
the API, and writes one file on the data volume; this module holds its format,
reads it and says when it is late. Nothing is priced here. A file that is absent or
of another format is an error the page shows, never an empty report.

Amounts are whole dollars: rounded first and summed after, so that the lines of a
day add up to it exactly.
"""

from __future__ import annotations

import os
from datetime import date, datetime, timedelta, timezone
from pathlib import Path
from typing import Literal

from pydantic import BaseModel, Field, FiniteFloat, ValidationError

from .schemas import MethodologySection

#: The report is rewritten after every session, Tuesday to Saturday: a weekend and a
#: holiday make four days.
LATE_AFTER = timedelta(days=4, hours=12)
#: Closes arrive the morning after: a long weekend and that morning.
OLD_AFTER = timedelta(days=5)

BookKey = Literal["vega", "spot"]
HoleReason = Literal["no_quotes", "model_refused", "poor_fit", "unstable_fit"]


METHODOLOGY: list[tuple[str, list[str]]] = [
    (
        "The book",
        [
            "Simulated: nothing is traded. On the first usable close of each month since "
            "January 2024 the desk sells one autocallable on the S&P 500, for two years. "
            "Every six months it is recalled if the index is at or above its level at "
            "issue, and then pays its notional plus one coupon a half-year elapsed. "
            "Never recalled, it pays its notional at the end if the index is at or above "
            "70 % of that level, and falls with the index below it.",
            "The coupon is the one that makes the note worth its notional at issue: the "
            "desk takes no margin, so its expected result is zero before costs. A month "
            "where the model gives no coupon has no note, and the notes panel counts them.",
        ],
    ),
    (
        "The marks",
        [
            "No market quotes these notes: they are worth what a model says. The model is "
            "a local volatility fitted each day to S&P 500 option quotes (ThetaData, "
            "17:15 New York, which reach the site the morning after), reduced to seven "
            "vols at each of five maturities.",
            "A day the fit misses the quotes by more than 1 point of vol has no P&L here, "
            "and a note whose value or vega jumps with the fit is left out of the day. "
            "Both are shown. They are the harder days, so the unexplained share of the "
            "days that remain is probably lower than it would be over all of them.",
        ],
    ),
    (
        "The hedge",
        [
            "One with a forward alone, set every session to cancel the book's sensitivity to "
            "the index; the other with one option near the money a note as well, set every "
            "month to cancel its vega. Over 2010 to 2026, the same replay could not "
            "tell the two apart by the spread of the cash left at the end of the notes, "
            "costs included.",
            "Costs are the quoted half-spread of each option traded and 0.25 bp of the "
            "forward's notional. They are beside the P&L, not in it.",
        ],
    ),
    (
        "The explain",
        [
            "Each morning's P&L is the value at one close less the value at the one before, "
            "the position held still. It is explained by the sensitivities of the "
            "first close times the moves of the market. Volatility is the move of the surface: "
            "the strikes sliding along it, its level, its slope, the rest of its shape, and the "
            "cross effects. An observation date has its own line, which is a full "
            "revaluation rather than a sensitivity.",
            "Unexplained is what is left. It is never spread over the other lines.",
            "The attribution test is the one of the Basel framework (MAR32): the rank correlation "
            "of the two series above 0.80, and the distance between their distributions "
            "below 0.09. It does not look at the size of the gap: a book can pass "
            "it with half of its P&L unexplained, hence the share shown beside it.",
        ],
    ),
]


class DeskUnavailable(RuntimeError):
    pass


class DeskTerms(BaseModel):
    """The explained P&L by cause, dollars."""

    theta: int
    delta: int
    gamma: int
    vega_roll: int
    vega_level: int
    vega_skew: int
    vega_curvature: int
    vanna: int
    volga: int
    rate: int
    dividend: int
    event: int = Field(
        description="What an observation date moved beyond the greeks of the day before."
    )


class DeskDay(BaseModel):
    date: date
    since: date = Field(description="The close the P&L starts from.")
    one_session: bool = Field(description="False: it spans closes that are missing.")
    actual: int
    explained: int
    unexplained: int = Field(description="actual - explained")
    terms: DeskTerms
    costs: int = Field(
        description="Of the trades that set the day's hedge, and of those that close "
        "the hedge of a note that ends. Not in the P&L above."
    )
    notes: int = Field(description="Alive over the day.")
    notes_left_out: int = Field(
        description="Of them, those the model cannot mark that day: not in the P&L."
    )
    hedge_lines_left_out: int = Field(
        description="Hedge lines without a quote at both closes: not in the P&L."
    )


class DeskHole(BaseModel):
    """A session without a P&L."""

    date: date
    reason: HoleReason
    costs: int = Field(description="The hedge is traded all the same.")


class DeskTest(BaseModel):
    """The P&L attribution test of MAR32 over the sessions shown."""

    days: int = Field(description="Those of one session, out of the ones shown.")
    correlation: FiniteFloat = Field(description="Spearman's.")
    min_correlation: FiniteFloat
    distance: FiniteFloat = Field(description="Kolmogorov-Smirnov's.")
    max_distance: FiniteFloat
    passed: bool
    unexplained_share: FiniteFloat = Field(
        description="sd of the unexplained over sd of the actual P&L."
    )


class DeskBook(BaseModel):
    """The ladder under one hedge."""

    key: BookKey
    days: list[DeskDay]
    holes: list[DeskHole]
    test: DeskTest | None = Field(description="None: too few days.")
    costs: int = Field(description="Over the sessions shown, holes included.")


class DeskNote(BaseModel):
    """A note alive at the last close."""

    issued: date
    ends: date
    next_observation: date
    observations_left: int
    coupon: FiniteFloat = Field(description="% of the notional, per half-year.")
    level: FiniteFloat = Field(
        description="The index, % of its level at issue, to 0.1. Recalled at 100."
    )


class DeskEnded(BaseModel):
    """A note that ended over the sessions shown."""

    issued: date
    ended: date
    recalled: bool
    paid: FiniteFloat = Field(description="% of the notional.")
    final_cash: dict[BookKey, int] = Field(
        description="What the desk is left with, costs included, under each hedge."
    )


class DeskReport(BaseModel):
    format: Literal["quant-modeling.desk.v1"]
    written_at: datetime
    started: date = Field(description="The first note was sold after this close.")
    first: date
    last: date = Field(description="The last close.")
    note_notional: int
    protection: FiniteFloat = Field(description="% of the level at issue.")
    books: list[DeskBook]
    notes: list[DeskNote]
    ended: list[DeskEnded]
    not_sold: int = Field(
        description="Since the start: months where no coupon made the note worth its notional."
    )


class DeskReportResponse(DeskReport):
    late: str | None = Field(description="Why the report is not the latest, or None.")
    methodology: list[MethodologySection]


def folder() -> Path:
    return Path(os.getenv("QM_DATA_DIR", "./data")) / "desk"


def path() -> Path:
    return folder() / "report.json"


def save(report: DeskReport) -> None:
    """Replaces the report whole: a reader sees the former one or this one."""
    folder().mkdir(parents=True, exist_ok=True)
    draft = path().with_suffix(".tmp")
    draft.write_text(report.model_dump_json())
    draft.replace(path())


def late(report: DeskReport, now: datetime) -> str | None:
    if now - report.written_at > LATE_AFTER:
        return "The daily computation has not run since this report was written."
    if now.date() - report.last > OLD_AFTER:
        return "The closes that follow have not reached the database."
    return None


def load(now: datetime | None = None) -> DeskReportResponse:
    try:
        raw = path().read_bytes()
    except FileNotFoundError:
        raise DeskUnavailable("The desk's first report is not written yet.") from None
    except OSError as exc:
        raise DeskUnavailable(
            f"The desk's report cannot be read: {exc.strerror}."
        ) from exc
    try:
        report = DeskReport.model_validate_json(raw)
    except ValidationError as exc:
        where = ".".join(str(p) for p in exc.errors()[0]["loc"]) or "file"
        raise DeskUnavailable(
            f"The desk's report is not the expected format ({where})."
        ) from exc
    why = late(report, now or datetime.now(timezone.utc))
    return DeskReportResponse(
        **report.model_dump(),
        late=why,
        methodology=[MethodologySection(title=t, paragraphs=p) for t, p in METHODOLOGY],
    )
