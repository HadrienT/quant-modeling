"""ATM swaption normal vols from real trades — the market input the /rates
page and the xVA work calibrate Hull-White on.

Nobody publishes a swaption volatility surface for free, but every swaption
traded by a US person is published, price included, by DTCC's swap data
repository (CFTC public dissemination); `data-ingest` stores those messages
and the day's SOFR par swap curve built from the swaps of the same file
(`rates.dtcc_swaptions`, `rates.dtcc_swap_rates`). This module turns them
into a grid of at-the-money normal vols:

    premium / notional × P(0, expiry) = annuity × Bachelier(forward, strike, expiry, σ)

inverted for σ, trade by trade, on the swap curve of the trade's own day;
then the median per (expiry, tenor) bucket over a rolling window, with the
number of trades behind each point.

The rules, found on the real files (blueprint/wp/23-xva.md §13.7, issue #137):

- only new trades with a full notional and a premium (db.dtcc_swaption_trades);
- **a straddle traded on a platform carries the premium of both legs on each
  leg**: a call and a put with the same dates, strike, notional and premium
  on a platform other than a bilateral one count for half the premium each.
  Left alone they come out at twice the vol;
- **a straddle reported as one product is two options, in a bilateral trade**:
  the rows whose type is neither a call nor a put (the product's own type,
  "Opt": the holder chooses at expiry) carry the premium of a payer and a
  receiver, and count for half of it. Left alone they come out at twice the
  vol: 186 bp against 94 on the EUR trades of early October 2026, 210
  against 107 in USD. On a platform the same row may carry one leg's premium
  (below);
- **a row whose premium may be one leg's or the whole straddle's is left
  out**, no field saying which (issues #193, #887): a call or a put on its own
  (bilateral, or on a platform without its other leg), and a one-product
  straddle on a platform. Trades of October to December 2026, set against the
  median of the platform straddles of the same bucket within ten days:

      read as above                      at the level   half   twice   other
      USD platform straddle, two rows           1,946     88       2       4
      USD bilateral, one product                   63      2       0       0
      USD bilateral call or put                   346     15     184       2
      USD platform, one product                    32     11       1       0
      EUR platform straddle, two rows             418     14       0       4
      EUR bilateral, one product                   64      7       0       0
      EUR bilateral call or put                    73      1     111       6
      EUR platform, one product                     3     38       0       0

  The last two kinds used to enter the median, which a minority does not
  move; in a bucket of a few trades they are the majority (3Y into 1Y on
  2026-12-24: 215.9 bp from four doubled trades out of seven, 111.0 from the
  three others), and the Hull-White sigma fitted that day was 1.28 % with
  them, 1.15 % without. They are counted, and a bucket without MIN_TRADES of
  the others gives no point;
- **a point at half or twice the level of the others is left out**: the kinds
  kept are still misread now and then (the table), and a thin bucket may hold
  nothing else. A vol read off the wrong premium is off by a factor of two,
  where the true ones stay within 0.7 to 1.3 of the median point: beyond
  LEVEL_FACTOR either way, the bucket's trades are counted, not used;
- **at the money, whatever "call" means**: the files do not say whether a
  call is a payer or a receiver swaption. A trade is kept only if the two
  readings give the same vol within `READING_TOLERANCE` — which is the case
  when the strike is at the forward, where payer and receiver are worth the
  same;
- **the premium is paid at expiry** (a forward premium, the convention of
  the swaption market), which the files do not say either: it is discounted
  to today before the inversion. Read as paid up front, the vols rise with
  the expiry like 1 / P(0, expiry) (135 bp at 10Y into 10Y where the
  discounted premium gives 86, flat from 2Y to 10Y). Measured on the USD
  trades of August to October 2026 with an expiry of five years or more
  (issue #142): 72 % sit at the level the discounted premium gives, 6 % at
  that level times P(0, expiry) (premiums paid up front, mostly bilateral
  trades), 18 % at twice it (the unknown convention above, now left out). No
  field tells the first two apart; the median does not move with the
  minority.

What this is not: a dealer's surface. It is the median of a handful of trades
per point, on a curve that is itself a median of trades; the count and the
quartiles are returned so that the reader can see what each number rests on.
"""

from __future__ import annotations

import bisect
import math
import statistics
from collections import defaultdict
from dataclasses import dataclass
from datetime import date
from typing import Dict, Iterable, List, Mapping, Optional, Sequence, Tuple

import quantmodeling as qm

from .db import SwapRate, SwaptionTrade

#: The grid: option expiries and swap tenors, in years.
EXPIRIES: Tuple[float, ...] = (0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 7.0, 10.0)
TENORS: Tuple[int, ...] = (1, 2, 5, 10, 30)
#: A trade belongs to a bucket if its expiry is within this fraction of the
#: bucket's and its tenor within TENOR_TOLERANCE years.
EXPIRY_TOLERANCE = 0.2
TENOR_TOLERANCE = 0.1
#: Payer and receiver readings of the same premium must agree this closely.
READING_TOLERANCE = 0.05
#: Fewer trades than this is not a quote.
MIN_TRADES = 3
#: Outside this range an implied normal vol is a reporting error (wrong
#: notional, premium in another unit), not a market level.
VOL_BOUNDS = (0.0010, 0.0400)
#: Platforms where a trade is bilateral: a leg's premium is its own, or both
#: legs'.
BILATERAL = frozenset({"BILT", "XXXX", None, ""})
#: A point further than this from the median point, either way, was read off
#: premiums of the other convention (a factor of two), not off the market.
LEVEL_FACTOR = 1.5
#: Why a trade is left out (shown on the Market page).
UNKNOWN_PREMIUM = "the premium may be one leg's or a whole straddle's"
OFF_LEVEL = "the point is at half or twice the level of the others"

_DAYS_PER_YEAR = 365.25


@dataclass(frozen=True)
class VolPoint:
    expiry: float
    tenor: int
    normal_vol: float  # median
    low: float  # lower quartile
    high: float  # upper quartile
    trades: int


@dataclass(frozen=True)
class VolGrid:
    points: List[VolPoint]
    #: Why trades were left out: reason -> count.
    rejected: Dict[str, int]
    trades_used: int


def _bucket(
    value: float, buckets: Sequence[float], tolerance: float, relative: bool
) -> Optional[float]:
    nearest = min(buckets, key=lambda b: abs(b - value))
    gap = abs(nearest - value) / nearest if relative else abs(nearest - value)
    return nearest if gap <= tolerance else None


def _straddle_legs(trades: Iterable[SwaptionTrade]) -> set:
    """Indices of the trades that are one leg of a platform straddle."""
    groups: Dict[tuple, List[int]] = defaultdict(list)
    listed = list(trades)
    for i, t in enumerate(listed):
        if t.platform in BILATERAL:
            continue
        groups[
            (
                t.report_date,
                t.expiry,
                t.underlier_maturity,
                t.strike,
                t.notional,
                t.premium,
            )
        ].append(i)
    legs = set()
    for members in groups.values():
        if {listed[i].option_type for i in members} >= {"call", "put"}:
            legs.update(members)
    return legs


def projection_curve(
    times: Sequence[float],
    dfs: Sequence[float],
    quotes: Sequence[Tuple[float, float]],
) -> Tuple[List[float], List[float]]:
    """The curve the floating leg of the swaps `quotes` (tenor, par rate) is read
    on, when `times` and `dfs` discount them. Annual on both legs, like every swap
    of this module: a swap of the engine at the quoted rate is worth zero."""
    curve = qm.bootstrap_projection_curve(
        list(times), list(dfs), [], list(quotes), 1, 1
    )
    return list(curve["times"]), list(curve["discount_factors"])


class _Curve:
    """The swap curve of one day, bootstrapped from its par rates: it discounts
    and projects. With `discounting`, the par rates of overnight swaps, those
    discount and `rates` only project."""

    def __init__(
        self,
        rates: Sequence[SwapRate],
        discounting: Optional[Sequence[SwapRate]] = None,
    ):
        quotes = [(float(r.tenor_years), r.rate) for r in rates]
        self.last = float(rates[-1].tenor_years)
        if discounting is None:
            curve = qm.bootstrap_ois_curve([], quotes)
            self.times, self.dfs = curve["times"], curve["discount_factors"]
            self.projection = self.times, self.dfs
            return
        curve = qm.bootstrap_ois_curve(
            [], [(float(r.tenor_years), r.rate) for r in discounting]
        )
        self.times, self.dfs = curve["times"], curve["discount_factors"]
        self.projection = projection_curve(self.times, self.dfs, quotes)
        self.last = min(self.last, float(discounting[-1].tenor_years))

    def discount(self, t: float) -> float:
        """P(0, t), log-linear between the curve's dates and from P(0, 0) = 1."""
        times, dfs = [0.0, *self.times], [1.0, *self.dfs]
        i = min(bisect.bisect_left(times, t), len(times) - 1)
        if i == 0:
            return 1.0
        w = (t - times[i - 1]) / (times[i] - times[i - 1])
        return math.exp((1.0 - w) * math.log(dfs[i - 1]) + w * math.log(dfs[i]))

    def forward_swap(self, start: float, tenor: int) -> Tuple[float, float]:
        """(forward par rate, annuity) of the annual swap starting at `start`."""
        swap = qm.price_swap(
            self.times,
            self.dfs,
            *self.projection,
            start,
            float(tenor),
            0.0,
            1,
            1,
            1.0,
            True,
            0.0,
        )
        return swap["par_rate"], swap["annuity"]


def atm_normal_vols(
    trades: Sequence[SwaptionTrade],
    curves: Mapping[date, Sequence[SwapRate]],
    discounting: Optional[Mapping[date, Sequence[SwapRate]]] = None,
) -> VolGrid:
    """The grid of ATM normal vols implied by `trades`, each priced on the
    swap curve of its report date (`curves`), and discounted on the overnight
    swaps of that date with `discounting`: a date without them has no curve."""
    rejected: Dict[str, int] = defaultdict(int)
    straddle = _straddle_legs(trades)
    built: Dict[date, Optional[_Curve]] = {}
    vols: Dict[Tuple[float, int], List[float]] = defaultdict(list)

    for i, trade in enumerate(trades):
        expiry = (trade.expiry - trade.trade_date).days / _DAYS_PER_YEAR
        tenor_years = (trade.underlier_maturity - trade.expiry).days / _DAYS_PER_YEAR
        expiry_bucket = (
            _bucket(expiry, EXPIRIES, EXPIRY_TOLERANCE, relative=True)
            if expiry > 0
            else None
        )
        tenor_bucket = _bucket(tenor_years, TENORS, TENOR_TOLERANCE, relative=False)
        if expiry_bucket is None or tenor_bucket is None:
            rejected["off the grid (expiry beyond ten years, odd tenor)"] += 1
            continue

        if trade.report_date not in built:
            rates = curves.get(trade.report_date)
            overnight = discounting.get(trade.report_date) if discounting else None
            complete = (
                rates is not None
                and len(rates) >= 5
                and (
                    discounting is None
                    or (overnight is not None and len(overnight) >= 5)
                )
            )
            built[trade.report_date] = _Curve(rates, overnight) if complete else None
        curve = built[trade.report_date]
        if curve is None or expiry + tenor_bucket > curve.last + 1.0:
            rejected["no swap curve that day"] += 1
            continue

        # A few rows publish the strike as a percentage (4.9 for 0.049).
        strike = trade.strike / 100.0 if trade.strike > 0.3 else trade.strike
        forward, annuity = curve.forward_swap(expiry, int(tenor_bucket))
        one_product = trade.option_type == "other"
        both_legs = i in straddle or one_product
        # Paid at expiry: its value today is the premium discounted.
        price = (
            trade.premium
            / trade.notional
            * (0.5 if both_legs else 1.0)
            * curve.discount(expiry)
        )
        payer = qm.bachelier_implied_vol(True, price, forward, strike, expiry, annuity)
        receiver = qm.bachelier_implied_vol(
            False, price, forward, strike, expiry, annuity
        )
        if not (payer == payer and receiver == receiver):  # NaN: below intrinsic
            rejected["away from the money"] += 1
            continue
        vol = 0.5 * (payer + receiver)
        if abs(payer - receiver) > READING_TOLERANCE * vol:
            rejected["away from the money"] += 1
            continue
        if not VOL_BOUNDS[0] <= vol <= VOL_BOUNDS[1]:
            rejected["implausible premium"] += 1
            continue
        if i not in straddle and not (one_product and trade.platform in BILATERAL):
            rejected[UNKNOWN_PREMIUM] += 1
            continue
        vols[(expiry_bucket, int(tenor_bucket))].append(vol)

    points: List[VolPoint] = []
    for (expiry_bucket, tenor_bucket), values in sorted(vols.items()):
        if len(values) < MIN_TRADES:
            rejected["bucket with too few trades"] += len(values)
            continue
        median = statistics.median(values)
        low, _, high = statistics.quantiles(values, n=4, method="inclusive")
        points.append(
            VolPoint(
                expiry_bucket,
                tenor_bucket,
                median,
                low,
                high,
                len(values),
            )
        )
    if len(points) >= 3:  # two points do not say which one is off
        level = statistics.median(p.normal_vol for p in points)
        kept = [
            p
            for p in points
            if level / LEVEL_FACTOR < p.normal_vol < level * LEVEL_FACTOR
        ]
        if len(kept) < len(points):
            rejected[OFF_LEVEL] = sum(p.trades for p in points) - sum(
                p.trades for p in kept
            )
        points = kept
    used = sum(p.trades for p in points)
    return VolGrid(points=points, rejected=dict(rejected), trades_used=used)
