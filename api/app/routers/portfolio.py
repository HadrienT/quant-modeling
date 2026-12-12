"""Portfolio CRUD, batch pricing, risk & stress-test endpoints."""

import uuid
from datetime import datetime
from typing import Dict, List

from fastapi import APIRouter, Depends, HTTPException
from starlette.concurrency import run_in_threadpool

from .. import portfolio_ledger as ledger
from ..auth import require_user
from ..logging_utils import get_logger
from ..portfolio_schemas import (
    BatchPriceResponse,
    Portfolio,
    PortfolioRiskSummary,
    PortfolioSummary,
    Position,
    PositionGreeks,
    PositionResult,
    ProductType,
)
from ..portfolio_storage import (
    delete_portfolio,
    get_portfolio,
    list_portfolios,
    save_portfolio,
)
from ..pricing_service import (
    price_asian,
    price_autocall,
    price_barrier,
    price_basket,
    price_commodity_forward,
    price_commodity_option,
    price_digital,
    price_dispersion_swap,
    price_fixed_rate_bond,
    price_future,
    price_fx_forward,
    price_fx_option,
    price_lookback,
    price_mountain,
    price_rainbow,
    price_vanilla,
    price_variance_swap,
    price_volatility_swap,
    price_zero_coupon_bond,
)
from ..schemas import (
    AsianRequest,
    AutocallRequest,
    BarrierRequest,
    BasketRequest,
    CommodityForwardRequest,
    CommodityOptionRequest,
    DigitalRequest,
    DispersionSwapRequest,
    FixedRateBondRequest,
    FutureRequest,
    FXForwardRequest,
    FXOptionRequest,
    LookbackRequest,
    MountainRequest,
    RainbowRequest,
    VanillaRequest,
    VarianceSwapRequest,
    VolatilitySwapRequest,
    ZeroCouponBondRequest,
)

router = APIRouter(prefix="/api/portfolios", tags=["portfolios"])
logger = get_logger()

# ── Engine label resolution ──────────────────────────────────────────────────

# Default engine per product type (when no explicit engine param)
_DEFAULT_ENGINE: Dict[ProductType, str] = {
    ProductType.european_call: "BS Analytic",
    ProductType.european_put: "BS Analytic",
    ProductType.american_call: "BS Binomial",
    ProductType.american_put: "BS Binomial",
    ProductType.asian: "BS Analytic (Geometric)",
    ProductType.barrier: "BS MC",
    ProductType.digital: "BS Analytic",
    ProductType.lookback: "BS MC",
    ProductType.basket: "BS MC",
    ProductType.zero_coupon_bond: "Discount Curve",
    ProductType.fixed_rate_bond: "Discount Curve",
    ProductType.future: "Cost of Carry",
    ProductType.autocall: "BS MC",
    ProductType.mountain: "BS MC",
    ProductType.variance_swap: "BS MC",
    ProductType.volatility_swap: "BS MC",
    ProductType.dispersion_swap: "BS MC",
    ProductType.fx_forward: "Garman-Kohlhagen",
    ProductType.fx_option: "Garman-Kohlhagen",
    ProductType.commodity_forward: "Cost of Carry",
    ProductType.commodity_option: "BS Analytic",
    ProductType.rainbow: "BS MC",
}

_ENGINE_LABELS = {
    "analytic": "BS Analytic",
    "mc": "BS Monte Carlo",
    "binomial": "BS Binomial",
    "trinomial": "BS Trinomial",
    "pde": "BS PDE (Crank-Nicolson)",
}


def _resolve_engine_label(pos: Position, params: dict) -> str:
    """Build a human-readable engine label for a position."""
    explicit = params.get("engine")
    if explicit:
        return _ENGINE_LABELS.get(explicit, explicit)
    return _DEFAULT_ENGINE.get(pos.product_type, "Unknown")


# ── Product-type → (schema, pricer) mapping ─────────────────────────────────

_PRICER_MAP: Dict[ProductType, tuple] = {
    ProductType.european_call: (VanillaRequest, price_vanilla),
    ProductType.european_put: (VanillaRequest, price_vanilla),
    ProductType.american_call: (VanillaRequest, price_vanilla),
    ProductType.american_put: (VanillaRequest, price_vanilla),
    ProductType.asian: (AsianRequest, price_asian),
    ProductType.barrier: (BarrierRequest, price_barrier),
    ProductType.digital: (DigitalRequest, price_digital),
    ProductType.lookback: (LookbackRequest, price_lookback),
    ProductType.basket: (BasketRequest, price_basket),
    ProductType.zero_coupon_bond: (ZeroCouponBondRequest, price_zero_coupon_bond),
    ProductType.fixed_rate_bond: (FixedRateBondRequest, price_fixed_rate_bond),
    ProductType.future: (FutureRequest, price_future),
    ProductType.autocall: (AutocallRequest, price_autocall),
    ProductType.mountain: (MountainRequest, price_mountain),
    ProductType.variance_swap: (VarianceSwapRequest, price_variance_swap),
    ProductType.volatility_swap: (VolatilitySwapRequest, price_volatility_swap),
    ProductType.dispersion_swap: (DispersionSwapRequest, price_dispersion_swap),
    ProductType.fx_forward: (FXForwardRequest, price_fx_forward),
    ProductType.fx_option: (FXOptionRequest, price_fx_option),
    ProductType.commodity_forward: (CommodityForwardRequest, price_commodity_forward),
    ProductType.commodity_option: (CommodityOptionRequest, price_commodity_option),
    ProductType.rainbow: (RainbowRequest, price_rainbow),
}


def _price_position(pos: Position) -> PositionResult:
    """Price a single position using its product type and parameters."""
    entry = _PRICER_MAP.get(pos.product_type)
    if entry is None:
        return PositionResult(
            diagnostics=f"Unsupported product type: {pos.product_type}"
        )
    schema_cls, pricer_fn = entry

    # Inject is_call / is_american for vanilla shortcuts
    params = dict(pos.parameters)
    if pos.product_type in (ProductType.european_call, ProductType.american_call):
        params.setdefault("is_call", True)
    elif pos.product_type in (ProductType.european_put, ProductType.american_put):
        params.setdefault("is_call", False)
    if pos.product_type in (ProductType.american_call, ProductType.american_put):
        params.setdefault("is_american", True)

    # Determine engine label for display
    engine_label = _resolve_engine_label(pos, params)

    try:
        req_obj = schema_cls(**params)
        resp = pricer_fn(req_obj)
        sign = 1.0 if pos.direction == "long" else -1.0
        return PositionResult(
            npv=resp.npv * pos.quantity * sign,
            unit_price=resp.npv,
            greeks=PositionGreeks(
                delta=(resp.greeks.delta or 0.0) * pos.quantity * sign,
                gamma=(resp.greeks.gamma or 0.0) * pos.quantity * sign,
                vega=(resp.greeks.vega or 0.0) * pos.quantity * sign,
                theta=(resp.greeks.theta or 0.0) * pos.quantity * sign,
                rho=(resp.greeks.rho or 0.0) * pos.quantity * sign,
            ),
            priced_at=datetime.utcnow().isoformat(),
            engine=engine_label,
            diagnostics=resp.diagnostics,
            mc_std_error=resp.mc_std_error * pos.quantity,
        )
    except Exception as exc:
        return PositionResult(engine=engine_label, diagnostics=f"Pricing error: {exc}")


def _aggregate_risk(portfolio: Portfolio) -> PortfolioRiskSummary:
    """Aggregate risk from all priced positions."""
    total_npv = 0.0
    total_pnl = 0.0
    total_delta = 0.0
    total_gamma = 0.0
    total_vega = 0.0
    total_theta = 0.0
    total_rho = 0.0
    priced = 0

    for pos in portfolio.positions:
        if pos.result is None:
            continue
        priced += 1
        total_npv += pos.result.npv
        sign = 1.0 if pos.direction == "long" else -1.0
        total_pnl += pos.result.npv - (pos.entry_price * pos.quantity * sign)
        g = pos.result.greeks
        total_delta += g.delta or 0.0
        total_gamma += g.gamma or 0.0
        total_vega += g.vega or 0.0
        total_theta += g.theta or 0.0
        total_rho += g.rho or 0.0

    return PortfolioRiskSummary(
        total_npv=round(total_npv, 6),
        total_pnl=round(total_pnl, 6),
        total_delta=round(total_delta, 6),
        total_gamma=round(total_gamma, 6),
        total_vega=round(total_vega, 6),
        total_theta=round(total_theta, 6),
        total_rho=round(total_rho, 6),
        positions_priced=priced,
        positions_total=len(portfolio.positions),
    )


# ── CRUD ─────────────────────────────────────────────────────────────────────


@router.get("", response_model=List[PortfolioSummary])
async def api_list_portfolios(user: str = Depends(require_user)):
    return await run_in_threadpool(list_portfolios, user)


@router.post("", response_model=Portfolio, status_code=201)
async def api_create_portfolio(
    name: str = "Untitled Portfolio", user: str = Depends(require_user)
):
    pf = Portfolio(id=str(uuid.uuid4()), name=name, owner=user, version=ledger.VERSION)
    await run_in_threadpool(save_portfolio, pf)
    return pf


@router.get("/{portfolio_id}", response_model=Portfolio)
async def api_get_portfolio(portfolio_id: str, user: str = Depends(require_user)):
    pf = await run_in_threadpool(get_portfolio, portfolio_id, user)
    if pf is None:
        raise HTTPException(status_code=404, detail="Portfolio not found")
    return pf


@router.put("/{portfolio_id}", response_model=Portfolio)
async def api_update_portfolio(
    portfolio_id: str, body: Portfolio, user: str = Depends(require_user)
):
    existing = await run_in_threadpool(get_portfolio, portfolio_id, user)
    if existing is None:
        raise HTTPException(status_code=404, detail="Portfolio not found")
    try:
        body = ledger.migrate(body)
        ledger.validate(body)
    except ValueError as exc:
        raise HTTPException(status_code=422, detail=str(exc)) from exc
    body.id = portfolio_id
    body.owner = user
    body.updated_at = datetime.utcnow().isoformat()
    await run_in_threadpool(save_portfolio, body)
    return body


@router.delete("/{portfolio_id}", status_code=204)
async def api_delete_portfolio(portfolio_id: str, user: str = Depends(require_user)):
    deleted = await run_in_threadpool(delete_portfolio, portfolio_id, user)
    if not deleted:
        raise HTTPException(status_code=404, detail="Portfolio not found")


# ── Position management ─────────────────────────────────────────────────────


@router.post("/{portfolio_id}/positions", response_model=Portfolio, status_code=201)
async def api_add_position(
    portfolio_id: str, position: Position, user: str = Depends(require_user)
):
    pf = await run_in_threadpool(get_portfolio, portfolio_id, user)
    if pf is None:
        raise HTTPException(status_code=404, detail="Portfolio not found")
    # ensure unique id
    if not position.id:
        position.id = str(uuid.uuid4())
    pf.positions.append(position)
    pf.updated_at = datetime.utcnow().isoformat()
    await run_in_threadpool(save_portfolio, pf)
    return pf


@router.put("/{portfolio_id}/positions/{position_id}", response_model=Portfolio)
async def api_update_position(
    portfolio_id: str,
    position_id: str,
    position: Position,
    user: str = Depends(require_user),
):
    pf = await run_in_threadpool(get_portfolio, portfolio_id, user)
    if pf is None:
        raise HTTPException(status_code=404, detail="Portfolio not found")
    idx = next((i for i, p in enumerate(pf.positions) if p.id == position_id), None)
    if idx is None:
        raise HTTPException(status_code=404, detail="Position not found")
    position.id = position_id
    pf.positions[idx] = position
    pf.updated_at = datetime.utcnow().isoformat()
    await run_in_threadpool(save_portfolio, pf)
    return pf


@router.delete("/{portfolio_id}/positions/{position_id}", response_model=Portfolio)
async def api_remove_position(
    portfolio_id: str, position_id: str, user: str = Depends(require_user)
):
    pf = await run_in_threadpool(get_portfolio, portfolio_id, user)
    if pf is None:
        raise HTTPException(status_code=404, detail="Portfolio not found")
    before = len(pf.positions)
    pf.positions = [p for p in pf.positions if p.id != position_id]
    if len(pf.positions) == before:
        raise HTTPException(status_code=404, detail="Position not found")
    pf.updated_at = datetime.utcnow().isoformat()
    await run_in_threadpool(save_portfolio, pf)
    return pf


# ── Batch pricing ────────────────────────────────────────────────────────────


@router.post("/{portfolio_id}/price", response_model=BatchPriceResponse)
async def api_price_portfolio(portfolio_id: str, user: str = Depends(require_user)):
    pf = await run_in_threadpool(get_portfolio, portfolio_id, user)
    if pf is None:
        raise HTTPException(status_code=404, detail="Portfolio not found")

    # Price every position
    for pos in pf.positions:
        pos.result = await run_in_threadpool(_price_position, pos)

    pf.updated_at = datetime.utcnow().isoformat()
    await run_in_threadpool(save_portfolio, pf)
    risk = _aggregate_risk(pf)
    return BatchPriceResponse(portfolio=pf, risk_summary=risk)
