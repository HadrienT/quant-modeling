"""Hazard curves by issuer, from the CDS trades DTCC publishes.

CDS quotes by issuer are not free; the trades are. The SEC's public
dissemination rule covers single-name CDS and `data-ingest` stores its messages
as reported (`credit.dtcc_cds_trades`, source `dtcc-cds-trades`, whose
docstring describes the files). This module turns them into the credit curve of
one issuer: a piecewise-constant hazard rate, `IssuerCurve.pillars()`, which is
the shape `qm.xva_netting_set` takes for a counterparty.

From messages to a curve:

1. **The trades still standing** (`standing_trades`): new trades, with their
   corrections applied, without the cancelled ones and the repeats. A leg of a
   basket carries the basket's price, not its issuer's, and is left out
   (`basket_trades`).
2. **The issuer**: its RED entity code (six characters), or a UPI that only
   ever carries that code.
3. **One quoted spread per trade** (`quote_trades`), by the ISDA converter of
   the C++ library on the swap curve of the trade's day. A CDS trades at a fixed
   coupon against an upfront payment, and what is published is

       |clean points upfront - accrued coupon| x (published notional)

   without its sign. Each amount therefore has two readings, a spread above the
   coupon and one below. See "The side of the coupon".
4. **One quote per maturity**: the median of the quoted spreads traded over the
   last `WINDOW_DAYS`, carried to the curve's date as a quoted spread, on the
   contract of the same maturity date.
5. **The curve**: `qm.bootstrap_standard_cds_curve` on the points upfront of
   these contracts. Each contract is then valued again on the curve
   (`max_repricing_error_bp`); a curve that does not give its inputs back is an
   error. This checks the bootstrap, not that the inputs are right.

**The side of the coupon.** 69 bp and 131 bp around a 100 bp coupon can cost the
same upfront, and no field says which. A trade is read only when something
settles it:

- its spread is published (platforms `SPREAD_PLATFORMS`), and agrees with the
  amount when there is one;
- the lower reading does not exist: the amount is more than a riskless issuer's
  contract could cost;
- one reading, and clearly not the other, is close to the spread of other trades
  of the same issuer, of the same or a near maturity and of a near date,
  themselves settled;
- the caller gives a `reference` spread, which the result then names.

Otherwise the trade is left out and counted. Nothing is assumed: an issuer
whose trades all stay unsettled has no curve, and that is an error.

**Corporate issuers only.** Upfronts are converted at the 40 % recovery of senior
corporate debt; sovereigns trade on other conventions (25 % for emerging markets),
and nothing in the files says which.

What this is not: a dealer's curve. It is a few trades per maturity, over two
weeks. "Senior" is DTCC's word, and for a European bank it covers preferred and
non-preferred debt, whose spreads differ. Beyond the last quoted maturity the
last hazard rate is held flat, which is an assumption.
"""

from __future__ import annotations

import bisect
import math
import statistics
from collections import Counter, defaultdict
from dataclasses import dataclass, field, replace
from datetime import date, timedelta
from typing import (
    Collection,
    Dict,
    Iterable,
    List,
    Mapping,
    Optional,
    Sequence,
    Set,
    Tuple,
)

import quantmodeling as qm

from .db import CdsMessage, SwapRate

#: Days of trades behind a curve, the curve's date included.
WINDOW_DAYS = 14
#: Fewer trades than this at a maturity is not a quote.
MIN_TRADES = 2
#: As many issuers at one price, maturity and coupon in a day are a basket.
BASKET_ISSUERS = 5
#: The currencies whose standard contract the library knows.
CURRENCIES = ("USD", "EUR")
#: The recovery of the ISDA converter for senior corporate debt ("Standard CDS
#: Examples", ISDA / Markit 2009): the one upfronts and quoted spreads are
#: exchanged with, whatever recovery the curve is then built on.
CONVERTER_RECOVERY = 0.40
#: Standard coupons (100 and 500 bp in North America, 25 and 1000 bp as well in
#: Europe). A few rows publish 1 for 1 %.
COUPONS: Tuple[float, ...] = (0.0025, 0.01, 0.05, 0.10)
#: The coupons a trade published with a spread, an upfront and no coupon may have.
USUAL_COUPONS: Tuple[float, ...] = (0.01, 0.05)
#: The platforms whose published spread is a decimal, and a market level.
SPREAD_PLATFORMS = frozenset({"GSBS", "TPSB"})
#: Outside this range a published spread is a reporting error. Above it, one read
#: off an upfront is refused too: 50 % a year is a default being settled.
SPREAD_BOUNDS = (0.0001, 0.50)
#: A published spread and the one its upfront implies must agree this closely
#: (relative, or half a basis point).
PUBLISHED_TOLERANCE = 0.05
#: The hazard rate at which the library's bootstrap stops looking: a default
#: within a week.
HIGHEST_HAZARD = 50.0
#: A contract closer to its maturity than this says nothing of a spread.
MIN_DAYS_TO_MATURITY = 90
#: A trade that starts later than this after its execution is a forward CDS.
MAX_DAYS_TO_START = 7
#: A swap curve older than this is not used.
MAX_CURVE_AGE_DAYS = 7
#: Fewer tenors than this is not a swap curve.
MIN_CURVE_TENORS = 5
#: How near a settled trade must be to settle another one: the days between
#: them, and the ratio of the times left to their maturities (1.35 takes four or
#: six years with five, and nothing but one year with one, where curves are steep).
NEAR_TRADE_DAYS = 10
NEAR_MATURITY_RATIO = 1.35
#: The reading kept must be within this ratio of the spreads that settle it.
SIDE_RATIO = 1.35
REFERENCE_RATIO = 2.0
#: How wrong, as a ratio, the spreads that settle a reading may be without
#: pointing to the other one: at the same maturity, and at a near one.
SAME_MATURITY_MARGIN = 1.05
NEAR_MATURITY_MARGIN = 1.25
#: A spread that is its trade's only reading is dropped when it is this many
#: times above or below those published around it, or the reference: the amount
#: is wrong. A maturity is a quote when most of its trades, and MIN_TRADES of
#: them, are within this ratio of their median.
OUTLIER_RATIO = 2.0
#: A curve that misses one of its own inputs by more than this is refused.
REPRICING_TOLERANCE_BP = 1e-4


class IssuerCurveUnavailable(RuntimeError):
    """No curve for this issuer on this date, and why."""


@dataclass(frozen=True)
class TradeQuote:
    """The quoted spread read off one trade."""

    trade_date: date
    maturity: date
    coupon: float
    spread: float
    #: "published", "only reading", "near trades" or "reference".
    settled_by: str


@dataclass(frozen=True)
class CurveQuote:
    """One input of the curve: the contract of a maturity on the curve's date."""

    maturity: date
    coupon: float
    quoted_spread: float  # median of the trades
    points_upfront: float  # the same quote, as the bootstrap takes it
    low: float  # lowest and highest quoted spread behind the median
    high: float
    trades: int
    last_trade: date
    settled_by: Dict[str, int]


@dataclass(frozen=True)
class IssuerCurve:
    red_entity: str
    currency: str
    as_of: date
    recovery: float
    discount_as_of: date
    quotes: List[CurveQuote]
    #: Piecewise-constant hazard rate; times are ACT/365F from `as_of`.
    times: List[float]
    hazards: List[float]
    #: Largest |model - input| over the quotes, in bp of notional upfront.
    max_repricing_error_bp: float
    #: The caller's spread, when one was given.
    reference: Optional[float] = None
    #: Why trades of the issuer were left out: reason -> count.
    rejected: Dict[str, int] = field(default_factory=dict)

    def pillars(self) -> Tuple[List[float], List[float]]:
        """(times, hazards): the `counterparty_hazard` of `qm.xva_netting_set`."""
        return self.times, self.hazards


# ── Discounting ──────────────────────────────────────────────────────────────


class SwapCurves:
    """The OIS curves of one currency, one per day, each built when asked for."""

    def __init__(self, by_day: Mapping[date, Sequence[SwapRate]]):
        self._rates = {d: r for d, r in by_day.items() if len(r) >= MIN_CURVE_TENORS}
        self._days = sorted(self._rates)
        self._built: Dict[date, Tuple[List[float], List[float]]] = {}

    def day(self, day: date) -> Optional[date]:
        """The day of the latest curve on or before `day`, None when it is
        older than MAX_CURVE_AGE_DAYS."""
        i = bisect.bisect_right(self._days, day) - 1
        if i < 0 or (day - self._days[i]).days > MAX_CURVE_AGE_DAYS:
            return None
        return self._days[i]

    def on(self, curve_day: date) -> Tuple[List[float], List[float]]:
        """(times, discount factors) of the curve of `curve_day`."""
        if curve_day not in self._built:
            curve = qm.bootstrap_ois_curve(
                [], [(float(r.tenor_years), r.rate) for r in self._rates[curve_day]]
            )
            self._built[curve_day] = (
                list(curve["times"]),
                list(curve["discount_factors"]),
            )
        return self._built[curve_day]


# ── Messages to trades ───────────────────────────────────────────────────────


def standing_trades(messages: Iterable[CdsMessage]) -> List[CdsMessage]:
    """The new trades of `messages` as they stand after them: a correction
    (CORR) replaces the message it names, a cancelled trade (EROR) is out unless
    it is revived later (REVI). Amendments and terminations are about an older
    trade: they leave its price as it was."""
    trades: Dict[str, CdsMessage] = {}
    root: Dict[str, str] = {}
    listed = sorted(messages, key=lambda m: (m.report_date, m.dissemination_id))
    for m in listed:
        if m.action_type == "NEWT" and m.event_type == "TRAD":
            trades[m.dissemination_id] = m
            root[m.dissemination_id] = m.dissemination_id
    # A correction may correct a correction, and be listed before it.
    waiting = [m for m in listed if m.action_type == "CORR"]
    while waiting:
        left = []
        for m in waiting:
            first = root.get(m.original_dissemination_id or "")
            if first is None:
                left.append(m)
                continue
            root[m.dissemination_id] = first
            trades[first] = m
        if len(left) == len(waiting):
            break  # corrections of messages that are not among these
        waiting = left
    cancelled = set()
    for m in listed:
        first = root.get(m.original_dissemination_id or "")
        if m.action_type == "EROR":
            cancelled.add(first)
        elif m.action_type == "REVI":
            cancelled.discard(first)
    return [t for first, t in trades.items() if first not in cancelled]


def entity_by_upi(messages: Iterable[CdsMessage]) -> Dict[str, str]:
    """UPI -> the one RED entity its messages name. A UPI that carries several
    is a catch-all, and names nobody."""
    seen: Dict[str, set] = defaultdict(set)
    for m in messages:
        if m.upi and m.red_entity:
            seen[m.upi].add(m.red_entity)
    return {upi: next(iter(names)) for upi, names in seen.items() if len(names) == 1}


def basket_trades(trades: Iterable[Tuple[str, CdsMessage]]) -> Set[str]:
    """The identifiers of the trades that are one leg of a basket, among
    (issuer, trade) pairs. A basket is reported name by name, each at the
    basket's own price: the same amount per unit of notional, the same day, at
    the same maturity and coupon, for `BASKET_ISSUERS` issuers or more. That
    price says nothing of one of them, and no field gives it away: `package` is
    false on most."""
    groups: Dict[tuple, List[Tuple[str, str]]] = defaultdict(list)
    for issuer, t in trades:
        if t.executed_at and t.upfront and t.notional:
            price = round(t.upfront / t.notional, 7)
            key = (t.executed_at.date(), t.currency, t.maturity, t.coupon, price)
            groups[key].append((issuer, t.dissemination_id))
    return {
        trade_id
        for legs in groups.values()
        if len({issuer for issuer, _ in legs}) >= BASKET_ISSUERS
        for _, trade_id in legs
    }


def distinct_prices(trades: Iterable[CdsMessage]) -> List[CdsMessage]:
    """One issuer's trades without the repeats: one row per maturity and second
    (two parties' reports, or a trade split between funds), and one per
    maturity, day and amount. The row kept is one with a published spread when
    there is one."""
    seen: Set[tuple] = set()
    kept = []
    for t in sorted(trades, key=lambda t: t.spread is None):
        same_time = (t.maturity, t.executed_at)
        same_amount = (t.maturity, t.executed_at.date(), t.notional, t.upfront)
        if same_time in seen or (t.upfront and same_amount in seen):
            continue
        seen.update((same_time, same_amount))
        kept.append(t)
    return kept


# ── Trades to quoted spreads ─────────────────────────────────────────────────


def _standard_coupon(coupon: Optional[float]) -> Optional[float]:
    """The standard coupon a row publishes, as a decimal; None for another."""
    if coupon is None:
        return None
    for c in COUPONS:
        if math.isclose(coupon, c, rel_tol=1e-9):
            return c
        # 1 for 1 %, 5 for 5 %: a coupon of 100 % does not exist.
        if coupon >= 1.0 and math.isclose(coupon / 100.0, c, rel_tol=1e-9):
            return c
    return None


@dataclass(frozen=True)
class _Reading:
    """A trade whose amount has been turned into spreads."""

    trade_date: date
    maturity: date
    coupon: float
    above: Optional[float]
    below: Optional[float]


def _readings(
    trade: CdsMessage,
    day: date,
    coupon: float,
    discount: Tuple[List[float], List[float]],
) -> _Reading:
    """The two quoted spreads at which `trade`'s contract costs its upfront."""
    times, dfs = discount
    contract = (day.isoformat(), trade.maturity.isoformat(), coupon)
    market = (times, dfs, CONVERTER_RECOVERY, trade.currency)
    riskless = qm.value_standard_cds(*contract, [1.0], [0.0], *market)
    lowest = riskless["points_upfront"]
    highest = qm.value_standard_cds(*contract, [1.0], [HIGHEST_HAZARD], *market)[
        "points_upfront"
    ]
    accrued = riskless["accrued"]
    amount = trade.upfront / trade.notional

    def spread(points: float) -> Optional[float]:
        # Outside, no hazard rate gives these points.
        if not lowest < points < highest:
            return None
        return qm.standard_cds_quoted_spread(*contract, points, *market)

    return _Reading(
        day, trade.maturity, coupon, spread(amount + accrued), spread(accrued - amount)
    )


def _agrees(spread: Optional[float], published: float) -> bool:
    return spread is not None and abs(spread - published) <= max(
        0.5e-4, PUBLISHED_TOLERANCE * published
    )


def _pick(r: _Reading, level: float, ratio: float, margin: float) -> Optional[float]:
    """The reading that `level` points to: the one on its side of the middle of
    the two, unless `level` is within `margin` of that middle, or farther than
    `ratio` from the reading."""
    middle = math.sqrt(r.above * r.below)
    if abs(math.log(level / middle)) < math.log(margin):
        return None
    spread = r.above if level > middle else r.below
    return spread if abs(math.log(spread / level)) <= math.log(ratio) else None


def _around(r: _Reading, quotes: Iterable[TradeQuote]) -> Tuple[Optional[float], float]:
    """(level, margin): the median spread of the trades of `quotes` near `r`, of
    the same maturity when there are some, of a near one otherwise; None when
    there is none. The margin is how far that level can be trusted."""
    recent = [
        q for q in quotes if abs((q.trade_date - r.trade_date).days) <= NEAR_TRADE_DAYS
    ]
    same = [q.spread for q in recent if q.maturity == r.maturity]
    if same:
        return statistics.median(same), SAME_MATURITY_MARGIN
    left = (r.maturity - r.trade_date).days
    near = [
        q.spread
        for q in recent
        if abs(math.log((q.maturity - q.trade_date).days / left))
        <= math.log(NEAR_MATURITY_RATIO)
    ]
    return (statistics.median(near) if near else None), NEAR_MATURITY_MARGIN


def quote_trades(
    trades: Iterable[CdsMessage],
    curves: SwapCurves,
    reference: Optional[float] = None,
    baskets: Collection[str] = (),
) -> Tuple[List[TradeQuote], Dict[str, int]]:
    """The quoted spreads of one issuer's trades, all in one currency, and the
    count of those left out by reason. `baskets` are the identifiers of those
    that carry a basket's price."""
    rejected: Counter = Counter()
    quotes: List[TradeQuote] = []
    single: List[_Reading] = []
    unsettled: List[_Reading] = []

    for t in trades:
        day = t.executed_at.date() if t.executed_at else None
        if day is None or t.maturity is None or not t.notional:
            rejected["no execution time, maturity or notional"] += 1
            continue
        if t.non_standard:
            rejected["non-standard terms"] += 1
            continue
        if t.maturity.day != 20 or t.maturity.month % 3 != 0:
            rejected["not a standard maturity"] += 1
            continue
        if (t.maturity - day).days < MIN_DAYS_TO_MATURITY:
            rejected["too close to maturity"] += 1
            continue
        if t.effective_date and (t.effective_date - day).days > MAX_DAYS_TO_START:
            rejected["starts later"] += 1
            continue
        coupon = _standard_coupon(t.coupon)
        if t.coupon is not None and coupon is None:
            rejected["not a standard coupon"] += 1
            continue

        published = None
        if t.spread is not None and t.platform in SPREAD_PLATFORMS:
            if t.spread_notation != "3" or not (
                SPREAD_BOUNDS[0] <= t.spread <= SPREAD_BOUNDS[1]
            ):
                rejected["implausible published spread"] += 1
                continue
            published = t.spread
        upfront = t.upfront is not None and t.upfront > 0.0
        if upfront and t.upfront_currency != t.currency:
            rejected["upfront in another currency"] += 1
            continue

        if not upfront:
            if published is None:
                rejected["no price"] += 1
            elif coupon is None:
                rejected["no coupon"] += 1
            else:
                quotes.append(
                    TradeQuote(day, t.maturity, coupon, published, "published")
                )
            continue
        curve_day = curves.day(day)
        if curve_day is None:
            rejected["no swap curve that day"] += 1
            continue
        discount = curves.on(curve_day)

        if published is not None:
            # These rows mostly leave the coupon out: the upfront tells it.
            for c in (coupon,) if coupon else USUAL_COUPONS:
                r = _readings(t, day, c, discount)
                if _agrees(r.above, published) or _agrees(r.below, published):
                    quotes.append(
                        TradeQuote(day, t.maturity, c, published, "published")
                    )
                    break
            else:
                rejected["published spread and upfront disagree"] += 1
            continue
        # A leg that publishes its own spread, above, has its own price.
        if t.dissemination_id in baskets or t.package:
            rejected["leg of a basket or a package"] += 1
            continue
        if coupon is None:
            rejected["no coupon"] += 1
            continue
        r = _readings(t, day, coupon, discount)
        if r.above is None or r.above > SPREAD_BOUNDS[1]:
            rejected["implausible upfront"] += 1
        elif r.below is None:
            single.append(r)
        else:
            unsettled.append(r)

    published_quotes = list(quotes)
    for r in single:
        level = _around(r, published_quotes)[0] or reference
        if level and abs(math.log(r.above / level)) > math.log(OUTLIER_RATIO):
            rejected["far from the published or reference spread"] += 1
        else:
            quotes.append(
                TradeQuote(r.trade_date, r.maturity, r.coupon, r.above, "only reading")
            )

    # Settled trades settle their neighbours, one maturity after the other.
    while unsettled:
        found, left = [], []
        for r in unsettled:
            level, margin = _around(r, quotes)
            spread = _pick(r, level, SIDE_RATIO, margin) if level else None
            if spread is None:
                left.append(r)
            else:
                found.append(
                    TradeQuote(
                        r.trade_date, r.maturity, r.coupon, spread, "near trades"
                    )
                )
        unsettled = left
        if not found:
            break
        quotes += found

    for r in unsettled:
        spread = (
            _pick(r, reference, REFERENCE_RATIO, NEAR_MATURITY_MARGIN)
            if reference
            else None
        )
        if spread is None:
            rejected["above or below the coupon: nothing says which"] += 1
        else:
            quotes.append(
                TradeQuote(r.trade_date, r.maturity, r.coupon, spread, "reference")
            )
    return quotes, dict(rejected)


# ── Quoted spreads to a curve ────────────────────────────────────────────────


def _points(
    day: str,
    maturity: date,
    coupon: float,
    spread: float,
    discount: Tuple[List[float], List[float]],
    currency: str,
) -> float:
    try:
        return qm.standard_cds_points_upfront(
            day,
            maturity.isoformat(),
            coupon,
            spread,
            *discount,
            CONVERTER_RECOVERY,
            currency,
        )
    except RuntimeError as exc:
        raise IssuerCurveUnavailable(
            f"The {maturity.isoformat()} CDS has no price on {day}: {exc}"
        ) from exc


def build_curve(
    red_entity: str,
    currency: str,
    as_of: date,
    trades: Sequence[TradeQuote],
    curves: SwapCurves,
    recovery: float = CONVERTER_RECOVERY,
    min_trades: int = MIN_TRADES,
) -> IssuerCurve:
    """The curve of the quoted spreads `trades`, on `as_of`."""
    curve_day = curves.day(as_of)
    if curve_day is None:
        raise IssuerCurveUnavailable(
            f"No {currency} swap curve in the {MAX_CURVE_AGE_DAYS} days before "
            f"{as_of.isoformat()} to discount the CDS of {red_entity}"
        )
    times, dfs = curves.on(curve_day)
    day = as_of.isoformat()

    by_maturity: Dict[date, List[TradeQuote]] = defaultdict(list)
    for q in trades:
        if (q.maturity - as_of).days >= MIN_DAYS_TO_MATURITY:
            by_maturity[q.maturity].append(q)
    quotes: List[CurveQuote] = []
    for maturity, group in sorted(by_maturity.items()):
        if len(group) < min_trades:
            continue
        spreads = [q.spread for q in group]
        coupon = Counter(q.coupon for q in group).most_common(1)[0][0]
        spread = statistics.median(spreads)
        close = sum(
            abs(math.log(s / spread)) <= math.log(OUTLIER_RATIO) for s in spreads
        )
        if close < min_trades or 2 * close <= len(spreads):
            continue
        quotes.append(
            CurveQuote(
                maturity,
                coupon,
                spread,
                _points(day, maturity, coupon, spread, (times, dfs), currency),
                min(spreads),
                max(spreads),
                len(group),
                max(q.trade_date for q in group),
                dict(Counter(q.settled_by for q in group)),
            )
        )
    if not quotes:
        raise IssuerCurveUnavailable(
            f"No maturity of {red_entity} has {min_trades} usable {currency} CDS "
            f"trades that agree up to {as_of.isoformat()} ({len(trades)} usable in all)"
        )

    try:
        boot = qm.bootstrap_standard_cds_curve(
            day,
            [(q.maturity.isoformat(), q.coupon, q.points_upfront) for q in quotes],
            times,
            dfs,
            recovery,
            currency,
        )
    except RuntimeError as exc:  # an inverted curve that no hazard rate gives
        raise IssuerCurveUnavailable(
            f"The CDS of {red_entity} on {day} give no hazard curve: {exc}"
        ) from exc
    hazard_times, hazards = list(boot["times"]), list(boot["hazards"])

    worst = 0.0
    for q in quotes:
        again = qm.value_standard_cds(
            day,
            q.maturity.isoformat(),
            q.coupon,
            hazard_times,
            hazards,
            times,
            dfs,
            recovery,
            currency,
        )
        worst = max(worst, abs(again["points_upfront"] - q.points_upfront) * 1e4)
    if not worst <= REPRICING_TOLERANCE_BP:
        raise IssuerCurveUnavailable(
            f"The hazard curve of {red_entity} on {day} misses one of its own CDS by "
            f"{worst:.2g} bp"
        )
    return IssuerCurve(
        red_entity,
        currency,
        as_of,
        recovery,
        curve_day,
        quotes,
        hazard_times,
        hazards,
        worst,
    )


class TradeBook:
    """What had been published by a date: the senior corporate trades still
    standing, by issuer and currency, and which are legs of a basket. One book serves every issuer of that date.

    `messages` are those of every issuer (`db.dtcc_cds_messages`), because the
    link from a UPI to its issuer rests on all of them. They must start before
    the window of the curves, or a correction finds no trade to correct."""

    def __init__(self, messages: Iterable[CdsMessage], as_of: date):
        self.as_of = as_of
        known = [m for m in messages if m.report_date <= as_of]
        names = entity_by_upi(known)
        self._senior: Dict[Tuple[str, str], List[CdsMessage]] = defaultdict(list)
        named = []
        for t in standing_trades(known):
            if not t.product.endswith("CDS Corp SN Sr"):
                continue
            entity = t.red_entity or names.get(t.upi or "")
            named.append((entity or t.upi or t.dissemination_id, t))
            if entity and t.currency:
                self._senior[(entity, t.currency)].append(t)
        self.baskets = basket_trades(named)

    def issuers(self, currency: str) -> List[str]:
        """The RED entities with a senior trade in `currency`."""
        return sorted(entity for entity, c in self._senior if c == currency)

    def senior(self, red_entity: str, currency: str, since: date) -> List[CdsMessage]:
        """The trades executed from `since` to the book's date, without repeats.
        One without an execution time cannot be dated, and is left out."""
        return distinct_prices(
            t
            for t in self._senior.get((red_entity, currency), [])
            if t.executed_at and since <= t.executed_at.date() <= self.as_of
        )


def issuer_curve(
    book: TradeBook,
    curves: SwapCurves,
    red_entity: str,
    currency: str = "USD",
    recovery: float = CONVERTER_RECOVERY,
    reference: Optional[float] = None,
    window_days: int = WINDOW_DAYS,
    min_trades: int = MIN_TRADES,
) -> IssuerCurve:
    """The senior hazard curve of `red_entity` on the book's date.

    `curves` are the OIS curves of `currency` (`db.dtcc_swap_curves`).
    `reference` is a spread the caller vouches for (a decimal, of any maturity),
    used only to say on which side of the coupon a trade lies when no other
    trade does, and to refuse an amount far from it.

    Raises IssuerCurveUnavailable when there is no curve to build."""
    if not 0.0 <= recovery < 1.0:
        raise ValueError("the recovery must be in [0, 1)")
    if reference is not None and not reference > 0.0:
        raise ValueError("the reference spread must be positive")
    if currency not in CURRENCIES:
        raise ValueError(f"no standard CDS conventions for {currency}")
    since = book.as_of - timedelta(days=window_days - 1)
    own = book.senior(red_entity, currency, since)
    if not own:
        raise IssuerCurveUnavailable(
            f"No senior corporate {currency} CDS of {red_entity} traded from {since.isoformat()} "
            f"to {book.as_of.isoformat()}"
        )
    quotes, rejected = quote_trades(own, curves, reference, book.baskets)
    try:
        curve = build_curve(
            red_entity, currency, book.as_of, quotes, curves, recovery, min_trades
        )
    except IssuerCurveUnavailable as exc:
        left_out = ", ".join(f"{n} {why}" for why, n in sorted(rejected.items()))
        raise IssuerCurveUnavailable(f"{exc}. Left out: {left_out or 'none'}") from exc
    return replace(curve, reference=reference, rejected=rejected)
