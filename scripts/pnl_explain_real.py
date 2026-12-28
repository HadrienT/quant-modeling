#!/usr/bin/env python3
"""The daily P&L explain on the real closes of S&P 500 options (WP 40, #929).

The question of `pnl_explain_study.py`, put to stored quotes instead of a
simulated market: over a year, does the explained P&L of a vanilla book follow
its actual one closely enough for the attribution test of MAR32? The books, the
explain, the broken explains and the thresholds are those of that study, imported
from it. Only the market changes. It also measures the error of the marks, on
which the simulated answer rests.

What is read, for one source of `options.chain_history_iv` a year (OptionsDX to
2023, ThetaData after; the table or its Parquet files, as QM_OPTION_HISTORY says,
api/app/option_history.py): the monthly SPX options (AM settlement), their implied
vols at the mid, and the forward and discount data-ingest took from parity. A
quote is used when it passes data-ingest's recommended filter (flags & 247 = 0).

Choices, all made before the first run on the database:

- **Each expiry is an underlying of its own**, at the same spot, with its own
  zero rate and dividend yield, so that its forward and discount are the
  stored ones exactly. The yield's move is then a risk factor per listed
  expiry, and the noise of parity is explained, under `dividend`: the variant
  "no dividend moves" shows what that hides.
- **The spot is the chain's own**: the median of F x DF over the expiries within
  45 days (failing that, the nearest expiry). ThetaData's quotes are of 17:15
  New York, not of the index's 16:00 close.
- **A contract of the book without a usable quote** is marked on the line through
  the vols of its two neighbours in strike, or at the nearest one beyond the last
  quote. The share of such marks is printed.
- **A line whose expiry is not usable at either close** (rejected by data-ingest, or
  under five quotes) is left out of that day, on both sides of the test. The share
  is printed. The vol factors of a day are drawn from the expiries of both closes.
- **A day is a pair of consecutive sessions**, both stored; a pair belongs to the
  year of its second session. MAR32 reads the last 250 days, so the last 250 pairs
  of the year are kept; the number used, and the pairs missing, are printed.
- **Twenty books a year.** They share the market, so they say how much the choice
  of the book matters, not how sure the year's figure is. A year meets the
  criterion when the median of its delta-hedged books does.

It prints aggregates only: no quote, price or vol of a contract. Read only, one
connection a worker. From the repository root, with the API's environment and the
database's PG* variables:

    PGHOST=... nice -n 15 python scripts/pnl_explain_real.py
    PGHOST=... python scripts/pnl_explain_real.py --years 2020 --books 2   # a quick look
    PGHOST=... QM_OPTION_HISTORY=files QM_OPTION_FILES=~/data-ingest/data/parquet \\
        nice -n 15 python scripts/pnl_explain_real.py
"""

from __future__ import annotations

import argparse
import json
import math
import sys
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass
from datetime import date, datetime, timedelta, timezone
from decimal import Decimal
from pathlib import Path
from typing import Iterator

import numpy as np
import quantmodeling as qm

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))

from pnl_explain_study import (  # noqa: E402
    BOOKS,
    DAYS,
    HEAD,
    MAX_DISTANCE,
    MIN_CORRELATION,
    MULTIPLIER,
    PILLARS,
    TERMS,
    Line,
    Series,
    attribution,
    explained_without,
    row,
    variants,
)

TICKER, OPTION_ROOT = "^SPX", "SPX"
FIRST_THETADATA_YEAR = 2024  # its first whole year; OptionsDX ends with 2023
SPOT_DAYS = 45
MAX_TTM = 2.6  # years read: the book's two, and the pillar beyond them
LINES = 30
MIN_DAYS = 200  # a year with fewer is shown, not judged


# ── What a close holds ───────────────────────────────────────────────────────


@dataclass
class Expiry:
    """One listed expiry at one close: its usable quotes, by strike."""

    ttm: float
    forward: float
    discount: float
    strikes: np.ndarray
    vols: np.ndarray
    calls: np.ndarray  # which side the vol was read on
    mids: np.ndarray
    half_spreads: np.ndarray  # in price


@dataclass
class Day:
    date: date
    as_of: datetime
    expiries: dict[date, Expiry]
    method: int = 0  # data-ingest's method version
    spot: float = 0.0

    def __post_init__(self) -> None:
        near = [x for e, x in self.expiries.items() if days_to(self, e) <= SPOT_DAYS]
        if not near and self.expiries:
            near = [min(self.expiries.values(), key=lambda x: x.ttm)]
        if near:
            self.spot = float(np.median([x.forward * x.discount for x in near]))


def days_to(d: Day, e: date) -> int:
    return (e - d.date).days


#: The usable quotes of one close: for each expiry, a row a quote in the order of
#: the strikes, (strike, implied vol, 1 for a call, mid, half-spread).
Quotes = dict[date, np.ndarray]


def quotes_in_postgres(
    conn, source: str, days: list[date]
) -> Iterator[tuple[date, Quotes]]:
    """Each day and its quotes. A strike off the listed grid of 5 points is corrupt
    (data-ingest#124): sessions computed before data-ingest flagged them may still
    pass the filter."""
    for d in days:
        quotes: dict[date, list] = {}
        # One day a query: the table is led by (source, ticker, date).
        for e, *rest in conn.execute(
            "SELECT expiry, strike, implied_vol, option_type = 'call', mid, "
            "(ask - bid) / 2 FROM options.chain_history_iv WHERE source = %s "
            "AND ticker = %s AND date = %s AND root = %s AND flags & 247 = 0 "
            "AND mod(strike::numeric, 5) = 0 AND ttm <= %s ORDER BY expiry, strike",
            (source, TICKER, d, OPTION_ROOT, MAX_TTM),
        ):
            quotes.setdefault(e, []).append(rest)
        yield d, {e: np.array(q, dtype=float) for e, q in quotes.items()}


def quotes_in_files(
    conn, folder: Path, source: str, days: list[date]
) -> Iterator[tuple[date, Quotes]]:
    """The same quotes, from data-ingest's Parquet files, a month at a time. A day
    without a usable quote is left out."""
    import pyarrow.compute as pc
    from app import option_files, option_history

    def registry():
        query = option_files.REGISTRY_SQL.format(table="chain_history_iv")
        return conn.execute(query, (source, TICKER, days[0], days[-1])).fetchall()

    if not days:
        return
    for _, rows in option_history.file_months(
        folder,
        "chain_history_iv",
        source,
        TICKER,
        days[0],
        days[-1],
        registry,
        "date expiry option_type strike implied_vol mid bid ask".split(),
        (pc.field("root") == OPTION_ROOT)
        & (pc.bit_wise_and(pc.field("flags"), 247) == 0)
        & (pc.field("ttm") <= MAX_TTM),
    ):
        strike = rows["strike"].to_numpy()
        listed, at = np.unique(strike, return_inverse=True)
        # As Postgres turns a double into a numeric: 15 significant digits.
        on_grid = np.array([Decimal(f"{k:.15g}") % 5 == 0 for k in listed], dtype=bool)
        table = np.column_stack(
            [
                strike,
                rows["implied_vol"].to_numpy(),
                pc.equal(rows["option_type"], "call").to_numpy().astype(float),
                rows["mid"].to_numpy(),
                (rows["ask"].to_numpy() - rows["bid"].to_numpy()) / 2,
            ]
        )
        day, expiry = rows["date"].to_numpy(), rows["expiry"].to_numpy()
        # Stable: the file is in the order of the strikes for each side.
        order = np.lexsort((strike, expiry, day))
        order = order[on_grid[at[order]]]
        day, expiry, table = day[order], expiry[order], table[order]
        for d in sorted(set(day.tolist()).intersection(days)):
            a, b = np.searchsorted(day, [np.datetime64(d), np.datetime64(d) + 1])
            expiries, starts = np.unique(expiry[a:b], return_index=True)
            yield d, dict(zip(expiries.tolist(), np.split(table[a:b], starts[1:])))


def read_days(
    conn, source: str, start: date, end: date, files: Path | None = None
) -> tuple[list[date], dict]:
    """The sessions of [start, end], and the closes stored for them, their quotes
    read in the folder `files` or, without one, in the table."""
    sessions = [
        r[0]
        for r in conn.execute(
            "SELECT DISTINCT date FROM prices.sp500_daily WHERE ticker = '^GSPC' "
            "AND close IS NOT NULL AND date BETWEEN %s AND %s ORDER BY date",
            (start, end),
        )
    ]
    at = {
        d: (t, version)
        for d, t, version in conn.execute(
            "SELECT date, valuation_time, method_version "
            "FROM options.chain_history_iv_loads "
            "WHERE source = %s AND ticker = %s AND date BETWEEN %s AND %s",
            (source, TICKER, start, end),
        )
    }
    terms: dict[date, list] = {}
    for d, *rest in conn.execute(
        "SELECT date, expiry, ttm, forward, discount "
        "FROM options.chain_history_iv_expiries WHERE source = %s AND ticker = %s "
        "AND root = %s AND status = 'accepted' AND ttm > 0 AND ttm <= %s "
        "AND date BETWEEN %s AND %s ORDER BY date, expiry",
        (source, TICKER, OPTION_ROOT, MAX_TTM, start, end),
    ):
        terms.setdefault(d, []).append(rest)
    stored = [d for d in sessions if d in at and d in terms]
    days = {}
    for d, quotes in (
        quotes_in_postgres(conn, source, stored)
        if files is None
        else quotes_in_files(conn, files, source, stored)
    ):
        expiries = {}
        for e, ttm, forward, discount in terms[d]:
            q = quotes.get(e, ())
            if len(q) >= 5:
                expiries[e] = Expiry(
                    ttm,
                    forward,
                    discount,
                    q[:, 0],
                    q[:, 1],
                    q[:, 2] > 0.5,
                    q[:, 3],
                    q[:, 4],
                )
        if expiries:
            closed_at, version = at[d]
            days[d] = Day(d, closed_at.astimezone(timezone.utc), expiries, version)
    return sessions, days


# ── Marks and factors ────────────────────────────────────────────────────────


def mark(x: Expiry, strike: float) -> tuple[float, int | None]:
    """The vol a contract is marked at, and its quote's index (None: it has no
    usable quote, and the vol is its neighbours')."""
    i = int(np.searchsorted(x.strikes, strike))
    if i < len(x.strikes) and x.strikes[i] == strike:
        return float(x.vols[i]), i
    return float(np.interp(strike, x.strikes, x.vols)), None


def factors(d: Day, expiries: list[date]) -> dict | None:
    """The study's factors on these expiries: 17 strikes each, evenly spread over
    2.5 standard deviations at a vol of 20 %, here the nearest ones quoted. None
    when no expiry has five of them."""
    slices = []
    for e in expiries:
        x = d.expiries[e]
        if days_to(d, e) < 7:
            continue
        width = 2.5 * 0.2 * math.sqrt(x.ttm)
        step = 2.0 * width / 16
        logs = np.log(x.strikes / d.spot)
        nearest = {
            int(np.argmin(np.abs(logs - g))) for g in np.linspace(-width, width, 17)
        }
        keep = sorted(j for j in nearest if abs(logs[j]) <= width + 0.5 * step)
        if len(keep) >= 5:
            slices.append(
                {
                    "expiry": x.ttm,
                    "forward": x.forward,
                    "strikes": x.strikes[keep].tolist(),
                    "vols": x.vols[keep].tolist(),
                }
            )
    return qm.smile_factor_curve(slices, PILLARS) if slices else None


def both_factors(a: Day, b: Day) -> tuple[dict | None, dict | None]:
    """The factors of two closes on the expiries they share. An expiry rejected at
    one of them would otherwise move the pillars it feeds, with no move of the
    market."""
    shared = [e for e in sorted(a.expiries) if e in b.expiries and days_to(b, e) >= 7]
    return factors(a, shared), factors(b, shared)


# ── The book ─────────────────────────────────────────────────────────────────


def new_line(rng: np.random.Generator, k: int, d: Day) -> Line:
    """The study's line, on a strike that is quoted: mostly short, 80 % to 115 %
    of the spot, a month to two years."""
    expiries = [e for e in sorted(d.expiries) if 25 <= days_to(d, e) <= 730]
    e = expiries[rng.integers(len(expiries))]
    quoted = d.expiries[e].strikes
    strike = float(quoted[np.argmin(np.abs(quoted - d.spot * rng.uniform(0.80, 1.15)))])
    sign = -1.0 if rng.random() < 0.7 else 1.0
    return Line(f"L{k}", e, strike, strike >= d.spot, sign * float(rng.integers(5, 51)))


def hedge_expiries(a: Day, b: Day) -> tuple[date | None, date | None]:
    """Of the option, three months out or more, and of the forward, the first
    quarterly one a month away or more, among the expiries stored at both closes."""
    both = [e for e in sorted(a.expiries) if e in b.expiries]
    return (
        next((e for e in both if days_to(a, e) >= 85), None),
        next((e for e in both if days_to(a, e) >= 30 and e.month % 3 == 0), None),
    )


def hedges(a: Day, b: Day) -> tuple[Line, date]:
    """The option nearest the money on its expiry, and the forward's expiry."""
    option, future = hedge_expiries(a, b)
    x = a.expiries[option]
    strike = float(x.strikes[np.argmin(np.abs(x.strikes - a.spot))])
    return Line("H", option, strike, True, 1.0), future


def instant(t: datetime) -> str:
    return t.strftime("%Y-%m-%dT%H:%M:%SZ")


def side(d: Day, lines: list[Line], future: date) -> dict:
    """A value_book request: one underlying an expiry, its forward and discount
    those stored."""
    spots, market, positions = {}, {}, []

    def underlying(e: date) -> tuple[str, str]:
        x = d.expiries[e]
        key = e.isoformat()
        rate = -math.log(x.discount) / x.ttm
        spots[key] = d.spot
        market[key] = {
            "rate": rate,
            "dividend_yield": rate - math.log(x.forward / d.spot) / x.ttm,
        }
        settles = d.as_of + timedelta(seconds=round(x.ttm * 365 * 86400))
        return key, instant(settles)

    for line in lines:
        key, settles = underlying(line.expiry)
        positions.append(
            {
                "key": line.key,
                "underlying": key,
                "right": "C" if line.call else "P",
                "strike": line.strike,
                "expiry_time": settles,
                "multiplier": MULTIPLIER,
                "quantity": line.quantity,
                "vol": mark(d.expiries[line.expiry], line.strike)[0],
            }
        )
    key, settles = underlying(future)
    positions.append(
        {
            "key": "F",
            "underlying": key,
            "instrument": "future",
            "expiry_time": settles,
            "multiplier": MULTIPLIER,
            "quantity": 1.0,
        }
    )
    return {
        "as_of": instant(d.as_of),
        "underlyings": spots,
        "market": {"underlyings": market},
        "positions": positions,
        "grid": {"spot_shocks": [], "vol_shocks": []},
    }


def check_prices(d: Day, lines: list[Line], priced: dict) -> None:
    """The book's value of a contract at its stored vol is its stored mid: the
    times, forwards and discounts here are those the vol was computed with."""
    for line in lines:
        x = d.expiries[line.expiry]
        _, i = mark(x, line.strike)
        if i is None or bool(x.calls[i]) != line.call:
            continue
        price = priced[line.key]["price"]
        if abs(price - x.mids[i]) > 0.01 + 1e-4 * x.mids[i]:
            raise RuntimeError(
                f"{d.date}: a contract is worth {price:.4f} at its stored vol and "
                f"its stored mid is {x.mids[i]:.4f}"
            )


@dataclass
class Coverage:
    line_days: int = 0
    left_out: int = 0  # expiry not usable at one of the closes
    marks: int = 0
    filled: int = 0  # marked on the neighbours


@dataclass
class Pair:
    """A day of P&L: its two closes, and their factors. `late` is the factors of
    the evening before and of the open, for the explain that runs a day late."""

    opened: Day
    closed: Day
    curves: tuple[dict, dict]
    late: tuple[dict, dict]


def pairs_of(
    sessions: list[date], days: dict, first: date
) -> tuple[list[Pair], list[date]]:
    """The consecutive sessions stored, the close on `first` or after, and the
    closes of the pairs missing: a session not stored (the evening before
    counts), no expiry to hedge on at both closes, or no smile to draw factors
    from."""
    pairs, missing = [], [d for d in sessions[:2] if d >= first]
    for z, a, b in zip(sessions, sessions[1:], sessions[2:]):
        if b < first:
            continue
        if not all(d in days for d in (z, a, b)):
            missing.append(b)
            continue
        curves, late = both_factors(days[a], days[b]), both_factors(days[z], days[a])
        if None in (*hedge_expiries(days[a], days[b]), *curves, *late):
            missing.append(b)
            continue
        pairs.append(Pair(days[a], days[b], curves, late))
    return pairs, missing


def run_book(
    seed: list[int], pairs: list[Pair], lines: int = LINES
) -> tuple[dict[str, Series], Coverage]:
    """One book over the pairs, as `run_year` does on a simulated year."""
    rng = np.random.default_rng(seed)
    out, seen = {b: Series() for b in BOOKS}, Coverage()
    book, k = [], 0
    for pair in pairs:
        opened, closed = pair.opened, pair.closed
        book = [x for x in book if days_to(opened, x.expiry) > 10]
        while len(book) < lines:
            book.append(new_line(rng, k, opened))
            k += 1
        held = [
            x
            for x in book
            if x.expiry in opened.expiries and x.expiry in closed.expiries
        ]
        seen.line_days += len(book)
        seen.left_out += len(book) - len(held)
        for d in (opened, closed):
            seen.marks += len(held)
            seen.filled += sum(
                mark(d.expiries[x.expiry], x.strike)[1] is None for x in held
            )
        option, future = hedges(opened, closed)
        every = held + [option]
        at_open = side(opened, every, future)
        names = list(at_open["underlyings"])

        def explain(start: dict, end: dict) -> dict:
            return qm.explain_book(
                {
                    "open": at_open,
                    "close": at_close,
                    "vol_factors": {n: {"open": start, "close": end} for n in names},
                }
            )["positions"]

        def flat(c: dict) -> dict:
            zero = [0.0] * len(PILLARS)
            return {**c, "skew": zero, "curvature": zero}

        at_close = side(closed, every, future)
        c0, c1 = pair.curves
        full = explain(c0, c1)
        late = explain(*pair.late)
        no_smile = explain(flat(c0), flat(c1))
        greeks = qm.value_book(at_open)["positions"]
        check_prices(opened, every, greeks)

        keys = [x.key for x in every] + ["F"]
        actual = np.array([full[n]["actual"] for n in keys])
        terms = np.array([[full[n]["terms"][t] for t in TERMS] for n in keys])
        marks = np.array([full[n]["unexplained_marks"] for n in keys])
        late_total = np.array([late[n]["explained"] for n in keys])
        flat_total = np.array([no_smile[n]["explained"] for n in keys])
        delta = np.array([greeks[n]["dollars"]["delta_shares"] for n in keys])
        vega = np.array([greeks[n]["dollars"]["vega_dollars"] for n in keys])
        for b in BOOKS:
            x = np.ones(len(keys))
            x[-2:] = 0.0
            if b == "delta- and vega-hedged":
                x[-2] = -(x @ vega) / vega[-2]
            if b != "unhedged":
                x[-1] = -(x @ delta) / delta[-1]
            s = out[b]
            s.actual.append(float(x @ actual))
            s.terms.append((x @ terms).tolist())
            s.marks.append(float(x @ marks))
            s.late.append(float(x @ late_total))
            s.flat.append(float(x @ flat_total))
    return out, seen


# ── The error of the marks ───────────────────────────────────────────────────


def quote_errors(x: Expiry, spot: float) -> dict[float, tuple[float, float, float]]:
    """strike -> (error of its vol, vega, half-spread in vol), of the strikes
    the books hold; the error is NaN where the quotes are too sparse for it. The error is the vol less a parabola through the three
    quotes on each side, over sqrt(1 + the sum of its squared weights): on a
    smooth smile with independent errors, it has their standard deviation."""
    k = np.log(x.strikes)
    n = len(k)
    out = {}
    # How far a smile is close to a parabola grows with the maturity, and so does
    # the spacing of the strikes listed.
    widest = max(0.10, 0.35 * math.sqrt(x.ttm))
    for i in range(n):
        if not 0.80 <= x.strikes[i] / spot <= 1.15:
            continue
        e = math.nan
        if 3 <= i < n - 3 and k[i + 3] - k[i - 3] <= widest:
            j = [i - 3, i - 2, i - 1, i + 1, i + 2, i + 3]
            u = (k[j] - k[i]) / (k[i + 3] - k[i - 3])
            w = np.linalg.pinv(np.vander(u, 3, increasing=True))[0]
            e = (x.vols[i] - w @ x.vols[j]) / math.sqrt(1.0 + w @ w)
        sd = x.vols[i] * math.sqrt(x.ttm)
        d1 = math.log(x.forward / x.strikes[i]) / sd + 0.5 * sd
        vega = (x.discount * x.forward * math.sqrt(x.ttm / (2 * math.pi))) * math.exp(
            -0.5 * d1 * d1
        )
        out[float(x.strikes[i])] = (e, vega, x.half_spreads[i] / vega)
    return out


def mark_errors(pairs: list[Pair]) -> dict[str, float]:
    """In bp of vol, over the contracts within the books' range:

    - `daily`: the root mean square of the error's change from one close to the
      next, over sqrt(2), each contract weighted by its vega squared, as its
      error enters the P&L. For independent errors it is their standard
      deviation: this is the figure to set beside the simulated study's 10 bp.
    - `level`: the same of the error itself. A kink of the smile that stays is in
      it and not in `daily`.
    - `typical`: a robust `daily`, 1.4826 x the median absolute change over
      sqrt(2), unweighted. Far below `daily`, a few bad quotes make the error.
    - `half_spread`: the median half-spread.
    - `measured`: the share of the range's quotes that `daily` covers, by vega
      squared; `measured_long`, the same beyond six months.

    Not seen: an error shared by neighbouring strikes, in any of them, nor one
    that lasts, in `daily`. NaN when no quote can be measured.
    """
    changes, weights, levels, level_weights, spreads = [], [], [], [], []
    seen = {False: [0.0, 0.0], True: [0.0, 0.0]}  # beyond six months: measured, all
    cache: dict[tuple, dict] = {}

    def errors(d: Day, e: date) -> dict:
        if (d.date, e) not in cache:
            cache[(d.date, e)] = quote_errors(d.expiries[e], d.spot)
        return cache[(d.date, e)]

    for a, b in ((p.opened, p.closed) for p in pairs):
        for e in a.expiries:
            if e not in b.expiries or not 10 < days_to(a, e) <= 730:
                continue
            at_a, at_b = errors(a, e), errors(b, e)
            for strike, (err, vega, spread) in at_a.items():
                spreads.append(spread)
                change = at_b[strike][0] - err if strike in at_b else math.nan
                tally = seen[days_to(a, e) > 182]
                tally[1] += vega * vega
                if math.isfinite(err):
                    levels.append(err)
                    level_weights.append(vega * vega)
                if math.isfinite(change):
                    changes.append(change)
                    weights.append(vega * vega)
                    tally[0] += vega * vega

    def rms(v: list, w: list) -> float:
        return math.sqrt(np.average(np.square(v), weights=w)) if v else math.nan

    def median(v) -> float:
        return float(np.median(v)) if len(v) else math.nan

    def share(measured: float, every: float) -> float:
        return measured / every if every else math.nan

    root2 = math.sqrt(2.0)
    return {
        "daily": 1e4 * rms(changes, weights) / root2,
        "level": 1e4 * rms(levels, level_weights),
        "typical": 1e4 * 1.4826 * median(np.abs(changes)) / root2,
        "half_spread": 1e4 * median(spreads),
        "measured": share(*np.add(seen[False], seen[True])),
        "measured_long": share(*seen[True]),
        "quotes": len(changes),
    }


# ── A year ───────────────────────────────────────────────────────────────────


def study(sessions: list[date], days: dict, year: int, books: int) -> dict:
    first = date(year, 1, 1)
    every, missing = pairs_of(sessions, days, first)
    pairs = every[-DAYS:]
    if len(pairs) < 2:
        raise RuntimeError(f"{year}: no two consecutive sessions are stored")
    results = []
    seen = Coverage()
    for b in range(books):
        series, c = run_book([year, b], pairs)
        for f in vars(seen):
            setattr(seen, f, getattr(seen, f) + getattr(c, f))
        summary = {}
        for name, s in series.items():
            total = explained_without(s)
            v = variants(s)
            v["no dividend moves"] = attribution(
                s.actual, explained_without(s, "dividend")
            )
            for x in v.values():
                # pla_test names a zone on exactly 250 days: the same limits on
                # a year with fewer, so that every year is counted.
                ok = x["correlation"] > MIN_CORRELATION and x["distance"] < MAX_DISTANCE
                if x["zone"] is None:
                    x["zone"] = "green" if ok else "not green"
            summary[name] = {
                "variants": v,
                "sd": float(np.std(s.actual)),
                "unexplained_sd": float(np.std(np.array(s.actual) - total)),
                "unexplained_marks_sd": float(np.std(s.marks)),
                "term_sd": dict(zip(TERMS, np.std(s.terms, axis=0).tolist())),
            }
        results.append(summary)
    return {
        "year": year,
        "pairs": len(pairs),
        "missing": [d.isoformat() for d in missing],
        "methods": sorted({d.method for p in pairs for d in (p.opened, p.closed)}),
        "filled": seen.filled / seen.marks,
        "left_out": seen.left_out / seen.line_days,
        "mark_errors": mark_errors(pairs),
        "books": results,
    }


def source_of(year: int) -> str:
    return "thetadata" if year >= FIRST_THETADATA_YEAR else "optionsdx"


def run_year(year: int, books: int) -> dict:
    sys.path.insert(0, str(ROOT / "api"))
    import psycopg
    from app import db, option_history

    files = option_history.files_root()
    with psycopg.connect(db._dsn()) as conn:
        conn.read_only = True
        conn.execute("SET max_parallel_workers_per_gather = 0")
        # Two weeks of the year before: its last close, and the evening before.
        sessions, days = read_days(
            conn, source_of(year), date(year - 1, 12, 15), date(year, 12, 31), files
        )
    return {"source": source_of(year), **study(sessions, days, year, books)}


def _job(args: tuple[int, int]) -> dict:
    """A year that fails says why and does not take the others with it."""
    try:
        return run_year(*args)
    except Exception as exc:  # noqa: BLE001
        return {"year": args[0], "error": f"{type(exc).__name__}: {exc}"}


# ── The tables ───────────────────────────────────────────────────────────────


def full(r: dict, book: str) -> list[dict]:
    return [b[book]["variants"]["full"] for b in r["books"]]


def meets(results: list[dict]) -> bool:
    return (
        float(np.median([x["correlation"] for x in results])) > MIN_CORRELATION
        and float(np.median([x["distance"] for x in results])) < MAX_DISTANCE
    )


def report(results: list[dict]) -> str:
    out = [f"\n{r['year']} FAILED: {r['error']}" for r in results if "error" in r]
    years = [r for r in results if "error" not in r]
    if not years:
        return "\n".join(out)
    head = HEAD.replace("Green years (95 %)", "Green books")

    def line(name: str, results: list[dict]) -> str:
        # The books share the market: `row`'s interval would mean nothing.
        return row(name, results).split(" (")[0] + " |"

    for b in BOOKS:
        out += [f"\n{b[0].upper() + b[1:]} book, year by year\n", head.format("Year")]
        out += [line(str(r["year"]), full(r, b)) for r in years]
    judged = [r for r in years if r["pairs"] >= MIN_DAYS]
    ok = [r["year"] for r in judged if meets(full(r, "delta-hedged"))]
    missed = [str(r["year"]) for r in judged if r["year"] not in ok]
    short = [str(r["year"]) for r in years if r not in judged]
    out.append(
        f"\nCriterion, medians of the delta-hedged books (correlation above "
        f"{MIN_CORRELATION}, distance below {MAX_DISTANCE}): met in {len(ok)} years of "
        f"{len(judged)}"
        + (f"; not in {', '.join(missed)}" if missed else "")
        + (f"; not judged, under {MIN_DAYS} days: {', '.join(short)}" if short else "")
    )
    out += [
        "\nThe data of each year, and the error of its marks (bp of vol)\n",
        "| Year | Source | Days used | Missing | Marks on neighbours | Lines left out | Method "
        "| Daily error | On (beyond 6 months) | Its level | Typical | Half-spread | Unexplained / actual (sd), "
        "delta-hedged | of which marks |\n" + "|---" * 14 + "|",
    ]
    for r in years:
        m = r["mark_errors"]
        books = [b["delta-hedged"] for b in r["books"]]
        share = [
            float(np.median([b[k] / b["sd"] for b in books]))
            for k in ("unexplained_sd", "unexplained_marks_sd")
        ]
        out.append(
            f"| {r['year']} | {r['source']} | {r['pairs']} | {len(r['missing'])} "
            f"| {100 * r['filled']:.1f} % | {100 * r['left_out']:.1f} % "
            f"| {', '.join(map(str, r['methods']))} | {m['daily']:.1f} "
            f"| {100 * m['measured']:.0f} % ({100 * m['measured_long']:.0f} %) "
            f"| {m['level']:.1f} | {m['typical']:.1f} "
            f"| {m['half_spread']:.1f} | {100 * share[0]:.0f} % | {100 * share[1]:.0f} % |"
        )
    out.append("\nCloses missing (a storm missing here flatters its year)\n")
    out += [
        f"- {r['year']}: {', '.join(r['missing'])}" for r in years if r["missing"]
    ] or ["none"]
    pooled = judged or years
    out += [
        "\nBroken explains, delta-hedged book, every year judged\n",
        head.format("Explain"),
    ]
    for v in pooled[0]["books"][0]["delta-hedged"]["variants"]:
        out.append(
            line(
                v,
                [b["delta-hedged"]["variants"][v] for r in pooled for b in r["books"]],
            )
        )
    out += [
        "\nSize of each term: its daily sd over the actual P&L's, median\n",
        "| Term | " + " | ".join(BOOKS) + " |\n|---|" + "---|" * len(BOOKS),
    ]
    for t in TERMS:
        cells = (
            np.median(
                [b[k]["term_sd"][t] / b[k]["sd"] for r in pooled for b in r["books"]]
            )
            for k in BOOKS
        )
        out.append(f"| {t} | " + " | ".join(f"{c:.3f}" for c in cells) + " |")
    return "\n".join(out)


def main() -> None:
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument(
        "--years", type=int, nargs="*", default=list(range(2010, 2027)), metavar="YEAR"
    )
    ap.add_argument("--books", type=int, default=20, help="books a year")
    ap.add_argument("--workers", type=int, default=4, choices=range(1, 5))
    ap.add_argument("--json", help="write every book's figures here (aggregates)")
    a = ap.parse_args()
    years = []
    with ProcessPoolExecutor(a.workers) as pool:
        for r in pool.map(_job, [(y, a.books) for y in sorted(a.years)]):
            years.append(r)
            print(f"{r['year']}: {r.get('error', 'done')}", file=sys.stderr, flush=True)
            if a.json:  # what is done is kept, whatever comes next
                Path(a.json).write_text(json.dumps(years))
    print(f"{a.books} books of {LINES} lines a year")
    print(report(years))


if __name__ == "__main__":
    main()
