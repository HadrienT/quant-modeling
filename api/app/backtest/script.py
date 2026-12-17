"""A strategy script run on this page (quant-backtest B11, issue #622).

The script is the strategy: its universe, calendar, signals, portfolio,
overlays and costs are declared in it, and the engine parses, checks and runs
it (`validate_strategy`, `run_strategy`). This module only says what the page
can hand the engine and reads it, as `engine.py` does for the built-in
methods; the response is the strategy route's, plus the script's identity
(fingerprint, read-back, warm-up).

What the page hands the engine: prices as quoted, dividends and splits, the
cash rate, and the S&P 500 membership at each date. Factors, fundamentals,
sectors and futures curves are not read yet (issue #734): a script that needs
them is refused before it runs, with what it needs, by `page_support`.
Short selling and borrowing are not offered on this page either: scripts are
checked with both off, so the engine refuses a short leg with its position.
"""

from __future__ import annotations

import json
import time
from datetime import date, timedelta
from typing import Any, Iterator, Optional

import quantbacktest as qb
from pydantic import BaseModel, Field, field_validator, model_validator

from . import engine
from . import market as mkt
from . import schemas as s

#: What the account may do on this page (`validate_strategy`, `run_strategy`).
ALLOW_SHORT = False
ALLOW_BORROWING = False

#: The universes a script may name here, and the page's reading of each.
UNIVERSES = {"sp500_members": "sp500", "all": "chosen"}

#: Operators that read a table this page does not read yet, and which table.
NEEDS = {
    "factor": "factor returns",
    "residual_volatility": "factor returns",
    "low_idiosyncratic_volatility": "factor returns",
    "fundamental": "fundamentals",
    "market_equity": "fundamentals",
    "value": "fundamentals",
    "profitability": "fundamentals",
    "carry": "futures curves",
    "membership": "named universes",
}

#: The script's own limit (contract §5: at most 64 KiB).
MAX_SCRIPT = 65_536


def validate(script: str) -> dict:
    return qb.validate_strategy(
        script, allow_short=ALLOW_SHORT, allow_borrowing=ALLOW_BORROWING
    )


def _nodes(node: Any) -> Iterator[dict]:
    if isinstance(node, dict):
        yield node
        for value in node.values():
            yield from _nodes(value)
    elif isinstance(node, list):
        for value in node:
            yield from _nodes(value)


def page_support(canonical: dict) -> list[str]:
    """Why this page cannot run a valid script, one sentence a reason; empty
    when it can. Read from the canonical form, not the text: comments and
    layout cannot hide a call."""
    reasons: list[str] = []
    universe = canonical.get("universe")
    if universe not in UNIVERSES:
        reasons.append(
            f'the universe "{universe}" is not one this page reads: write '
            "universe sp500_members (the S&P 500 members of each day) or "
            "universe all (the tickers chosen on the page)"
        )
    missing: dict[str, set[str]] = {}
    for node in _nodes(canonical):
        call = node.get("call")
        if call in NEEDS:
            missing.setdefault(NEEDS[call], set()).add(f"{call}()")
        group = node.get("group")
        if isinstance(group, str) and group != "universe":
            missing.setdefault("groups such as sectors", set()).add(group)
    for table, users in sorted(missing.items()):
        reasons.append(
            f"{', '.join(sorted(users))} needs {table}, which this page does not "
            "read yet"
        )
    portfolio = canonical.get("portfolio", {}).get("call")
    if universe == "sp500_members" and portfolio in s.SP500_REFUSED_METHODS:
        reasons.append(
            f"{portfolio} on the S&P 500 takes minutes (some 500 names): choose "
            "equal_weight, minimum_variance or maximum_sharpe, or universe all"
        )
    return reasons


# ── The run ──────────────────────────────────────────────────────────────────


class StrategyScriptRequest(s.Inference):
    """A script and the data it runs on. The script declares everything a
    strategy request's method fields say, its costs and execution included."""

    script: str = Field(..., min_length=1, max_length=MAX_SCRIPT)
    tickers: list[str] = Field(
        default_factory=list,
        max_length=30,
        description="2 to 30 tickers for a script on 'universe all'; empty "
        "for 'universe sp500_members'.",
    )
    start: date = Field(..., description="First day the strategy is invested")
    end: date
    initial_capital: float = Field(..., gt=0, le=1e12)

    @field_validator("tickers")
    @classmethod
    def _tickers(cls, value: list[str]) -> list[str]:
        return s.clean_tickers(value)

    @model_validator(mode="after")
    def _dates(self):
        if self.end <= self.start:
            raise ValueError("end must be after start")
        return self


class StrategyScriptResponse(s.StrategyResponse):
    script: str
    fingerprint: str = Field(
        ..., description="SHA-256 of the canonical form, the title left out."
    )
    canonical: str
    read_back: str = Field(
        ..., description="Generated by the engine from the script, never by an LLM."
    )
    warm_up: str
    first_decision: Optional[date]


def _located(errors: list[dict]) -> str:
    return "The script is not valid: " + "; ".join(
        f"line {e['line']}, column {e['column']}: {e['message']}" for e in errors
    )


def _first(start: date, warm_up: dict) -> date:
    """First day to read: the warm-up ends on the first decision. Calendar
    months and trading days into calendar days, with room for holidays; more
    than needed is harmless, `start_index` says where the book opens."""
    days = int(warm_up["months"]) * 31 + int(int(warm_up["days"]) * 1.6) + 15
    return start - timedelta(days=days)


def run_script(req: StrategyScriptRequest) -> StrategyScriptResponse:
    began = time.perf_counter()
    checked = validate(req.script)
    if not checked["ok"]:
        raise engine.Error(_located(checked["errors"]))
    canonical = json.loads(checked["canonical"])
    reasons = page_support(canonical)
    if reasons:
        raise engine.Error("This page cannot run the script: " + "; ".join(reasons))
    universe = UNIVERSES[canonical["universe"]]
    if universe == "chosen" and len(req.tickers) < 2:
        raise mkt.MissingData(
            "The script runs on 'universe all': choose at least two tickers."
        )
    if universe == "sp500" and req.tickers:
        raise mkt.MissingData(
            "The script runs on the S&P 500 members of each day: it takes no "
            "tickers."
        )
    inputs = engine.read_from(
        _first(req.start, checked["warm_up"]),
        req.start,
        req.end,
        universe,
        req.tickers,
    )
    market = inputs.market
    benchmark, benchmark_print = engine._benchmark(inputs)
    tables = inputs.tables
    membership = tables.pop("universe", None)
    result = qb.run_strategy(
        req.script,
        market.dates,
        market.close,
        initial_capital=req.initial_capital,
        universes=None if membership is None else {"sp500_members": membership},
        allow_short=ALLOW_SHORT,
        allow_borrowing=ALLOW_BORROWING,
        **tables,
    )
    response = engine.respond(req, inputs, benchmark, benchmark_print, result, began)
    first_decision = result.get("first_decision")
    return StrategyScriptResponse(
        **response.model_dump(),
        script=req.script,
        fingerprint=result["fingerprint"],
        canonical=result["canonical"],
        read_back=result["read_back"],
        warm_up=result["warm_up"]["text"],
        first_decision=(
            None
            if first_decision is None
            else date.fromisoformat(str(first_decision)[:10])
        ),
    )
