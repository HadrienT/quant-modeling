#!/usr/bin/env python3
"""How many factors across the strikes does the P&L explain need? (WP 40 section 11,
#929)

The explain follows a smile by its level, skew and curvature, and most of what it
misses on the real closes is the shape of the smile between the strikes
(`pnl_unexplained_real.py`, WP 40 section 10). Here the factors of a maturity are the vols of the
smile at a few fixed moneynesses x = ln(K / F) / sqrt(T), its nodes, joined by a
natural cubic spline:

    base         level, skew and curvature through 17 strikes, as today
    3, all       the same three, through every quote of the same range
    5, 7, 9      that many nodes, through every quote
    smooth       a local parabola in strike (`smooth_vols`): the most to hope for

All but `smooth` are read at the study's five constant maturities.

**A contract never explains itself.** In the last five, the vol a contract is given
at each close is drawn from the other quotes: its own is left out of the fit. Nothing passes
by following each quote, its error included.

**The explain** is the library's (`qm.explain_book`), its vol move replaced: vega,
vanna and volga of the open times the new move, less the same on the old one.

**The days that weigh.** For each year, the share of the unexplained's sum of squares
that its five worst days make, and their dates.

It prints aggregates only. Read only, one connection a worker:

    PGHOST=... nice -n 15 python scripts/pnl_smile_nodes_real.py --json out.json
"""

from __future__ import annotations

import argparse
import json
import math
import sys
from collections import Counter
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass, field
from datetime import date
from pathlib import Path

import numpy as np
import quantmodeling as qm

sys.path.insert(0, str(Path(__file__).resolve().parent))

import pnl_explain_real as real  # noqa: E402
import pnl_unexplained_real as un  # noqa: E402
from pnl_explain_study import (  # noqa: E402
    DAYS,
    MAX_DISTANCE,
    MIN_CORRELATION,
    MULTIPLIER,
    PILLARS,
    Line,
    attribution,
)

HEDGED = un.HEDGED
# Closer together near the money, where the vega is.
NODES = {
    "5 nodes": (-0.8, -0.4, -0.15, 0.05, 0.3),
    "7 nodes": (-1.0, -0.6, -0.35, -0.15, 0.0, 0.15, 0.35),
    "9 nodes": (-1.2, -0.8, -0.55, -0.35, -0.2, -0.08, 0.04, 0.17, 0.35),
}
RANGE = (-1.5, 0.8)  # of the quotes the nodes are drawn from
# Settles the nodes no quote is near: a smile bending by 1 over the whole range costs as
# much as one quote missed by 0.3 vol point.
PENALTY = 5e-6
PARABOLA = 0.5  # the study's range: 2.5 standard deviations at a vol of 20 %
CANDIDATES = ("3, all", *NODES)  # from the fewest factors to the most
EXPLAINS = ("base", *CANDIDATES, "smooth")
# Fixed before the run on the database (WP 40 section 11).
CHOSEN_ON = range(2011, 2027, 2)
JUDGED_ON = range(2010, 2027, 2)
MISSES = 1  # years a candidate may fail, in each half
WORST = 5


# ── The smile of one expiry ──────────────────────────────────────────────────


def second_derivatives(nodes: np.ndarray) -> np.ndarray:
    """Of a natural cubic spline at its nodes, as a matrix on its values there."""
    h = np.diff(nodes)
    n = len(nodes)
    a, b = np.eye(n), np.zeros((n, n))
    for i in range(1, n - 1):
        a[i, i - 1 : i + 2] = h[i - 1] / 6, (h[i - 1] + h[i]) / 3, h[i] / 6
        b[i, i - 1 : i + 2] = 1 / h[i - 1], -1 / h[i - 1] - 1 / h[i], 1 / h[i]
    return np.linalg.solve(a, b)


def spline_row(nodes: np.ndarray, bend: np.ndarray, x: np.ndarray) -> np.ndarray:
    """The spline at x, as a matrix on its values at the nodes; linear outside."""
    x = np.atleast_1d(np.asarray(x, dtype=float))
    n = len(nodes)
    i = np.clip(np.searchsorted(nodes, x, side="right") - 1, 0, n - 2)
    h = nodes[i + 1] - nodes[i]
    inside = np.clip(x, nodes[0], nodes[-1])
    b = (inside - nodes[i]) / h
    a = 1.0 - b
    unit = np.eye(n)
    out = (
        a[:, None] * unit[i]
        + b[:, None] * unit[i + 1]
        + ((a**3 - a) * h**2 / 6)[:, None] * bend[i]
        + ((b**3 - b) * h**2 / 6)[:, None] * bend[i + 1]
    )
    slope = (
        (unit[i + 1] - unit[i]) / h[:, None]
        - ((3 * a**2 - 1) * h / 6)[:, None] * bend[i]
        + ((3 * b**2 - 1) * h / 6)[:, None] * bend[i + 1]
    )
    return out + (x - inside)[:, None] * slope


@dataclass(frozen=True)
class Shape:
    """What the vols of an expiry are a combination of: a row of numbers at each x."""

    name: str
    nodes: np.ndarray | None  # None: 1, x, x^2

    @property
    def bend(self) -> np.ndarray:
        if self.name not in _BENDS:
            _BENDS[self.name] = second_derivatives(self.nodes)
        return _BENDS[self.name]

    def rows(self, x) -> np.ndarray:
        x = np.atleast_1d(np.asarray(x, dtype=float))
        if self.nodes is None:
            return np.vander(x, 3, increasing=True)
        return spline_row(self.nodes, self.bend, np.clip(x, *RANGE))

    def used(self, x: np.ndarray) -> np.ndarray:
        if self.nodes is None:
            return np.abs(x) <= PARABOLA
        return (x >= RANGE[0]) & (x <= RANGE[1])

    def penalty(self) -> np.ndarray:
        """The integral of the squared second derivative: it settles the nodes no
        quote is near, by going straight, and nothing else."""
        if self.nodes is None:
            return np.zeros((3, 3))
        h, m = np.diff(self.nodes), self.bend
        out = np.zeros((len(self.nodes),) * 2)
        for i, w in enumerate(h):
            a, b = m[i], m[i + 1]
            out += w / 3 * (np.outer(a, a) + np.outer(b, b))
            out += w / 6 * (np.outer(a, b) + np.outer(b, a))
        return out


_BENDS: dict[str, np.ndarray] = {}
SHAPES = {
    "3, all": Shape("3, all", None),
    **{k: Shape(k, np.array(v)) for k, v in NODES.items()},
}


@dataclass
class Fit:
    """The least squares of one expiry, and what each quote does to it."""

    values: np.ndarray
    inverse: np.ndarray
    strikes: np.ndarray
    rows: np.ndarray
    errors: np.ndarray

    def without(self, strike: float) -> np.ndarray:
        """The values had the quote at this strike not been there (Sherman and
        Morrison): the fit itself when there is none."""
        i = int(np.searchsorted(self.strikes, strike))
        if i >= len(self.strikes) or self.strikes[i] != strike:
            return self.values
        moved = self.inverse @ self.rows[i]
        return self.values - moved * self.errors[i] / (1.0 - self.rows[i] @ moved)


def fit(x: real.Expiry, shape: Shape) -> Fit | None:
    """None under five quotes in the range, the study's rule, or one more than the
    parabola needs without any of them."""
    y = np.log(x.strikes / x.forward) / math.sqrt(x.ttm)
    near = shape.used(y)
    if near.sum() < 5:
        return None
    rows, vols = shape.rows(y[near]), x.vols[near]
    inverse = np.linalg.inv(rows.T @ rows + PENALTY * shape.penalty())
    values = inverse @ (rows.T @ vols)
    return Fit(values, inverse, x.strikes[near], rows, vols - rows @ values)


# ── The surface of a close ───────────────────────────────────────────────────


def in_time(ts, values: np.ndarray, variance: np.ndarray, at) -> np.ndarray:
    """One row of values a maturity, read at others: linear in total variance for the
    columns that are vols, in time for the others, flat outside (SmileFactorCurve::at).
    """
    ts = np.asarray(ts, dtype=float)
    at = np.clip(np.atleast_1d(at), ts[0], ts[-1])
    if len(ts) == 1:
        return np.repeat(values, len(at), axis=0)
    i = np.clip(np.searchsorted(ts, at, side="right"), 1, len(ts) - 1)
    w = ((at - ts[i - 1]) / (ts[i] - ts[i - 1]))[:, None]
    straight = (1 - w) * values[i - 1] + w * values[i]
    total = (1 - w) * values[i - 1] ** 2 * ts[i - 1, None] + w * values[i] ** 2 * ts[
        i, None
    ]
    return np.where(variance, np.sqrt(total / at[:, None]), straight)


@dataclass
class Smiles:
    """The vols the contracts have on each surface of each close, kept."""

    of: un.Surfaces = field(default_factory=un.Surfaces)
    fits: dict = field(default_factory=dict)
    known: dict = field(default_factory=dict)

    def fitted(self, d: real.Day, shared: tuple[date, ...], name: str):
        key = (d.date, shared, name)
        if key not in self.fits:
            one = {}
            for e in shared:
                if (d.date, e, name) not in self.fits:
                    self.fits[(d.date, e, name)] = fit(d.expiries[e], SHAPES[name])
                f = self.fits[(d.date, e, name)]
                if f is not None:
                    one[e] = f
            self.fits[key] = one
        return self.fits[key]

    def nodes_vol(self, d, shared, line: Line, name: str) -> float | None:
        fits = self.fitted(d, shared, name)
        if not fits:
            return None
        shape, x = SHAPES[name], d.expiries[line.expiry]
        values = np.array(
            [
                f.without(line.strike) if e == line.expiry else f.values
                for e, f in fits.items()
            ]
        )
        if shape.nodes is None:
            variance = np.array([True, False, False])
        else:
            variance = np.ones(values.shape[1], dtype=bool)
            values = np.maximum(values, 0.01)
        ts = [d.expiries[e].ttm for e in fits]
        pillars = in_time(ts, values, variance, PILLARS)
        here = in_time(PILLARS, pillars, variance, x.ttm)[0]
        y = math.log(line.strike / x.forward) / math.sqrt(x.ttm)
        return float((shape.rows(y) @ here)[0])

    def smooth(self, d, line: Line) -> float | None:
        x = d.expiries[line.expiry]
        keep = x.strikes != line.strike
        if keep.sum() < 5:
            return None
        others = real.Expiry(
            x.ttm,
            x.forward,
            x.discount,
            *(
                getattr(x, f)[keep]
                for f in ("strikes", "vols", "calls", "mids", "half_spreads")
            ),
        )
        return float(un.smooth_vols(others, np.array([line.strike]))[0])

    def vols(self, d, shared, line: Line) -> dict[str, float | None]:
        key = (d.date, shared, line.expiry, line.strike)
        if key not in self.known:
            self.known[key] = {
                **{n: self.nodes_vol(d, shared, line, n) for n in CANDIDATES},
                "smooth": self.smooth(d, line),
            }
        return self.known[key]


# ── The explain ──────────────────────────────────────────────────────────────


def vol_terms(d: real.Day, line: Line, spot_move: float, move: np.ndarray):
    """Vega, vanna and volga of the open (Black, the forward moving like the spot),
    in dollars, for each of these vol moves."""
    x = d.expiries[line.expiry]
    vol, root = real.mark(x, line.strike)[0], math.sqrt(x.ttm)
    d1 = math.log(x.forward / line.strike) / (vol * root) + 0.5 * vol * root
    d2 = d1 - vol * root
    density = math.exp(-0.5 * d1 * d1) / math.sqrt(2 * math.pi)
    vega = MULTIPLIER * line.quantity * x.discount * x.forward * density * root
    vanna = -vega * d2 / (d.spot * vol * root)
    volga = vega * d1 * d2 / vol
    return vega * move + vanna * spot_move * move + 0.5 * volga * move**2


def run_book(seed: list[int], pairs: list[real.Pair], smiles: Smiles) -> dict:
    """{book: {explain: (actual, explained)}}, and the share of the line-days a
    candidate has no surface for (it then keeps the base's vol move)."""
    out = {b: {e: ([], []) for e in EXPLAINS} for b in HEDGED}
    lines_seen = without = 0
    for pair, book in zip(pairs, un.books_held(seed, pairs)):
        a, b = pair.opened, pair.closed
        held = [x for x in book if x.expiry in a.expiries and x.expiry in b.expiries]
        option, future = real.hedges(a, b)
        lines = held + [option]
        at_open, at_close = (real.side(d, lines, future) for d in (a, b))
        c0, c1 = pair.curves
        p = qm.explain_book(
            {
                "open": at_open,
                "close": at_close,
                "vol_factors": {
                    n: {"open": c0, "close": c1} for n in at_open["underlyings"]
                },
            }
        )["positions"]
        greeks = qm.value_book(at_open)["positions"]
        keys = [x.key for x in lines] + ["F"]
        actual, base = (
            np.array([p[n][f] for n in keys]) for f in ("actual", "explained")
        )
        delta = np.array([greeks[n]["dollars"]["delta_shares"] for n in keys])
        vega = np.array([greeks[n]["dollars"]["vega_dollars"] for n in keys])
        shared = tuple(
            e for e in sorted(a.expiries) if e in b.expiries and real.days_to(b, e) >= 7
        )
        # What each explain adds to the base's, position by position.
        more = np.zeros((len(keys), len(EXPLAINS)))
        for i, x in enumerate(lines):
            if x.expiry not in shared:
                continue
            was = p[x.key]["factor_vol_move"]
            v0, v1 = (smiles.vols(d, shared, x) for d in (a, b))
            moves = []
            for e in EXPLAINS[1:]:
                lines_seen += 1
                missing = v0[e] is None or v1[e] is None
                without += missing
                moves.append(was if missing else v1[e] - v0[e])
            terms = vol_terms(a, x, b.spot - a.spot, np.array([was, *moves]))
            more[i] = terms - terms[0]
        for name in HEDGED:
            q = np.ones(len(keys))
            q[-2:] = 0.0
            if name == HEDGED[1]:
                q[-2] = -(q @ vega) / vega[-2]
            q[-1] = -(q @ delta) / delta[-1]
            for k, e in enumerate(EXPLAINS):
                out[name][e][0].append(float(q @ actual))
                out[name][e][1].append(float(q @ (base + more[:, k])))
    return {"series": out, "without": without / max(lines_seen, 1)}


def study(sessions: list[date], days: dict, year: int, books: int) -> dict:
    pairs = real.pairs_of(sessions, days, date(year, 1, 1))[0][-DAYS:]
    if len(pairs) < 2:
        raise RuntimeError(f"{year}: no two consecutive sessions are stored")
    smiles, results = Smiles(), []
    worst = {b: {e: Counter() for e in EXPLAINS} for b in HEDGED}
    for k in range(books):
        r = run_book([year, k], pairs, smiles)
        one = {"without": r["without"]}
        for b in HEDGED:
            one[b] = {}
            for e in EXPLAINS:
                actual, explained = (np.array(v) for v in r["series"][b][e])
                square = (actual - explained - np.mean(actual - explained)) ** 2
                top = np.argsort(square)[::-1][:WORST]
                worst[b][e].update(pairs[i].closed.date.isoformat() for i in top)
                one[b][e] = {
                    **attribution(actual, explained),
                    "worst": float(square[top].sum() / square.sum()),
                }
        results.append(one)
    return {
        "year": year,
        "pairs": len(pairs),
        "books": results,
        # The dates among a book's five worst, and in how many books.
        "dates": {
            b: {e: worst[b][e].most_common(WORST) for e in EXPLAINS} for b in HEDGED
        },
    }


def run_year(year: int, books: int) -> dict:
    sys.path.insert(0, str(real.ROOT / "api"))
    import psycopg
    from app import db

    source = real.source_of(year)
    with psycopg.connect(db._dsn()) as conn:
        conn.read_only = True
        conn.execute("SET max_parallel_workers_per_gather = 0")
        sessions, days = real.read_days(
            conn, source, date(year - 1, 12, 15), date(year, 12, 31)
        )
    return {"source": source, **study(sessions, days, year, books)}


def _job(args: tuple[int, int]) -> dict:
    try:
        return run_year(*args)
    except Exception as exc:  # noqa: BLE001
        return {"year": args[0], "error": f"{type(exc).__name__}: {exc}"}


# ── The reading ──────────────────────────────────────────────────────────────


def within(m: dict) -> bool:
    return m["correlation"] > MIN_CORRELATION and m["distance"] < MAX_DISTANCE


def met(r: dict, book: str, explain: str) -> bool:
    keys = ("correlation", "distance")
    return within({k: un.median(r["books"], book, explain, k) for k in keys})


def verdict(years: list[dict]) -> str:
    """Section 11's rule: the fewest factors that pass on the odd years, then judged
    on the even ones, both on the delta- and vega-hedged book."""
    judged = [r for r in years if r["pairs"] >= real.MIN_DAYS]
    odd = [r for r in judged if r["year"] in CHOSEN_ON]
    even = [r for r in judged if r["year"] in JUDGED_ON]
    if not odd or not even:
        return "Not judged: a half of the years is missing."

    def passes(half: list[dict], e: str) -> bool:
        return sum(not met(r, HEDGED[1], e) for r in half) <= MISSES

    chosen = next((e for e in CANDIDATES if passes(odd, e)), None)
    if chosen is None:
        return "No candidate passes on the odd years: not repaired."
    won = passes(even, chosen)
    kept = all(met(r, HEDGED[0], chosen) for r in judged)
    return f"Chosen on the odd years: {chosen}. On the even years it " + (
        "passes" if won else "fails"
    ) + f". The delta-hedged book {'still meets' if kept else 'does NOT meet'} the " "thresholds every year. " + (
        "REPAIRED" if won and kept else "NOT REPAIRED"
    )


def report(results: list[dict]) -> str:
    out = [f"\n{r['year']} FAILED: {r['error']}" for r in results if "error" in r]
    years = [r for r in results if "error" not in r]
    if not years:
        return "\n".join(out)
    judged = [r for r in years if r["pairs"] >= real.MIN_DAYS]
    for b in HEDGED:
        out += [
            f"\n{b[0].upper() + b[1:]} book\n",
            "| Explain | Rank correlation, median | Distance, median | Unexplained / actual (sd) "
            "| Years met, odd | even | Green books |",
            "|---" * 7 + "|",
        ]
        for e in EXPLAINS:
            c, d, u = (
                np.median(
                    [un.median(r["books"], b, e, k) for r in judged] or [math.nan]
                )
                for k in ("correlation", "distance", "unexplained")
            )
            halves = [
                [met(r, b, e) for r in judged if r["year"] in half]
                for half in (CHOSEN_ON, JUDGED_ON)
            ]
            # By the thresholds: `pla_test` names a zone on exactly 250 days only.
            green = [within(x[b][e]) for r in judged for x in r["books"]]
            out.append(
                f"| {e} | {c:.3f} | {d:.3f} | {100 * u:.0f} % | "
                + " | ".join(f"{sum(h)} of {len(h)}" for h in halves)
                + f" | {sum(green)} of {len(green)} |"
            )
        out += [
            f"\n{b[0].upper() + b[1:]} book, year by year: unexplained / actual (sd), and "
            f"the share of its five worst days\n",
            "| Year | " + " | ".join(EXPLAINS) + " | Worst days, smooth (books) |",
            "|---" * (len(EXPLAINS) + 2) + "|",
        ]
        for r in years:
            cells = [
                f"{100 * un.median(r['books'], b, e, 'unexplained'):.0f} %"
                f"{'' if met(r, b, e) else ' ✗'}, "
                f"{100 * un.median(r['books'], b, e, 'worst'):.0f} %"
                for e in EXPLAINS
            ]
            days = ", ".join(f"{d} ({n})" for d, n in r["dates"][b]["smooth"][:3])
            out.append(f"| {r['year']} | " + " | ".join(cells) + f" | {days} |")
    share = max(x["without"] for r in years for x in r["books"])
    out.append(
        f"\n✗: thresholds not met. Contracts without a surface of their own at a close: "
        f"{100 * share:.1f} % at most in a book."
    )
    out.append("\n" + verdict(years))
    return "\n".join(out)


def main() -> None:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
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
            if a.json:
                Path(a.json).write_text(json.dumps(years))
    print(f"{a.books} books of {real.LINES} lines a year")
    print(report(years))


if __name__ == "__main__":
    main()
