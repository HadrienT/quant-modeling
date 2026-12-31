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
"Equivalence"). `identity.script()` writes that script, so the ledger, the audit and
a future scripted run name the same strategy with the same fingerprint;
`api/tests/test_backtest_ledger.py` checks the bit-for-bit equivalence on
each method. A script on `universe all` does not say which tickers it ran on:
a trial is named by that fingerprint and its tickers together
(`identity.trial_fingerprint`, issue #765).

**The table.** `strategy_report(trials=...)` wants one row per period of the
run and one column per trial (`run_allocation_grid()['returns']`). A
recorded trial enters when its series covers every period of the run, cut
to those periods; a trial on a shorter or shifted window cannot be put on
the run's rows and is counted apart (`not_aligned`), as is a failed run (no
series). A trial on another window was still a trial of the selection: its
distinct series (`other_trials`) add to N, the number of trials of Bailey
and López de Prado (2014, eq. 2), through `strategy_report(other_trials=)`,
but not to V, the variance of the Sharpe ratios, which the engine estimates
on the table's columns, one sample (issue #739, maintainer decision).

Two trials whose columns are equal to the bit are one column
(`duplicates`), so that running the same request twice does not pass for two
strategies. When the two were recorded on different windows (the same
strategy run to a later end date, cut to this run's periods), the second is
still one more trial, choosing the window being a selection (issue #767,
maintainer decision): it adds to N as any trial on another window, and not
to V, where it would count one Sharpe ratio twice. A failed run adds to
neither: no Sharpe ratio was observed, so none could be selected (issue
#767); it is counted and shown. The response states each of these counts
beside the number of columns.
"""

from __future__ import annotations

import secrets
import threading
from dataclasses import dataclass
from typing import Optional

import numpy as np
from ..storage import get_storage
from ..tasks import Cancelled, Task
from ..valuation import value_hash
from . import engine, options, report
from . import script as sc
from . import ledger as lg
from . import schemas as s
from .identity import (  # noqa: F401 -- SP500_UNIVERSE: re-exported
    SP500_UNIVERSE,
    fingerprint,
    script,
    trial_fingerprint,
    universe_tickers,
)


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


#: The family a signed-in account's runs land in when no other is picked
#: (issue #736): the page asks for it on sign-in, so that every signed-in run
#: is counted in the ledger.
DEFAULT_NAME = "Default family"
DEFAULT_QUESTION = (
    "Every backtest run from this account's page while no other research "
    "family is picked."
)


def default_family_id(username: str) -> Optional[str]:
    """The id of the account's default family, if it has one (open or
    closed); None before the page first asked for it."""
    with _OWNER_LOCK:
        stored = get_storage().read_json(_owner_path(username)) or {}
    value = stored.get("default_family")
    return str(value) if value else None


def default_family(username: str, ledger: lg.TrialLedger) -> lg.Family:
    """The account's default research family, opened on first call and
    again after the user closed it; the same family on every other call.

    Which family is the default is a pointer kept beside the owner key in the
    account's store, not a row of the ledger: the pointer moves when a closed
    default is replaced, and the ledger takes no update (ADR-014). The lock
    makes the check-then-open atomic, so two pages opening at once get one
    family; deleting the account deletes the pointer with the key."""
    key = owner_key(username)
    assert key is not None
    with _OWNER_LOCK:
        path = _owner_path(username)
        stored = get_storage().read_json(path) or {}
        current = stored.get("default_family")
        if current:
            try:
                found = ledger.owned_family(str(current), key)
            except lg.UnknownFamily:
                found = None
            if found is not None and not found.closed:
                return found
        opened = ledger.open_family(key, DEFAULT_NAME, DEFAULT_QUESTION)
        get_storage().write_json(path, {**stored, "default_family": opened.id})
        return opened


# ── The table handed to the report ───────────────────────────────────────────


@dataclass(frozen=True)
class Table:
    returns: np.ndarray  # periods × columns
    #: The column of the trial `chosen_id`, -1 when none was asked for.
    chosen: int
    not_aligned: int
    duplicates: int
    failed: int
    recorded: int
    #: The trials on another window that add to N (issue #739): the distinct
    #: series among the `not_aligned` runs, and among the `duplicates` those
    #: recorded on another window than the column they equal (issue #767). A
    #: run repeated on the same window has the same series and is one trial.
    other_trials: int = 0
    #: Per column, the ledger rows it holds (several when duplicates), first
    #: recorded first.
    column_trials: tuple[tuple[int, ...], ...] = ()
    #: Per column, the strategy title of its first trial's script.
    titles: tuple[str, ...] = ()
    #: Per column, the tickers of its first trial (`identity.universe_tickers`).
    tickers: tuple[tuple[str, ...], ...] = ()


def title(text: str) -> str:
    """The title a strategy script declares on its first line
    (`strategy "..."`), or its first line when it declares none."""
    first = text.strip().splitlines()[0] if text.strip() else ""
    if first.startswith("strategy"):
        quoted = first[len("strategy") :].strip()
        if len(quoted) >= 2 and quoted[0] == quoted[-1] == '"':
            return quoted[1:-1]
    return first


def table(
    ledger: lg.TrialLedger,
    family_id: str,
    up_to: int,
    chosen_id: Optional[int],
    dates: np.ndarray,
) -> Table:
    """The family's trials up to row `up_to`, on the run's `dates` (one per
    period), and the column of the trial `chosen_id` (None: a validation
    grid, whose best column the engine picks)."""
    trials = ledger.trials(family_id, up_to=up_to)
    completed = [t for t in trials if t.series_digest is not None]
    stored = ledger.series(sorted({t.series_digest for t in completed}))
    dates = np.asarray(dates, dtype="datetime64[D]")
    columns: list[np.ndarray] = []
    holders: list[list[int]] = []
    titles: list[str] = []
    tickers: list[tuple[str, ...]] = []
    seen: dict[bytes, int] = {}
    chosen = -1
    not_aligned = duplicates = 0
    elsewhere: set[str] = set()
    held: set[str] = set()  # the series the columns are cut from
    for t in completed:
        series = stored[t.series_digest]
        rows = np.searchsorted(series.dates, dates)
        inside = rows < len(series.dates)
        if not inside.all() or not np.array_equal(series.dates[rows], dates):
            not_aligned += 1
            elsewhere.add(t.series_digest)
            if t.id == chosen_id:
                raise RuntimeError("the run's own series does not cover its dates")
            continue
        column = series.returns[rows]
        key = column.tobytes()
        if key in seen:
            duplicates += 1
            index = seen[key]
            if t.series_digest not in held:
                # Equal on these periods, recorded on another window: the
                # same strategy, one more choice of window (issue #767).
                elsewhere.add(t.series_digest)
            holders[index].append(t.id)
        else:
            index = seen[key] = len(columns)
            columns.append(column)
            held.add(t.series_digest)
            holders.append([t.id])
            titles.append(title(t.script))
            tickers.append(tuple(universe_tickers(t.request)))
        if t.id == chosen_id:
            chosen = index
    if chosen_id is not None and chosen < 0:
        raise RuntimeError(f"trial {chosen_id} is not in the family's ledger")
    return Table(
        returns=(np.column_stack(columns) if columns else np.empty((len(dates), 0))),
        chosen=chosen,
        not_aligned=not_aligned,
        duplicates=duplicates,
        failed=len(trials) - len(completed),
        recorded=len(trials),
        other_trials=len(elsewhere),
        column_trials=tuple(tuple(h) for h in holders),
        titles=tuple(titles),
        tickers=tuple(tickers),
    )


def _elsewhere(t: Table) -> str:
    """What the trials on another window weigh in N and V (issue #739),
    whether or not their series covers the run's periods (issue #767)."""
    if not t.other_trials:
        return ""
    return (
        f" On another window: {t.other_trials} distinct trial(s), counted in N, "
        "the number of trials, but not in V, the variance of the trials' Sharpe "
        "ratios, estimated on the table's columns only."
    )


def _failed(t: Table) -> str:
    """Failed runs are shown and not counted in N (issue #767, maintainer
    decision)."""
    return (
        f"{t.failed} failed run(s), not counted in N: no Sharpe ratio was "
        "observed, so none could be selected"
    )


#: The effective number of trials clusters the correlation matrix of the
#: trials' returns (López de Prado and Lewis 2019, §8.1; kbase
#: `lopezdeprado-lewis-2019-detection-false-investment-strategies`), which
#: needs them on the same dates: the maintainer's decision on #767 keeps it
#: on the columns and has the report say so.
_EFFECTIVE = (
    " The effective number of trials (ONC, López de Prado and Lewis 2019) is "
    "estimated on the {n} column(s) only: it clusters the correlations of the "
    "trials' returns, which need common dates."
)


def note(t: Table, family: lg.Family) -> str:
    n = t.returns.shape[1]
    out = (
        f"Research family “{family.name}”: {t.recorded} run(s) recorded, "
        f"N = {n + t.other_trials} trial(s), {n} distinct trial(s) on this run's "
        "periods handed to the report"
    )
    apart = []
    if t.failed:
        apart.append(_failed(t))
    if t.not_aligned:
        apart.append(
            f"{t.not_aligned} run(s) on a window that does not cover this run's "
            "periods"
        )
    if t.duplicates:
        apart.append(f"{t.duplicates} run(s) equal to the bit to another trial")
    if apart:
        out += "; left out of the table: " + "; ".join(apart)
    out += "." + _elsewhere(t)
    if n > 1:
        out += _EFFECTIVE.format(n=n)
    if n == 1:
        out += (
            " With one trial the engine computes no correction for the search: "
            "the validation figures are omitted, not shown as if corrected."
        )
    return out


def report_trials(
    t: Table,
    family: lg.Family,
    trial_ids: list[int],
    up_to: int,
    added: bool = True,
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
        other_trials=t.other_trials,
        duplicates=t.duplicates,
        up_to=up_to,
        added=added,
        note=note(t, family),
    )


# ── Runs in a family ─────────────────────────────────────────────────────────


def _family_run(
    ledger: lg.TrialLedger, family_id: str, ids: list[int], added: bool = True
) -> s.FamilyRun:
    family = ledger.family(family_id)
    return s.FamilyRun(
        family_id=family.id,
        family_name=family.name,
        trial_ids=ids,
        recorded=family.trials,
        failed=family.failed,
        added=added,
    )


def _already_recorded(trial: lg.NewTrial, rows: list[lg.Trial]) -> Optional[int]:
    """The latest of the family's rows that holds this very run: the same
    strategy, the same request and the same returns to the bit (issue #764).
    On revised data the returns differ, and the run is not that trial."""
    digest = lg.series_digest(trial.dates, trial.returns)
    for row in reversed(rows):
        if (
            row.series_digest == digest
            and row.request_hash == trial.request_hash
            and row.strategy_fingerprint == trial.strategy_fingerprint
        ):
            return row.id
    return None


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
    req: s.StrategyRequest, family: Optional[lg.Family], record: bool = True
) -> s.StrategyResponse:
    """`record=False` (issue #764): the run is shown, the ledger only read. A
    trial is a decision to test something; reading a link, or the same
    configuration in another family, is not one."""
    if family is None:
        return engine.run_strategy(req)
    ledger = lg.get_ledger()
    try:
        response = engine.run_strategy(req)
    except Exception as exc:
        if record:
            _record_failure(ledger, family, "strategy", req, exc)
        raise
    dates, returns = _strategy_returns(response)
    trial = new_trial("strategy", req, req, dates, returns)
    if record:
        ids = ledger.record(family.id, family.owner, [trial])
    else:
        found = _already_recorded(trial, ledger.trials(family.id))
        ids = [] if found is None else [found]
    response.family = _family_run(ledger, family.id, ids, added=record)
    return response


def _script_trial(
    req: sc.StrategyScriptRequest,
    fingerprint: str,
    dates: Optional[np.ndarray] = None,
    returns: Optional[np.ndarray] = None,
    error: Optional[str] = None,
) -> lg.NewTrial:
    request = req.model_dump(mode="json")
    return lg.NewTrial(
        kind="script",
        strategy_fingerprint=fingerprint,
        script=req.script,
        request_hash=value_hash(request),
        request=request,
        window_start=req.start,
        window_end=req.end,
        dates=dates,
        returns=returns,
        error=error,
    )


def run_script(
    req: sc.StrategyScriptRequest, family: Optional[lg.Family]
) -> sc.StrategyScriptResponse:
    """A strategy script run in a family: one trial, named by the engine's
    fingerprint of the script (`validate_strategy`, B11 §5), the identity a
    configuration's script has too, so the family's deflated Sharpe ratio
    and report count it beside the configurations (issue #737).

    A script the engine does not parse has no fingerprint: it names no
    strategy, nothing ran, and it is not recorded (the page shows the
    located errors to fix). A valid script that fails afterwards (refused by
    this page, missing data, an engine error) is a failed trial, as a
    configuration's failed run is (ADR-014)."""
    if family is None:
        return sc.run_script(req)
    checked = sc.validate(req.script)
    if not checked["ok"]:
        return sc.run_script(req)  # raises the located errors
    fingerprint = str(checked["fingerprint"])
    ledger = lg.get_ledger()
    try:
        response = sc.run_script(req)
    except Exception as exc:
        try:
            ledger.record(
                family.id,
                family.owner,
                [_script_trial(req, fingerprint, error=str(exc) or type(exc).__name__)],
            )
        except lg.LedgerError:
            pass
        raise
    dates, returns = _strategy_returns(response)
    ids = ledger.record(
        family.id, family.owner, [_script_trial(req, fingerprint, dates, returns)]
    )
    response.family = _family_run(ledger, family.id, ids)
    return response


def _option_trial(
    req: options.OptionStrategyRequest,
    fingerprint: str,
    dates: Optional[np.ndarray] = None,
    returns: Optional[np.ndarray] = None,
    error: Optional[str] = None,
) -> lg.NewTrial:
    request = req.model_dump(mode="json")
    return lg.NewTrial(
        kind="options",
        strategy_fingerprint=fingerprint,
        script=req.script,
        request_hash=value_hash(request),
        request=request,
        window_start=req.start,
        window_end=req.end,
        dates=dates,
        returns=returns,
        error=error,
    )


def option_returns(
    req: options.OptionStrategyRequest, r: options.OptionStrategyResponse
) -> tuple[np.ndarray, np.ndarray]:
    """The per-period returns of an option run, one per close after the first,
    as every recorded series.

    A book opened on the first close has already paid its costs there, so the
    first period is measured from the initial equity: compounded, the returns
    are the run's, the cost of its first trade included.

    A short book can lose more than its equity. The first close at or below
    zero is a return of -100 %, and nothing is earned afterwards: a return on
    a negative equity has no meaning, and the trial must still count."""
    value = np.asarray(r.equity, dtype=np.float64).copy()
    ruined = np.flatnonzero(value <= 0.0)
    if len(ruined):
        # Never the first value, the initial equity below: a book already
        # ruined on the first close loses everything over the first period.
        value[max(int(ruined[0]), 1) :] = 0.0
    value[0] = req.initial_equity
    before = value[:-1]
    returns = np.zeros(len(before))
    alive = before > 0.0
    returns[alive] = value[1:][alive] / before[alive] - 1.0
    return np.asarray(r.dates[1:], dtype="datetime64[D]"), returns


def run_options(
    req: options.OptionStrategyRequest,
    family: Optional[lg.Family],
    task: Optional[Task] = None,
) -> options.OptionStrategyResponse:
    """An option strategy run in a family: one trial, as a script's run
    (issue #1045), named by the engine's fingerprint of the script and by the
    root it traded (`identity.universe_tickers`).

    It runs as a task, so its row is written when it ends. Stopped half-way it
    is a failed trial (ADR-014: abandoned variants count); a task cancelled
    while it was queued never comes here, and a script the engine does not
    parse names no strategy: neither is recorded. A family closed while the
    task waited or ran refuses the trial, and the run with it."""
    if family is None:
        return options.run_option_strategy(req, task)
    checked = sc.validate(req.script)
    if not checked["ok"]:
        return options.run_option_strategy(req, task)  # raises its errors
    fingerprint = str(checked["fingerprint"])
    ledger = lg.get_ledger()
    if ledger.family(family.id).closed:
        # Said before minutes of work, not after.
        raise options.UserError(
            f"The research family {family.name!r} was closed while this run waited: "
            "it takes no new trial."
        )
    try:
        response = options.run_option_strategy(req, task)
    except Exception as exc:
        error = (
            "Cancelled before it finished."
            if isinstance(exc, Cancelled)
            else str(exc) or type(exc).__name__
        )
        try:
            ledger.record(
                family.id, family.owner, [_option_trial(req, fingerprint, error=error)]
            )
        except lg.LedgerError:
            pass
        raise
    dates, returns = option_returns(req, response)
    try:
        ids = ledger.record(
            family.id, family.owner, [_option_trial(req, fingerprint, dates, returns)]
        )
    except lg.ClosedFamily as exc:
        raise options.UserError(str(exc)) from exc
    response.family = _family_run(ledger, family.id, ids)
    return response


def validation_trials(
    ledger: lg.TrialLedger,
    family_id: str,
    run_ids: list[int],
    dates: np.ndarray,
) -> engine.TrialTable:
    """The table a validation grid's deflated Sharpe ratio counts in a family
    (issue #737): every completed trial of the family up to the grid's last
    row, on the grid's dates, the grid's own columns among them.

    Bailey and López de Prado (2014, eq. 2) deflate the best Sharpe ratio by
    the expected maximum of N trials of no skill, which grows with N and with
    V[{SR_n}], the variance of the trials' Sharpe ratios. V is estimated on
    the trials' returns over one sample of length T, the selected
    strategy's, so a trial is a column when its recorded series covers the
    grid's dates (cut to them), as in the report's table. A trial on another
    window cannot be a column, but it was a trial of the selection: its
    distinct series add to N only (`other_trials`, issue #739, maintainer
    decision), V staying that of the columns, so that it does not mix the
    sampling noise of windows of other lengths. A failed run counts in
    the family (ADR-014) but has no returns: no Sharpe ratio was seen, so
    none was selected or spreads V; it is counted in the response, neither a
    column nor in N (issue #767). Two trials equal to the bit on these dates
    are one column, kept once (Bailey and López de Prado's N counts
    independent trials; the engine's `effective_trials` (B15) goes further, by clustering, in the
    report)."""
    t = table(ledger, family_id, run_ids[-1], None, dates)
    grid_index = {trial_id: j for j, trial_id in enumerate(run_ids)}
    grid_columns: list[Optional[int]] = []
    descriptions: list[str] = []
    for holders, name, tickers in zip(t.column_trials, t.titles, t.tickers):
        ours = [grid_index[i] for i in holders if i in grid_index]
        grid_columns.append(ours[0] if ours else None)
        on = f", on {' '.join(tickers)}" if tickers else ""
        descriptions.append(f"{name} (trial #{holders[0]} of the family{on})")
    family = ledger.family(family_id)
    in_grid = sum(1 for g in grid_columns if g is not None)
    columns = len(grid_columns)
    n = columns + t.other_trials
    words = (
        f"Counted from the trial ledger of the research family “{family.name}”: "
        f"N = {n} trial(s), {in_grid} column(s) of this grid, "
        f"{columns - in_grid} from the family's earlier runs on its dates and "
        f"{t.other_trials} on another window, out of "
        f"{t.recorded} run(s) recorded up to this grid's last row. "
        f"V, the variance of the trials' Sharpe ratios, is estimated on the "
        f"{columns} column(s) alone, over the grid's {len(dates)} periods"
    )
    apart = []
    if t.failed:
        apart.append(_failed(t))
    if t.not_aligned:
        apart.append(
            f"{t.not_aligned} run(s) on a window that does not cover this grid's "
            "dates"
        )
    if t.duplicates:
        apart.append(f"{t.duplicates} run(s) equal to the bit to another column")
    if apart:
        words += "; no column for " + "; ".join(apart)
    words += "." + _elsewhere(t) + " The audit-trail journal is not read in a family."
    return engine.TrialTable(
        returns=t.returns,
        grid_columns=grid_columns,
        descriptions=descriptions,
        ledger=s.DeflatedLedger(
            family_id=family_id,
            recorded=t.recorded,
            failed=t.failed,
            not_aligned=t.not_aligned,
            other_trials=t.other_trials,
            duplicates=t.duplicates,
            up_to=run_ids[-1],
        ),
        words=words,
        other_trials=t.other_trials,
    )


def run_validation(
    req: s.ValidationRequest, family: Optional[lg.Family]
) -> s.ValidationResponse:
    """Every column of the grid is a trial of the family, and the deflated
    Sharpe ratio counts every trial of the family (issue #737)."""
    if family is None:
        return engine.run_validation(req)
    ledger = lg.get_ledger()
    recorded: list[int] = []

    def on_grid(dates: np.ndarray, returns: np.ndarray) -> engine.TrialTable:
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
        return validation_trials(ledger, family.id, recorded, dates)

    try:
        response = engine.run_validation(req, on_grid=on_grid)
    except Exception as exc:
        if not recorded:
            _record_failure(ledger, family, "validation", req, exc)
        raise
    response.family = _family_run(ledger, family.id, recorded)
    return response


def replay_validation(family_id: str, trial_ids: list[int]) -> engine.OnGrid:
    """The table a recorded validation counted: the ledger is append-only,
    so its rows up to the grid's last are the same today. Nothing is
    recorded."""
    ledger = lg.get_ledger()

    def on_grid(dates: np.ndarray, returns: np.ndarray) -> engine.TrialTable:
        return validation_trials(ledger, family_id, list(trial_ids), dates)

    return on_grid


#: (the run's period dates, its returns) → (table of trials, chosen column,
#: what the response says about them), or None: a run outside any family.
TrialsHook = report.Trials


def run_report(
    req: s.StrategyRequest, family: Optional[lg.Family], record: bool = True
) -> s.StrategyReportResponse:
    """`record=False` (issue #764): nothing is written. When the family holds
    this run already, the report is that trial's, against every row recorded
    so far, those after it included: its N is the search as it stands, not as
    it stood when the run was made. When it does not, the report is made
    outside the family: a correction that did not count this run would look
    corrected."""
    if family is None:
        return report.run_report(req)
    ledger = lg.get_ledger()
    recorded: list[int] = []

    def trials(dates: np.ndarray, returns: np.ndarray):
        trial = new_trial("report", req, req, dates, returns)
        if record:
            recorded.extend(ledger.record(family.id, family.owner, [trial]))
            (trial_id,) = recorded
            up_to = trial_id
        else:
            rows = ledger.trials(family.id)
            found = _already_recorded(trial, rows)
            if found is None:
                return None
            trial_id, up_to = found, rows[-1].id
        t = table(ledger, family.id, up_to, trial_id, dates)
        info = report_trials(
            t, ledger.family(family.id), [trial_id], up_to, added=record
        )
        return t.returns, t.chosen, info

    try:
        return report.run_report(req, trials)
    except Exception as exc:
        if record and not recorded:
            _record_failure(ledger, family, "report", req, exc)
        raise


def replay_trials(
    family_id: str, trial_id: int, up_to: Optional[int] = None
) -> TrialsHook:
    """The table a report received: the ledger is append-only, so its rows up
    to `up_to` are the same today. `up_to` is the report's own row (the
    default) when it added one, and the last row it read when it was made on
    an earlier trial (issue #764). Nothing is recorded."""
    ledger = lg.get_ledger()
    last = trial_id if up_to is None else up_to

    def trials(dates: np.ndarray, returns: np.ndarray):
        t = table(ledger, family_id, last, trial_id, dates)
        info = report_trials(t, ledger.family(family_id), [trial_id], last, added=False)
        return t.returns, t.chosen, info

    return trials


# ── The ledger's rows as the API shows them ──────────────────────────────────


def family_out(f: lg.Family, default_id: Optional[str] = None) -> s.ResearchFamily:
    return s.ResearchFamily(
        id=f.id,
        default=f.id == default_id,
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
        tickers=universe_tickers(t.request),
        trial_fingerprint=trial_fingerprint(t.strategy_fingerprint, t.request),
        script=t.script,
        request_hash=t.request_hash,
        window_start=t.window_start,
        window_end=t.window_end,
        series_digest=t.series_digest,
        error=t.error,
        created_at=t.created_at,
        row_hash=t.row_hash,
    )
