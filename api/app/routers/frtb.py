"""Router — market risk capital under the FRTB standardised approach
(blueprint/wp/37-frtb-sa.md §13).

GET  /api/frtb/portfolios   the trial portfolios
POST /api/frtb/capital      the capital of one, under the five texts

The computation lives in `frtb_capital.py`. Every run emits a `frtb.capital`
audit event (`frtb_record.py`, which also replays it).
"""

from datetime import date

from fastapi import APIRouter, HTTPException

from .. import compute_slots, db, frtb_book, frtb_capital, frtb_record, frtb_text
from ..audit import emit
from ..frtb_market import FrtbUnavailable
from ..frtb_schemas import (
    FrtbPortfolioInfo,
    FrtbPortfoliosResponse,
    FrtbRequest,
    FrtbResponse,
)
from .errors import store_unavailable

router = APIRouter()


@router.get("/api/frtb/portfolios", response_model=FrtbPortfoliosResponse)
def frtb_portfolios() -> FrtbPortfoliosResponse:
    return FrtbPortfoliosResponse(
        portfolios=[
            FrtbPortfolioInfo(id=i, label=p.label, lesson=p.lesson)
            for i, p in frtb_book.PORTFOLIOS.items()
        ],
        verdict=frtb_text.VERDICT,
        checks=frtb_text.CHECKS,
        sources=frtb_text.SOURCES,
    )


@router.post("/api/frtb/capital", response_model=FrtbResponse)
async def frtb_capital_endpoint(req: FrtbRequest) -> FrtbResponse:
    """The capital of a trial portfolio under each text, on stored market data."""
    if req.as_of and req.as_of > date.today():
        raise HTTPException(status_code=422, detail="as_of is in the future")
    try:
        response, inputs = await compute_slots.run(
            frtb_capital.compute, req, what="market risk capital"
        )
    except db.StoreUnavailable as exc:
        raise store_unavailable() from exc
    except FrtbUnavailable as exc:
        raise HTTPException(status_code=503, detail=str(exc)) from exc
    emit(frtb_record.EVENT_TYPE, frtb_record.payload(response, inputs))
    return response
