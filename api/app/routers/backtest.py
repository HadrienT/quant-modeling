"""Router — backtests (blueprint/wp/24-backtest.md, lot B8).

GET  /api/backtest/universe     what can be backtested, and on which engine
POST /api/backtest/strategy     an allocation strategy, with its comparison
                                points, its metrics and their intervals
POST /api/backtest/report       the strategy report of quant-backtest B14:
                                every figure with its interval, every chart
                                as series (501 on a wheel without it)
POST /api/backtest/script       a strategy script of quant-backtest B11,
                                run with the strategy route's comparison
                                points (issue #622)
POST /api/backtest/validation   a grid of configurations against overfitting
POST /api/backtest/hedging      an option delta-hedged in a simulated world:
                                a task (minutes in a Heston world), whose id
                                is returned at once
POST /api/backtest/options      a strategy script over SPX options on their
                                end-of-day history: a task
POST /api/backtest/options/starts
                                the same strategy from each day of one of its
                                cycles: a task, on demand
POST /api/backtest/risk-model   a portfolio's VaR against its hypothetical
                                P&L over a year: a task
GET  /api/backtest/tasks/{id}   a task's progress, then its result
DELETE /api/backtest/tasks/{id} cancel it

POST /api/backtest/families                 open a research family
POST /api/backtest/families/default         the account's default family,
                                            opened on first call (issue #736)
GET  /api/backtest/families                 the account's families
GET  /api/backtest/families/{id}            one, with its trial count
GET  /api/backtest/families/{id}/trials     its rows of the trial ledger
POST /api/backtest/families/{id}/close      close it: no new trial, nothing removed
POST /api/backtest/families/{id}/trials/{trial}/promotion
                                            the quant-trading package of one of
                                            its reports, or the criteria that
                                            refuse it (issue #625, ADR-012)

The strategy, script, report, validation and options routes take
`?family=<id>`: the run is then recorded in the trial ledger (issue #623, `backtest/ledger.py`),
failed or not; the report receives the table of every trial of the family,
and the validation's deflated Sharpe ratio counts it (issue #737). The strategy
and report routes take `&record=false` to show a run without making it a trial
(issue #764): the ledger is read and not written.

It validates, reads, calls the `quantbacktest` wheel and returns: the engine
lives in the quant-backtest repository and nothing is computed here
(`backtest/engine.py` says what little is done to a number). Every run emits a
`backtest.run` audit event that `POST /api/admin/replay/{id}` replays.
"""

from __future__ import annotations

from typing import Any, Callable, Literal, Optional

from fastapi import APIRouter, Depends, HTTPException, Query
from pydantic import BaseModel
from starlette.concurrency import run_in_threadpool

from ..audit import emit
from .. import compute_slots, tasks
from ..auth import optional_user, require_user
from ..backtest import (
    engine,
    family,
    market,
    promotion,
    record,
    report,
    script,
    universe,
)
from ..backtest import ledger as lg
from ..backtest import options
from ..backtest.hedging import HedgingRequest, HedgingResponse, run_hedging
from ..backtest.option_starts import OptionStartsResponse, run_option_starts
from ..backtest.options import (
    OptionHistory,
    OptionStrategyRequest,
    OptionStrategyResponse,
)
from ..backtest.risk_model import RiskModelRequest, RiskModelResponse, run_risk_model
from ..backtest.schemas import (
    FamilyClose,
    FamilyCreate,
    LedgerTrial,
    ResearchFamily,
    StrategyReportResponse,
    StrategyRequest,
    StrategyResponse,
    UniverseResponse,
    ValidationRequest,
    ValidationResponse,
)

router = APIRouter(prefix="/api/backtest", tags=["backtest"])

_ERRORS = {
    422: {"description": "A datum is missing, or the engine refuses the request."},
    503: {"description": "The market data store is unreachable."},
}


#: Of the routes that compute.
_RUN_ERRORS = {
    **_ERRORS,
    408: {"description": "The backtest ran past its timeout."},
    429: {"description": "Every computing slot is taken: retry in a few seconds."},
}

_FAMILY_ERRORS = {
    401: {"description": "A research family belongs to an account: sign in."},
    404: {"description": "No such research family on this account."},
    409: {"description": "The research family is closed: it takes no new trial."},
}


async def _guarded(call: Callable[..., Any], *args: Any, computes: bool = True) -> Any:
    """`call(*args)` off the event loop (the engine releases the GIL), in one
    of the computing slots every heavy route shares (compute_slots.py: 429
    when they are all taken, 408 past the timeout); `computes=False`: a read
    of the database, which takes none."""
    try:
        if not computes:
            return await run_in_threadpool(call, *args)
        return await compute_slots.run(
            call, *args, what="backtest", share=compute_slots.backtests
        )
    except (market.MissingData, engine.Error) as exc:
        # Both carry an English message meant to be shown as it is.
        raise HTTPException(status_code=422, detail=str(exc)) from exc
    except lg.ClosedFamily as exc:
        raise HTTPException(status_code=409, detail=str(exc)) from exc
    except lg.UnknownFamily as exc:
        raise HTTPException(status_code=404, detail=str(exc)) from exc


def _audited(kind: str, call: Callable[..., Any], req: Any, *args: Any) -> Any:
    """`call(req, *args)`, then its audit event, both on the thread that
    computes: a run its request gave up on (408) still ends, and still leaves
    its trial in the ledger."""
    response = call(req, *args)
    emit(record.EVENT_TYPE, record.payload(kind, req, response))
    return response


FamilyQuery = Query(
    None,
    alias="family",
    description="A research family of the account: the run is recorded in its "
    "trial ledger, and a report receives every trial of the family.",
    max_length=64,
)


RecordQuery = Query(
    True,
    alias="record",
    description="With `family`: whether this run is a trial. False shows it "
    "without writing to the ledger; `family.trial_ids` then names the row an "
    "earlier identical run left, if there is one, and a report counts the "
    "family's trials only in that case.",
)


def _family(
    family_id: Optional[str], user: Optional[str], record: bool = True
) -> Optional[lg.Family]:
    """The family a run is recorded in, open, or the one it is read against,
    open or closed; checked before anything runs."""
    if family_id is None:
        return None
    if user is None:
        raise HTTPException(
            status_code=401,
            detail="A research family belongs to an account: sign in to run in one.",
        )
    try:
        found = lg.get_ledger().owned_family(family_id, family.owner_key(user))
    except lg.UnknownFamily as exc:
        raise HTTPException(status_code=404, detail=str(exc)) from exc
    if record and found.closed:
        raise HTTPException(
            status_code=409,
            detail=f"The research family {found.name!r} is closed: it takes no new "
            "trial. Open another family for a new question.",
        )
    return found


@router.get("/universe", response_model=UniverseResponse, responses=_ERRORS)
async def backtest_universe() -> UniverseResponse:
    return await _guarded(universe.universe, computes=False)


@router.post(
    "/strategy",
    response_model=StrategyResponse,
    responses={**_RUN_ERRORS, **_FAMILY_ERRORS},
)
async def backtest_strategy(
    req: StrategyRequest,
    family_id: Optional[str] = FamilyQuery,
    recorded: bool = RecordQuery,
    user: Optional[str] = Depends(optional_user),
) -> StrategyResponse:
    found = _family(family_id, user, recorded)
    return await _guarded(
        _audited, "strategy", family.run_strategy, req, found, recorded
    )


@router.post(
    "/script",
    response_model=script.StrategyScriptResponse,
    responses={**_RUN_ERRORS, **_FAMILY_ERRORS},
)
async def backtest_script(
    req: script.StrategyScriptRequest,
    family_id: Optional[str] = FamilyQuery,
    user: Optional[str] = Depends(optional_user),
) -> script.StrategyScriptResponse:
    found = _family(family_id, user)
    return await _guarded(_audited, "script", family.run_script, req, found)


class ReportUnavailable(HTTPException):
    """A 501 the page can tell apart: `code` replaces the generic `error`
    in the error body (main.py)."""

    code = "report_unavailable"

    def __init__(self) -> None:
        super().__init__(status_code=501, detail=report.unavailable_reason())


@router.post(
    "/report",
    response_model=StrategyReportResponse,
    responses={
        **_RUN_ERRORS,
        **_FAMILY_ERRORS,
        501: {"description": "The installed engine has no strategy report."},
    },
)
async def backtest_report(
    req: StrategyRequest,
    family_id: Optional[str] = FamilyQuery,
    recorded: bool = RecordQuery,
    user: Optional[str] = Depends(optional_user),
) -> StrategyReportResponse:
    if not report.available():
        raise ReportUnavailable()
    found = _family(family_id, user, recorded)
    return await _guarded(_audited, "report", family.run_report, req, found, recorded)


@router.post(
    "/validation",
    response_model=ValidationResponse,
    responses={**_RUN_ERRORS, **_FAMILY_ERRORS},
)
async def backtest_validation(
    req: ValidationRequest,
    family_id: Optional[str] = FamilyQuery,
    user: Optional[str] = Depends(optional_user),
) -> ValidationResponse:
    found = _family(family_id, user)
    return await _guarded(_audited, "validation", family.run_validation, req, found)


# ── Hedging: a task ──────────────────────────────────────────────────────────


class TaskStatus(BaseModel):
    id: str
    kind: str
    status: Literal["queued", "running", "done", "failed", "cancelled"]
    progress: float
    step: str
    #: Tasks running or waiting before this one (0: it runs).
    ahead: int
    error: Optional[str] = None
    hedging: Optional[HedgingResponse] = None
    risk_model: Optional[RiskModelResponse] = None
    options: Optional[OptionStrategyResponse] = None
    option_starts: Optional[OptionStartsResponse] = None


def _status(task: tasks.Task) -> TaskStatus:
    return TaskStatus(
        id=task.id,
        kind=task.kind,
        status=task.status,
        progress=task.progress,
        step=task.step,
        ahead=tasks.position(task) if task.status == "queued" else 0,
        error=task.error,
        hedging=task.result if task.kind == "hedging" else None,
        risk_model=task.result if task.kind == "risk_model" else None,
        options=task.result if task.kind == "options" else None,
        option_starts=task.result if task.kind == "option_starts" else None,
    )


@router.post(
    "/hedging",
    response_model=TaskStatus,
    status_code=202,
    responses={429: {"description": "Too many backtests queued."}},
)
async def backtest_hedging(req: HedgingRequest) -> TaskStatus:
    def record_it(response: HedgingResponse) -> None:
        emit(record.EVENT_TYPE, record.payload("hedging", req, response))

    try:
        task = tasks.submit("hedging", lambda t: run_hedging(req, t), on_done=record_it)
    except tasks.QueueFull as exc:
        raise HTTPException(status_code=429, detail=str(exc)) from exc
    return _status(task)


@router.post(
    "/risk-model",
    response_model=TaskStatus,
    status_code=202,
    responses={429: {"description": "Too many long runs queued."}},
)
async def backtest_risk_model(req: RiskModelRequest) -> TaskStatus:
    def record_it(response: RiskModelResponse) -> None:
        emit(record.EVENT_TYPE, record.payload("risk_model", req, response))

    try:
        task = tasks.submit(
            "risk_model", lambda t: run_risk_model(req, t), on_done=record_it
        )
    except tasks.QueueFull as exc:
        raise HTTPException(status_code=429, detail=str(exc)) from exc
    return _status(task)


@router.get("/options/history", response_model=list[OptionHistory])
async def backtest_options_history() -> list[OptionHistory]:
    """The option roots an option strategy can run on, with the days stored and
    whose chains they come from."""
    return await run_in_threadpool(options.histories)


@router.post(
    "/options",
    response_model=TaskStatus,
    status_code=202,
    responses={
        **_FAMILY_ERRORS,
        429: {"description": "Too many long runs queued."},
    },
)
async def backtest_options(
    req: OptionStrategyRequest,
    family_id: Optional[str] = FamilyQuery,
    user: Optional[str] = Depends(optional_user),
) -> TaskStatus:
    """A strategy script over SPX options, or covered calls on a stock, on the
    end-of-day history (quant-backtest B18): a task, polled at `/tasks/{id}`. In a family its
    trial is recorded when the task ends (issue 1045)."""
    found = _family(family_id, user)

    def record_it(response: OptionStrategyResponse) -> None:
        emit(record.EVENT_TYPE, record.payload("options", req, response))

    try:
        task = tasks.submit(
            "options", lambda t: family.run_options(req, found, t), on_done=record_it
        )
    except tasks.QueueFull as exc:
        raise HTTPException(status_code=429, detail=str(exc)) from exc
    return _status(task)


@router.post(
    "/options/starts",
    response_model=TaskStatus,
    status_code=202,
    responses={429: {"description": "Too many long runs queued."}},
)
async def backtest_option_starts(req: OptionStrategyRequest) -> TaskStatus:
    """How much an option strategy's result owes to its first day: the same
    request started on each close of one of its cycles, every run measured over
    the same days. A task, polled at `/tasks/{id}`. It is no trial: nothing is
    chosen among the starts."""

    def record_it(response: OptionStartsResponse) -> None:
        emit(record.EVENT_TYPE, record.payload("option_starts", req, response))

    try:
        task = tasks.submit(
            "option_starts", lambda t: run_option_starts(req, t), on_done=record_it
        )
    except tasks.QueueFull as exc:
        raise HTTPException(status_code=429, detail=str(exc)) from exc
    return _status(task)


def _task(task_id: str) -> tasks.Task:
    task = tasks.get(task_id)
    if task is None:
        raise HTTPException(
            status_code=404,
            detail="No such task: it finished more than an hour ago, or the "
            "server restarted. Run it again.",
        )
    return task


@router.get("/tasks/{task_id}", response_model=TaskStatus)
async def backtest_task(task_id: str) -> TaskStatus:
    return _status(_task(task_id))


@router.delete("/tasks/{task_id}", response_model=TaskStatus)
async def backtest_cancel(task_id: str) -> TaskStatus:
    _task(task_id)
    return _status(tasks.cancel(task_id))


# ── Research families and the trial ledger (issue #623) ──────────────────────


async def _ledger(call: Callable[..., Any], *args: Any) -> Any:
    try:
        return await run_in_threadpool(call, *args)
    except lg.UnknownFamily as exc:
        raise HTTPException(status_code=404, detail=str(exc)) from exc
    except lg.ClosedFamily as exc:
        raise HTTPException(status_code=409, detail=str(exc)) from exc


@router.post("/families", response_model=ResearchFamily, status_code=201)
async def backtest_open_family(
    body: FamilyCreate, user: str = Depends(require_user)
) -> ResearchFamily:
    f = await _ledger(
        lg.get_ledger().open_family, family.owner_key(user), body.name, body.question
    )
    return family.family_out(f)


@router.post("/families/default", response_model=ResearchFamily)
async def backtest_default_family(
    user: str = Depends(require_user),
) -> ResearchFamily:
    """The family a signed-in account's runs are recorded in when no other
    is picked: opened on the first call, again after the user closed it, the
    same one otherwise (issue 736). A POST, since it may open a family; the
    listing below never does."""
    f = await _ledger(family.default_family, user, lg.get_ledger())
    return family.family_out(f, f.id)


@router.get("/families", response_model=list[ResearchFamily])
async def backtest_families(user: str = Depends(require_user)) -> list[ResearchFamily]:
    owner = family.owner_key(user, create=False)
    if owner is None:
        return []
    default = family.default_family_id(user)
    return [
        family.family_out(f, default)
        for f in await _ledger(lg.get_ledger().families, owner)
    ]


@router.get(
    "/families/{family_id}", response_model=ResearchFamily, responses=_FAMILY_ERRORS
)
async def backtest_family(
    family_id: str, user: str = Depends(require_user)
) -> ResearchFamily:
    return family.family_out(
        await _ledger(lg.get_ledger().owned_family, family_id, family.owner_key(user)),
        family.default_family_id(user),
    )


@router.get(
    "/families/{family_id}/trials",
    response_model=list[LedgerTrial],
    responses=_FAMILY_ERRORS,
)
async def backtest_family_trials(
    family_id: str, user: str = Depends(require_user)
) -> list[LedgerTrial]:
    ledger = lg.get_ledger()
    await _ledger(ledger.owned_family, family_id, family.owner_key(user))
    rows = await _ledger(ledger.trials, family_id)
    return [family.trial_out(t) for t in rows]


@router.post(
    "/families/{family_id}/close",
    response_model=ResearchFamily,
    responses=_FAMILY_ERRORS,
)
async def backtest_close_family(
    family_id: str, body: FamilyClose, user: str = Depends(require_user)
) -> ResearchFamily:
    """Closed, a family takes no new trial; its trials stay and keep
    counting (ADR-014: a family is closed, never shrunk)."""
    return family.family_out(
        await _ledger(
            lg.get_ledger().close_family, family_id, family.owner_key(user), body.reason
        ),
        family.default_family_id(user),
    )


@router.post(
    "/families/{family_id}/trials/{trial_id}/promotion",
    response_model=promotion.PromotionResponse,
    responses={
        **_RUN_ERRORS,
        **_FAMILY_ERRORS,
        501: {"description": "The installed engine has no strategy report."},
    },
)
async def backtest_promotion(
    family_id: str,
    trial_id: int,
    up_to: Optional[int] = Query(
        None,
        ge=1,
        description="The last ledger row the report counted (its "
        "`family.up_to`); the trial's own row when omitted.",
    ),
    user: str = Depends(require_user),
) -> promotion.PromotionResponse:
    """The `quant-trading.promotion.v1` package of a report of the family
    (quant-trading docs/contract.md §3.5), built only when every criterion
    of ADR-012 and every integrity check passes; otherwise the checks, with
    a refusal that names each one that failed. The report is run again on
    the ledger as it was, recording nothing; nothing is sent to
    quant-trading: the package is returned, to download."""
    if not report.available():
        raise ReportUnavailable()
    owner = family.owner_key(user, create=False)
    if owner is None:
        raise HTTPException(status_code=404, detail="No such research family.")
    try:
        return await _guarded(promotion.promote, family_id, trial_id, owner, up_to)
    except promotion.NotPromotable as exc:
        raise HTTPException(status_code=422, detail=str(exc)) from exc
