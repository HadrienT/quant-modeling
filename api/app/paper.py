"""The paper portfolios of quant-trading, for the `/paper` page (issue #1075).

quant-trading writes one file (`quant-trading.portfolios.v1`, its
`docs/contract.md` §3.6), replaced whole; this module reads it and checks its
shape. Nothing is computed here but differences of figures the file states, and
the API has no access to the book's database. A file that is absent, unreadable
or of another format is an error the page shows, never an empty portfolio.
"""

from __future__ import annotations

import os
from datetime import date, datetime
from pathlib import Path
from typing import Literal

from pydantic import BaseModel, Field, FiniteFloat, ValidationError

DEFAULT_FILE = "/data/paper/portfolios.json"
#: Far above what years of several strategies take; a larger file is not ours.
MAX_BYTES = 5_000_000


class PaperUnavailable(RuntimeError):
    pass


class PaperPosition(BaseModel):
    contract: str
    quantity: int
    mark: FiniteFloat | None


class PaperBacktest(BaseModel):
    checked_on: date
    gap: Literal["none", "explained", "unexplained", "not_compared"]
    detail: str


class PaperClose(BaseModel):
    date: date
    value: FiniteFloat


class PaperPortfolio(BaseModel):
    name: str
    capital: FiniteFloat
    value: FiniteFloat | None = Field(description="None: a position has no mark.")
    day_start: FiniteFloat
    peak: FiniteFloat | None
    max_daily_loss: FiniteFloat | None
    max_drawdown: FiniteFloat | None
    positions: list[PaperPosition]
    suspended: str | None = Field(description="Why it does not trade, or None.")
    backtest: PaperBacktest | None
    closes: list[PaperClose]


class PaperPortfolios(BaseModel):
    format: Literal["quant-trading.portfolios.v1"]
    written_at: datetime
    marked_at: datetime | None
    currency: str
    trading_stopped: bool
    gaps: list[str]
    by_hand: dict[str, int]
    portfolios: list[PaperPortfolio]


def path() -> Path:
    return Path(os.getenv("QM_PAPER_FILE") or DEFAULT_FILE)


def load() -> PaperPortfolios:
    try:
        with path().open("rb") as f:
            raw = f.read(MAX_BYTES + 1)
    except FileNotFoundError:
        raise PaperUnavailable(
            "quant-trading has written no portfolio yet, or its folder is not mounted"
        ) from None
    except OSError as exc:
        raise PaperUnavailable(
            f"the portfolios cannot be read: {exc.strerror}"
        ) from exc
    if len(raw) > MAX_BYTES:
        raise PaperUnavailable("the portfolio file is too large to be quant-trading's")
    try:
        return PaperPortfolios.model_validate_json(raw)
    except ValidationError as exc:
        first = exc.errors()[0]
        where = ".".join(str(p) for p in first["loc"]) or "file"
        raise PaperUnavailable(
            f"the portfolio file is not the expected format: {where}: {first['msg']}"
        ) from exc
