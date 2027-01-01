"""Answers of the paper market maker's routes (`routers/market_making.py`)."""

from __future__ import annotations

from datetime import date, datetime
from typing import List, Literal, Optional

from pydantic import BaseModel, Field

from .schemas import MethodologySection


class MakerAccount(BaseModel):
    """The account at the end of a minute; money, in whole dollars, and counts run
    from midnight UTC."""

    ts: datetime = Field(..., description="Start of the minute, UTC.")
    position: float = Field(..., description="Coins held; negative when short.")
    gross: float = Field(..., description="spread + inventory, dollars.")
    net: float = Field(..., description="gross - fees, dollars.")
    spread: float = Field(..., description="Spread captured by the fills, dollars.")
    inventory: float = Field(
        ..., description="Change in value of what was held, dollars."
    )
    fees: float = Field(
        ..., description="Maker fees by the volume of the last 30 days, dollars."
    )
    fills: int


class MakerSettings(BaseModel):
    gamma: float = Field(..., description="Risk aversion, per tick and per order.")
    order_size: float = Field(..., description="Coins per order.")
    inventory_limit: float = Field(..., description="Coins, on each side.")
    latency_ms: float
    skew: bool = Field(..., description="Whether the quotes lean on the inventory.")


class MakerStatus(BaseModel):
    state: Literal["not_started", "running", "late", "not_quoting"]
    reason: Optional[str] = Field(None, description="Why nothing is quoted.")
    checked_at: datetime
    last_minute: Optional[MakerAccount] = None
    quoted_width: Optional[float] = Field(
        None,
        description="Ask less bid of its own quotes, dollars; None unless both are there.",
    )
    quoted_sides: int = Field(0, description="0, 1 or 2.")
    calibration_date: Optional[date] = Field(
        None, description="The day whose measures the quotes use."
    )
    fee_rate: Optional[float] = Field(
        None, description="Maker fee it pays now, a fraction of the amount traded."
    )
    volume_30d: Optional[float] = Field(
        None, description="Traded over 30 days, today included, which sets the fee."
    )
    settings: Optional[MakerSettings] = None
    methodology: List[MethodologySection]


class MakerDay(MakerAccount):
    """The account at the last minute written of a day."""

    date: date
    complete: bool = Field(..., description="False for a day still in progress.")
    holes: int = Field(..., description="Interruptions of the feed.")
    unknown_seconds: float = Field(..., description="Their total length.")


class MakerDays(BaseModel):
    days: List[MakerDay] = Field(..., description="The latest first.")


class MakerQuoting(BaseModel):
    since: datetime
    quoting: bool
    reason: Optional[str] = None
    calibration_date: Optional[date] = None


class MakerMinutes(BaseModel):
    date: date
    parameters: List[MakerQuoting] = Field(
        ..., description="What the quotes used, or why there were none."
    )
    minutes: List[MakerAccount] = Field(
        ..., description="Without those of an interruption of the recording."
    )


class MakerMarkout(BaseModel):
    seconds: int = Field(..., description="Time after the fill; 0 is the fill itself.")
    n: int = Field(..., description="Fills whose markout is known.")
    mean: Optional[float] = Field(
        None, description="Dollars per coin, weighted by the size of the fills."
    )
    half_width: Optional[float] = Field(
        None,
        description="Of the 95 % interval, clustered by hour; None with fewer than 5 hours.",
    )


class MakerFill(BaseModel):
    ts: datetime
    side: Literal["buy", "sell"]
    quantity: float
    edge: Optional[float] = Field(
        None, description="Distance to the mid at the fill, dollars per coin."
    )
    markout_1s: Optional[float] = None
    markout_10s: Optional[float] = None
    markout_60s: Optional[float] = None


class MakerFills(BaseModel):
    first: date
    last: date
    total: int
    markouts: List[MakerMarkout]
    fills: List[MakerFill] = Field(..., description="The most recent of them.")


class MakerRate(BaseModel):
    distance: float = Field(..., description="Dollars from the mid.")
    measured: Optional[float] = Field(
        None, description="Orders per hour and per side that reach that far."
    )
    low: Optional[float] = None
    high: Optional[float] = None
    model: Optional[float] = Field(None, description="A exp(-k d), same unit.")


class MakerCalibration(BaseModel):
    date: date
    volatility: Optional[float] = Field(
        None, description="Of the mid at one minute, dollars per root minute."
    )
    decay: Optional[float] = Field(None, description="k, per dollar.")
    decay_low: Optional[float] = None
    decay_high: Optional[float] = None
    rates: List[MakerRate]
