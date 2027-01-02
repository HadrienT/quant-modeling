#!/usr/bin/env python3
"""A ladder of autocallables, hedged and explained day by day on the real closes
of S&P 500 options (WP 40, section 13, #929).

One note is sold on the first usable session of each month, and has its own account
under each of five hedges. Two answers: how much of the ladder's daily P&L the
explain follows, and which hedge leaves the least uncertain cash once a note is
over. The design, the hedges and the way they are judged were written in the work
package before the first run; the closes, their filter and the marks are those of
`pnl_explain_real.py`.

Choices the design left open, made before the first run too:

- **Two sessions can follow each other** when both are stored, and the expiries they share (a
  week away or more, five quotes in the nodes' range) are three at least and reach one
  year. The replay follows the chain that keeps the most sessions, never more than 21 apart;
  the others are skipped, the position being carried over them. A day of P&L longer
  than one session counts in the accounts, not in the attribution test.
- **A contract without a usable quote** is marked between its neighbours' vols, or on the
  nodes' surface when its whole expiry is missing, and is then left out of the
  attribution on both sides. Its half-spread is the last one seen. Shares printed.
- **A local vol that misses the surface's vols by more than 100 bp somewhere** is not used. At the
  open: the hedge ratios of the day before are kept, as when the model refuses the
  open, and no note is issued. At either end: the day is out of the attribution. Counted, with dates.
- **The zone of MAR32** is read off its two thresholds, green or not, whatever the number of days.
- **A second reading**, on the notes whose two years are over by the last close: those issued later
  are over only if recalled early, so counting them picks notes by their outcome.
- **Hedge options** have 60 days to run at least when bought, the forward 45, so that none
  expires before the next month's trade.

Added after the first full run was read, so not blind (section 14):

- **A note whose fit jumps** is not used that day either. Its values with every vol 10 bp lower, as it is and
  higher, on one grid (`qm.note_vol_shift`), must be on a line within 0.05 % of the notional, at either end;
  and at the open, its vegas to the nodes must add up to the vega to that move, within 20 % (or 2 of notional per
  unit of vol). Same treatment as a poor fit, for that note alone, counted apart. `--unchecked` turns both off.

It prints aggregates only: no quote, price or vol of a contract. Read only, four connections at
most. From the repository root, with the API's environment and the database's PG* variables:

    PGHOST=... nice -n 15 python scripts/pnl_autocall_ladder_real.py --workers 24
    PGHOST=... python scripts/pnl_autocall_ladder_real.py --years 2018 2019 2020   # a quick look
"""

from __future__ import annotations

import argparse
import json
import math
import multiprocessing
import pickle
import sys
import time
from collections import Counter
from collections.abc import Callable
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass, field
from datetime import date, datetime, timedelta
from functools import partial
from pathlib import Path

import numpy as np
import quantmodeling as qm

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))

import pnl_explain_real as real  # noqa: E402
from pnl_explain_study import (  # noqa: E402
    MULTIPLIER,
    MAX_DISTANCE,
    MIN_CORRELATION,
    PILLARS,
    TERMS,
    Line,
    attribution,
)

NODES = (-1.0, -0.6, -0.35, -0.15, 0.0, 0.15, 0.35)
RANGE = (-1.5, 0.8)
NOTIONAL = 100.0
PERIODS, MONTHS = 4, 6  # two years, observed every six months
PROTECTION = 0.7
HEDGES = ("none", "spot", "vega", "term", "skew")
AGAINST = "spot"
COMPARED = ("vega", "term", "skew")
GROUPS = (0.5, 1.0, 2.0)  # the pillars up to each, and the option's maturity
SKEW_STRIKE = 0.85  # of the forward
OPTION_DAYS, FORWARD_DAYS = 60, 45
CASH_RATE = 0.25  # years: a shorter rate drawn from parity is mostly its noise
FORWARD_COST = 0.25e-4  # of the notional traded
SECONDS = 365.0 * 86400.0
BLOCK = 24  # months of issue
CONFIDENCE = 1.0 - 0.10 / len(COMPARED)
DRAWS = 10_000
APART = 21  # sessions between two closes that follow each other, at most
FIT_LIMIT = 100e-4  # the worst miss of a local vol that is used
SHIFT = 10e-4  # of every vol, to see whether a fit jumps
VEGA_LIMIT, VEGA_FLOOR = 0.20, 2.0
BEND_LIMIT = 0.0005 * NOTIONAL


# ── The closes, chained ──────────────────────────────────────────────────────


@dataclass
class Pair:
    """Two usable sessions in a row, and the surface of each on what they share."""

    a: real.Day
    b: real.Day
    elapsed: float
    open: dict
    close: dict
    reach: float  # the longest expiry shared, in years
    one_session: bool


def in_range(x: real.Expiry) -> int:
    y = np.log(x.strikes / x.forward) / math.sqrt(x.ttm)
    return int(np.sum((y >= RANGE[0]) & (y <= RANGE[1])))


def market(d: real.Day, shared: list[date], ages: list[float]) -> dict:
    """A close as the library's note reads it; `ages`: the years to each expiry."""
    xs = [d.expiries[e] for e in shared]
    rates = [-math.log(x.discount) / x.ttm for x in xs]
    carry = [math.log(x.forward / d.spot) / x.ttm for x in xs]
    slices = [
        {"expiry": x.ttm, "forward": x.forward, "strikes": x.strikes, "vols": x.vols}
        for x in xs
    ]
    vols = qm.smile_node_curve(slices, list(PILLARS), list(NODES), list(RANGE))
    curve = {
        "times": ages,
        "rates": rates,
        "dividends": [r - c for r, c in zip(rates, carry)],
    }
    return {"spot": d.spot, "curve": curve, "vols": vols}


def join(a: real.Day, b: real.Day, one_session: bool) -> Pair | None:
    shared = [
        e
        for e in sorted(a.expiries)
        if e in b.expiries
        and real.days_to(b, e) >= 7
        and min(in_range(d.expiries[e]) for d in (a, b)) >= 5
    ]
    if len(shared) < 3 or a.expiries[shared[-1]].ttm < 1.0:
        return None
    elapsed = (b.as_of - a.as_of).total_seconds() / SECONDS
    ages = [a.expiries[e].ttm for e in shared]
    later = [t - elapsed for t in ages]
    if any(abs(t - b.expiries[e].ttm) > 1e-4 for t, e in zip(later, shared)):
        raise RuntimeError(f"{b.date}: the times to expiry do not follow the clock")
    try:
        ends = market(a, shared, ages), market(b, shared, later)
    except qm.InvalidInput:
        return None
    return Pair(a, b, elapsed, *ends, ages[-1], one_session)


def chain(sessions: list[date], days: dict) -> tuple[list[Pair], int]:
    """The longest run of sessions that can follow each other, two by two, and how many
    sessions it skips. One poor close cannot hold up those after it."""
    length: dict[int, int] = {}  # of the longest chain that ends on a session
    before: dict[int, Pair | None] = {}
    came: dict[int, int] = {}
    for i, d in enumerate(sessions):
        if d not in days:
            continue
        length[i], before[i] = 1, None
        near = [j for j in range(max(0, i - APART), i) if j in length]
        for j in sorted(near, key=lambda j: (-length[j], -j)):
            p = join(days[sessions[j]], days[d], i == j + 1)
            if p is not None:
                length[i], before[i], came[i] = length[j] + 1, p, j
                break
    if not length:
        return [], len(sessions)
    i = max(length, key=lambda i: (length[i], i))  # as many days: the later close
    pairs = []
    while (p := before[i]) is not None:
        pairs.append(p)
        i = came[i]
    return pairs[::-1], len(sessions) - len(pairs) - 1


# ── The notes ────────────────────────────────────────────────────────────────


@dataclass
class Note:
    first: int  # the pair it opens on
    initial: float
    observed: list[int]  # the pairs that end on an observation, those stored
    dates: list[datetime]  # of the four observations
    coupon: float = 0.0
    last: int | None = None  # the pair it ends on; None: alive at the last close
    paid: float = 0.0
    recalled: bool = False

    @property
    def key(self) -> str:
        return f"N{self.first}"

    def request(self, i: int, pairs: list[Pair]) -> dict:
        """The note as the library sees it at the open of pair i, sold; at the last
        close when i is one past the pairs."""
        now = pairs[i].a.as_of if i < len(pairs) else pairs[-1].b.as_of
        left = [t for t in self.dates if t > now]
        return {
            "key": self.key,
            "initial": self.initial,
            "coupon": self.coupon,
            "protection": PROTECTION,
            "notional": -NOTIONAL,
            "past": PERIODS - len(left),
            "observations": [(t - now).total_seconds() / SECONDS for t in left],
        }


def add_months(d: date, n: int) -> date:
    m = d.month - 1 + n
    first = date(d.year + m // 12, m % 12 + 1, 1)
    following = date(first.year + first.month // 12, first.month % 12 + 1, 1)
    return min(first + timedelta(days=d.day - 1), following - timedelta(days=1))


#: The close of the first session on or after a date, as far as is known.
Calendar = Callable[[date], datetime]


def issue(pairs: list[Pair], calendar: Calendar | None = None) -> list[Note]:
    """One on the first usable session of each month. An observation falls on the
    first usable session of its date or after; those past the last close keep
    the calendar's date, or with `calendar` the session's, so that the terms of a note
    do not change when the session comes."""
    closes = [p.b.date for p in pairs]
    notes, month = [], None
    for i, p in enumerate(pairs):
        d = p.a.date
        if (d.year, d.month) == month:
            continue
        month = (d.year, d.month)
        observed, dates = [], []
        for k in range(1, PERIODS + 1):
            due = add_months(d, MONTHS * k)
            j = int(np.searchsorted(np.array(closes), due))
            if j < len(pairs):
                observed.append(j)
                dates.append(pairs[j].b.as_of)
            elif calendar is not None:
                # Gone by without a usable close: the next session's, once stored.
                after = pairs[-1].b
                if (at := calendar(due)) <= after.as_of:
                    at = calendar(after.date + timedelta(days=1))
                dates.append(at)
            else:
                dates.append(p.a.as_of + (due - d))
        notes.append(Note(i, p.a.spot, observed, dates))
    return notes


def settle(note: Note, pairs: list[Pair]) -> None:
    """When it ended and what it paid, from the spots alone."""
    for k, j in enumerate(note.observed):
        level = pairs[j].b.spot / note.initial
        if level >= 1.0:
            note.paid = NOTIONAL * (1.0 + note.coupon * (k + 1))
        elif k == PERIODS - 1:
            note.paid = NOTIONAL * (1.0 if level >= PROTECTION else level)
        else:
            continue
        note.last, note.recalled = j, level >= 1.0
        return


# ── The hedges ───────────────────────────────────────────────────────────────


@dataclass
class Contract:
    """A line at one close: its mark, and what it does per unit of the index."""

    price: float
    delta: float
    vega: float
    x: float
    ttm: float
    half_spread: float | None  # None: no usable quote
    stored: bool  # its expiry is


def curve_value(m: dict, name: str, t: float) -> float:
    return float(np.interp(t, m["curve"]["times"], m["curve"][name]))


def contract(p: Pair, end: str, line: Line) -> Contract:
    """Black at the contract's mark, on its expiry's forward and discount; on the
    note's curve and surface when the expiry is not stored."""
    d, m = (p.a, p.open) if end == "open" else (p.b, p.close)
    stored = d.expiries.get(line.expiry)
    half = None
    if stored is not None:
        t, forward, discount = stored.ttm, stored.forward, stored.discount
        vol, i = real.mark(stored, line.strike)
        half = None if i is None else float(stored.half_spreads[i])
    else:
        # A day at least, were it to expire in a hole of the closes.
        t = max((line.settles - d.as_of).total_seconds() / SECONDS, 1.0 / 365.0)
        r, q = curve_value(m, "rates", t), curve_value(m, "dividends", t)
        forward, discount = d.spot * math.exp((r - q) * t), math.exp(-r * t)
        vol = surface_vol(m["vols"], line.strike, forward, t)
    sd = vol * math.sqrt(t)
    d1 = math.log(forward / line.strike) / sd + 0.5 * sd
    sign = 1.0 if line.call else -1.0
    n1, n2 = (0.5 * math.erfc(-sign * z / math.sqrt(2.0)) for z in (d1, d1 - sd))
    density = math.exp(-0.5 * d1 * d1) / math.sqrt(2.0 * math.pi)
    return Contract(
        price=discount * sign * (forward * n1 - line.strike * n2),
        delta=sign * discount * forward / d.spot * n1,
        vega=discount * forward * density * math.sqrt(t),
        x=math.log(line.strike / forward) / math.sqrt(t),
        ttm=t,
        half_spread=half,
        stored=stored is not None,
    )


def surface_vol(vols: dict, strike: float, forward: float, t: float) -> float:
    """Read off the nodes: straight between them, enough for a missing expiry."""
    ts, rows = np.array(vols["expiries"]), np.array(vols["vols"])
    x = math.log(strike / forward) / math.sqrt(t)
    smile = np.array([np.interp(x, vols["nodes"], row) for row in rows])
    at = float(np.clip(t, ts[0], ts[-1]))
    return math.sqrt(float(np.interp(at, ts, smile**2 * ts)) / at)


@dataclass(eq=False)
class Listed(Line):
    """The study's line, one unit, known by its contract."""

    settles: datetime | None = None

    def __hash__(self) -> int:
        return hash((self.expiry, self.strike, self.call))

    def __eq__(self, other) -> bool:
        return (self.expiry, self.strike, self.call) == (
            other.expiry,
            other.strike,
            other.call,
        )


def choose(p: Pair, maturity: float, moneyness: float) -> Listed | None:
    """The quoted contract nearest to this maturity and share of the forward: a call at
    the money, a put below. Its expiry is stored at both closes."""
    expiries = [
        e
        for e in p.a.expiries
        if e in p.b.expiries and real.days_to(p.a, e) >= OPTION_DAYS
    ]
    if not expiries:
        return None
    e = min(expiries, key=lambda k: abs(p.a.expiries[k].ttm - maturity))
    x = p.a.expiries[e]
    strike = float(x.strikes[np.argmin(np.abs(x.strikes - moneyness * x.forward))])
    settles = p.a.as_of + timedelta(seconds=x.ttm * SECONDS)
    call = moneyness >= 1.0
    return Listed(f"{e}{strike:g}{'C' if call else 'P'}", e, strike, call, 1.0, settles)


def pillar_weights(vols: dict, t: float) -> np.ndarray:
    """How the vol at t moves with the vol of each pillar, at the money: the total
    variance is linear between them."""
    ts, atm = np.array(vols["expiries"]), np.array(vols["vols"])[:, NODES.index(0.0)]
    out = np.zeros(len(ts))
    if t <= ts[0] or t >= ts[-1]:
        out[0 if t <= ts[0] else -1] = 1.0
        return out
    i = int(np.searchsorted(ts, t, side="right"))
    w = (t - ts[i - 1]) / (ts[i] - ts[i - 1])
    total = (1 - w) * atm[i - 1] ** 2 * ts[i - 1] + w * atm[i] ** 2 * ts[i]
    vol = math.sqrt(total / t)
    out[i - 1] = (1 - w) * atm[i - 1] * ts[i - 1] / (vol * t)
    out[i] = w * atm[i] * ts[i] / (vol * t)
    return out


def options_for(hedge: str, p: Pair, vega: np.ndarray) -> dict[Listed, float]:
    """The options that cancel what the hedge looks at of the note's vega, given per
    pillar and node."""
    if hedge in ("none", "spot"):
        return {}
    ts = np.array(p.open["vols"]["expiries"])
    level = vega.sum(axis=1)
    if not np.any(level):
        return {}
    centre = float(np.abs(level) @ ts / np.abs(level).sum())
    if hedge == "term":
        picked = [choose(p, t, 1.0) for t in GROUPS]
    else:
        picked = [choose(p, centre, 1.0)]
        if hedge == "skew":
            picked.append(choose(p, centre, SKEW_STRIKE))
    lines = list(dict.fromkeys(x for x in picked if x is not None))
    if not lines:
        return {}
    marks = [contract(p, "open", x) for x in lines]
    if hedge == "term":
        edges = np.searchsorted(GROUPS, ts - 1e-9)
        want = np.array([level[edges == g].sum() for g in range(len(GROUPS))])
        each = [
            [c.vega * w[edges == g].sum() for g in range(len(GROUPS))]
            for c in marks
            for w in [pillar_weights(p.open["vols"], c.ttm)]
        ]
    elif hedge == "skew":
        want = np.array([level.sum(), float((vega @ np.array(NODES)).sum())])
        each = [[c.vega, c.vega * c.x] for c in marks]
    else:
        want, each = np.array([level.sum()]), [[c.vega] for c in marks]
    q = np.linalg.lstsq(np.array(each).T, -want, rcond=None)[0]
    return {x: float(k) for x, k in zip(lines, q)}


@dataclass
class Account:
    """One note under one hedge. Cash, then what the hedge cost, each earning the
    three-month rate."""

    cash: float = NOTIONAL
    costs: float = 0.0
    options: dict = field(default_factory=dict)
    forward: tuple[date, float] | None = None
    spreads: dict = field(default_factory=dict)
    seen: Counter = field(default_factory=Counter)
    daily: dict = field(default_factory=dict)  # pair -> (actual, explained)
    terms: dict = field(default_factory=dict)  # pair -> one amount a term of TERMS
    out: dict = field(default_factory=dict)  # pair -> hedge lines without a mark
    spent: Counter = field(default_factory=Counter)  # the costs, by close of a pair

    def trade(self, p: Pair, end: str, target: dict) -> None:
        for line in dict.fromkeys([*self.options, *target]):
            change = target.get(line, 0.0) - self.options.get(line, 0.0)
            c = contract(p, end, line)
            self.note_spread(line, c)
            self.cash -= change * c.price
            self.pay(p, abs(change) * self.spreads.get(line, 0.0))
        self.options = {k: q for k, q in target.items() if q != 0.0}

    def pay(self, p: Pair, cost: float) -> None:
        self.costs += cost
        self.spent[p.b.date] += cost

    def note_spread(self, line: Listed, c: Contract) -> None:
        if c.half_spread is not None:
            self.spreads[line] = c.half_spread

    def set_forward(self, p: Pair, end: str, expiry: date | None, q: float) -> None:
        before = self.forward
        if before is not None and (expiry != before[0]):
            self.pay(p, FORWARD_COST * abs(before[1]) * forward_price(p, end, before))
            before = None
        if expiry is None:
            self.forward = None
            return
        change = q - (before[1] if before else 0.0)
        self.forward = (expiry, q)
        self.pay(p, FORWARD_COST * abs(change) * forward_price(p, end, self.forward))


def forward_price(p: Pair, end: str, held: tuple[date, float]) -> float:
    d, m = (p.a, p.open) if end == "open" else (p.b, p.close)
    if held[0] in d.expiries:
        return d.expiries[held[0]].forward
    # Its expiry is missing today: on the note's curve, at noon or so of its date.
    t = max((held[0] - d.date).days, 1) / 365.0
    carry = curve_value(m, "rates", t) - curve_value(m, "dividends", t)
    return d.spot * math.exp(carry * t)


def forward_expiry(p: Pair) -> date | None:
    both = [
        e
        for e in sorted(p.a.expiries)
        if e in p.b.expiries and real.days_to(p.a, e) >= FORWARD_DAYS
    ]
    return next((e for e in both if e.month % 3 == 0), both[0] if both else None)


def explained_hedge(p: Pair, account: Account) -> tuple[float, float, np.ndarray, int]:
    """(actual, explained, its terms) of the hedge over the pair, by explain_book, over
    the lines whose expiry is stored at both closes; and how many are not."""
    nothing = np.zeros(len(TERMS))
    lines = [x for x in account.options if x.expiry in p.a.expiries]
    lines = [x for x in lines if x.expiry in p.b.expiries]
    expiry, q = account.forward or (None, 0.0)
    left_out = len(account.options) - len(lines)
    if expiry is not None and not (expiry in p.a.expiries and expiry in p.b.expiries):
        left_out += 1
        expiry = None
    if expiry is None:
        if not lines:
            return 0.0, 0.0, nothing, left_out
        future, q = lines[0].expiry, 0.0
    else:
        future = expiry
    at_open, at_close = (real.side(d, lines, future) for d in (p.a, p.b))
    curves = {"open": p.open["vols"], "close": p.close["vols"]}
    request = {
        "open": at_open,
        "close": at_close,
        "vol_factors": {n: curves for n in at_open["underlyings"]},
    }
    try:
        answer = qm.explain_book(request)["positions"]
    except qm.InvalidInput:
        return 0.0, 0.0, nothing, left_out + len(lines) + 1
    weights = {x.key: account.options[x] for x in lines} | {"F": q}
    return (
        *(
            sum(w * answer[k][f] for k, w in weights.items()) / MULTIPLIER
            for f in ("actual", "explained")
        ),
        np.array(
            [sum(w * answer[k]["terms"][t] for k, w in weights.items()) for t in TERMS]
        )
        / MULTIPLIER,
        left_out,
    )


def run_account(note: Note, hedge: str, pairs: list[Pair], greeks: dict) -> Account:
    """The note's life under one hedge. `greeks`: pair -> what explain_notes says of
    the note there; no key when it cannot be used."""
    account, known, month = Account(), None, None
    end = note.last if note.last is not None else len(pairs) - 1
    for i in range(note.first, end + 1):
        p, g = pairs[i], greeks.get(i)
        if g is not None:
            known = g
        else:
            account.seen["not hedged" if known is None else "kept"] += 1
        account.seen["days"] += 1
        if hedge != "none" and known is not None:
            if (p.a.date.year, p.a.date.month) != month or i - 1 in note.observed:
                month = (p.a.date.year, p.a.date.month)
                target = options_for(hedge, p, np.array(known["vega"]))
                account.trade(p, "open", target)
                expiry = forward_expiry(p)
            else:
                expiry = account.forward[0] if account.forward else forward_expiry(p)
            delta = known["delta"]
            for x, q in account.options.items():
                c = contract(p, "open", x)
                account.note_spread(x, c)
                delta += q * c.delta
            if expiry is not None:
                # A forward moves with the spot by F / S, the change being paid daily.
                here = forward_price(p, "open", (expiry, 0.0)) / p.a.spot
                account.set_forward(p, "open", expiry, -delta / here)
        # The day.
        actual, explained, terms, left_out = explained_hedge(p, account)
        account.seen["lines"] += len(account.options) + (account.forward is not None)
        account.seen["left out"] += left_out
        if g is not None and g["marked"]:
            event = g["event"]
            account.daily[i] = (
                g["actual"] + actual,
                g["explained"] + explained,
                g["explained"] - event + explained,
            )
            account.terms[i] = np.array([g["terms"][t] for t in TERMS]) + terms
            account.out[i] = left_out
        grown = math.exp(curve_value(p.open, "rates", CASH_RATE) * p.elapsed)
        account.cash *= grown
        account.costs *= grown
        if account.forward is not None:
            move = forward_price(p, "close", account.forward) - forward_price(
                p, "open", account.forward
            )
            account.cash += account.forward[1] * move
    p, spent = pairs[end], Counter(account.spent)
    account.trade(p, "close", {})
    account.set_forward(p, "close", None, 0.0)
    if note.last is not None:
        account.cash -= note.paid
    else:  # alive: its hedge was sold to value it, not in fact
        account.spent = spent
    return account


# ── The runs, in parallel ────────────────────────────────────────────────────

# What the workers share: filled before they are forked, only read after.
PAIRS: list[Pair] = []
NOTES: list[Note] = []
GREEKS: dict[int, dict[int, dict]] = {}


def misfit(m: dict) -> float:
    """How far the local vol is from the surface it is drawn from, at worst, in vol."""
    return qm.value_notes([], m)["fit_error"]


def steady(m: dict, requests: list[dict], explained: dict | None) -> set[str]:
    """The notes whose value does not jump between two fits of the local vol; with
    `explained`, whose vegas to the nodes add up to the one of a move together too."""
    out = set()
    for k, s in qm.note_vol_shift(requests, m, SHIFT).items():
        gap = np.sum(explained[k]["vega"]) - s["vega"] if explained else 0.0
        if abs(s["bend"]) <= BEND_LIMIT and abs(gap) <= max(
            VEGA_LIMIT * abs(s["vega"]), VEGA_FLOOR
        ):
            out.add(k)
    return out


def at_the_open(p: Pair, requests: list[dict]) -> dict:
    """The notes' greeks with nothing read of the next close: as if only time went by."""
    curve = p.open["curve"]
    later = curve | {"times": [t - p.elapsed for t in curve["times"]]}
    return qm.explain_notes(requests, p.open, p.open | {"curve": later}, p.elapsed)


def _coupon(k: int) -> float:
    """NaN: the note is not issued, its model being refused or its fit poor that day."""
    n, p = NOTES[k], PAIRS[NOTES[k].first]
    n.coupon = 0.0
    request = {**n.request(n.first, PAIRS), "notional": NOTIONAL}
    try:
        if misfit(p.open) > FIT_LIMIT:
            return math.nan
        coupon = qm.note_fair_coupon(request, p.open, NOTIONAL)
        one = [request | {"coupon": coupon}]
        return coupon if steady(p.open, one, at_the_open(p, one)) else math.nan
    except qm.InvalidInput:
        return math.nan


@dataclass
class Explained:
    """What explain_notes says of the notes alive over a pair. A note whose vega cannot
    be used is not in it; `marked` is false on one kept out of the attribution."""

    notes: dict = field(default_factory=dict)
    fits: tuple[float, float] = (0.0, 0.0)  # how far the two closes' local vols are off
    jumped: int = 0  # notes whose value or vega jumps
    refused: bool = False  # by the model, at either close


def _explain(i: int) -> tuple[int, Explained]:
    p = PAIRS[i]
    live = [n for n in NOTES if n.first <= i and (n.last is None or i <= n.last)]
    if not live:
        return i, Explained()
    requests = [n.request(i, PAIRS) for n in live]
    keys = {n.key for n in live}
    try:
        here = misfit(p.open)
        if here > FIT_LIMIT:
            return i, Explained(fits=(here, 0.0))
        alone = None
        try:
            fits = here, misfit(p.close)
            out = qm.explain_notes(requests, p.open, p.close, p.elapsed)
            on = [n for n in live if n.last != i]
            after = steady(p.close, [n.request(i + 1, PAIRS) for n in on], None)
        except qm.InvalidInput:  # the close's doing, or the next lines raise too
            alone = at_the_open(p, requests)
        good = steady(p.open, requests, alone or out)
    except qm.InvalidInput:
        return i, Explained(fits=(math.nan, math.nan), refused=True)
    if alone is not None:
        notes = {k: g | {"marked": False} for k, g in alone.items() if k in good}
        return i, Explained(notes, (here, math.nan), refused=True)
    for n in live:
        if out[n.key]["ended"] != (n.last == i):
            raise RuntimeError("the library and the replay do not end a note together")
        if n.last == i and abs(out[n.key]["cash"] + n.paid) > 1e-9 * NOTIONAL:
            raise RuntimeError("the library and the replay do not pay the same")
    after |= keys - {n.key for n in on}
    notes = {
        k: g | {"marked": fits[1] <= FIT_LIMIT and k in after}
        for k, g in out.items()
        if k in good
    }
    return i, Explained(notes, fits, len(keys - (good & after)))


def _accounts(hedges: tuple[str, ...], k: int) -> dict[str, Account]:
    return {h: run_account(NOTES[k], h, PAIRS, GREEKS[k]) for h in hedges}


def replay(
    sessions: list[date],
    days: dict,
    workers: int,
    hedges: tuple[str, ...] = HEDGES,
    calendar: Calendar | None = None,
    explain: Callable | None = None,
) -> dict:
    """`explain(each)` gives `_explain` of every pair, for a caller that keeps its
    answers from one run to the next (scripts/desk_report.py)."""
    global PAIRS, NOTES, GREEKS
    PAIRS, skipped = chain(sessions, days)
    if not PAIRS:
        raise RuntimeError("no two usable sessions in a row")
    NOTES = issue(PAIRS, calendar)

    def each(job, tasks: list, chunk: int = 1) -> list:
        if workers == 1:
            return [job(t) for t in tasks]
        context = multiprocessing.get_context("fork")
        with ProcessPoolExecutor(workers, mp_context=context) as pool:
            return list(pool.map(job, tasks, chunksize=chunk))

    for n, c in zip(NOTES, each(_coupon, list(range(len(NOTES))))):
        n.coupon = c
    unissued = sum(math.isnan(n.coupon) for n in NOTES)
    NOTES = [n for n in NOTES if not math.isnan(n.coupon)]
    for n in NOTES:
        settle(n, PAIRS)
    over = sum(n.last is not None for n in NOTES)
    print(
        f"{len(PAIRS)} pairs, {skipped} sessions skipped, {unissued} notes not issued, "
        f"{len(NOTES)} issued, {over} over",
        file=sys.stderr,
        flush=True,
    )
    if not over:
        raise RuntimeError("no note is over: nothing to judge")
    started, fits, misfits, jumps = time.monotonic(), [], [], Counter()
    refused = []
    GREEKS = {k: {} for k in range(len(NOTES))}
    of = {n.key: k for k, n in enumerate(NOTES)}
    answers = explain(each) if explain else each(_explain, list(range(len(PAIRS))), 4)
    for i, x in answers:
        for key, g in x.notes.items():
            GREEKS[of[key]][i] = g
        if x.refused:
            refused.append(PAIRS[i].b.date.isoformat())
            continue
        fits.append(max(x.fits))
        if fits[-1] > FIT_LIMIT:
            misfits.append(PAIRS[i].b.date.isoformat())
        elif x.jumped:
            jumps[PAIRS[i].b.date.isoformat()] = x.jumped
    print(f"notes explained in {time.monotonic() - started:.0f} s", file=sys.stderr)
    accounts = each(partial(_accounts, hedges), list(range(len(NOTES))))
    return {
        "skipped": skipped,
        "refused": len(refused),
        "refused days": refused,
        "misfits": misfits,
        "jumps": dict(jumps),
        "unissued": unissued,
        "note days": sum(a[hedges[0]].seen["days"] for a in accounts),
        "ratios of the day before": sum(a[hedges[0]].seen["kept"] for a in accounts),
        "not hedged": sum(a[hedges[0]].seen["not hedged"] for a in accounts),
        "fit_error": [float(np.median(fits)), float(np.max(fits))],
        "accounts": accounts,
        "pairs": PAIRS,
        "notes": NOTES,
    }


# ── What is read of it ───────────────────────────────────────────────────────


def ratio_interval(cash: np.ndarray, base: np.ndarray, seed: int = 929) -> list[float]:
    """Of the ratio of two standard deviations, by blocks of neighbouring notes,
    the same ones on both sides (a circular block bootstrap)."""
    n = len(cash)
    block = min(BLOCK, n)
    rng = np.random.default_rng(seed)
    starts = rng.integers(n, size=(DRAWS, math.ceil(n / block)))
    index = (starts[:, :, None] + np.arange(block)).reshape(DRAWS, -1)[:, :n] % n
    ratio = np.std(cash[index], axis=1) / np.std(base[index], axis=1)
    tail = 50.0 * (1.0 - CONFIDENCE)
    return [float(np.percentile(ratio, q)) for q in (tail, 100.0 - tail)]


def attributed(actual, explained) -> dict:
    out = attribution(actual, explained)
    # pla_test names a zone on exactly 250 days: the same limits, for any number.
    ok = out["correlation"] > MIN_CORRELATION and out["distance"] < MAX_DISTANCE
    return out | {"zone": "green" if ok else "not green"}


def summary(run: dict) -> dict:
    notes, accounts, pairs = run["notes"], run["accounts"], run["pairs"]
    over = [k for k, n in enumerate(notes) if n.last is not None]
    whole = [k for k in over if notes[k].dates[-1] <= pairs[-1].b.as_of]
    hole = max(pairs, key=lambda p: p.b.date - p.a.date)
    out = {
        "from": pairs[0].a.date.isoformat(),
        "to": pairs[-1].b.date.isoformat(),
        "hole": [hole.a.date.isoformat(), hole.b.date.isoformat()],
        "whole": len(whole),
        "notes": len(notes),
        "over": len(over),
        "recalled": dict(
            Counter(
                notes[k].observed.index(notes[k].last) + 1
                for k in over
                if notes[k].recalled
            )
        ),
        "below protection": sum(
            not notes[k].recalled and notes[k].paid < NOTIONAL for k in over
        ),
        "coupon": [
            float(np.percentile([n.coupon for n in notes], q)) for q in (0, 50, 100)
        ],
        "short surface": sum(pairs[n.first].reach < 2.0 for n in notes),
        **{
            k: run[k]
            for k in (
                *("skipped", "refused", "misfits", "jumps", "unissued", "fit_error"),
                *("note days", "ratios of the day before", "not hedged"),
            )
        },
        "pairs": len(pairs),
        "hedges": {},
        "years": {},
    }
    after = {
        h: np.array([accounts[k][h].cash - accounts[k][h].costs for k in over])
        for h in HEDGES
    }
    for h in HEDGES:
        x = np.sort(after[h])
        seen = sum((accounts[k][h].seen for k in range(len(notes))), Counter())
        out["hedges"][h] = {
            "sd": float(np.std(x)),
            "typical": float(np.median(np.abs(x - np.median(x)))),
            "sd before costs": float(np.std([accounts[k][h].cash for k in over])),
            "mean": float(np.mean(x)),
            "costs": float(np.mean([accounts[k][h].costs for k in over])),
            "worst": float(x[0]),
            "tail": float(np.mean(x[: max(1, len(x) // 10)])),
            "left out": seen["left out"] / max(seen["lines"], 1),
        }
        if whole:
            kept = np.isin(over, whole)
            out["hedges"][h]["sd whole"] = float(np.std(after[h][kept]))
        if h in COMPARED and len(over) >= 2 * BLOCK:
            lo, hi = ratio_interval(after[h], after[AGAINST])
            verdict = "better" if hi < 1 else "worse" if lo > 1 else "not told apart"
            out["hedges"][h] |= {"ratio": [lo, hi], "verdict": verdict}
    for h in HEDGES:
        ladder: dict[int, np.ndarray] = {}
        for one in accounts:
            for i, v in one[h].daily.items():
                ladder[i] = ladder.get(i, 0.0) + np.array(v)
        for year in sorted({pairs[i].b.date.year for i in ladder}):
            days = [
                i
                for i in sorted(ladder)
                if pairs[i].b.date.year == year and pairs[i].one_session
            ]
            if len(days) < 20:
                continue
            a, e, without = np.array([ladder[i] for i in days]).T
            square = (a - e - np.mean(a - e)) ** 2
            out["years"].setdefault(year, {})[h] = {
                "days": len(days),
                "with": attributed(a, e),
                "without": attributed(a, without),
                "sd": float(np.std(a)),
                "worst": [
                    pairs[days[j]].b.date.isoformat()
                    for j in np.argsort(square)[::-1][:5]
                ],
            }
    return out


def report(s: dict) -> str:
    recalled = ", ".join(
        f"{v} at {MONTHS * k} months" for k, v in sorted(s["recalled"].items())
    )
    low, middle, high = (100 * c for c in s["coupon"])
    out = [
        f"{s['notes']} notes ({s['unissued']} not issued, no price), {s['over']} over: recalled {recalled or 'none'}; "
        f"{s['below protection']} below the protection level.",
        f"Coupon per half-year: {middle:.2f} % (from {low:.2f} to {high:.2f}). "
        f"{s['short surface']} notes issued on quotes shorter than two years.",
        f"{s['pairs']} days of P&L, {s['skipped']} sessions skipped, {s['refused']} days "
        f"refused by the model. From {s['from']} to {s['to']}; longest hole: "
        f"{s['hole'][0]} to {s['hole'][1]}. Fit of the local vol: {1e4 * s['fit_error'][0]:.1f} bp "
        f"(median), {1e4 * s['fit_error'][1]:.1f} (worst); "
        f"over {1e4 * FIT_LIMIT:.0f} bp, not used: {len(s['misfits'])} days"
        f"{': ' if s['misfits'] else ''}{', '.join(s['misfits'][:20])}; "
        f"a fit that jumps, not used: {sum(s['jumps'].values())} notes over "
        f"{len(s['jumps'])} days{': ' if s['jumps'] else ''}{', '.join([*s['jumps']][:20])}.",
        f"Of {s['note days']} days of a note, hedged on the ratios of an earlier day: "
        f"{s['ratios of the day before']}; with no ratio yet, so not hedged: {s['not hedged']}.",
        "",
        "Final cash of a note, % of its notional, after costs; typical: median distance to the median; "
        f"whole: the {s['whole']} notes whose two years are over",
        "| Hedge | sd | sd, whole | typical | before costs | mean | costs | worst | worst tenth | lines left out | sd / spot's | |",
        "|---|---|---|---|---|---|---|---|---|---|---|---|",
    ]
    for h, x in s["hedges"].items():
        ratio = f"{x['ratio'][0]:.2f} to {x['ratio'][1]:.2f}" if "ratio" in x else ""
        out.append(
            f"| {h} | {x['sd']:.2f} | {x.get('sd whole', math.nan):.2f} | {x['typical']:.2f} | {x['sd before costs']:.2f} | {x['mean']:+.2f} | "
            f"{x['costs']:.2f} | {x['worst']:+.2f} | {x['tail']:+.2f} | "
            f"{100 * x['left out']:.1f} % | {ratio} | {x.get('verdict', '')} |"
        )
    out += [
        "",
        "The ladder's daily P&L: unexplained / actual (sd), rank correlation, distance, zone; "
        "then the same without the event line",
        "| Year | Hedge | Days | Unexplained | Corr. | Dist. | Zone | Unexpl. | Corr. | Dist. | Zone |",
        "|---|---|---|---|---|---|---|---|---|---|---|",
    ]
    for year, hedges in s["years"].items():
        for h, x in hedges.items():
            cells = " | ".join(
                f"{100 * t['unexplained']:.0f} % | {t['correlation']:.3f} | "
                f"{t['distance']:.3f} | {t['zone'] or '-'}"
                for t in (x["with"], x["without"])
            )
            out.append(f"| {year} | {h} | {x['days']} | {cells} |")
    out += ["", "The five days that weigh most in the unexplained, vega hedge"]
    out += [
        f"- {year}: {', '.join(h['vega']['worst'])}"
        for year, h in s["years"].items()
        if "vega" in h
    ]
    return "\n".join(out)


def _load(year: int) -> tuple[list[date], dict]:
    sys.path.insert(0, str(ROOT / "api"))
    import psycopg
    from app import db, option_history

    files = option_history.files_root()
    with psycopg.connect(db._dsn()) as conn:
        conn.read_only = True
        conn.execute("SET max_parallel_workers_per_gather = 0")
        return real.read_days(
            conn, real.source_of(year), date(year, 1, 1), date(year, 12, 31), files
        )


def unchecked() -> None:
    """Use every fit, whatever it is worth: to see what the checks change."""
    global FIT_LIMIT, VEGA_FLOOR, BEND_LIMIT
    FIT_LIMIT = VEGA_FLOOR = BEND_LIMIT = math.inf


def bare(p: Pair) -> Pair:
    """The pair without its quotes: what `summary` reads of it."""
    a, b = (real.Day(d.date, d.as_of, {}) for d in (p.a, p.b))
    return Pair(a, b, p.elapsed, {}, {}, p.reach, p.one_session)


def main() -> None:
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument(
        "--years", type=int, nargs="*", default=list(range(2010, 2027)), metavar="YEAR"
    )
    ap.add_argument("--workers", type=int, default=4, help="processes that compute")
    ap.add_argument(
        "--keep", help="pickle the accounts here before summing them up; not to share"
    )
    ap.add_argument("--json", help="write the figures here (aggregates)")
    ap.add_argument(
        "--unchecked",
        action="store_true",
        help="use every fit of the local vol, even one the checks refuse",
    )
    a = ap.parse_args()
    if a.unchecked:
        unchecked()
    sessions, days = [], {}
    with ProcessPoolExecutor(4) as pool:  # the connections: four at most
        for s, d in pool.map(_load, sorted(a.years)):
            sessions += s
            days |= d
    run = replay(sessions, days, a.workers)
    if a.keep:
        # Not the closes: their dates, and what each account ended with.
        kept = run | {"pairs": [bare(p) for p in run["pairs"]]}
        Path(a.keep).write_bytes(pickle.dumps(kept))
    result = summary(run)
    if a.json:
        Path(a.json).write_text(json.dumps(result))
    print(report(result))


if __name__ == "__main__":
    main()
