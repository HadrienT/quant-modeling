"""Router — site settings and pages every visitor reads: the hidden pages,
and the Infrastructure page's datasets and live aggregates (issue #404)."""

from __future__ import annotations

from datetime import date, datetime, timezone
from typing import List, Optional

from fastapi import APIRouter
from pydantic import BaseModel, Field
from starlette.concurrency import run_in_threadpool

from .. import infrastructure, site_pages

router = APIRouter(prefix="/api/site", tags=["site"])


class PublicSitePages(BaseModel):
    hidden: list[str]


@router.get("/pages", response_model=PublicSitePages)
async def get_site_pages() -> PublicSitePages:
    """The pages hidden from visitors. Who hid them, and when, is for admins."""
    pages = await run_in_threadpool(site_pages.load)
    return PublicSitePages(hidden=pages.hidden)


class InfrastructureDataset(BaseModel):
    source: str = Field(..., description="data-ingest's source name.")
    dag: str = Field(..., description="Its Airflow DAG.")
    label: str
    provider: str = Field(..., description="The public source.")
    table: str = Field(..., description="schema.table in the market-data database.")
    cadence: str
    consumers: List[str] = Field(..., description="What reads it on the site.")
    last_date: Optional[date] = Field(
        None, description="How far the table goes; None when no query backs it."
    )
    rows_estimate: Optional[int] = Field(
        None,
        description="Rows, as Postgres's statistics estimate them (refreshed by "
        "ANALYZE): an estimate, not a count.",
    )
    tickers: Optional[int] = Field(
        None, description="Tickers of the latest load (option chains only)."
    )


class InfrastructureResponse(BaseModel):
    """Aggregates only: no ticker, user, IP, hostname, port or credential."""

    datasets: List[InfrastructureDataset]
    undescribed: List[str] = Field(
        ...,
        description="Tables of the market-data database no dataset describes: a "
        "source data-ingest added that the page does not show yet.",
    )
    audited_valuations: Optional[int] = Field(
        None, description="pricing.valuation events in the audit database."
    )
    gpus: Optional[int] = None
    gpu_name: Optional[str] = None
    commit: str
    as_of: datetime


@router.get("/infrastructure", response_model=InfrastructureResponse)
async def get_infrastructure() -> InfrastructureResponse:
    """Every dataset behind the site and the live figures it is safe to show,
    read at most every five minutes. A figure no query backs is None."""
    import os

    live = await run_in_threadpool(infrastructure.live)

    def dataset(d: infrastructure.Dataset) -> InfrastructureDataset:
        figures = live.datasets.get(d.source) or infrastructure.DatasetLive()
        return InfrastructureDataset(
            source=d.source,
            dag=f"ingest_{d.source.replace('-', '_')}",
            label=d.label,
            provider=d.provider,
            table=d.table,
            cadence=d.cadence,
            consumers=list(d.consumers),
            last_date=figures.last_date,
            rows_estimate=figures.rows_estimate,
            tickers=figures.tickers,
        )

    return InfrastructureResponse(
        datasets=[dataset(d) for d in infrastructure.DATASETS],
        undescribed=live.undescribed,
        audited_valuations=live.audited_valuations,
        gpus=live.gpus,
        gpu_name=live.gpu_name,
        commit=os.getenv("COMMIT_SHA", "dev"),
        as_of=datetime.fromtimestamp(live.as_of, tz=timezone.utc),
    )
