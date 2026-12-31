"""What an option strategy reads, in the shape `qb.option_strategy` takes
(quant-backtest B18, lots 1 and 2; ~/quant-backtest/docs/contract.md).

Reads and reshapes only, as `market.py` does: the chain of one root of the
^SPX options from one source of `options.chain_history` (`..option_history`: the
table, or its Parquet files under QM_OPTION_HISTORY=files), the forwards and
discounts data-ingest computed on that same chain
(`options.chain_history_iv_expiries`: the accepted expiries, and those rejected
for the dispersion of their quotes, whose use is reported), the final settlement
values, the index level and the cash rate. The quotes of the other expiries are
handed over too, and the engine lists the days they mattered. The marks, fills,
collateral and settlement are the engine's.

The chain is filtered here, as B18 §5.3 asks (SPX alone is 30 M rows): an
expiry window in calendar days and a band of log-moneyness around each
expiry's forward, or the index's close without one. Both are handed to the
engine as facts, which prints them in the conventions and fails a run whose
selection lands on their edge.

Missing data is an error (`MissingData`), never a fallback.
"""

from __future__ import annotations

import time
from dataclasses import dataclass, fields
from datetime import date, timedelta
from typing import Literal, Optional

import numpy as np
import quantbacktest as qb
from pydantic import BaseModel, Field, model_validator

from .. import db, option_history
from ..tasks import Cancelled, Task
from . import market as mkt
from . import schemas as s
from .hedging import UserError

#: The European, cash-settled roots lots 1 to 4 trade (B18 §5.10, decision
#: 3), with their ticker in `options.chain_history`, their settlement and the
#: trading class of their final settlement values.
ROOTS = {
    "SPX": ("^SPX", "cash_am", "SPX"),
    "SPXW": ("^SPX", "cash_pm", None),
}
#: The sources whose ^SPX chains are computed (data-ingest #51).
SOURCES = ("optionsdx", "thetadata")
#: The index the options settle on, and its multiplier.
INDEX = "^GSPC"
MULTIPLIER = 100.0
#: The filter of the chain read, unless the run asks for another.
MAX_EXPIRY_DAYS = 70
MAX_ABS_LOG_MONEYNESS = 0.25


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
    source: str,
    start: date,
    end: date,
    initial_equity: float,
    max_expiry_days: int = MAX_EXPIRY_DAYS,
    max_abs_log_moneyness: float = MAX_ABS_LOG_MONEYNESS,
) -> OptionInputs:
    if root not in ROOTS:
        raise ValueError(f"root {root!r}: one of {', '.join(ROOTS)}")
    if source not in SOURCES:
        raise ValueError(f"source {source!r}: one of {', '.join(SOURCES)}")
    ticker, settlement, trading_class = ROOTS[root]

    closes = db.index_closes(INDEX, start, end)
    if not closes:
        raise mkt.MissingData(f"No {INDEX} close between {start} and {end}.")
    dates = np.array([d for d, _ in closes], dtype="datetime64[D]")
    close = np.array([c for _, c in closes])
    cash_rate = qb.period_rates(
        dates, mkt.annual_cash_rate(dates), basis=mkt.CASH_BASIS
    )

    terms = db.option_history_terms(source, ticker, root, start, end, max_expiry_days)
    if not terms:
        raise mkt.MissingData(
            f"No {root} forwards of {source} between {start} and {end} "
            "(options.chain_history_iv_expiries)."
        )
    quotes = option_history.quotes(
        source, ticker, root, start, end, max_expiry_days, max_abs_log_moneyness, closes
    )
    if not len(quotes):
        raise mkt.MissingData(
            f"No {root} quotes of {source} between {start} and {end}."
        )

    chain = {f.name: getattr(quotes, f.name) for f in fields(quotes)}
    term_table = dict(
        date=np.array([t[0] for t in terms], dtype="datetime64[D]"),
        expiry=np.array([t[1] for t in terms], dtype="datetime64[D]"),
        forward=np.array([t[2] for t in terms], dtype=np.float64),
        discount=np.array([t[3] for t in terms], dtype=np.float64),
    )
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
    arrays = [dates, close, cash_rate, *chain.values(), *term_table.values()]
    if settlements is not None:
        arrays += list(settlements.values())
    return OptionInputs(
        underlying=dict(dates=dates, close=close, cash_rate=cash_rate),
        chain=chain,
        terms=term_table,
        settlements=settlements,
        facts=facts,
        fingerprint=qb.fingerprint(*arrays),
        dispersed=frozenset((t[0], t[1]) for t in terms if t[4]),
    )


def run_option_script(script: str, inputs: OptionInputs, **callbacks) -> dict:
    """The engine's run of a strategy script over options on these inputs."""
    return qb.option_strategy(
        inputs.underlying,
        inputs.chain,
        inputs.terms,
        inputs.settlements,
        script=script,
        facts=inputs.facts,
        **callbacks,
    )


# ── The route's request and response ────────────────────────────────────────

#: The longest window a run reads. The filtered SPXW chain is about two
#: million quotes a year, read from Postgres as Python rows before they become
#: arrays; two years keep a run under a gigabyte of memory.
MAX_YEARS = 2


class OptionStrategyRequest(BaseModel):
    script: str = Field(
        ...,
        max_length=4000,
        description="A strategy script over options (underlying, schedule, "
        "options, size, costs): the grammar of `GET /api/backtest/grammar`.",
    )
    root: Literal["SPX", "SPXW"] = Field(
        "SPX", description="SPX: AM-settled monthlies; SPXW: PM-settled weeklies."
    )
    source: Literal["optionsdx", "thetadata"] = Field(
        "thetadata",
        description="Whose end-of-day chains: OptionsDX 2010-2023, ThetaData "
        "from 2023-06. One source per run.",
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
        if (self.end - self.start).days > 366 * MAX_YEARS:
            raise ValueError(f"a run covers at most {MAX_YEARS} years")
        return self


class OptionJournal(BaseModel):
    date: list[date]
    expiry: list[date]
    type: list[str]
    strike: list[float]
    quantity: list[float]
    price: list[Optional[float]] = Field(
        ..., description="None on a refused order: there was no usable quote."
    )
    mid: list[Optional[float]]
    cost: list[float]
    delta: list[Optional[float]]
    event: list[str]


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


class OptionStrategyData(BaseModel):
    source: str
    root: str
    fingerprints: dict[str, str]


class OptionStrategyResponse(BaseModel):
    dates: list[date]
    equity: list[float]
    cash: list[float]
    options_value: list[float]
    collateral: list[float]
    journal: OptionJournal
    pnl_parts: dict[str, float] = Field(
        ...,
        description="equity - initial equity = premiums + settlements + "
        "interest + open_value - costs.",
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


def _dates(values) -> list[date]:
    return [d.astype(object) for d in np.asarray(values, dtype="datetime64[D]")]


def _dispersed_used(inputs: OptionInputs, raw: dict) -> DispersedForwards:
    """Of the forwards `inputs.dispersed`, those of a contract in the book, and
    those of the unusable days (an opening that waited has no contract)."""
    j = raw["journal"]
    opened: Optional[tuple[date, date]] = None  # (opening day, expiry)
    spans: list[tuple[date, date, date]] = []  # (first day, last day, expiry)
    for day, expiry, event in zip(_dates(j["date"]), _dates(j["expiry"]), j["event"]):
        if event == "opened":
            opened = (day, expiry)
        elif event in ("closed", "settled") and opened is not None:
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


def run_option_strategy(
    req: OptionStrategyRequest, task: Optional[Task] = None
) -> OptionStrategyResponse:
    """The run, a pure function of its request and the stored data. With a
    task, progress is reported to it and its cancellation stops the engine."""
    from .engine import build

    started = time.perf_counter()
    report = task.report if task is not None else (lambda *_a, **_k: False)
    report(0.0, f"Reading the {req.root} chains of {req.source}")
    inputs = option_inputs(
        req.root,
        req.source,
        req.start,
        req.end,
        req.initial_equity,
        req.max_expiry_days,
        req.max_abs_log_moneyness,
    )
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
        journal=OptionJournal(
            date=_dates(j["date"]),
            expiry=_dates(j["expiry"]),
            type=list(j["type"]),
            strike=[float(v) for v in j["strike"]],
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
            source=req.source,
            root=req.root,
            fingerprints={"options": inputs.fingerprint},
        ),
        engine=build(),
        compute_ms=(time.perf_counter() - started) * 1e3,
    )
