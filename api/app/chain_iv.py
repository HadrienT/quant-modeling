"""
The quotes data-ingest cleaned at ingestion (options.chain_iv, WP 31), made
ready for the vol surface.

data-ingest computes, per quote, our own Black-76 implied vol on the quote's
European price against its expiry's forward F and discount DF (parity on a
European chain, carry on an American one, whose mids it de-Americanizes), and
flags what fails a data-quality check instead of dropping it. This module is
the consumer's half of that contract: which flags exclude a quote (WP 31
§6.1, decision D4), the two-zero-bid stop of the Cboe VIX strip, and decision
D2: S&P 500 products are priced on the European SPX surface, carried onto
the product's own forwards.

Why the SPX surface transfers: a surface in k = ln(K / F) and T describes the
index's distribution relative to its forward. SPY is the index less its
dividends and fees, which sit in SPY's forward, not in the smile. Black's
price is homogeneous of degree one in (F, K, price), so scaling an SPX
quote's strike, bid and ask by F_SPY(T) / F_SPX(T) leaves its implied vol and
its k unchanged and puts it on SPY's forward: the same surface, at SPY's
scale.
"""

from __future__ import annotations

import bisect
import enum
import math
from dataclasses import dataclass, replace
from typing import Dict, List, Optional, Sequence, Tuple

import quantmodeling as qm

from . import db


class Flag(enum.IntFlag):
    """Bits of options.chain_iv.flags, as data-ingest's docs/sources.md
    defines them (a bit's meaning never changes there)."""

    NO_BID = 1
    WIDE_SPREAD = 2
    BELOW_TWO_TICKS = 4
    STALE = 8
    PARITY_OUTLIER = 16
    EXPIRY_REJECTED = 32
    IV_FAILED = 64
    NOT_OTM = 128
    SHORT_MATURITY = 256
    RATE_FALLBACK = 512


#: What excludes a quote from the surface (WP 31 §6.1). Not in the set:
#: STALE, wrong on a holiday's snapshot (data-ingest#34), and RATE_FALLBACK,
#: reported as a warning instead.
EXCLUDED = (
    Flag.NO_BID
    | Flag.WIDE_SPREAD
    | Flag.BELOW_TWO_TICKS
    | Flag.PARITY_OUTLIER
    | Flag.EXPIRY_REJECTED
    | Flag.IV_FAILED
    | Flag.NOT_OTM
    | Flag.SHORT_MATURITY
)

#: After this many consecutive zero bids walking away from the forward, no
#: further strike of that side is used (the Cboe VIX strip's rule).
ZERO_BID_STOP = 2

#: The tickers priced on a European index chain's surface (decision D2), and
#: that chain's ticker in options.chain_iv.
EUROPEAN_PROXY: Dict[str, str] = {"SPY": "^SPX"}

#: The fund's annual fee, the drift of its forward against its index's past
#: its own last listed expiry (extended_by_proxy, #684). SPY: the SPDR S&P
#: 500 ETF Trust's expense ratio, 0.0945 % a year (its prospectus), which
#: the trust deducts from the dividends it collects.
EXPENSE_RATIO: Dict[str, float] = {"SPY": 0.000945}

#: An index expiry extends the fund's curve when it lies at least this far
#: past the fund's last expiry (one day, in years): the index's AM-settled
#: expiry of the fund's last date is not a new pillar.
EXTENSION_GAP = 1.0 / 365.0


def usable(rows: Sequence["db.ChainIvRow"]) -> List["db.ChainIvRow"]:
    """The rows the surface may read: OTM, unflagged by EXCLUDED, and short
    of the two-zero-bid stop on their side of their expiry."""
    cut = set()
    sides: Dict[Tuple, List["db.ChainIvRow"]] = {}
    for r in rows:
        if not r.flags & Flag.NOT_OTM:
            sides.setdefault((r.expiry, r.root, r.option_type), []).append(r)
    for (_, _, option_type), side in sides.items():
        # Away from the forward: puts downwards in strike, calls upwards.
        side.sort(key=lambda r: r.strike, reverse=option_type == "put")
        zeros = 0
        for i, r in enumerate(side):
            zeros = zeros + 1 if r.flags & Flag.NO_BID else 0
            if zeros >= ZERO_BID_STOP:
                cut.update(id(x) for x in side[i + 1 :])
                break
    return [
        r for r in rows if not r.flags & EXCLUDED and id(r) not in cut and r.ttm > 0
    ]


def quote(
    r: "db.ChainIvRow", scale: float = 1.0, forward: Optional[float] = None
) -> "qm.RawOptionQuote":
    """The native quote of a row, its strike and prices scaled by `scale`
    onto `forward` (D2); scale 1 keeps the row's own."""
    q = qm.RawOptionQuote()
    q.strike = r.strike * scale
    q.ttm = r.ttm
    q.is_call = r.option_type == "call"
    q.bid = (r.bid or 0.0) * scale
    q.ask = (r.ask or 0.0) * scale
    q.last = (r.mid or 0.0) * scale
    iv = r.implied_vol
    q.has_iv = iv is not None and iv == iv and iv > 0.0
    q.implied_vol = float(iv) if q.has_iv else 0.0
    q.forward = forward if forward is not None else r.forward
    q.discount = r.discount
    return q


def row_key(r: "db.ChainIvRow") -> tuple:
    """What a row contributes to the surface: what a digest of the rows
    hashes when the registry has no checksum."""
    return (
        r.expiry.isoformat(),
        r.root,
        r.option_type,
        r.strike,
        r.ttm,
        r.bid,
        r.ask,
        r.forward,
        r.discount,
        r.implied_vol,
        r.flags,
    )


@dataclass(frozen=True)
class CarryCurve:
    """A ticker's market forwards as a carry rate c(T) = ln(F(T) / S) / T,
    linear in T between its expiries and flat beyond them, from its accepted
    options.chain_iv_expiries."""

    spot: float
    ttms: Tuple[float, ...]
    carries: Tuple[float, ...]

    @staticmethod
    def of(expiries: Sequence["db.ChainIvExpiry"], spot: float) -> "CarryCurve":
        points: Dict[float, float] = {}
        for e in expiries:
            s = e.spot if e.spot else spot
            points.setdefault(e.ttm, math.log(e.forward / s) / e.ttm)
        ttms = tuple(sorted(points))
        if not ttms:
            raise ValueError("no accepted expiry to read the forwards from")
        return CarryCurve(spot, ttms, tuple(points[t] for t in ttms))

    def carry(self, ttm: float) -> float:
        i = bisect.bisect_left(self.ttms, ttm)
        if i == 0:
            return self.carries[0]
        if i == len(self.ttms):
            return self.carries[-1]
        t0, t1 = self.ttms[i - 1], self.ttms[i]
        c0, c1 = self.carries[i - 1], self.carries[i]
        return c0 + (c1 - c0) * (ttm - t0) / (t1 - t0)

    def forward(self, ttm: float) -> float:
        return self.spot * math.exp(self.carry(ttm) * ttm)


def carried_onto(
    proxy_rows: Sequence["db.ChainIvRow"], target: CarryCurve
) -> List["qm.RawOptionQuote"]:
    """The proxy's usable quotes carried onto the target's forwards (D2):
    each scaled by F_target(T) / F_proxy(T), its implied vol, k and discount
    unchanged."""
    out = []
    for r in usable(proxy_rows):
        f = target.forward(r.ttm)
        out.append(quote(r, f / r.forward, f))
    return out


@dataclass(frozen=True)
class ProxyExtension:
    """How a fund's forward curve was continued past its last listed expiry
    on its index's (extended_by_proxy)."""

    proxy: str
    #: The fund's last accepted expiry, in years: where the extension starts.
    anchor: float
    #: The pillars added past it, in years.
    ttms: Tuple[float, ...]
    #: ln(F/S) of the fund minus ln(F/S) of the index at the anchor: the
    #: basis the extension carries on unchanged, plus the fee's drift.
    basis: float
    expense_ratio: float


def extended_by_proxy(
    expiries: Sequence["db.ChainIvExpiry"],
    proxy_expiries: Sequence["db.ChainIvExpiry"],
    proxy: str,
    expense_ratio: float,
) -> Tuple[List["db.ChainIvExpiry"], Optional[ProxyExtension]]:
    """A fund's accepted expiries continued past its last one on its
    index's (#684): for each index expiry T past the fund's last T_L,

        F_fund(T) = F_fund(T_L) * F_index(T) / F_index(T_L) * exp(-fee (T - T_L)),

    F_index(T_L) read on the index's curve (ln F linear in T, as MarketCurve
    reads it), and the index's own discount DF(T), the day's curve both
    share. Past its last listed expiry the fund's forward carry is the
    index's less the fee: SPY holds the index and pays its dividends out,
    less the fee, a quarter late.

    Anchored on the fund's last forward, not on a carry basis measured over
    the overlap: the basis there moves with each day's quote asynchrony and
    the fund's dividend projection, and every term of it but the fee is
    level, so it is held as of T_L (the measurements are in #684). What
    remains is the fund's dividend phase: its accrued dividends at T_L,
    up to a quarter's, which it pays at the next ex-date; at most one
    month's (about 9 bp of the forward) from SPY's January LEAPS.

    The list is returned unchanged, with no extension, when the index lists
    no expiry past the fund's or does not bracket its last."""
    own = sorted(expiries, key=lambda e: e.ttm)
    index = sorted(proxy_expiries, key=lambda e: e.ttm)
    if not own or len(index) < 2:
        return list(own), None
    last = own[-1]
    t_l = last.ttm
    beyond = [e for e in index if e.ttm > t_l + EXTENSION_GAP]
    before = [e for e in index if e.ttm <= t_l]
    if not beyond or not before:
        return list(own), None
    p0, p1 = before[-1], beyond[0]
    # ln F of the index at T_L, on its own curve's interpolation (MarketCurve
    # carries every forward onto one close; the index's share it already).
    w = (t_l - p0.ttm) / (p1.ttm - p0.ttm)
    ln_index_l = (1.0 - w) * math.log(p0.forward) + w * math.log(p1.forward)
    ln_fund_l = math.log(last.forward)
    added = [
        db.ChainIvExpiry(
            expiry=e.expiry,
            root=e.root,
            ttm=e.ttm,
            forward=math.exp(
                ln_fund_l
                + math.log(e.forward)
                - ln_index_l
                - expense_ratio * (e.ttm - t_l)
            ),
            discount=e.discount,
            # The fund's own spot: CarryCurve and MarketCurve read ln(F / S)
            # against it.
            spot=last.spot,
            discount_source=e.discount_source,
            discount_ttm=e.discount_ttm,
        )
        for e in beyond
    ]
    index_spot = p0.spot or p1.spot
    fund_spot = last.spot
    basis = (
        (ln_fund_l - math.log(fund_spot)) - (ln_index_l - math.log(index_spot))
        if index_spot and fund_spot
        else float("nan")
    )
    return own + added, ProxyExtension(
        proxy, t_l, tuple(e.ttm for e in added), basis, expense_ratio
    )


#: The least time a rate is read over, in years: one second. Under it a
#: discount factor counts no interest, and -ln DF / time is rounding.
MIN_INTEREST_YEARS = 1.0 / (365.0 * 86400.0)


def interest_years(expiries: Sequence["db.ChainIvExpiry"], t: float) -> float:
    """The years of interest the curve's DF(t) counts, not always t: an index
    option's premium and exercise are each paid a business day later, so its
    DF runs from payment to payment (data-ingest#111, docs/short-end-curve.md
    there): 3 days from a Thursday to its Friday, 0 from the Friday before
    Columbus Day to that Monday.

    Each expiry counts its `discount_ttm`, or its `ttm` on a row without one:
    the count its own DF was computed with, so a curve may mix the two.
    Between and past the pillars the count follows ln DF: it is read as
    MarketCurve.discount reads the DF of a 100 % rate over those years. The
    rate -ln DF(t) / interest_years(t) between two pillars is then the mean of
    theirs, weighted by the interest each counts."""
    unit = [
        replace(
            e, discount=math.exp(-(e.ttm if e.discount_ttm is None else e.discount_ttm))
        )
        for e in expiries
    ]
    return -math.log(MarketCurve.of(unit, 1.0, None).discount(t))


@dataclass(frozen=True)
class MarketCarry:
    """The flat (rate, dividend yield) a product is priced at (WP 31 L6, D1):
    fitted to the market's discount and forward at its horizon T, so that a
    vanilla expiring at T reprices on the surface's forward under every
    model. A typed rate replaces the discount only: the forward stays the
    market's, so the yield becomes rate - carry.

    The carry is read on the MarketCurve every model on one underlying steps
    on (#709): ln F / S linear in T between the pillars, the discrete
    dividends as drops at their ex-dates, the last segment's carry past the
    last pillar. A flat (r, q) product then sees the curve's forward at its
    horizon exactly, where a carry interpolated between expiries missed a
    dividend going ex between the horizon and the next expiry (SPY, 26 bp
    at one year on 2026-12-16).

    The market rate is -ln DF(T) / T on the same curve, DF read as the C++
    ForwardCurve reads it (MarketCurve.discount: ln DF linear in T between
    the pillars, the last segment's forward rate past the last, #719): the
    flat discount is then the curve's to rounding. A zero rate linear in T,
    flat past the last expiry, missed it by up to 3.5e-3 of the discount
    past AAPL's last expiry at three years.

    `market_rate`, `rate` and `dividend` are what the pricers take: spread
    over T, they give back DF(T) and F(T) whatever days the DF counts. The
    rate to show is `zero_rate`, over the years of interest the DF counts
    (#853). `dividend` needs no such correction: ln(F DF / S) = -q T, F
    earning the interest DF takes off."""

    horizon: float
    market_rate: float  # -ln DF(T) / T, DF the curve's: the pricers', not shown
    carry: float  # ln(F(T) / S) / T
    rate: float
    dividend: float
    typed: bool
    interest: float  # the years of interest DF(T) counts (interest_years)

    @property
    def counts_calendar_time(self) -> bool:
        """DF(T) counts T itself, to a second: every rate below is the same."""
        return abs(self.interest - self.horizon) <= MIN_INTEREST_YEARS

    @property
    def zero_rate(self) -> Optional[float]:
        """The market's zero rate at T, -ln DF(T) / interest: the one to show.
        None when DF(T) counts no interest: there is no rate to read."""
        if self.counts_calendar_time:
            return self.market_rate
        if not self.interest > MIN_INTEREST_YEARS:
            return None
        return self.market_rate * self.horizon / self.interest

    @staticmethod
    def at(
        expiries: Sequence["db.ChainIvExpiry"],
        spot: float,
        horizon: float,
        typed_rate: Optional[float],
        curve: Optional["MarketCurve"] = None,
    ) -> "MarketCarry":
        """`curve`: the market's forward curve on these expiries, with the
        dividends placed (MarketCurve.of); built without dividends when
        omitted."""
        if curve is None:
            curve = MarketCurve.of(expiries, spot, typed_rate)
        c = math.log(curve.forward(spot, horizon) / spot) / horizon
        # The market's discount: a typed rate's curve holds none, so it is
        # read on the expiries' own (their discounts log-linear, as the
        # dividends' pillars are placed, so the same DF to rounding).
        on = curve if curve.discounts else MarketCurve.of(expiries, spot, None)
        z = -math.log(on.discount(horizon)) / horizon
        r = z if typed_rate is None else float(typed_rate)
        return MarketCarry(
            horizon,
            z,
            c,
            r,
            r - c,
            typed_rate is not None,
            interest_years(expiries, horizon),
        )


#: The two pillars of a dividend, in years: one second, as WP 32 F1 tested
#: the pattern (the PDE treats a segment under 1e-5 years as a jump).
DIVIDEND_GAP = 1.0 / (365.0 * 86400.0)


@dataclass(frozen=True)
class MarketCurve:
    """The market's forwards and discounts on a ticker's accepted expiries,
    as the C++ ForwardCurve takes them (WP 32 F5): every model on one
    underlying steps on its carry and discounts on its DF(T), ln F and ln DF
    linear in T between the expiries. Each forward is the expiry's own,
    carried onto the close the product is priced from (F S / S_expiry, as
    CarryCurve reads it). A typed rate replaces the discount, flat, and keeps
    the forwards: `discounts` is then empty and the pricers discount at the
    rate they are given."""

    times: Tuple[float, ...]
    forwards: Tuple[float, ...]
    discounts: Tuple[float, ...]
    #: The discrete dividends placed on the curve (WP 33 §4.6): (ttm, cash
    #: amount, proportional drop D / F(t-)), each two pillars DIVIDEND_GAP
    #: apart. Empty when the ticker has no stored schedule.
    dividends: Tuple[Tuple[float, float, float], ...] = ()

    @staticmethod
    def of(
        expiries: Sequence["db.ChainIvExpiry"],
        spot: float,
        typed_rate: Optional[float],
        dividends: Sequence[Tuple[float, float]] = (),
    ) -> "MarketCurve":
        """`dividends`: the (ttm, cash amount) schedule the forwards were
        computed with (options.chain_iv_dividends): see with_dividends."""
        points: Dict[float, Tuple[float, float]] = {}
        for e in expiries:
            s = e.spot if e.spot else spot
            points.setdefault(e.ttm, (spot * e.forward / s, e.discount))
        times = tuple(sorted(points))
        if not times:
            raise ValueError("no accepted expiry to read the forwards from")
        curve = MarketCurve(
            times,
            tuple(points[t][0] for t in times),
            tuple(points[t][1] for t in times),
        )
        if dividends:
            curve = curve.with_dividends(spot, dividends)
        if typed_rate is not None:
            curve = MarketCurve(curve.times, curve.forwards, (), curve.dividends)
        return curve

    def with_dividends(
        self, spot: float, dividends: Sequence[Tuple[float, float]]
    ) -> "MarketCurve":
        """The curve with each dividend as a proportional jump of the
        forward at its ex-date (blueprint/wp/33-pde.md §4.6, decision D2).

        Between two expiries (the first from the spot at 0), ln F is a line
        of slope c plus a drop ln(1 - delta_i) at each dividend inside, and
        it still passes through both expiries' forwards: c is solved with
        delta_i = D_i / F(t_i-), a fixed point that converges in a few
        iterations (delta moves c by D/F times itself). Each dividend
        becomes two pillars DIVIDEND_GAP apart, F(t-) then F(t+) =
        F(t-)(1 - delta); their discounts are the curve's, log-linear. The
        expiries' forwards and discounts are untouched, so every vanilla
        reprices as before; the PDE and the Monte Carlo then see the drop
        on the ex-date instead of a carry spread between the expiries.
        Dividends after the last expiry are left out (the stored schedule
        stops there)."""
        divs = sorted((float(t), float(d)) for t, d in dividends if t > 0 and d > 0)
        times = [0.0, *self.times]
        fwds = [spot, *self.forwards]
        dfs = [1.0, *self.discounts] if self.discounts else []
        out_t, out_f, out_d, placed = [], [], [], []
        for k in range(1, len(times)):
            ta, tb = times[k - 1], times[k]
            fa, fb = fwds[k - 1], fwds[k]
            inside = [(t, d) for t, d in divs if ta < t < tb]
            jumps: List[float] = [0.0] * len(inside)
            c = math.log(fb / fa) / (tb - ta)

            def before(c: float, jumps: List[float]) -> List[float]:
                # F(t-) at each dividend, walking the pillars as placed below
                out, log_f, last = [], math.log(fa), ta
                for (t, _d), j in zip(inside, jumps):
                    log_f += c * (t - last)
                    out.append(math.exp(log_f))
                    t_after = min(t + DIVIDEND_GAP, 0.5 * (t + tb))
                    log_f += j + c * (t_after - t)
                    last = t_after
                return out

            for _ in range(20):
                f_before = before(c, jumps)
                new = [
                    math.log(max(1.0 - d / fm, 1e-6))
                    for (_t, d), fm in zip(inside, f_before)
                ]
                c_new = (math.log(fb / fa) - sum(new)) / (tb - ta)
                done = abs(c_new - c) <= 1e-16 * (1 + abs(c)) and new == jumps
                jumps, c = new, c_new
                if done:
                    break
            # the last c's F(t-): its jumps, D / F(t-), to rounding
            jumps = [
                math.log(max(1.0 - d / fm, 1e-6))
                for (_t, d), fm in zip(inside, before(c, jumps))
            ]
            c = (math.log(fb / fa) - sum(jumps)) / (tb - ta)
            log_f, last = math.log(fa), ta
            for (t, d), j in zip(inside, jumps):
                log_f += c * (t - last)
                last = t
                t_after = min(t + DIVIDEND_GAP, 0.5 * (t + tb))
                for tt, lf in ((t, log_f), (t_after, log_f + j + c * (t_after - t))):
                    out_t.append(tt)
                    out_f.append(math.exp(lf))
                    if dfs:
                        w = (tt - ta) / (tb - ta)
                        out_d.append(
                            math.exp(
                                (1 - w) * math.log(dfs[k - 1]) + w * math.log(dfs[k])
                            )
                        )
                log_f += j + c * (t_after - t)
                last = t_after
                placed.append((t, d, 1.0 - math.exp(j)))
            out_t.append(tb)
            out_f.append(fb)
            if dfs:
                out_d.append(dfs[k])
        return MarketCurve(tuple(out_t), tuple(out_f), tuple(out_d), tuple(placed))

    def kwargs(self) -> Dict[str, List[float]]:
        """The forward_times / forwards / forward_dfs arguments of the
        module's price_script, calibrate_vol_surface, dupire_superbucket and
        calibrate_slv_leverage."""
        return {
            "forward_times": list(self.times),
            "forwards": list(self.forwards),
            "forward_dfs": list(self.discounts),
        }

    def forward(self, spot: float, t: float) -> float:
        """F(t) from `spot` (the close the forwards were carried onto), as
        the C++ ForwardCurve::forward reads it (src/market/forward_curve.cpp):
        ln F / S linear in t between the pillars, from 0 at t = 0 to the
        first, and the last segment's carry rate past the last pillar."""
        if t <= 0.0:
            return spot
        ts = self.times
        y = [math.log(f / spot) for f in self.forwards]
        n = len(ts)
        if t <= ts[0]:
            return spot * math.exp(y[0] * t / ts[0])
        if t >= ts[-1]:
            slope = y[0] / ts[0] if n == 1 else (y[-1] - y[-2]) / (ts[-1] - ts[-2])
            return spot * math.exp(y[-1] + slope * (t - ts[-1]))
        i = bisect.bisect_right(ts, t)
        w = (t - ts[i - 1]) / (ts[i] - ts[i - 1])
        return spot * math.exp((1.0 - w) * y[i - 1] + w * y[i])

    def discount(self, t: float) -> float:
        """DF(t), as the C++ ForwardCurve::discount reads it on these
        pillars (DiscountCurve with CurveExtrapolation::FlatForward,
        src/market/discount_curve.cpp): ln DF linear in t between the
        pillars, from 0 at t = 0 to the first, and the last segment's
        forward rate past the last pillar. Needs the market's discounts (a
        typed rate's curve holds none)."""
        if not self.discounts:
            raise ValueError("a typed rate's curve holds no market discount")
        if t <= 0.0:
            return 1.0
        ts = self.times
        ln = [math.log(d) for d in self.discounts]
        n = len(ts)
        if t <= ts[0]:
            return math.exp(ln[0] * t / ts[0])
        if t >= ts[-1]:
            f = -ln[0] / ts[0] if n == 1 else -(ln[-1] - ln[-2]) / (ts[-1] - ts[-2])
            return self.discounts[-1] * math.exp(-f * (t - ts[-1]))
        i = bisect.bisect_right(ts, t)
        w = (t - ts[i - 1]) / (ts[i] - ts[i - 1])
        return math.exp((1.0 - w) * ln[i - 1] + w * ln[i])

    def expiry_times(self) -> Tuple[float, ...]:
        """The pillars that are market expiries: every pillar but the two
        each placed dividend adds (with_dividends)."""
        placed = set()
        for t, _d, _delta in self.dividends:
            i = self.times.index(t)
            placed.update((i, i + 1))
        return tuple(t for i, t in enumerate(self.times) if i not in placed)

    def risks_on_expiries(self, risks: Optional[List]) -> Optional[List]:
        """`risks` ([{label, value, std_error}], the tape's or a closed
        form's) with the per-pillar rho and dividend risk of the dividends'
        pillars moved onto the market expiries that bracket them (#719).

        A dividend's two pillars are not market data: with_dividends places
        their discounts on ln DF linear in T between the expiries t_a and
        t_b around them, and their forwards on ln F linear in T plus the
        drops, so a move of an expiry moves them by the interpolation's
        weight, w = (t - t_a) / (t_b - t_a). The pillar shifts are zero rates
        and dividend yields (CurveCarry, models/equity/curve_carry.hpp:
        d ln DF(t_j) = -t_j delta_j), so an expiry's shift moves the
        dividend pillar's by (1 - w) t_a / t from t_a and w t_b / t from
        t_b, and the chain rule books its risk there: the Jacobian from the
        model's sensitivities to the market instruments' (Crepey, Li, Nguyen
        and Saadeddine 2024, arxiv-2407.18583, §2.3). The two weights sum to
        one, so every total (rate, div, the sum of the pillars) is
        unchanged; before the first expiry (t_a = 0, DF = F / S = 1 there)
        all of it goes to the first.

        A Monte-Carlo std_error of a moved entry is the sum of its parts'
        (sigma_a + alpha sigma_d): the tape's pillar estimates come from the
        same paths and the result carries no covariance, so the triangle
        inequality's bound is the honest one, an upper bound whatever their
        correlation. Labels as CurveCarry::years writes them (%.10g)."""
        if not risks or not self.dividends:
            return risks
        expiries = self.expiry_times()
        onto: Dict[str, List[Tuple[str, float]]] = {}
        for i, t in enumerate(self.times):
            if t in expiries:
                continue
            j = bisect.bisect_right(expiries, t)
            ta = expiries[j - 1] if j > 0 else 0.0
            tb = expiries[j]  # dividends past the last expiry are not placed
            w = (t - ta) / (tb - ta)
            parts = [(tb, w * tb / t)]
            if ta > 0.0:
                parts.insert(0, (ta, (1.0 - w) * ta / t))
            for kind in ("zero", "div_yield"):
                onto[f"{kind}[{t:.10g}]"] = [(f"{kind}[{x:.10g}]", a) for x, a in parts]
        if not any(r["label"] in onto for r in risks):
            return risks
        out = [dict(r) for r in risks if r["label"] not in onto]
        by_label = {r["label"]: r for r in out}
        for r in risks:
            for label, a in onto.get(r["label"], ()):
                target = by_label.get(label)
                if target is None:
                    raise ValueError(
                        f"the risk {r['label']} maps onto {label}, which the "
                        "result does not list"
                    )
                target["value"] += a * r["value"]
                if "std_error" in target:
                    target["std_error"] += a * float(r.get("std_error") or 0.0)
        return out

    def key(self) -> List[List[float]]:
        """What a cache key or an audit record keeps of it."""
        return [list(self.times), list(self.forwards), list(self.discounts)]

    @property
    def n_expiries(self) -> int:
        return len(self.times) - 2 * len(self.dividends)
