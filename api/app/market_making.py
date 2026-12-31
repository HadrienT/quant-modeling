"""The paper market maker: what data-ingest's service wrote, read for the page.

`data-ingest` runs the market maker of `quant-microstructure` on the order book
it records and stores its account every minute (its docs/paper-maker.md). This
module reads those rows and says what state they are in. It computes no quote
and no fill: only sums of stored figures, the standard error of the mean
markouts, and the fees. The service charges one rate on every trade; the exchange
charges by the volume of the last 30 days (`FEE_SCHEDULE`), and the quotes
ignore both, so its fees give the amount traded and the schedule is applied here.

Tables (schema `microstructure`):
  paper_maker_config      the settings, under a config_id
  paper_maker_parameters  what the quotes used and since when, or why none
  paper_maker_1m          the account at the end of each minute, from midnight UTC
  paper_maker_fills       every simulated fill and its markouts
  daily_calibration       the parameters measured on each day (hour -1: the day)

What is left out of the answers, on purpose: the market's own prices (the mid,
the quotes, the price of a fill). The page publishes results, not market data:
a fill is given by its distance to the mid. The amounts leave the API in whole
dollars (`routers/market_making.py`): to the cent, fees over size would give the
price of a fill, and the P&L over the position every move of the mid.
"""

from __future__ import annotations

import math
from collections import defaultdict
from dataclasses import dataclass, replace
from datetime import date, datetime, timedelta, timezone
from typing import Any, Callable, Iterable, Sequence

from scipy.stats import t as student

from . import db

VENUE, PAIR = "bitstamp", "btcusd"
#: The price step of the pair, dollars: the calibration counts in ticks.
TICK = 0.01

#: A minute is written when the first event of the next one arrives. Beyond
#: this the page says that the figures are late (data-ingest's health check
#: uses the same three minutes).
LATE_AFTER = timedelta(minutes=3)

MINUTE = timedelta(minutes=1)

#: (dollars traded over 30 days, maker fee from there on): the exchange's
#: published schedule for this pair, column "Standard Maker fee", as read by the
#: maintainer on 2026-12-31 (https://www.bitstamp.net/fee-schedule/).
FEE_SCHEDULE = (
    (0.0, 0.0030),
    (1e4, 0.0020),
    (1e5, 0.0010),
    (5e5, 0.0008),
    (1.5e6, 0.0006),
    (5e6, 0.0003),
    (2e7, 0.0002),
    (5e7, 0.0001),
    (1e8, 0.0),
)
FEE_WINDOW = 30
HORIZONS = (1, 10, 60)
#: Below this many hours with a fill, a standard error clustered by hour is a
#: number without a meaning, and none is given.
MIN_CLUSTERS = 5

METHODOLOGY: list[tuple[str, list[str]]] = [
    (
        "Where the figures come from",
        [
            "Another service of the same server records one exchange's BTC/USD order "
            "book, order by order, and replays each event to a market maker as it "
            "arrives. Nothing is sent to the exchange: no account, no key, no order.",
            "The quotes are the closed-form approximation of Guéant, Lehalle and "
            "Fernandez-Tapia (2013): a half-spread and a skew that grows with the "
            "inventory, from the volatility and the order arrival rates measured on "
            "the day before. A day starts flat at midnight UTC.",
        ],
    ),
    (
        "How the P&L is split",
        [
            "Spread captured: for each fill, its distance to the mid at that moment "
            "times its size. Inventory: the change of the mid times the position held. "
            "Their sum is the result before fees; "
            "the fees come after. What is held is valued at the mid, at no cost.",
            "Fees: the exchange's published maker schedule, by the amount traded over "
            "the last 30 days. The account is new on its first day: it pays 0.30 %, then "
            "less as its volume passes each step (0.20 % from $10,000, 0.10 % from "
            "$100,000, 0.08 % from $500,000, 0.06 % from $1.5 million, 0.03 % from "
            "$5 million). The 30 days are UTC days, the current one included, and a "
            "step counts at once: when the exchange itself updates a rate is not modelled.",
        ],
    ),
    (
        "How to read a markout",
        [
            "The markout of a fill is what it is worth some seconds later: the side "
            "times (mid then less price paid), in dollars per coin. The spread earned "
            "at the fill is included. A markout that falls towards zero or below as "
            "time passes means that the orders were filled by better informed traders.",
            "The mean is per coin: a fill counts for its size. The interval is at 95 %, "
            "clustered by hour: fills of one hour share the same market and are not "
            "independent.",
        ],
    ),
]


class NotStarted(RuntimeError):
    """The service has never written on this database."""


@dataclass(frozen=True)
class Account:
    """The account at the end of a minute, since midnight UTC."""

    ts: datetime
    position: float
    spread: float
    inventory: float
    fees: float
    fills: int
    orders_sent: int
    holes: int
    unknown_seconds: float
    quoted_width: float | None
    #: 0, 1 or 2: a quote is absent at the limit, or when nothing is quoted.
    quoted_sides: int

    @property
    def gross(self) -> float:
        return self.spread + self.inventory

    @property
    def net(self) -> float:
        return self.gross - self.fees

    @property
    def day(self) -> date:
        return self.ts.astimezone(timezone.utc).date()

    @property
    def complete(self) -> bool:
        ts = self.ts.astimezone(timezone.utc)
        return (ts.hour, ts.minute) == (23, 59)


_ACCOUNT = (
    "m.ts, m.position, m.spread, m.inventory, m.fees, m.fills, m.orders_sent, "
    "m.holes, m.unknown_seconds, m.ask - m.bid, "
    "num_nonnulls(m.bid, m.ask)"
)
_SETTINGS = (
    "gamma",
    "order_size",
    "inventory_limit",
    "latency",
    "maker_fee",
    "skew",
)


def _rows(sql: str, params: Sequence[Any]) -> list[tuple]:
    """The rows, or NotStarted when data-ingest has not created the tables."""
    try:
        with db._cursor() as cur:
            cur.execute(sql, params)
            return cur.fetchall()
    except db.StoreUnavailable as exc:
        # 42P01 undefined_table, 3F000 undefined schema
        if getattr(exc.__cause__, "sqlstate", None) in ("42P01", "3F000"):
            raise NotStarted("the paper market maker has not run yet") from exc
        raise


def _midnight(day: date) -> datetime:
    return datetime(day.year, day.month, day.day, tzinfo=timezone.utc)


@dataclass(frozen=True)
class Series:
    """The settings in use, and the last minute written under them."""

    config_id: str
    settings: dict[str, Any]
    last: Account


def current() -> Series:
    """The series that is being written: other settings are another series."""
    rows = _rows(
        f"SELECT c.config_id, {', '.join('c.' + s for s in _SETTINGS)}, {_ACCOUNT} "
        "FROM microstructure.paper_maker_config c CROSS JOIN LATERAL ("
        " SELECT * FROM microstructure.paper_maker_1m"
        " WHERE venue = %s AND pair = %s AND config_id = c.config_id"
        " ORDER BY ts DESC LIMIT 1) m ORDER BY m.ts DESC, c.first_seen DESC LIMIT 1",
        (VENUE, PAIR),
    )
    if not rows:
        raise NotStarted("the paper market maker has not run yet")
    row = rows[0]
    n = 1 + len(_SETTINGS)
    return Series(row[0], dict(zip(_SETTINGS, row[1:n])), Account(*row[n:]))


def fee_rate(volume: float) -> float:
    """The maker fee of an account that has traded `volume` over 30 days."""
    return next(rate for start, rate in reversed(FEE_SCHEDULE) if volume >= start)


def fees_up_to(volume: float) -> float:
    """What the first `volume` dollars cost, step by step."""
    ends = [start for start, _ in FEE_SCHEDULE[1:]] + [math.inf]
    return math.fsum(
        rate * (min(volume, end) - start)
        for (start, rate), end in zip(FEE_SCHEDULE, ends)
        if volume > start
    )


def traded(series: Series, account: Account) -> float:
    """The dollars traded since midnight, from the service's own flat fee."""
    rate = series.settings["maker_fee"]
    if not rate > 0:
        raise ValueError("a series without a fee does not say what it traded")
    return account.fees / rate


def volume_before(series: Series, day: date, closed: Iterable[Account]) -> float:
    """Dollars traded in the window that ends on `day`, `day` left out; `closed`
    holds the last account of each day."""
    first = day - timedelta(days=FEE_WINDOW - 1)
    return math.fsum(traded(series, a) for a in closed if first <= a.day < day)


def charged(series: Series, account: Account, before: float) -> Account:
    """The account with the fees of the schedule, after `before` dollars traded
    earlier in the window."""
    now = before + traded(series, account)
    return replace(account, fees=fees_up_to(now) - fees_up_to(before))


@dataclass(frozen=True)
class Quoting:
    since: datetime
    quoting: bool
    reason: str | None
    calibration_date: date | None


def quoting(config_id: str, day: date) -> list[Quoting]:
    """What the quotes of a day used, in order; empty when unknown."""
    return [
        Quoting(*row)
        for row in _rows(
            "SELECT since, quoting, reason, calibration_date "
            "FROM microstructure.paper_maker_parameters "
            "WHERE venue = %s AND pair = %s AND config_id = %s AND date = %s "
            "ORDER BY since",
            (VENUE, PAIR, config_id, day),
        )
    ]


def state(last: Account, latest: Quoting | None, now: datetime) -> str:
    """`late`, `not_quoting` or `running`. Late first: old figures say nothing
    of what the service does now."""
    if now - (last.ts + MINUTE) > LATE_AFTER:
        return "late"
    if latest is not None and not latest.quoting:
        return "not_quoting"
    return "running"


def observed(rows: Sequence[Account]) -> list[Account]:
    """The minutes of a day whose end was seen. The service writes every minute,
    those of an interruption too, with the account frozen; the length of the
    interruption is added to `unknown_seconds` in the minute where the feed comes
    back. What lies that far before the end of that minute is left out."""
    out: list[Account] = []
    before = 0.0
    for row in rows:
        lost = timedelta(seconds=row.unknown_seconds - before)
        before = row.unknown_seconds
        if lost > MINUTE:
            came_back = row.ts + MINUTE
            while out and out[-1].ts + MINUTE > came_back - lost:
                out.pop()
        out.append(row)
    return out


def minutes(config_id: str, day: date) -> list[Account]:
    """A day minute by minute, without the interruptions of the recording nor
    what precedes its first book (no mid yet)."""
    rows = [
        Account(*row)
        for row in _rows(
            f"SELECT {_ACCOUNT} FROM microstructure.paper_maker_1m m "
            "WHERE venue = %s AND pair = %s AND config_id = %s "
            "AND ts >= %s AND ts < %s AND mid IS NOT NULL ORDER BY ts",
            (VENUE, PAIR, config_id, _midnight(day), _midnight(day + timedelta(1))),
        )
    ]
    return observed(rows)


def days(config_id: str, last: date, count: int) -> list[Account]:
    """The last minute written of each day that has one, the latest day first."""
    first = last - timedelta(days=count - 1)
    return [
        Account(*row)
        for row in _rows(
            f"SELECT {_ACCOUNT} FROM generate_series(0, %s) AS n CROSS JOIN LATERAL ("
            " SELECT * FROM microstructure.paper_maker_1m"
            " WHERE venue = %s AND pair = %s AND config_id = %s"
            " AND ts >= %s + n * interval '1 day'"
            " AND ts < %s + (n + 1) * interval '1 day'"
            " ORDER BY ts DESC LIMIT 1) m ORDER BY m.ts DESC",
            (count - 1, VENUE, PAIR, config_id, _midnight(first), _midnight(first)),
        )
    ]


@dataclass(frozen=True)
class Fill:
    ts: datetime
    side: str
    quantity: float
    edge: float | None
    markouts: tuple[float | None, ...]


def fills(config_id: str, first: date, last: date) -> list[Fill]:
    """The fills of `first` to `last`, the latest first. `edge` is the distance
    to the mid just before the fill, positive when it is on the good side."""
    return [
        Fill(ts, side, qty, edge, tuple(rest))
        for ts, side, qty, edge, *rest in _rows(
            "SELECT ts, side, quantity, "
            "CASE WHEN side = 'buy' THEN mid_before - price ELSE price - mid_before END, "
            + ", ".join(f"markout_{h}s" for h in HORIZONS)
            + " FROM microstructure.paper_maker_fills "
            "WHERE venue = %s AND pair = %s AND config_id = %s "
            "AND date BETWEEN %s AND %s ORDER BY ts DESC, n DESC",
            (VENUE, PAIR, config_id, first, last),
        )
    ]


@dataclass(frozen=True)
class Mean:
    n: int
    mean: float | None
    #: Half-width of the 95 % interval; None when there are too few hours.
    half_width: float | None


def clustered_mean(values: Iterable[tuple[Any, float, float | None]]) -> Mean:
    """The mean of (cluster, weight, value) triples, with a standard error that
    lets the values of one cluster be correlated: the cluster-robust variance of
    a weighted mean, G / (G - 1) x sum over g of (sum of the weighted residuals
    of g)^2 / (sum of the weights)^2, and Student's quantile with G - 1 degrees
    of freedom, as clusters are few (Cameron & Miller 2015, eq. 11 with a
    constant as only regressor, and section VI)."""
    groups: dict[Any, list[tuple[float, float]]] = defaultdict(list)
    for cluster, weight, value in values:
        if value is not None:
            groups[cluster].append((weight, value))
    n = sum(map(len, groups.values()))
    if n == 0:
        return Mean(0, None, None)
    total = math.fsum(w for x in groups.values() for w, _ in x)
    mean = math.fsum(w * v for x in groups.values() for w, v in x) / total
    g = len(groups)
    if g < MIN_CLUSTERS:
        return Mean(n, mean, None)
    squares = math.fsum(
        math.fsum(w * (v - mean) for w, v in x) ** 2 for x in groups.values()
    )
    error = math.sqrt(g / (g - 1) * squares) / total
    return Mean(n, mean, float(student.ppf(0.975, g - 1)) * error)


def markouts(rows: Sequence[Fill]) -> list[tuple[int, Mean]]:
    """(seconds, mean per coin), from the fill itself (0 s: the edge) to a minute."""

    def mean(value: Callable[[Fill], float | None]) -> Mean:
        return clustered_mean(
            (f.ts.replace(minute=0, second=0, microsecond=0), f.quantity, value(f))
            for f in rows
        )

    return [(0, mean(lambda f: f.edge))] + [
        (h, mean(lambda f, i=i: f.markouts[i])) for i, h in enumerate(HORIZONS)
    ]


@dataclass(frozen=True)
class Calibration:
    date: date
    parameters: dict[str, tuple[float | None, float | None, float | None]]


def calibration(on_or_before: date) -> Calibration | None:
    """The latest whole-day calibration, no later than a date."""
    rows = _rows(
        "SELECT date, parameter, value, low, high "
        "FROM microstructure.daily_calibration "
        "WHERE venue = %s AND pair = %s AND hour = -1 AND date = ("
        " SELECT max(date) FROM microstructure.daily_calibration"
        " WHERE venue = %s AND pair = %s AND hour = -1 AND date <= %s)",
        (VENUE, PAIR, VENUE, PAIR, on_or_before),
    )
    if not rows:
        return None
    return Calibration(rows[0][0], {p: (v, lo, hi) for _, p, v, lo, hi in rows})
