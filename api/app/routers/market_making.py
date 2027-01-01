"""Router — the paper market maker (`market_making.py`), read only.

GET /api/market-making/status                  running, late, not quoting and why
GET /api/market-making/days?count=30           the result of each day
GET /api/market-making/minutes?day=2026-12-31  a day, minute by minute
GET /api/market-making/fills?day=&days=1       markouts over some days, last fills
GET /api/market-making/calibration?day=        measured arrival rates and the fit
"""

import math
from datetime import date, datetime, timedelta, timezone
from typing import Callable, Optional, TypeVar

from fastapi import APIRouter, Depends, HTTPException, Query

from .. import market_making as mm
from ..cache import TTLCache
from ..market_making_schemas import (
    MakerAccount,
    MakerCalibration,
    MakerDay,
    MakerDays,
    MakerFill,
    MakerFills,
    MakerMarkout,
    MakerMinutes,
    MakerQuoting,
    MakerRate,
    MakerSettings,
    MakerStatus,
)
from ..request_context import set_cache_hit
from ..schemas import MethodologySection

router = APIRouter(prefix="/api/market-making", tags=["market-making"])

#: The service writes once a minute: a shorter life would only repeat a read.
_CACHE = TTLCache[str, object](max_size=200, ttl_seconds=15)
FILLS_SHOWN = 50

T = TypeVar("T")


def _cached(key: str, read: Callable[[], T]) -> T:
    hit = _CACHE.get(key)
    if hit is not None:
        set_cache_hit()
        return hit  # type: ignore[return-value]
    value = read()
    _CACHE.set(key, value)
    return value


def _now() -> datetime:
    return datetime.now(timezone.utc)


def _series() -> mm.Series:
    """The series in progress; 404 before the first one."""
    try:
        return _cached("series", mm.current)
    except mm.NotStarted as exc:
        raise HTTPException(status_code=404, detail=str(exc)) from exc


def _account(a: mm.Account) -> dict:
    """Whole dollars and hundredths of a coin, so that no market price can be
    worked out of the account; the sums are those of the rounded parts."""
    spread, inventory, fees = (round(x) for x in (a.spread, a.inventory, a.fees))
    return {
        "ts": a.ts,
        "position": round(a.position, 2),
        "fills": a.fills,
        "spread": spread,
        "inventory": inventory,
        "fees": fees,
        "gross": spread + inventory,
        "net": spread + inventory - fees,
    }


def _whole(x: Optional[float]) -> Optional[float]:
    return None if x is None else round(x)


def _day(day: Optional[date] = Query(None, description="UTC.")) -> Optional[date]:
    """A date the arithmetic below can take."""
    if day is not None and not 2000 <= day.year <= 2100:
        raise HTTPException(status_code=422, detail="day is out of range")
    return day


def _volume_before(series: mm.Series, day: date) -> float:
    """What sets the fees of `day`: the volume of the days before it."""
    count = mm.FEE_WINDOW - 1
    closed = _cached(
        f"closed:{series.config_id}:{day}",
        lambda: mm.days(series.config_id, day - timedelta(days=1), count),
    )
    return mm.volume_before(series, day, closed)


@router.get("/status", response_model=MakerStatus)
def maker_status() -> MakerStatus:
    now = _now()
    methodology = [MethodologySection(title=t, paragraphs=p) for t, p in mm.METHODOLOGY]
    try:
        series = _cached("series", mm.current)
    except mm.NotStarted:
        return MakerStatus(state="not_started", checked_at=now, methodology=methodology)
    last = series.last
    used = _cached(
        f"quoting:{last.day}", lambda: mm.quoting(series.config_id, last.day)
    )
    latest = used[-1] if used else None
    s = series.settings
    before = _volume_before(series, last.day)
    volume = before + mm.traded(series, last)
    return MakerStatus(
        state=mm.state(last, latest, now),
        reason=latest.reason if latest and not latest.quoting else None,
        checked_at=now,
        last_minute=MakerAccount(**_account(mm.charged(series, last, before))),
        quoted_width=last.quoted_width,
        quoted_sides=last.quoted_sides,
        calibration_date=latest.calibration_date if latest else None,
        fee_rate=mm.fee_rate(volume),
        volume_30d=round(volume, -3),
        settings=MakerSettings(
            gamma=s["gamma"],
            order_size=s["order_size"],
            inventory_limit=s["inventory_limit"],
            latency_ms=1000 * s["latency"],
            skew=s["skew"],
        ),
        methodology=methodology,
    )


@router.get("/days", response_model=MakerDays)
def maker_days(count: int = Query(30, ge=1, le=90)) -> MakerDays:
    series = _series()
    # The days before the first one shown set its fees.
    reach = count + mm.FEE_WINDOW - 1
    rows = _cached(
        f"days:{series.config_id}:{series.last.day}:{count}",
        lambda: mm.days(series.config_id, series.last.day, reach),
    )
    first = series.last.day - timedelta(days=count - 1)
    return MakerDays(
        days=[
            MakerDay(
                **_account(
                    mm.charged(series, a, mm.volume_before(series, a.day, rows))
                ),
                date=a.day,
                complete=a.complete,
                holes=a.holes,
                unknown_seconds=a.unknown_seconds,
            )
            for a in rows
            if a.day >= first
        ]
    )


@router.get("/minutes", response_model=MakerMinutes)
def maker_minutes(day: Optional[date] = Depends(_day)) -> MakerMinutes:
    series = _series()
    on = day or series.last.day

    def read() -> MakerMinutes:
        before = _volume_before(series, on)
        return MakerMinutes(
            date=on,
            parameters=[
                MakerQuoting(**vars(q)) for q in mm.quoting(series.config_id, on)
            ],
            minutes=[
                MakerAccount(**_account(mm.charged(series, a, before)))
                for a in mm.minutes(series.config_id, on)
            ],
        )

    return _cached(f"minutes:{series.config_id}:{on}", read)


@router.get("/fills", response_model=MakerFills)
def maker_fills(
    day: Optional[date] = Depends(_day),
    days: int = Query(1, ge=1, le=14, description="How many days, up to it."),
) -> MakerFills:
    series = _series()
    last = day or series.last.day
    first = last - timedelta(days=days - 1)

    def read() -> MakerFills:
        rows = mm.fills(series.config_id, first, last)
        return MakerFills(
            first=first,
            last=last,
            total=len(rows),
            markouts=[
                MakerMarkout(seconds=s, n=m.n, mean=m.mean, half_width=m.half_width)
                for s, m in mm.markouts(rows)
            ],
            fills=[
                MakerFill(
                    ts=f.ts,
                    side=f.side,
                    quantity=f.quantity,
                    edge=f.edge,
                    markout_1s=_whole(f.markouts[0]),
                    markout_10s=_whole(f.markouts[1]),
                    markout_60s=_whole(f.markouts[2]),
                )
                for f in rows[:FILLS_SHOWN]
            ],
        )

    return _cached(f"fills:{series.config_id}:{first}:{last}", read)


@router.get("/calibration", response_model=MakerCalibration)
def maker_calibration(day: Optional[date] = Depends(_day)) -> MakerCalibration:
    """The measures of a day, or the latest before it."""
    on = day or _now().date()

    def read() -> MakerCalibration:
        try:
            found = mm.calibration(on)
        except mm.NotStarted as exc:
            raise HTTPException(status_code=404, detail=str(exc)) from exc
        if found is None:
            raise HTTPException(
                status_code=404, detail=f"no calibration on or before {on}"
            )
        return _calibration(found)

    return _cached(f"calibration:{on}", read)


def _calibration(found: mm.Calibration) -> MakerCalibration:
    nothing = (None, None, None)
    p = found.parameters
    a, k = p.get("A", nothing)[0], p.get("k", nothing)

    def hourly(x: Optional[float]) -> Optional[float]:
        return None if x is None else 3600 * x

    rates = []
    for name, (value, low, high) in p.items():
        prefix, _, ticks = name.partition("_")
        if prefix != "rate" or not ticks.isdigit():
            continue
        d = int(ticks)
        model = None if a is None or k[0] is None else a * math.exp(-k[0] * d)
        rates.append(
            MakerRate(
                distance=d * mm.TICK,
                measured=hourly(value),
                low=hourly(low),
                high=hourly(high),
                model=hourly(model),
            )
        )
    sigma = p.get("sigma_60s", nothing)[0]

    def per_dollar(x: Optional[float]) -> Optional[float]:
        return None if x is None else x / mm.TICK

    return MakerCalibration(
        date=found.date,
        volatility=None if sigma is None else sigma * mm.TICK * math.sqrt(60),
        decay=per_dollar(k[0]),
        decay_low=per_dollar(k[1]),
        decay_high=per_dollar(k[2]),
        rates=sorted(rates, key=lambda r: r.distance),
    )
