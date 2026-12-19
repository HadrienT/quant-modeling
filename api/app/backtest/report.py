"""The strategy report: `strategy_report()` of the wheel on a strategy run
(quant-backtest B14, ADR-016: the report is data, the page draws it; issue
#624).

As in `engine.py`, nothing is computed here: the run is the strategy route's
(`engine.allocate`), the report is the wheel's, and this module only reshapes
it (dates into strings, NaN into null, the sections into a list in the
engine's order).

The pinned wheel may predate B14. `available()` says whether the installed
one has the function; the route then answers 501 with the reason, and the
universe route carries the flag so the page hides the report rather than
offering a button that fails.
"""

from __future__ import annotations

import hashlib
import json
import math
import time
from datetime import date
from typing import Any, Callable, Optional

import numpy as np
import quantbacktest as qb

from . import engine, identity
from . import market as mkt
from . import schemas as s


class Unavailable(RuntimeError):
    """The installed wheel has no `strategy_report()`."""


def available() -> bool:
    return hasattr(qb, "strategy_report")


def unavailable_reason() -> str:
    info = qb.build_info()
    return (
        f"The installed backtest engine (quantbacktest {info['version']}, "
        f"commit {info['git_sha'][:12]}) has no strategy report: it comes with "
        "quant-backtest B14, a newer engine than the one this server pins."
    )


def data_fingerprint(fingerprints: dict[str, str]) -> str:
    """SHA-256 of the tables' fingerprints, keys sorted: one string that
    names every table the run read (64 hexadecimal digits, as the wheel's
    `fingerprint()`)."""
    canonical = json.dumps(fingerprints, sort_keys=True, separators=(",", ":"))
    return hashlib.sha256(canonical.encode()).hexdigest()


# ── Shapes ───────────────────────────────────────────────────────────────────


def _plain(value: Any) -> Any:
    """numpy into JSON: arrays into lists, dates into "YYYY-MM-DD", NaN and
    NaT into None."""
    if isinstance(value, dict):
        return {str(k): _plain(v) for k, v in value.items()}
    if isinstance(value, (list, tuple)):
        return [_plain(v) for v in value]
    if isinstance(value, np.ndarray):
        # datetime64[D] lists as datetime.date, NaT as None.
        return [_plain(v) for v in value.tolist()]
    if isinstance(value, np.datetime64):
        return None if np.isnat(value) else str(value.astype("datetime64[D]"))
    if isinstance(value, date):
        return value.isoformat()
    if isinstance(value, np.generic):
        value = value.item()
    if isinstance(value, float) and not math.isfinite(value):
        return None
    return value


def _section(name: str, raw: dict) -> s.ReportSection:
    return s.ReportSection(
        name=name,
        figures={k: engine._metric(m) for k, m in raw.get("figures", {}).items()},
        charts={
            k: s.ReportChart(**_plain(c)) for k, c in raw.get("charts", {}).items()
        },
        tables={
            k: s.ReportTable(**_plain(t)) for k, t in raw.get("tables", {}).items()
        },
        omitted=dict(raw.get("omitted", {})),
    )


def _identity(raw: dict) -> s.ReportIdentity:
    days = raw["undefined_days"]
    return s.ReportIdentity(
        script=_plain(raw.get("script")),
        data_fingerprint=raw.get("data_fingerprint"),
        conventions=dict(raw["conventions"]),
        undefined_days=s.UndefinedDays(
            rule=str(days["rule"]),
            count=int(days["count"]),
            dates=engine._days(np.asarray(days["dates"], dtype="datetime64[D]")),
            messages=[str(m) for m in days["messages"]],
        ),
        build_info={k: str(v) for k, v in raw["build_info"].items()},
        settings=_plain(raw["settings"]),
    )


# ── The run ──────────────────────────────────────────────────────────────────


#: (the run's period dates, its returns) → (the table of the research
#: family's trials, the column of this run, what the response says of them):
#: `family.run_report` records the run in the trial ledger and reads the
#: table back (issue #623); a replay reads the ledger as it was. None: the run
#: is in no trial of the family, and the report is made outside it (#764).
Trials = Callable[
    [np.ndarray, np.ndarray], Optional[tuple[np.ndarray, int, s.ReportTrials]]
]


def run_report(
    req: s.StrategyRequest, trials: Optional[Trials] = None
) -> s.StrategyReportResponse:
    if not available():
        raise Unavailable(unavailable_reason())
    began = time.perf_counter()
    inputs, benchmark, benchmark_print, result = engine.allocate(req)
    market = inputs.market
    fingerprints = {**inputs.fingerprints, "benchmark": benchmark_print}
    table, chosen, family = None, None, None
    if trials is not None:
        # A period ends on each day after the book opens (`engine._returns`):
        # the rows `strategy_report` wants the trials on.
        dates = market.dates[inputs.start_index + 1 :]
        returns = engine._returns(result["strategy"]["value"])
        counted = trials(dates, returns)
        if counted is not None:
            table, chosen, family = counted
            # The table is an input of the report like the market: its
            # fingerprint enters the data fingerprint, and a replay that read
            # other trials would say so.
            fingerprints["trials"] = qb.fingerprint(table)
    fingerprint = data_fingerprint(fingerprints)

    # French's factors are published with a lag and the report refuses a
    # factor row that is missing: the attribution regresses on the benchmark
    # (the strategy route keeps the French regression on its own window).
    raw = qb.strategy_report(
        result,
        dates=market.dates,
        cash_rate=inputs.cash_rate,
        benchmark=benchmark,
        assets=list(market.tickers),
        bootstrap_replications=req.bootstrap_replications,
        mean_block_length=req.mean_block_length,
        seed=req.seed,
        newey_west_lags=req.newey_west_lags,
        # The page runs configurations; the script each one is, so that the
        # report names the strategy by itself (issue #768).
        script=identity.strategy_document(req, req),
        data_fingerprint=fingerprint,
        trials=table,
        chosen_trial=chosen,
        # The family's trials on another window: in N, not in V (#739).
        other_trials=0 if family is None else family.other_trials,
        threads=engine.THREADS,
    )
    return s.StrategyReportResponse(
        tickers=list(market.tickers),
        benchmark_ticker=mkt.BENCHMARK,
        sections=[_section(name, raw[name]) for name in raw["sections"]],
        identity=_identity(raw["identity"]),
        quality=engine._quality(raw["data_quality"]["issues"], market.tickers),
        omitted=dict(raw["omitted"]),
        trials=1 if table is None else int(table.shape[1]),
        data_fingerprint=fingerprint,
        data=engine._data(inputs, fingerprints),
        engine=engine.build(),
        compute_ms=(time.perf_counter() - began) * 1e3,
        family=family,
    )
