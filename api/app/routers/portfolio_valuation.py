"""Router — portfolio valuation (MTM, daily P&L, transactions).

Stateless: every endpoint takes the portfolio (its ledger) in the body, so the
same code values an anonymous portfolio kept in the browser and a signed-in
one stored on the server. The computation and the methodology text live in
`portfolio_valuation.py`; the accounting in `portfolio_ledger.py`.

POST /api/portfolio-valuation/snapshot   positions marked to market at a date
POST /api/portfolio-valuation/history    daily P&L over a window
POST /api/portfolio-valuation/migrate    a position-based portfolio → ledger
GET  /api/portfolio-valuation/close      a ticker's close on a date (trade form)
GET  /api/portfolio-valuation/demos      read-only demo portfolios
GET  /api/portfolio-valuation/counterparty-examples   example counterparties
POST /api/portfolio-valuation/rate-fx/quote   a rate or FX trade at the market
POST /api/portfolio-valuation/stress     the book under spot, vol and rate shocks
POST /api/portfolio-valuation/var        historical VaR and ES: a task
GET  /api/portfolio-valuation/var/{id}   its progress, then its result
DELETE /api/portfolio-valuation/var/{id} cancel it
"""

from datetime import date, timedelta
from typing import Dict, List, Literal, Optional

from fastapi import APIRouter, HTTPException, Query
from pydantic import BaseModel, Field
from starlette.concurrency import run_in_threadpool

from .. import compute_slots, db, tasks
from .. import portfolio_counterparties, portfolio_demos, portfolio_rates
from .. import portfolio_scripts
from .. import portfolio_risk as risk
from .. import portfolio_valuation as pv
from ..logging_utils import get_logger
from ..portfolio_ledger import migrate, validate
from ..portfolio_schemas import Counterparty, Portfolio, RateFxSpec, ScriptSpec
from ..schemas import MethodologySection

router = APIRouter(prefix="/api/portfolio-valuation", tags=["portfolios"])
logger = get_logger()

#: A valuation reprices every derivative for every day of a window.
MAX_INSTRUMENTS = 200
MAX_TRADES = 5000

WINDOWS = {"1M": 31, "3M": 92, "6M": 183, "1Y": 366, "ALL": 36500}


class InputView(BaseModel):
    name: str
    status: Literal["observed", "stale", "proxied", "default"]
    value: Optional[float]
    as_of: Optional[date]


class ModelParamView(BaseModel):
    name: str
    value: Optional[float] = None
    text: Optional[str] = None
    status: Literal["observed", "calibrated", "stale", "proxied", "contract", "default"]
    source: str = ""


class ModelView(BaseModel):
    """The model a derivative's mark was priced with (portfolio_models.py)."""

    model: str
    engine: str
    why: str
    params: List[ModelParamView]
    std_error: Optional[float] = Field(
        None, description="Monte-Carlo standard error of the unit mark."
    )


class PositionMark(BaseModel):
    instrument_id: str
    label: str
    kind: Literal["equity", "derivative", "rate_fx", "script"]
    currency: str
    quantity: float
    average_cost: float
    mark: Optional[float]
    market_value: Optional[float]
    market_value_base: Optional[float]
    unrealised: Optional[float]
    unrealised_base: Optional[float]
    realised_base: float
    fees_base: float
    day_pnl_base: Optional[float]
    fx_rate: Optional[float] = Field(
        description="Base units per instrument-currency unit."
    )
    inputs: List[InputView]
    greeks: Dict[str, Optional[float]]
    note: Optional[str]
    model: Optional[ModelView] = None
    day_pnl_since: Optional[date] = Field(
        None,
        description="The day P&L is measured from the position's mark on this "
        "earlier date, the previous business day having none; absent when it is "
        "measured from the previous business day.",
    )


class SnapshotRequest(BaseModel):
    portfolio: Portfolio
    as_of: Optional[date] = None


class SnapshotResponse(BaseModel):
    as_of: date
    base_currency: str
    positions: List[PositionMark]
    market_value: float
    unrealised: float
    realised: float
    fees: float
    total_pnl: float
    day_pnl: Optional[float]
    warnings: List[str]
    methodology: List[MethodologySection]


class HistoryRequest(BaseModel):
    portfolio: Portfolio
    window: Literal["1M", "3M", "6M", "1Y", "ALL"] = "3M"
    end: Optional[date] = None


class HistoryPointView(BaseModel):
    date: date
    market_value: Optional[float]
    daily_pnl: Optional[float]
    cumulative_pnl: Optional[float]
    pnl_since: Optional[date] = Field(
        None,
        description="The daily P&L is measured from the portfolio's value on "
        "this earlier date, the business days in between having no mark; absent "
        "when it is measured from the previous business day.",
    )


class HistoryResponse(BaseModel):
    base_currency: str
    points: List[HistoryPointView]
    warnings: List[str]


class MigrateRequest(BaseModel):
    portfolio: Portfolio


class CloseResponse(BaseModel):
    ticker: str
    date: date
    close: float
    currency: str


def _bounded(pf: Portfolio) -> None:
    # `positions`: an old portfolio, each of which migrates to an instrument
    if (
        max(len(pf.instruments), len(pf.positions)) > MAX_INSTRUMENTS
        or len(pf.transactions) > MAX_TRADES
    ):
        raise HTTPException(
            status_code=422,
            detail=f"at most {MAX_INSTRUMENTS} instruments and {MAX_TRADES} trades",
        )


async def _migrated(pf: Portfolio) -> Portfolio:
    """The portfolio in its current form, once its size is known to be
    acceptable; off the event loop, as migrating one reads the closes its
    trades were struck on in the database."""
    _bounded(pf)
    pf = await run_in_threadpool(migrate, pf)
    _bounded(pf)
    return pf


async def _checked(pf: Portfolio) -> Portfolio:
    pf = await _migrated(pf)
    try:
        await run_in_threadpool(validate, pf)
    except ValueError as exc:
        raise HTTPException(status_code=422, detail=str(exc)) from exc
    return pf


@router.post("/snapshot", response_model=SnapshotResponse)
async def portfolio_snapshot(req: SnapshotRequest) -> SnapshotResponse:
    pf = await _checked(req.portfolio)
    as_of = req.as_of or date.today()
    s = await compute_slots.run(pv.snapshot, pf, as_of, what="valuation")
    return SnapshotResponse(
        as_of=s.as_of,
        base_currency=s.base_currency,
        positions=[
            PositionMark(
                **{k: v for k, v in vars(p).items() if k not in ("inputs", "model")},
                inputs=[InputView(**vars(i)) for i in p.inputs],
                model=(
                    ModelView(
                        **{**vars(p.model), "params": [vars(x) for x in p.model.params]}
                    )
                    if p.model
                    else None
                ),
            )
            for p in s.positions
        ],
        market_value=s.market_value,
        unrealised=s.unrealised,
        realised=s.realised,
        fees=s.fees,
        total_pnl=s.total_pnl,
        day_pnl=s.day_pnl,
        warnings=s.warnings,
        methodology=[
            MethodologySection(title=t, paragraphs=p) for t, p in pv.METHODOLOGY
        ],
    )


@router.post("/history", response_model=HistoryResponse)
async def portfolio_history(req: HistoryRequest) -> HistoryResponse:
    pf = await _checked(req.portfolio)
    end = req.end or date.today()
    start = end - timedelta(days=WINDOWS[req.window])
    points, warnings = await compute_slots.run(
        pv.history, pf, start, end, what="valuation"
    )
    return HistoryResponse(
        base_currency=pf.base_currency,
        points=[HistoryPointView(**vars(p)) for p in points],
        warnings=warnings,
    )


@router.post("/migrate", response_model=Portfolio)
async def portfolio_migrate(req: MigrateRequest) -> Portfolio:
    return await _migrated(req.portfolio)


@router.get("/close", response_model=CloseResponse)
async def ticker_close(
    ticker: str = Query(..., min_length=1, max_length=16),
    on: date = Query(..., alias="date"),
) -> CloseResponse:
    """The close on or before a date — the default price of a trade form."""
    ticker = ticker.strip().upper()
    rows = await run_in_threadpool(db.price_history, ticker, on - timedelta(days=14))
    ccy = await run_in_threadpool(db.ticker_currency, ticker)
    rows = [r for r in rows if r[0] <= on]
    if not rows:
        raise HTTPException(
            status_code=404, detail=f"no close for {ticker} on or before {on}"
        )
    d, close = rows[-1]
    return CloseResponse(ticker=ticker, date=d, close=close, currency=ccy or "USD")


class DemoPortfolio(BaseModel):
    portfolio: Portfolio
    description: str


@router.get("/demos", response_model=List[DemoPortfolio])
async def portfolio_demos_list() -> List[DemoPortfolio]:
    """Demo ledgers, each trade priced from the stored market on its date
    (portfolio_demos.py). Built once a day; a demo whose data is missing is
    left out and logged."""
    built = await run_in_threadpool(portfolio_demos.demos)
    out = []
    for demo, pf, error in built:
        if pf is None:
            logger.warning("demo portfolio %s unavailable: %s", demo.id, error)
            continue
        out.append(DemoPortfolio(portfolio=pf, description=demo.description))
    return out


@router.get("/counterparty-examples", response_model=List[Counterparty])
async def counterparty_examples() -> List[Counterparty]:
    """Fictional counterparties with their usual netting and collateral
    terms, to copy into a portfolio (portfolio_counterparties.py)."""
    return portfolio_counterparties.examples()


class RateFxDraft(BaseModel):
    """A rate or FX trade whose rates may be left out: they are then set at
    the market of the trade date (portfolio_rates.at_market)."""

    product: Literal[
        "swap", "swaption", "bermudan", "fx_forward", "cross_currency_swap"
    ]
    currency: Literal["USD", "EUR"]
    notional: float = Field(gt=0, le=1e12)
    payer: bool = True
    start: date
    maturity: date
    fixed_rate: Optional[float] = None
    foreign_rate: Optional[float] = None
    domestic_notional: Optional[float] = None


class RateFxQuoteRequest(BaseModel):
    draft: RateFxDraft
    trade_date: date


class RateFxQuote(BaseModel):
    spec: RateFxSpec
    label: str
    value: float = Field(
        description="What one contract is worth on the trade date, in "
        "`currency`: the price a trade on it is booked at by default"
    )
    currency: str


@router.post("/rate-fx/quote", response_model=RateFxQuote)
async def rate_fx_quote(req: RateFxQuoteRequest) -> RateFxQuote:
    """The contract with the rates the draft leaves out at the market of the
    trade date, and its value that day. 503 when the store has no market for
    the date: nothing is priced on an older one."""

    def run() -> RateFxQuote:
        md = pv.MarketData(req.trade_date)
        spec = portfolio_rates.at_market(
            req.draft.model_dump(mode="json"), req.trade_date, md
        )
        m = portfolio_rates.mark(spec, req.trade_date, md)
        if m.value is None:
            raise portfolio_rates.NoMark(m.note or "no value")
        return RateFxQuote(
            spec=spec,
            label=portfolio_rates.label(spec),
            value=m.value,
            currency=spec.value_currency,
        )

    try:
        return await compute_slots.run(run, what="valuation")
    except portfolio_rates.NoMark as exc:
        raise HTTPException(status_code=503, detail=str(exc)) from exc
    except ValueError as exc:
        raise HTTPException(status_code=422, detail=str(exc)) from exc


class ScriptQuoteRequest(BaseModel):
    """A product of the script library to book: its terms (decimals, as the
    Price page sends them), the trade date and, for an equity product, the
    ticker its spot() reads."""

    product: str
    terms: Dict[str, float] = Field(default_factory=dict)
    trade_date: date
    underlying: Optional[str] = None
    currency: Optional[str] = Field(
        None,
        description="A rates product on a government curve: its currency (USD, "
        "EUR or JPY). An equity product is in its listing's currency.",
    )


class ScriptQuote(BaseModel):
    spec: ScriptSpec
    label: str
    value: float = Field(
        description="What one unit is worth on the trade date, in `currency`: "
        "the price a trade on it is booked at by default"
    )
    currency: str


@router.post("/script/quote", response_model=ScriptQuote)
async def script_quote(req: ScriptQuoteRequest) -> ScriptQuote:
    """The position of a library product booked on the trade date (issue
    313, lot b3): its script rendered with its terms on that date (its dates
    are the contract's from then on) and its mark that day. 422 for a product
    a portfolio cannot hold; 503 when the store has no market for the date."""

    def run() -> ScriptQuote:
        md = pv.MarketData(req.trade_date)
        ccy = req.currency
        if req.underlying and not ccy:
            ccy = md.currency(req.underlying.upper()) or "USD"
        spec = portfolio_scripts.book(
            req.product, req.terms, req.trade_date, req.underlying, ccy
        )
        m = portfolio_scripts.mark(spec, req.trade_date, md)
        if m.value is None:
            raise portfolio_rates.NoMark(m.note or "no value")
        return ScriptQuote(
            spec=spec,
            label=portfolio_scripts.label(spec),
            value=m.value,
            currency=spec.currency,
        )

    try:
        return await compute_slots.run(run, what="valuation")
    except portfolio_rates.NoMark as exc:
        raise HTTPException(status_code=503, detail=str(exc)) from exc
    except ValueError as exc:
        raise HTTPException(status_code=422, detail=str(exc)) from exc


# ── Stress tests and value at risk (issue #292) ──────────────────────────────


class StressRequest(BaseModel):
    portfolio: Portfolio
    as_of: Optional[date] = None


class StressRowView(BaseModel):
    instrument_id: str
    label: str
    underlying: str
    pnl: Optional[float] = Field(
        None, description="Base currency; null when the position was not revalued."
    )
    note: str = ""


class StressScenarioView(BaseModel):
    name: str
    description: str
    spot_factor: float
    vol_shift: float
    rate_shift: float
    pnl: float = Field(
        ..., description="Sum over the revalued positions, base currency."
    )
    by_underlying: Dict[str, float]
    rows: List[StressRowView]
    not_revalued: List[str]


class StressResponse(BaseModel):
    as_of: date
    base_currency: str
    scenarios: List[StressScenarioView]
    warnings: List[str]


@router.post("/stress", response_model=StressResponse)
async def portfolio_stress(req: StressRequest) -> StressResponse:
    pf = await _checked(req.portfolio)
    as_of = req.as_of or date.today()
    results, warnings = await compute_slots.run(
        risk.stress, pf, as_of, what="stress test"
    )
    return StressResponse(
        as_of=as_of,
        base_currency=pf.base_currency,
        scenarios=[
            StressScenarioView(
                name=r.scenario.name,
                description=r.scenario.description,
                spot_factor=r.scenario.spot,
                vol_shift=r.scenario.vol,
                rate_shift=r.scenario.rate,
                pnl=r.pnl,
                by_underlying=r.by_underlying,
                rows=[StressRowView(**vars(row)) for row in r.rows],
                not_revalued=r.not_revalued,
            )
            for r in results
        ],
        warnings=warnings,
    )


class VarRequest(BaseModel):
    portfolio: Portfolio
    as_of: Optional[date] = None
    window: int = Field(
        risk.VAR_WINDOW, ge=risk.VAR_MIN_SCENARIOS, le=500, description="Business days."
    )


class EstimateView(BaseModel):
    value: float
    lower: float
    upper: float
    confidence: float
    method: str


class VarLevelView(BaseModel):
    confidence: float
    var: EstimateView
    expected_shortfall: EstimateView
    exceedances: int


class VarResponse(BaseModel):
    as_of: date
    base_currency: str
    window_start: date
    window_end: date
    scenarios: List[float] = Field(
        ..., description="P&L of today's holdings, one per day."
    )
    dates: List[date]
    levels: List[VarLevelView]
    instruments: int
    left_out: List[str]
    days_dropped: int


class VarTask(BaseModel):
    id: str
    status: Literal["queued", "running", "done", "failed", "cancelled"]
    progress: float
    step: str
    ahead: int
    error: Optional[str] = None
    var: Optional[VarResponse] = None


def _var_task(t: tasks.Task) -> VarTask:
    return VarTask(
        id=t.id,
        status=t.status,
        progress=t.progress,
        step=t.step,
        ahead=tasks.position(t) if t.status == "queued" else 0,
        error=t.error,
        var=t.result if t.kind == "portfolio-var" else None,
    )


@router.post(
    "/var",
    response_model=VarTask,
    status_code=202,
    responses={429: {"description": "Too many long runs queued."}},
)
async def portfolio_var(req: VarRequest) -> VarTask:
    pf = await _checked(req.portfolio)
    as_of = req.as_of or date.today()

    def run(task: tasks.Task) -> VarResponse:
        task.report(0.0, "Revaluing every position on each day of the window")
        try:
            r = risk.value_at_risk(
                pf, as_of, req.window, lambda f: task.report(0.95 * f)
            )
        except ValueError as exc:
            exc.user_facing = True  # type: ignore[attr-defined]
            raise
        return VarResponse(
            as_of=r.as_of,
            base_currency=pf.base_currency,
            window_start=r.window[0],
            window_end=r.window[1],
            scenarios=r.scenarios,
            dates=r.dates,
            levels=[
                VarLevelView(
                    confidence=L.confidence,
                    var=EstimateView(**vars(L.var)),
                    expected_shortfall=EstimateView(**vars(L.expected_shortfall)),
                    exceedances=L.exceedances,
                )
                for L in r.levels
            ],
            instruments=r.instruments,
            left_out=r.left_out,
            days_dropped=r.days_dropped,
        )

    try:
        task = tasks.submit("portfolio-var", run)
    except tasks.QueueFull as exc:
        raise HTTPException(status_code=429, detail=str(exc)) from exc
    return _var_task(task)


def _known(task_id: str) -> tasks.Task:
    t = tasks.get(task_id)
    if t is None or t.kind != "portfolio-var":
        raise HTTPException(
            status_code=404,
            detail="No such task: it finished more than an hour ago, or the server restarted.",
        )
    return t


@router.get("/var/{task_id}", response_model=VarTask)
async def portfolio_var_task(task_id: str) -> VarTask:
    return _var_task(_known(task_id))


@router.delete("/var/{task_id}", response_model=VarTask)
async def portfolio_var_cancel(task_id: str) -> VarTask:
    _known(task_id)
    return _var_task(tasks.cancel(task_id))
