"""What an option strategy reads, in the shape `qb.option_strategy` takes
(quant-backtest B18, lots 1 to 3, and its ADR-034;
~/quant-backtest/docs/contract.md).

Reads and reshapes only, as `market.py` does: the chain of one root, of the
^SPX options or of a stock or an ETF, from `options.chain_history` (`..option_history`: the
table, or its Parquet files under QM_OPTION_HISTORY=files), the forwards and
discounts data-ingest computed on that same chain
(`options.chain_history_iv_expiries`: the accepted expiries, and those rejected
for the dispersion of their quotes, whose use is reported), the final settlement
values, the level of the index or the close as quoted of the stock, its
dividends and the cash rate. The quotes of the other expiries are
handed over too, and the engine lists the days they mattered. The marks, fills,
collateral and settlement are the engine's.

The chain is filtered here, as B18 §5.3 asks (SPX alone is 30 M rows): an
expiry window in calendar days and a band of log-moneyness around each
expiry's forward, or the index's close without one. Both are handed to the
engine as facts, which prints them in the conventions and fails a run whose
selection lands on their edge.

The sources read as one history: each day has one source, chosen by the days
stored and never by the quotes found (`joined`), so a window that crosses a
change of source runs like any other. They quote at different times of the day,
16:00 or 17:15 New York, and the run says what the change did to the contract
then held (`_mark_changes`).

Missing data is an error (`MissingData`), never a fallback.
"""

from __future__ import annotations

import json
import time
from bisect import bisect_left
from dataclasses import dataclass, fields
from datetime import date, timedelta
from typing import Any, Literal, Optional, Sequence

import numpy as np
import quantbacktest as qb
from pydantic import BaseModel, Field, model_validator

from .. import db, option_history
from ..tasks import Cancelled, Task
from . import market as mkt
from . import schemas as s
from . import script
from .hedging import UserError

#: The European, cash-settled roots (B18 §5.10, decision 3), with their ticker in
#: `options.chain_history`, their settlement and the trading class of their
#: final settlement values. Any other root is a stock's or an ETF's: its own
#: ticker, American, settled by delivery of the shares, and the engine writes
#: covered calls on it (quant-backtest ADR-034).
ROOTS = {
    "SPX": ("^SPX", "cash_am", "SPX"),
    "SPXW": ("^SPX", "cash_pm", None),
}
DELIVERY = "physical"
Source = Literal["thetadata", "github-mirror", "optionsdx"]
#: The sources whose chains have forwards (data-ingest #51), the preferred
#: first: ThetaData is the one still collected; on the ETFs, the calls and puts
#: of the GitHub mirror agree with each other better than OptionsDX's
#: (data-ingest docs/sources.md, #83).
SOURCES: tuple[Source, ...] = ("thetadata", "github-mirror", "optionsdx")
#: The index the options settle on, its total return, which gives the
#: dividends of a covered call on it, and the contracts' multiplier.
INDEX = "^GSPC"
TOTAL_RETURN = "^SP500TR"
MULTIPLIER = 100.0
#: The filter of the chain read, unless the run asks for another.
MAX_EXPIRY_DAYS = 70
MAX_ABS_LOG_MONEYNESS = 0.25


class SourceSpan(BaseModel):
    """Consecutive days whose chains come from one source."""

    source: Source
    first: date
    last: date


class OptionHistory(BaseModel):
    """The days a root has option chains for, with forwards."""

    root: str
    first: date
    last: date
    sources: list[SourceSpan] = Field(
        ..., description="Whose chains each part of these days comes from."
    )
    european: bool = Field(
        ...,
        description="Cash-settled index options; otherwise American options on a "
        "stock or an ETF, on which only covered calls run.",
    )
    max_years: int = Field(..., description="The longest run on this root.")


def max_years(root: str) -> int:
    return MAX_YEARS if root in DENSE_ROOTS else MAX_YEARS_STOCK


def joined(stored: Sequence[SourceSpan], start: date, end: date) -> list[SourceSpan]:
    """One source a day from `start` to `end`: the preferred one of those that
    have it. A day outside every source's goes with the days before it, or
    after it at the start: nothing is stored there, and the run says so.
    Empty when no source has a day of the window."""
    held = sorted(
        (h for h in stored if h.first <= end and h.last >= start),
        key=lambda h: SOURCES.index(h.source),
    )
    if not held:
        return []
    day = timedelta(days=1)
    cuts = {start, *(h.first for h in held), *(h.last + day for h in held)}
    spans: list[SourceSpan] = []
    for cut in sorted(c for c in cuts if start <= c <= end):
        source = next((h.source for h in held if h.first <= cut <= h.last), None)
        if source is None or (spans and source == spans[-1].source):
            continue
        if spans:
            spans[-1].last = cut - day
        spans.append(SourceSpan(source=source, first=cut if spans else start, last=end))
    return spans


def _stored() -> dict[str, list[SourceSpan]]:
    """The days each source has, by ticker, from data-ingest's registry."""
    found: dict[str, list[SourceSpan]] = {}
    for source, ticker, first, last in db.option_history_coverage():
        if source in SOURCES:
            span = SourceSpan(source=source, first=first, last=last)
            found.setdefault(ticker, []).append(span)
    return found


def histories() -> list[OptionHistory]:
    """What can be run, read from data-ingest's registry: a ticker it starts to
    collect is offered without a change here."""
    roots: dict[str, list[str]] = {}
    for root, (ticker, _, _) in ROOTS.items():
        roots.setdefault(ticker, []).append(root)
    found = []
    for ticker, stored in _stored().items():
        first, last = min(h.first for h in stored), max(h.last for h in stored)
        for root in roots.get(ticker, [ticker]):
            found.append(
                OptionHistory(
                    root=root,
                    first=first,
                    last=last,
                    sources=joined(stored, first, last),
                    european=root in ROOTS,
                    max_years=max_years(root),
                )
            )
    return sorted(found, key=lambda h: (not h.european, h.root))


def sources_of(root: str, start: date, end: date) -> list[SourceSpan]:
    """Whose chains a run on `root` reads, day by day."""
    ticker = ROOTS[root][0] if root in ROOTS else root
    stored = _stored().get(ticker, [])
    spans = joined(stored, start, end)
    if not spans:
        days = (
            f"stored from {min(h.first for h in stored)} "
            f"to {max(h.last for h in stored)}"
            if stored
            else "not stored"
        )
        raise mkt.MissingData(
            f"No {root} options between {start} and {end}: they are {days}."
        )
    return spans


def support(canonical: dict, available: Optional[Sequence[OptionHistory]]) -> list[str]:
    """Why this page cannot run a valid script over options, one sentence a
    reason; empty when it can. `available` None: the registry was not read."""
    if available is None:
        return ["the option history cannot be read at the moment: try again later"]
    root = str(canonical.get("underlying"))
    held = [h for h in available if h.root == root]
    if not held:
        roots = ", ".join(dict.fromkeys(h.root for h in available)) or "none"
        return [
            f"the underlying {root} has no option history here: the roots that "
            f"have one are {roots}"
        ]
    size = canonical.get("size", {}).get("call")
    if not held[0].european and size != "covered":
        return [
            f"the underlying {root} is a stock or an ETF, whose options are American: "
            "only calls written on shares held run there (options short call, "
            "size covered)"
        ]
    return []


def _last_trading_day(
    expiry: np.ndarray, days: np.ndarray, sessions: np.ndarray
) -> tuple[np.ndarray, np.ndarray]:
    """The expiry of each row as the day its option last trades, and the rows to
    keep. Until February 2015 the monthly options were dated on the Saturday
    after their last session, and the chains of those years keep that date: it is
    brought back to the last session before. A row left with no day to trade
    goes, and so does one whose day already has an expiry of its own."""
    weekend = ~np.is_busday(expiry)
    if not weekend.any():
        return expiry, np.ones(len(expiry), dtype=bool)
    moved = expiry.copy()
    at = np.searchsorted(sessions, expiry[weekend], side="right") - 1
    friday = np.busday_offset(expiry[weekend], 0, roll="preceding")
    # Past the sessions read, the calendar's Friday: nothing expires there.
    moved[weekend] = np.where(
        expiry[weekend] > sessions[-1], friday, sessions[np.maximum(at, 0)]
    ).astype("datetime64[D]")
    row = days.astype(np.int64) * 1_000_000 + moved.astype(np.int64)
    taken = np.isin(row, row[~weekend])
    return moved, ~(weekend & (taken | (moved <= days)))


def _index_dividends(closes: Sequence[tuple[date, float]], start: date, end: date):
    """The dividends in index points that take the S&P 500 to its total return.
    Published levels are rounded, so a day without one may give a small
    negative number: it is taken off the next ones, which keeps their sum."""
    total = {b[0]: float(b[5]) for b in db.raw_daily_bars([TOTAL_RETURN], start, end)}
    missing = [d for d, _ in closes if d not in total]
    if missing:
        raise mkt.MissingData(
            f"No {TOTAL_RETURN} close on {missing[0]}"
            + (f" and {len(missing) - 1} other days" if len(missing) > 1 else "")
            + ": a covered call on the index needs its dividends."
        )
    out, owed = np.zeros(len(closes)), 0.0
    for t in range(1, len(closes)):
        (before, held), (day, close) = closes[t - 1], closes[t]
        value = held * total[day] / total[before] - close + owed
        out[t], owed = max(value, 0.0), min(value, 0.0)
    return out


def _stock_closes(ticker: str, start: date, end: date) -> list[tuple[date, float]]:
    """The closes as quoted. Stored bars are restated for the splits since, and
    a chain is not: a run that a split follows would hold its strikes against
    a close in other units."""
    splits = db.splits([ticker], start, date.today())
    if splits:
        raise mkt.MissingData(
            f"{ticker} split on {splits[-1][1]}: its stored closes are restated for "
            "it and the strikes of its options are not, so a run must start after."
        )
    bars = db.raw_daily_bars([ticker], start, end)
    return [(b[0], float(b[5])) for b in bars if b[5] is not None]


def _stock_dividends(ticker: str, days: Sequence[date]) -> np.ndarray:
    """What goes ex after the previous day and up to each one."""
    out = np.zeros(len(days))
    for _, ex_date, amount in db.dividends([ticker], days[0], days[-1]):
        t = bisect_left(days, ex_date)
        if t > 0:
            out[t] += float(amount)
    return out


@dataclass(frozen=True)
class OptionInputs:
    underlying: dict
    chain: dict
    terms: dict
    settlements: Optional[dict]
    facts: dict
    fingerprint: str
    #: (date, expiry) whose forward data-ingest rejected on the dispersion of
    #: its quotes, and which the engine was given all the same.
    dispersed: frozenset[tuple[date, date]]


def option_inputs(
    root: str,
    sources: Sequence[SourceSpan],
    start: date,
    end: date,
    initial_equity: float,
    max_expiry_days: int = MAX_EXPIRY_DAYS,
    max_abs_log_moneyness: float = MAX_ABS_LOG_MONEYNESS,
    covered: bool = False,
) -> OptionInputs:
    """`sources`: whose chains to read, day by day, from `start` to `end`.
    `covered`: the run holds the underlying, so its dividends are read."""
    ticker, settlement, trading_class = ROOTS.get(root, (root, DELIVERY, None))
    index = root in ROOTS

    closes = (
        db.index_closes(INDEX, start, end)
        if index
        else _stock_closes(ticker, start, end)
    )
    if not closes:
        raise mkt.MissingData(
            f"No {INDEX if index else ticker} close between {start} and {end}."
        )
    dates = np.array([d for d, _ in closes], dtype="datetime64[D]")
    close = np.array([c for _, c in closes])
    cash_rate = qb.period_rates(
        dates, mkt.annual_cash_rate(dates), basis=mkt.CASH_BASIS
    )

    names = ", ".join(h.source for h in sources)
    terms = [
        term
        for h in sources
        for term in db.option_history_terms(
            h.source, ticker, root, h.first, h.last, max_expiry_days
        )
    ]
    if not terms:
        raise mkt.MissingData(
            f"No {root} forwards of {names} between {start} and {end} "
            "(options.chain_history_iv_expiries)."
        )
    parts = [
        option_history.quotes(
            h.source,
            ticker,
            root,
            h.first,
            h.last,
            max_expiry_days,
            max_abs_log_moneyness,
            [c for c in closes if h.first <= c[0] <= h.last],
        )
        for h in sources
    ]
    if not any(len(p) for p in parts):
        raise mkt.MissingData(f"No {root} quotes of {names} between {start} and {end}.")

    chain = {
        f.name: np.concatenate([getattr(p, f.name) for p in parts])
        for f in fields(option_history.Quotes)
    }
    del parts
    term_table = dict(
        date=np.array([t[0] for t in terms], dtype="datetime64[D]"),
        expiry=np.array([t[1] for t in terms], dtype="datetime64[D]"),
        forward=np.array([t[2] for t in terms], dtype=np.float64),
        discount=np.array([t[3] for t in terms], dtype=np.float64),
    )
    if not index:
        # The engine checks parity at the spot these forwards imply: the quotes
        # of an ETF are a few cents wide, and not of the moment of its close.
        term_table["parity_forward"] = np.array(
            [np.nan if t[5] is None else t[5] for t in terms], dtype=np.float64
        )
    noisy = np.array([bool(t[4]) for t in terms])
    if not index:
        # A day with quotes and no close is a session all the same: its expiry
        # must not slide to the day before.
        sessions = np.union1d(dates, chain["date"])
        for table in (chain, term_table):
            moved, kept = _last_trading_day(table["expiry"], table["date"], sessions)
            table["expiry"] = moved
            table.update({k: v[kept] for k, v in table.items()})
            if table is term_table:
                noisy = noisy[kept]
    settlements = None
    if trading_class is not None:
        # Every expiry up to a quarter past the window: a position opened
        # near the end settles after it.
        rows = [
            (e, v)
            for e, v in db.final_settlements(trading_class)
            if start <= e <= end + timedelta(days=max_expiry_days)
        ]
        settlements = dict(
            expiry=np.array([e for e, _ in rows], dtype="datetime64[D]"),
            value=np.array([v for _, v in rows], dtype=np.float64),
        )
    facts = dict(
        multiplier=MULTIPLIER,
        settlement=settlement,
        max_expiry_days=max_expiry_days,
        max_abs_log_moneyness=max_abs_log_moneyness,
        initial_equity=initial_equity,
    )
    underlying = dict(dates=dates, close=close, cash_rate=cash_rate)
    if covered:
        underlying["dividend"] = (
            _index_dividends(closes, start, end)
            if index
            else _stock_dividends(ticker, [d for d, _ in closes])
        )
    arrays = [*underlying.values(), *chain.values(), *term_table.values()]
    if settlements is not None:
        arrays += list(settlements.values())
    return OptionInputs(
        underlying=underlying,
        chain=chain,
        terms=term_table,
        settlements=settlements,
        facts=facts,
        fingerprint=qb.fingerprint(*arrays),
        dispersed=frozenset(
            zip(_dates(term_table["date"][noisy]), _dates(term_table["expiry"][noisy]))
        ),
    )


def run_option_script(text: str, inputs: OptionInputs, **callbacks) -> dict:
    """The engine's run of a strategy script over options on these inputs."""
    return qb.option_strategy(
        inputs.underlying,
        inputs.chain,
        inputs.terms,
        inputs.settlements,
        script=text,
        facts=inputs.facts,
        **callbacks,
    )


# ── The route's request and response ────────────────────────────────────────

#: The longest window a run reads. The filtered SPXW chain is about two
#: million quotes a year, read from Postgres as Python rows before they become
#: arrays; two years keep a run under a gigabyte of memory. A stock lists far
#: fewer contracts than the index and the large ETFs.
MAX_YEARS = 2
MAX_YEARS_STOCK = 5
DENSE_ROOTS = (*ROOTS, "SPY", "QQQ", "IWM")


class OptionStrategyRequest(BaseModel):
    script: str = Field(
        ...,
        max_length=4000,
        description="A strategy script over options (underlying, schedule, "
        "options, size, costs): the grammar of `GET /api/backtest/grammar`.",
    )
    root: str = Field(
        "SPX",
        pattern=r"^[A-Z][A-Z.]{0,5}$",
        description="SPX: AM-settled monthlies; SPXW: PM-settled weeklies; else the "
        "ticker of a stock or an ETF, for covered calls. What is stored: "
        "`GET /api/backtest/options/history`.",
    )
    source: Optional[Source] = Field(
        None,
        description="Whose end-of-day chains. None, the default: the sources as one "
        "history, each day from the preferred one that has it (the response says "
        "which). One name: that source alone, to compare two of them.",
    )
    start: date
    end: date
    initial_equity: float = Field(1e6, gt=0)
    max_expiry_days: int = Field(
        MAX_EXPIRY_DAYS, ge=7, le=400, description="Expiries read, calendar days."
    )
    max_abs_log_moneyness: float = Field(
        MAX_ABS_LOG_MONEYNESS,
        gt=0.0,
        le=1.0,
        description="Strikes read, |ln(K / F)| at most this; the index close stands "
        "for F when the expiry has no usable forward.",
    )

    @model_validator(mode="after")
    def _window(self) -> "OptionStrategyRequest":
        if self.end <= self.start:
            raise ValueError("end must be after start")
        if (self.end - self.start).days > 366 * max_years(self.root):
            raise ValueError(
                f"a run on {self.root} covers at most {max_years(self.root)} years"
            )
        return self


class OptionJournal(BaseModel):
    date: list[date]
    expiry: list[Optional[date]] = Field(
        ..., description="None on a trade of the underlying, as the strike."
    )
    type: list[str] = Field(..., description="call, put or underlying.")
    strike: list[Optional[float]]
    quantity: list[float]
    price: list[Optional[float]] = Field(
        ...,
        description="None on a refused order: there was no usable quote. On the line "
        "of shares delivered, the strike.",
    )
    mid: list[Optional[float]]
    cost: list[float]
    delta: list[Optional[float]]
    event: list[str] = Field(
        ...,
        description="opened, closed, settled, rejected_no_quote, underlying_traded, "
        "assigned (exercised at expiry), assigned_early (before an ex-date).",
    )


class UnusableDays(BaseModel):
    """The days whose data the engine could not use, and what it did instead
    (quant-backtest ADR-031): one row per day and action, columnar."""

    date: list[date]
    expiry: list[Optional[date]]
    reason: list[str] = Field(
        ..., description="no_forward, no_quote, parity, forward_off_parity, no_close."
    )
    action: list[str] = Field(
        ...,
        description="marked_at_mid, marked_by_model, marked_on_index, "
        "mark_carried, "
        "opening_postponed, closing_postponed.",
    )
    detail: list[str]


class DispersedForwards(BaseModel):
    """The days a contract was held, opened or postponed on a forward that
    data-ingest rejected because the expiry's quotes disagree by more than
    their spread."""

    date: list[date]
    expiry: list[date]


class SourceUsed(SourceSpan):
    mark_change: Optional[float] = Field(
        None,
        description="On the first day, what the contract held was worth on this "
        "source's quotes less what it was worth on those of the source before, "
        "which has that day too. None: the first source, no contract held, or no "
        "quote of it on both.",
    )


class OptionStrategyData(BaseModel):
    sources: list[SourceUsed] = Field(
        ..., description="Whose chains were read, in the order of the days."
    )
    root: str
    fingerprints: dict[str, str]


class OptionStrategyResponse(BaseModel):
    dates: list[date]
    equity: list[float]
    cash: list[float]
    options_value: list[float]
    collateral: list[float]
    underlying_value: list[float] = Field(
        ..., description="The shares held against written calls, at their close."
    )
    underlying_close: list[float]
    journal: OptionJournal
    pnl_parts: dict[str, float] = Field(
        ...,
        description="equity - initial equity = premiums + settlements + "
        "interest + open_value + underlying_moves + dividends - costs.",
    )
    marks: dict[str, Optional[float]]
    parity_checks: int
    unusable_days: UnusableDays = Field(
        ...,
        description="Days whose data could not be used, and what the run did: "
        "to show beside the equity, never to hide.",
    )
    dispersed_forwards: DispersedForwards = Field(
        ...,
        description="Days whose forward comes from noisy quotes, given to the "
        "engine all the same: to show beside the unusable days.",
    )
    crossed_quotes: int = Field(
        ..., description="Quotes read whose ask is below the bid: not usable."
    )
    conventions: str
    data: OptionStrategyData
    engine: s.EngineBuild
    compute_ms: float
    #: The research family the run was recorded in, and its ledger row; None
    #: outside any family.
    family: Optional[s.FamilyRun] = None


def _floats(values) -> list[Optional[float]]:
    return [
        None if not np.isfinite(v) else float(v)
        for v in np.asarray(values, dtype=float)
    ]


def _dates(values) -> list[Any]:
    """Days, None for a missing one."""
    return [d.astype(object) for d in np.asarray(values, dtype="datetime64[D]")]


def holds_underlying(req: OptionStrategyRequest) -> bool:
    """Whether the script holds the underlying. Raises, before anything is read,
    when the engine refuses the script or this request cannot run it."""
    checked = script.validate(req.script)
    if not checked["ok"]:
        raise UserError(script.located(checked["errors"]))
    canonical = json.loads(checked["canonical"])
    if "underlying" not in canonical:
        raise UserError(
            "The script is over a universe of assets, not over options: run it in "
            "the Script section."
        )
    named = str(canonical["underlying"])
    if named != req.root and not (named in ROOTS and req.root in ROOTS):
        raise UserError(
            f"The script is written on {named} and the run is asked on {req.root}: "
            "choose the same root."
        )
    return canonical["size"]["call"] == "covered"


#: The events that end a contract.
ENDS = ("closed", "settled", "assigned", "assigned_early")


def _dispersed_used(inputs: OptionInputs, raw: dict) -> DispersedForwards:
    """Of the forwards `inputs.dispersed`, those of a contract in the book, and
    those of the unusable days (an opening that waited has no contract)."""
    j = raw["journal"]
    opened: Optional[tuple[date, date]] = None  # (opening day, expiry)
    spans: list[tuple[date, date, date]] = []  # (first day, last day, expiry)
    for day, expiry, event in zip(_dates(j["date"]), _dates(j["expiry"]), j["event"]):
        if event == "opened":
            opened = (day, expiry)
        elif event in ENDS and opened is not None:
            spans.append((opened[0], day, opened[1]))
            opened = None
    if opened is not None:
        spans.append((opened[0], _dates(raw["dates"])[-1], opened[1]))
    u = raw["unusable_days"]
    listed = {
        (d, date.fromisoformat(e))
        for d, e in zip(_dates(u["date"]), u["expiry"])
        if e is not None
    }
    used = sorted(
        (day, expiry)
        for day, expiry in inputs.dispersed
        if (day, expiry) in listed
        or any(a <= day <= b and expiry == e for a, b, e in spans)
    )
    return DispersedForwards(date=[d for d, _ in used], expiry=[e for _, e in used])


def _mid(quotes: Any, expiry: date, is_call: bool, strike: float) -> Optional[float]:
    """The mid of one contract on the only day of `quotes`."""
    at = np.flatnonzero(
        (quotes.expiry == np.datetime64(expiry))
        & (quotes.is_call == int(is_call))
        & (quotes.strike == strike)
    )
    mid = (quotes.bid[at[0]] + quotes.ask[at[0]]) / 2 if len(at) else np.nan
    return float(mid) if np.isfinite(mid) else None


def _mark_changes(
    req: OptionStrategyRequest, sources: Sequence[SourceSpan], inputs: OptionInputs, raw
) -> list[SourceUsed]:
    """`sources`, with what each change did to the contract held through it. The
    two sources are read on the same day, so the market's move is not in it."""
    used = [SourceUsed(**h.model_dump()) for h in sources]
    j = raw["journal"]
    trades = list(
        zip(
            _dates(j["date"]),
            _dates(j["expiry"]),
            j["type"],
            j["strike"],
            j["quantity"],
            j["event"],
        )
    )
    days = _dates(inputs.underlying["dates"])
    ticker = ROOTS[req.root][0] if req.root in ROOTS else req.root
    for before, after in zip(used, used[1:]):
        t = bisect_left(days, after.first)
        if t == len(days) or days[t] > after.last:
            continue
        held = None
        for day, expiry, kind, strike, quantity, event in trades:
            if day >= days[t]:
                break
            if event == "opened":
                held = (expiry, kind == "call", float(strike), float(quantity))
            elif event in ENDS:
                held = None
        if held is None:
            continue
        *contract, quantity = held
        close = [(days[t], float(inputs.underlying["close"][t]))]
        old, new = (
            _mid(
                option_history.quotes(
                    h.source,
                    ticker,
                    req.root,
                    days[t],
                    days[t],
                    req.max_expiry_days,
                    req.max_abs_log_moneyness,
                    close,
                ),
                *contract,
            )
            for h in (before, after)
        )
        if old is not None and new is not None:
            after.mark_change = quantity * MULTIPLIER * (new - old)
    return used


def read(
    req: OptionStrategyRequest, covered: bool
) -> tuple[list[SourceSpan], OptionInputs]:
    """What a checked request runs on, and whose chains they are."""
    sources = (
        sources_of(req.root, req.start, req.end)
        if req.source is None
        else [SourceSpan(source=req.source, first=req.start, last=req.end)]
    )
    return sources, option_inputs(
        req.root,
        sources,
        req.start,
        req.end,
        req.initial_equity,
        req.max_expiry_days,
        req.max_abs_log_moneyness,
        covered,
    )


def run_option_strategy(
    req: OptionStrategyRequest, task: Optional[Task] = None
) -> OptionStrategyResponse:
    """The run, a pure function of its request and the stored data. With a
    task, progress is reported to it and its cancellation stops the engine."""
    from .engine import build

    started = time.perf_counter()
    report = task.report if task is not None else (lambda *_a, **_k: False)
    covered = holds_underlying(req)
    report(0.0, f"Reading the {req.root} chains")
    sources, inputs = read(req, covered)
    report(0.1, "Running the option book")
    try:
        raw = run_option_script(
            req.script,
            inputs,
            progress=lambda f: report(0.1 + 0.9 * float(f), "Running the option book"),
            cancel=lambda: bool(task and task.cancel_requested),
        )
    except qb.Cancelled as exc:
        raise Cancelled() from exc
    except qb.Error as exc:
        raise UserError(str(exc)) from exc
    j = raw["journal"]
    u = raw["unusable_days"]
    return OptionStrategyResponse(
        dates=_dates(raw["dates"]),
        equity=[float(v) for v in raw["equity"]],
        cash=[float(v) for v in raw["cash"]],
        options_value=[float(v) for v in raw["options_value"]],
        collateral=[float(v) for v in raw["collateral"]],
        underlying_value=[float(v) for v in raw["underlying_value"]],
        underlying_close=[float(v) for v in inputs.underlying["close"]],
        journal=OptionJournal(
            date=_dates(j["date"]),
            expiry=_dates(j["expiry"]),
            type=list(j["type"]),
            strike=_floats(j["strike"]),
            quantity=[float(v) for v in j["quantity"]],
            price=_floats(j["price"]),
            mid=_floats(j["mid"]),
            cost=[float(v) for v in j["cost"]],
            delta=_floats(j["delta"]),
            event=list(j["event"]),
        ),
        pnl_parts={k: float(v) for k, v in raw["pnl_parts"].items()},
        marks={k: (None if v is None else float(v)) for k, v in raw["marks"].items()},
        parity_checks=int(raw["parity_checks"]),
        unusable_days=UnusableDays(
            date=_dates(u["date"]),
            expiry=[None if e is None else date.fromisoformat(e) for e in u["expiry"]],
            reason=list(u["reason"]),
            action=list(u["action"]),
            detail=list(u["detail"]),
        ),
        dispersed_forwards=_dispersed_used(inputs, raw),
        crossed_quotes=int(raw["crossed_quotes"]),
        conventions=str(raw["conventions"]),
        data=OptionStrategyData(
            sources=_mark_changes(req, sources, inputs, raw),
            root=req.root,
            fingerprints={"options": inputs.fingerprint},
        ),
        engine=build(),
        compute_ms=(time.perf_counter() - started) * 1e3,
    )
