"""Router — the exotic desk's evening report (`desk.py`), read only."""

from fastapi import APIRouter, HTTPException

from .. import desk

router = APIRouter(prefix="/api/desk", tags=["desk"])


@router.get(
    "/report",
    response_model=desk.DeskReportResponse,
    responses={503: {"description": "No report yet, or not one this build reads."}},
)
def desk_report() -> desk.DeskReportResponse:
    """The daily P&L of a simulated ladder of autocallables, by cause, with what
    the explain leaves unexplained."""
    try:
        return desk.load()
    except desk.DeskUnavailable as exc:
        raise HTTPException(status_code=503, detail=str(exc)) from exc
