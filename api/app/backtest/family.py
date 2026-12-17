"""A run inside a research family: its strategy's identity, its row in the
trial ledger (`ledger.py`) and the table of the family's trials the report
receives (issue #623; quant-backtest ADR-014).

Nothing is computed here either (see `engine.py`): the fingerprint is the
wheel's `validate_strategy()`, the returns are the run's, and the table is
the recorded series put side by side on the run's dates.

**The strategy's identity.** The routes take a configuration (method,
look-back, rebalancing, cap, cost, timing, universe), not a script. The
wheel's fingerprint is that of a script (B11 §5: SHA-256 of the canonical
form, the title left out), and a script whose portfolio is a built-in method
runs, bit for bit, as `run_allocation` with the same settings (B11 §7,
"Equivalence"). `script()` writes that script, so the ledger, the audit and
a future scripted run name the same strategy with the same fingerprint;
`api/tests/test_backtest_ledger.py` checks the bit-for-bit equivalence on
each method.

**The table.** `strategy_report(trials=...)` wants one row per period of the
run and one column per trial (`run_allocation_grid()['returns']`). A
recorded trial enters when its series covers every period of the run, cut
to those periods; a trial on a shorter or shifted window cannot be put on
the run's rows and is counted apart (`not_aligned`), as is a failed run (no
series). Two trials whose columns are equal to the bit are one test on these
periods and are kept once (`duplicates`), so that running the same request
twice does not pass for two strategies. The response states each of these
counts beside the number of columns.
"""

from __future__ import annotations

import secrets
import threading
from dataclasses import dataclass
from typing import Callable, Optional

import numpy as np
import quantbacktest as qb
from ..storage import get_storage
from ..valuation import value_hash
from . import engine, report
from . import ledger as lg
from . import schemas as s

#: The script language's name of the S&P 500 membership table; the
#: universe a run reads is handed to the engine under this name.
SP500_UNIVERSE = "sp500_members"


def _percent(fraction: float) -> str:
    # 12 significant digits: a cap typed as 0.07 is written 7%, not
    # 7.000000000000001%; 7% is read back as 0.07, the double of the request.
    return f"{format(fraction * 100.0, '.12g')}%"


def script(config: s.Configuration, window: s._Window) -> str:
    """The strategy script of a configuration (B11 §3), equivalent to the
    `run_allocation` call `engine.allocate` makes."""
    rebalance = (
        "monthly" if config.rebalance == "monthly" else f"every({config.rebalance}d)"
    )
    arguments = f"window={config.lookback}d"
    if config.method in s.BOUNDED_METHODS:
        arguments += f", max_weight={_percent(config.max_weight)}"
    universe = SP500_UNIVERSE if window.universe == "sp500" else "all"
    cost = format(window.proportional_cost_bps, ".12g")
    return (
        f'strategy "{config.method} {config.lookback}d"\n'
        f"universe {universe}\n"
        f"schedule rebalance {rebalance}, execute {window.timing}\n"
        f"portfolio {config.method}({arguments})\n"
        f"costs proportional({cost}bp)\n"
    )


def fingerprint(text: str) -> str:
    checked = qb.validate_strategy(text)
    if not checked["ok"]:
        # A configuration the request model accepted always writes a valid
        # script; an error here is a bug of `script()`, not of the request.
        raise RuntimeError(
            f"the strategy script does not validate: {checked['errors']}"
        )
    return str(checked["fingerprint"])


def _request(window: s._Window, config: Optional[s.Configuration]) -> dict:
    """The request of one trial: a validation grid's column is the window
    with that configuration."""
    request = window.model_dump(mode="json")
    if config is not None:
        request.pop("grid", None)
        request.update(config.model_dump(mode="json"))
    return request


def new_trial(
    kind: str,
    window: s._Window,
    config: s.Configuration,
    dates: Optional[np.ndarray] = None,
    returns: Optional[np.ndarray] = None,
    error: Optional[str] = None,
) -> lg.NewTrial:
    text = script(config, window)
    request = _request(window, config if kind == "validation" else None)
    return lg.NewTrial(
        kind=kind,
        strategy_fingerprint=fingerprint(text),
        script=text,
        request_hash=value_hash(request),
        request=request,
        window_start=window.start,
        window_end=window.end,
        dates=dates,
        returns=returns,
        error=error,
    )


def failed(kind: str, req: s._Window, error: str) -> list[lg.NewTrial]:
    """The rows of a run that failed: one per configuration it tried."""
    configs = req.grid if isinstance(req, s.ValidationRequest) else [req]
    return [new_trial(kind, req, c, error=error) for c in configs]


# ── Owners ───────────────────────────────────────────────────────────────────

_OWNERS = "backtest/ledger_owners"
_OWNER_LOCK = threading.Lock()


def _owner_path(username: str) -> str:
    safe = username.strip().lower().replace("/", "_").replace("..", "_") or "_anon"
    return f"{_OWNERS}/{safe}"


def owner_key(username: str, create: bool = True) -> Optional[str]:
    """The random key that owns the account's families in the ledger, kept
    in the account's store. The ledger never holds the username: deleting
    the account deletes this key (`forget_owner`), and its rows, which stay,
    no longer name anyone."""
    with _OWNER_LOCK:
        stored = get_storage().read_json(_owner_path(username))
        if stored and stored.get("key"):
            return str(stored["key"])
        if not create:
            return None
        key = secrets.token_hex(32)
        get_storage().write_json(_owner_path(username), {"key": key})
        return key


def forget_owner(username: str) -> bool:
    with _OWNER_LOCK:
        return get_storage().delete(_owner_path(username))


# ── The table handed to the report ───────────────────────────────────────────


@dataclass(frozen=True)
class Table:
    returns: np.ndarray  # periods × columns
    chosen: int
    not_aligned: int
    duplicates: int
    failed: int
    recorded: int


def table(
    ledger: lg.TrialLedger,
    family_id: str,
    up_to: int,
    chosen_id: int,
    dates: np.ndarray,
) -> Table:
    """The family's trials up to row `up_to`, on the run's `dates` (one per
    period), and the column of the trial `chosen_id`."""
    trials = ledger.trials(family_id, up_to=up_to)
    completed = [t for t in trials if t.series_digest is not None]
    stored = ledger.series(sorted({t.series_digest for t in completed}))
    dates = np.asarray(dates, dtype="datetime64[D]")
    columns: list[np.ndarray] = []
    seen: dict[bytes, int] = {}
    chosen = -1
    not_aligned = duplicates = 0
    for t in completed:
        series = stored[t.series_digest]
        rows = np.searchsorted(series.dates, dates)
        inside = rows < len(series.dates)
        if not inside.all() or not np.array_equal(series.dates[rows], dates):
            not_aligned += 1
            if t.id == chosen_id:
                raise RuntimeError("the run's own series does not cover its dates")
            continue
        column = series.returns[rows]
        key = column.tobytes()
        if key in seen:
            duplicates += 1
            index = seen[key]
        else:
            index = seen[key] = len(columns)
            columns.append(column)
        if t.id == chosen_id:
            chosen = index
    if chosen < 0:
        raise RuntimeError(f"trial {chosen_id} is not in the family's ledger")
    return Table(
        returns=np.column_stack(columns),
        chosen=chosen,
        not_aligned=not_aligned,
        duplicates=duplicates,
        failed=len(trials) - len(completed),
        recorded=len(trials),
    )


def note(t: Table, family: lg.Family) -> str:
    n = t.returns.shape[1]
    out = (
        f"Research family “{family.name}”: {t.recorded} run(s) recorded, "
        f"{n} distinct trial(s) on this run's periods handed to the report"
    )
    apart = []
    if t.failed:
        apart.append(f"{t.failed} failed run(s), without returns")
    if t.not_aligned:
        apart.append(
            f"{t.not_aligned} run(s) on a window that does not cover this run's "
            "periods"
        )
    if t.duplicates:
        apart.append(f"{t.duplicates} run(s) equal to the bit to another trial")
    if apart:
        out += "; left out of the table: " + ", ".join(apart)
    out += "."
    if n == 1:
        out += (
            " With one trial the engine computes no correction for the search: "
            "the validation figures are omitted, not shown as if corrected."
        )
    return out


def report_trials(
    t: Table, family: lg.Family, trial_ids: list[int], up_to: int
) -> s.ReportTrials:
    return s.ReportTrials(
        family_id=family.id,
        family_name=family.name,
        trial_ids=trial_ids,
        recorded=t.recorded,
        failed=t.failed,
        columns=int(t.returns.shape[1]),
        chosen_trial=t.chosen,
        not_aligned=t.not_aligned,
        duplicates=t.duplicates,
        up_to=up_to,
        note=note(t, family),
    )


# ── Runs in a family ─────────────────────────────────────────────────────────


def _family_run(ledger: lg.TrialLedger, family_id: str, ids: list[int]) -> s.FamilyRun:
    family = ledger.family(family_id)
    return s.FamilyRun(
        family_id=family.id,
        family_name=family.name,
        trial_ids=ids,
        recorded=family.trials,
        failed=family.failed,
    )


def _record_failure(
    ledger: lg.TrialLedger, family: lg.Family, kind: str, req, exc: Exception
) -> None:
    """A run that failed is a trial too (ADR-014: every variant counts,
    failed and abandoned ones included). A closed family raises here as on
    a completed run; the run's own error is what the caller sees."""
    try:
        ledger.record(
            family.id, family.owner, failed(kind, req, str(exc) or type(exc).__name__)
        )
    except lg.LedgerError:
        pass


def _strategy_returns(r: s.StrategyResponse) -> tuple[np.ndarray, np.ndarray]:
    """The run's per-period returns from its values, the operation of
    `engine._returns` on the same doubles: equal to the bit to the series a
    report of the same request records."""
    value = np.asarray(r.strategy.value, dtype=np.float64)
    dates = np.asarray(r.dates[1:], dtype="datetime64[D]")
    return dates, value[1:] / value[:-1] - 1.0


def run_strategy(
    req: s.StrategyRequest, family: Optional[lg.Family]
) -> s.StrategyResponse:
    if family is None:
        return engine.run_strategy(req)
    ledger = lg.get_ledger()
    try:
        response = engine.run_strategy(req)
    except Exception as exc:
        _record_failure(ledger, family, "strategy", req, exc)
        raise
    dates, returns = _strategy_returns(response)
    ids = ledger.record(
        family.id, family.owner, [new_trial("strategy", req, req, dates, returns)]
    )
    response.family = _family_run(ledger, family.id, ids)
    return response


def run_validation(
    req: s.ValidationRequest, family: Optional[lg.Family]
) -> s.ValidationResponse:
    """Every column of the grid is a trial of the family."""
    if family is None:
        return engine.run_validation(req)
    ledger = lg.get_ledger()
    recorded: list[int] = []

    def on_grid(dates: np.ndarray, returns: np.ndarray) -> None:
        recorded.extend(
            ledger.record(
                family.id,
                family.owner,
                [
                    new_trial("validation", req, c, dates, returns[:, j])
                    for j, c in enumerate(req.grid)
                ],
            )
        )

    try:
        response = engine.run_validation(req, on_grid=on_grid)
    except Exception as exc:
        if not recorded:
            _record_failure(ledger, family, "validation", req, exc)
        raise
    response.family = _family_run(ledger, family.id, recorded)
    return response


#: (the run's period dates, its returns) → (table of trials, chosen column,
#: what the response says about them).
TrialsHook = Callable[[np.ndarray, np.ndarray], tuple[np.ndarray, int, s.ReportTrials]]


def run_report(
    req: s.StrategyRequest, family: Optional[lg.Family]
) -> s.StrategyReportResponse:
    if family is None:
        return report.run_report(req)
    ledger = lg.get_ledger()
    recorded: list[int] = []

    def trials(dates: np.ndarray, returns: np.ndarray):
        recorded.extend(
            ledger.record(
                family.id, family.owner, [new_trial("report", req, req, dates, returns)]
            )
        )
        (trial_id,) = recorded
        t = table(ledger, family.id, trial_id, trial_id, dates)
        info = report_trials(t, ledger.family(family.id), recorded, trial_id)
        return t.returns, t.chosen, info

    try:
        return report.run_report(req, trials)
    except Exception as exc:
        if not recorded:
            _record_failure(ledger, family, "report", req, exc)
        raise


def replay_trials(family_id: str, trial_id: int) -> TrialsHook:
    """The table a recorded report received: the ledger is append-only, so
    its rows up to the report's own are the same today. Nothing is
    recorded."""
    ledger = lg.get_ledger()

    def trials(dates: np.ndarray, returns: np.ndarray):
        t = table(ledger, family_id, trial_id, trial_id, dates)
        info = report_trials(t, ledger.family(family_id), [trial_id], trial_id)
        return t.returns, t.chosen, info

    return trials


# ── The ledger's rows as the API shows them ──────────────────────────────────


def family_out(f: lg.Family) -> s.ResearchFamily:
    return s.ResearchFamily(
        id=f.id,
        name=f.name,
        question=f.question,
        created_at=f.created_at,
        closed=f.closed,
        closed_at=f.closed_at,
        close_reason=f.close_reason,
        trials=f.trials,
        failed=f.failed,
    )


def trial_out(t: lg.Trial) -> s.LedgerTrial:
    return s.LedgerTrial(
        id=t.id,
        kind=t.kind,
        status=t.status,
        strategy_fingerprint=t.strategy_fingerprint,
        script=t.script,
        request_hash=t.request_hash,
        window_start=t.window_start,
        window_end=t.window_end,
        series_digest=t.series_digest,
        error=t.error,
        created_at=t.created_at,
        row_hash=t.row_hash,
    )
