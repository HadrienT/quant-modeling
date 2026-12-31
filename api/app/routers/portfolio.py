"""Portfolio CRUD endpoints.

Pricing, risk and stress tests of a portfolio live in `portfolio_valuation.py`
(the term-sheet book, WP 36). The version-1 `positions` and their batch pricer
over the hand-written payoff routes were retired with those routes (WP 36 lot 5).
"""

import uuid
from typing import List

from fastapi import APIRouter, Depends, HTTPException
from starlette.concurrency import run_in_threadpool

from .. import portfolio_ledger as ledger
from ..auth import require_user
from ..portfolio_schemas import Portfolio, PortfolioSummary
from ..portfolio_storage import (
    delete_portfolio,
    get_portfolio,
    list_portfolios,
    save_portfolio,
)
from ..timestamps import utc_now_iso

router = APIRouter(prefix="/api/portfolios", tags=["portfolios"])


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
        # off the event loop: a migration reads closes in the database
        body = await run_in_threadpool(ledger.migrate, body)
        await run_in_threadpool(ledger.validate, body)
    except ValueError as exc:
        raise HTTPException(status_code=422, detail=str(exc)) from exc
    body.id = portfolio_id
    body.owner = user
    body.updated_at = utc_now_iso()
    await run_in_threadpool(save_portfolio, body)
    return body


@router.delete("/{portfolio_id}", status_code=204)
async def api_delete_portfolio(portfolio_id: str, user: str = Depends(require_user)):
    deleted = await run_in_threadpool(delete_portfolio, portfolio_id, user)
    if not deleted:
        raise HTTPException(status_code=404, detail="Portfolio not found")
