"""A strategy script run on this page (quant-backtest B11, issue #622).

The script is the strategy: its universe, calendar, signals, portfolio,
overlays and costs are declared in it, and the engine parses, checks and runs
it (`validate_strategy`, `run_strategy`). This module only says what the page
can hand the engine and reads it, as `engine.py` does for the built-in
methods; the response is the strategy route's, plus the script's identity
(fingerprint, read-back, warm-up).

What the page hands the engine: prices as quoted, dividends and splits, the
cash rate, the S&P 500 membership at each date, and, when the script names
them (issue #734), Kenneth French's daily factor returns, the figures of the
10-K and 10-Q filings and the sector of each stock at the time
(`market.SCRIPT_FACTORS`, `market.SCRIPT_FUNDAMENTALS`, `market.SCRIPT_GROUPS`:
`sector` is the GICS sector, `ff12` and `ff49` the Fama-French sectors and
industries of the SIC code of each 10-K). Futures curves are not read:
data-ingest holds no margin history for its futures (data-ingest#64). A script
that needs them, or names a group the page does not hold, is refused before it
runs, with what it needs, by `page_support`. Short selling and borrowing are
not offered on this page either (a real borrow-fee source first, decision of
2026-12-17 on #734, data-ingest#91): scripts are checked with both off, so the
engine refuses a short leg with its position.

Sectors are point in time: a decision reads the classification in force at its
day's close (quant-backtest#69), from data-ingest's spells, which date a change
late, never early (`conventions["groups"]`).

Factors are published late: French's library is rebuilt about once a month,
one to two months behind. Each value is handed over with the day it became
available (quant-backtest#68), and a decision only reads those available on its
day: a regression window ends one to two months earlier, and the decisions after
the last value stored reuse the last window, which the response says
(`conventions["factors"]`). `factors.french_daily` was first loaded in October
2026 with a century of history: the values of that load are taken as published
at the end of their month plus 43 days (`market.assumed_publication`, issue
#783).
"""

from __future__ import annotations

import dataclasses
import json
import time
from datetime import date, timedelta
from typing import Any, Iterator, Optional

import numpy as np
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

#: Operators that read a table this page does not read, and which table.
NEEDS = {
    "carry": "futures curves",
    "membership": "named universes",
}
#: Why a table is not read: the data are missing, not the page.
WHY = {
    "futures curves": "the database holds futures settlements but no margin "
    "history (data-ingest#64)",
    "named universes": "only sp500_members and all are read",
}
#: Operators that read factor returns, and the argument that names them.
FACTOR_CALLS = {
    "factor": "name",
    "residual_volatility": "factors",
    "low_idiosyncratic_volatility": "factors",
}
#: Operators that read fundamentals: the argument that names a table, or the
#: tables a named signal of B12 reads.
FUNDAMENTAL_CALLS: dict[str, Any] = {
    "fundamental": "name",
    "market_equity": "shares",
    "value": ("book_equity", "shares_outstanding"),
    "profitability": ("gross_profit", "total_assets"),
}

#: How much earlier a script with factors is read: the oldest the last value
#: available can be on a day, a whole month and the publication lag.
FACTOR_WARM_UP = timedelta(days=31 + mkt.FACTOR_PUBLICATION_LAG_DAYS)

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


def _strings(node: Any) -> list[str]:
    if isinstance(node, dict):
        if "string" in node:
            return [node["string"]]
        return [s for item in node.get("list", []) for s in _strings(item)]
    return []


def named_groups(canonical: dict) -> set[str]:
    """The groups the script reads (`within`, `neutral(sector, by=...)`,
    `neutralize(x, by=...)`), by name; the universe is not one."""
    return {
        node["group"]
        for node in _nodes(canonical)
        if isinstance(node.get("group"), str) and node["group"] != "universe"
    }


def named_tables(canonical: dict) -> tuple[set[str], set[str]]:
    """The factors and the fundamentals the script reads, by name."""
    factors: set[str] = set()
    fundamentals: set[str] = set()
    for node in _nodes(canonical):
        call = node.get("call")
        args = node.get("args", {})
        if call in FACTOR_CALLS:
            factors.update(_strings(args.get(FACTOR_CALLS[call])))
        elif call in FUNDAMENTAL_CALLS:
            names = FUNDAMENTAL_CALLS[call]
            if isinstance(names, str):
                # market_equity's shares default to shares_outstanding.
                found = _strings(args.get(names)) or ["shares_outstanding"]
                fundamentals.update(found)
            else:
                fundamentals.update(names)
    return factors, fundamentals


def page_support(canonical: dict) -> list[str]:
    """Why this page cannot run a valid script, one sentence a reason; empty
    when it can. Read from the canonical form, not the text: comments and
    layout cannot hide a call. A script over options has no universe: what it can
    run on is `options.support`, and it runs with `options.run_option_strategy`."""
    if "underlying" in canonical:
        return [
            "it is over options (an `underlying` line): it runs on the option "
            "history, not on a universe of assets"
        ]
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
    for table, users in sorted(missing.items()):
        reasons.append(
            f"{', '.join(sorted(users))} needs {table}, which this page does not "
            f"read yet: {WHY[table]}"
        )
    factors, fundamentals = named_tables(canonical)
    unknown = sorted(factors - set(mkt.SCRIPT_FACTORS))
    if unknown:
        reasons.append(
            f"{', '.join(unknown)} is not a factor this page reads: the factors "
            f"are {', '.join(mkt.SCRIPT_FACTORS)} (Kenneth French's daily library)"
        )
    unknown = sorted(fundamentals - set(mkt.SCRIPT_FUNDAMENTALS))
    if unknown:
        reasons.append(
            f"{', '.join(unknown)} is not a fundamental this page reads: the "
            f"fundamentals are {', '.join(mkt.SCRIPT_FUNDAMENTALS)}"
        )
    unknown = sorted(named_groups(canonical) - set(mkt.SCRIPT_GROUPS))
    if unknown:
        reasons.append(
            f"{', '.join(unknown)} is not a group this page reads: the groups "
            "are sector (GICS, also named gics), ff12 and ff49 (the Fama-French "
            "sectors and industries of the SIC code of each 10-K)"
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


def located(errors: list[dict]) -> str:
    return "The script is not valid: " + "; ".join(
        f"line {e['line']}, column {e['column']}: {e['message']}" for e in errors
    )


def _first(start: date, warm_up: dict) -> date:
    """First day to read: the warm-up ends on the first decision. Calendar
    months and trading days into calendar days, with room for holidays; more
    than needed is harmless, `start_index` says where the book opens."""
    days = int(warm_up["months"]) * 31 + int(int(warm_up["days"]) * 1.6) + 15
    return start - timedelta(days=days)


@dataclasses.dataclass(frozen=True)
class _ScriptTables:
    """The tables of #734 a script names, on the run's days, with their
    fingerprints (named in the `backtest.run` replay when revised) and what
    the response says of them."""

    factors: dict[str, tuple[np.ndarray, np.ndarray, np.ndarray]]
    fundamentals: dict[str, mkt.Events]
    groups: dict[str, np.ndarray]
    fingerprints: dict[str, str]
    conventions: dict[str, str]

    @staticmethod
    def read(
        inputs: engine._Inputs,
        factors: dict[str, mkt.FactorSeries],
        fundamental_names: set[str],
        group_names: set[str],
    ) -> "_ScriptTables":
        market = inputs.market
        for name, series in sorted(factors.items()):
            mkt.check_no_hole(name, series, market.dates)
        factor_tables = {n: series.table for n, series in sorted(factors.items())}
        fingerprints: dict[str, str] = {}
        conventions: dict[str, str] = {}
        if factor_tables:
            fingerprints["script_factors"] = qb.fingerprint(
                *(
                    array
                    for dates, values, available in factor_tables.values()
                    for array in (dates, available, values)
                )
            )
            conventions["factors"] = (
                f"Factor returns ({', '.join(factor_tables)}) from Kenneth French's "
                "daily library, in decimals, every version stored. French publishes "
                "a month at a time, one to two months behind, and a decision only "
                "reads the values available on its day. Assumption: the values of "
                "our first load (October 2026, with the history since 1926) are "
                "taken as published at the end of their month plus "
                f"{mkt.FACTOR_PUBLICATION_LAG_DAYS} days, the longest lag measured; "
                "later ones from the day they were stored."
            )
        tables: dict[str, mkt.Events] = {}
        if fundamental_names:
            tables = mkt.fundamentals(
                market.tickers, fundamental_names, market.dates[-1].astype(object)
            )
            fingerprints["fundamentals"] = qb.fingerprint(
                *(array for name in sorted(tables) for array in tables[name])
            )
            held = len({int(i) for e in tables.values() for i in e[0]})
            rules = {
                "any": "the latest balance sheet or cover page of every 10-K and 10-Q",
                "annual": "the fiscal year of the annual reports (10-K)",
            }
            read = "; ".join(
                f"{name}: {rules[mkt.SCRIPT_FUNDAMENTALS[name]]}"
                for name in sorted(tables)
            )
            conventions["fundamentals"] = (
                "Figures of the SEC filings (EDGAR, fundamentals.items), each "
                "known from its filing date, never from the end of its period "
                f"(quant-backtest B12 section 3). {read}. {held} of the "
                f"{len(market.tickers)} tickers have a filing. The filings start "
                "in 2009 and cover today's S&P 500 members only (data-ingest#60): "
                "a fundamental signal on them carries a survivorship bias."
            )
        groups = {name: mkt.groups(name, market) for name in sorted(group_names)}
        if groups:
            fingerprints["groups"] = qb.fingerprint(
                *(
                    array
                    for g in groups.values()
                    for array in (g.codes, np.array(g.labels, dtype=str))
                )
            )
            conventions["groups"] = _groups_convention(inputs, groups)
        return _ScriptTables(
            factor_tables,
            tables,
            {name: g.codes for name, g in groups.items()},
            fingerprints,
            conventions,
        )


#: What each scheme of `prices.sp500_sectors` is, and what can be wrong with
#: it (data-ingest, sources/sp500_sectors.py and docs/sources.md).
_SCHEMES = {
    "gics": (
        "the GICS sector the index itself uses (11 sectors, 10 before "
        "2016-09-19, known from 2007-03-06), read from the history of "
        "Wikipedia's list of S&P 500 companies: a change is dated by the first "
        "revision of the article that shows it, so it is read days or weeks "
        "late, never early, except the three revisions of the GICS structure "
        "(2016-09-19, 2018-09-24, 2023-03-20), dated the day the index applied "
        "them. An editor's mistake present from a stock's first revision is "
        "kept. GICS belongs to MSCI and S&P Dow Jones Indices: it is read here "
        "for internal use and its values are not shown"
    ),
    "sic": (
        "the SIC code in the header of each 10-K on EDGAR (known from 1996), in "
        "force from the day of the filing, mapped to the 12 sectors and 49 "
        "industries of Kenneth French's data library. SIC is coarse and does "
        "not agree with GICS by design; it is unknown before a change of "
        "registrant and for most members of the 1990s"
    ),
}


def _groups_convention(inputs: engine._Inputs, groups: dict[str, mkt.Groups]) -> str:
    """The source, the scheme, the point-in-time rule and the coverage of
    each group a script names."""
    market = inputs.market
    held = ~np.isnan(market.close[inputs.start_index :])
    if inputs.universe is not None:
        held &= inputs.universe[inputs.start_index :]
    parts = []
    for name, g in groups.items():
        scheme, column = mkt.SCRIPT_GROUPS[name]
        known = (g.codes[inputs.start_index :] >= 0) & held
        share = known.sum() / max(held.sum(), 1)
        what = {
            ("gics", "sector"): "GICS sector",
            ("sic", "sector"): "Fama-French 12 sector",
            ("sic", "industry"): "Fama-French 49 industry",
        }[scheme, column]
        parts.append(
            f"{name}: the {what} of each stock as it was classified at the time "
            f"({len(g.labels)} groups over the run), known on {share:.1%} of the "
            "days and stocks the run may hold"
        )
    schemes = sorted({mkt.SCRIPT_GROUPS[name][0] for name in groups})
    return (
        f"Groups from prices.sp500_sectors (data-ingest's sp500-sectors). "
        f"{'; '.join(parts)}. A decision reads the classification in force at "
        "its day's close, a spell holding from its first day to the day before "
        "the next (quant-backtest#69). A stock outside the S&P 500 that day, or "
        "on a day the sources say nothing of, is in no group and takes no part "
        "in an operation within groups (rank, demean, neutralize...): no sector "
        "is carried back. " + " ".join(f"{s.upper()}: {_SCHEMES[s]}." for s in schemes)
    )


def run_script(req: StrategyScriptRequest) -> StrategyScriptResponse:
    began = time.perf_counter()
    checked = validate(req.script)
    if not checked["ok"]:
        raise engine.Error(located(checked["errors"]))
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
    first = _first(req.start, checked["warm_up"])
    factor_names, fundamental_names = named_tables(canonical)
    if factor_names:
        # A regression's window ends on the last value published by then.
        first -= FACTOR_WARM_UP
    factors = mkt.factor_series(sorted(factor_names), first, req.end)
    inputs = engine.read_from(first, req.start, req.end, universe, req.tickers)
    market = inputs.market
    extra = _ScriptTables.read(
        inputs, factors, fundamental_names, named_groups(canonical)
    )
    inputs = dataclasses.replace(
        inputs, fingerprints={**inputs.fingerprints, **extra.fingerprints}
    )
    benchmark, benchmark_print = engine._benchmark(inputs)
    tables = inputs.tables
    membership = tables.pop("universe", None)
    result = qb.run_strategy(
        req.script,
        market.dates,
        market.close,
        initial_capital=req.initial_capital,
        universes=None if membership is None else {"sp500_members": membership},
        factors=extra.factors or None,
        fundamentals=extra.fundamentals or None,
        groups=extra.groups or None,
        allow_short=ALLOW_SHORT,
        allow_borrowing=ALLOW_BORROWING,
        **tables,
    )
    if "factors" in extra.conventions:
        # The engine's own sentence says the last value read and from when the
        # regressions are stale.
        extra.conventions[
            "factors"
        ] += f" In the engine's words: {result['conventions']['factors']}."
    result["conventions"] = {**result["conventions"], **extra.conventions}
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
