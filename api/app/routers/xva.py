"""Router — xVA of a netting set (blueprint/wp/23-xva.md, lot X3).

GET  /api/xva/portfolios    the teaching portfolios and the ratings
POST /api/xva/netting-set   exposure, CVA / DVA and each trade's share
POST /api/xva/portfolio     the same for a netting set of a portfolio's ledger
POST /api/xva/sensitivities             sensitivities by adjoint differentiation
POST /api/xva/portfolio/sensitivities   the same for a netting set of a ledger

The computation and the methodology live in `xva.py`. Every run emits an
`xva.valuation` audit event with its request, seed, model and market inputs
(`xva_record.py`, which also replays it).
"""

from fastapi import APIRouter, HTTPException

from .. import compute_slots, db, portfolio_xva, xva, xva_record
from ..audit import emit
from ..xva_schemas import (
    WrongWayScenario,
    XvaPortfolioInfo,
    XvaPortfoliosResponse,
    XvaRequest,
    XvaResponse,
    XvaSensitivitiesRequest,
    XvaSensitivitiesResponse,
)
from .errors import store_unavailable

router = APIRouter()


@router.get("/api/xva/portfolios", response_model=XvaPortfoliosResponse)
def xva_portfolios() -> XvaPortfoliosResponse:
    return XvaPortfoliosResponse(
        portfolios=[
            XvaPortfolioInfo(id=pid, label=label, lesson=lesson)
            for pid, label, lesson in xva.portfolios()
        ],
        ratings=xva.RATINGS,
        wrong_way_scenarios=[
            WrongWayScenario(id=i, label=label, wrong_way_risk=b, explanation=text)
            for i, label, b, text in xva.wrong_way_scenarios()
        ],
    )


async def _computed(fn, *args):
    """Runs `fn(*args)` off the event loop (a few seconds of C++ on several
    threads) in one of the computing slots shared with the pricings
    (compute_slots.py: 429 when they are all taken, 408 past the timeout),
    and turns its failures into HTTP errors: 503 when the market data or a
    model input is unavailable, 422 for an input the computation refuses
    (InvalidInput from the C++ arrives as a RuntimeError)."""
    try:
        return await compute_slots.run(fn, *args, what="xVA")
    except db.StoreUnavailable as exc:
        raise store_unavailable() from exc
    except xva.XvaUnavailable as exc:
        raise HTTPException(status_code=503, detail=str(exc)) from exc
    except (xva.XvaInputError, RuntimeError) as exc:
        raise HTTPException(status_code=422, detail=str(exc)) from exc


@router.post("/api/xva/netting-set", response_model=XvaResponse)
async def xva_netting_set(req: XvaRequest) -> XvaResponse:
    response = await _computed(xva.compute, req)
    emit(xva_record.EVENT_TYPE, xva_record.payload(req, response))
    return response


@router.post("/api/xva/portfolio", response_model=XvaResponse)
async def xva_portfolio(req: portfolio_xva.PortfolioXvaRequest) -> XvaResponse:
    """Exposure and xVA of one netting set of a portfolio: the trades held
    under it today, the counterparty's rating and the collateral agreement
    of the ledger, on the market of the xVA page."""
    run, response = await _computed(portfolio_xva.compute, req)
    emit(xva_record.EVENT_TYPE, xva_record.payload(run, response, trades=True))
    return response


@router.post("/api/xva/sensitivities", response_model=XvaSensitivitiesResponse)
async def xva_sensitivities(req: XvaSensitivitiesRequest) -> XvaSensitivitiesResponse:
    """The sensitivities of the adjustments to every market quote, by adjoint
    differentiation, and SA-CVA from them."""
    return await _computed(xva.compute_sensitivities, req)


@router.post(
    "/api/xva/portfolio/sensitivities", response_model=XvaSensitivitiesResponse
)
async def xva_portfolio_sensitivities(
    req: portfolio_xva.PortfolioXvaSensitivitiesRequest,
) -> XvaSensitivitiesResponse:
    """The sensitivities of the adjustments of one netting set of a
    portfolio to every market quote, by adjoint differentiation."""
    return await _computed(portfolio_xva.compute_sensitivities, req)
