#!/usr/bin/env python3
"""What the unexplained P&L of `pnl_explain_real.py` is made of (WP 40 section 9, #929).

On the real closes of S&P 500 options, a third of the P&L of the delta-hedged books
is unexplained, and more than half of it once their vega is hedged. Nearly all of it
is the move of a contract's own vol away from the vol the factors give it. Is that
gap an error of the quotes, or a move of the surface the factors do not follow?

**An error goes away, a move stays.** Let u be a contract's vol less the factors'
vol, at a fixed strike and expiry, and U the book's sum of vega x u. If u is an
error drawn afresh at each close, the change of U over two days has the variance of
its change over one; if u wanders, twice that. So with V(h) the mean square of the
change over h days, the contracts and the weights held,

    transitory share = (h V(1) - V(h)) / ((h - 1) V(1))

is 1 for errors and 0 for moves that stay. It sees an error shared by neighbouring
strikes, or by a whole expiry, which `mark_errors` does not. It cannot tell an error
that lasts for weeks from a move, nor a real move undone the next day from an error.

**Where the gap is.** Between the factors' vol and the contract's own, two
smoother surfaces, each drawn from the quotes of its close alone:

    base    the study's factors: a parabola an expiry, read at five constant maturities
    expiry  the same parabolas, each at its own expiry
    smooth  a local parabola in strike on each expiry (`smooth_vols`)
    own     the contract's stored vol

`maturity` is expiry - base (what five maturities miss), `strike` smooth - expiry
(what a parabola misses), `local` own - smooth. Each has its share of the variance
(covariance with the whole, so the three sum to one) and its transitory share.

**Would better factors or better marks do?** The attribution test again, on
the same books: explained with the vols of `expiry` or `smooth` in place of `base`,
and with the contracts marked on `smooth`. To first order in the vol: the vega of the
open times the difference.

The books, the closes and the filters are those of `pnl_explain_real.py`, imported.
It prints aggregates only. Read only, one connection a worker:

    PGHOST=... nice -n 15 python scripts/pnl_unexplained_real.py --json out.json
"""

from __future__ import annotations

import argparse
import json
import math
import sys
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass, field
from datetime import date, timedelta
from pathlib import Path

import numpy as np
import quantmodeling as qm

sys.path.insert(0, str(Path(__file__).resolve().parent))

import pnl_explain_real as real  # noqa: E402
from pnl_explain_study import (  # noqa: E402
    BOOKS,
    DAYS,
    MAX_DISTANCE,
    MIN_CORRELATION,
    MULTIPLIER,
    PILLARS,
    Line,
    attribution,
)

HORIZONS = (2, 5)
HEDGED = BOOKS[1:]
PARTS = ("maturity", "strike", "local")
WHOLE = "whole"
FORWARDS = "forwards"
EXPLAINS = (
    "base",
    "expiry",
    "smooth",
    "base, smooth marks",
    "expiry, smooth marks",
)
# The reading, fixed before the run on the database (WP 40 section 9).
ERRORS_FROM, MOVES_UNTIL = 2.0 / 3.0, 1.0 / 3.0


# ── The surfaces of a close ──────────────────────────────────────────────────


def smooth_vols(x: real.Expiry, strikes: np.ndarray) -> np.ndarray:
    """A local parabola in ln K at each strike, with tricube weights, over 0.15
    sqrt(T) on each side or the ninth nearest quote, whichever is further. The
    quote at the strike itself counts, with the others."""
    k = np.log(x.strikes)
    out = np.empty(len(strikes))
    for i, at in enumerate(np.log(strikes)):
        distance = np.abs(k - at)
        reach = max(
            0.15 * math.sqrt(x.ttm),
            1.001 * float(np.sort(distance)[min(8, len(k) - 1)]),
        )
        near = distance < reach
        w = (1.0 - (distance[near] / reach) ** 3) ** 3
        basis = np.vander((k[near] - at) / reach, 3, increasing=True)
        root = np.sqrt(w)
        fit = np.linalg.lstsq(basis * root[:, None], x.vols[near] * root, rcond=None)
        out[i] = fit[0][0]
    return out


def parabola(d: real.Day, e: date) -> tuple[float, float, float] | None:
    """The study's parabola on one expiry, on the study's strikes; None under five."""
    c = real.factors(d, [e])
    # One expiry only: the same factors at every pillar.
    return (c["level"][0], c["skew"][0], c["curvature"][0]) if c else None


def curve_at(c: dict, t: float) -> tuple[float, float, float]:
    """SmileFactorCurve::at (market/smile_factors.cpp)."""
    ts, level, skew, curvature = (
        c[k] for k in ("expiries", "level", "skew", "curvature")
    )
    if t <= ts[0]:
        return level[0], skew[0], curvature[0]
    if t >= ts[-1]:
        return level[-1], skew[-1], curvature[-1]
    i = int(np.searchsorted(ts, t, side="right"))
    w = (t - ts[i - 1]) / (ts[i] - ts[i - 1])
    v = (1 - w) * level[i - 1] ** 2 * ts[i - 1] + w * level[i] ** 2 * ts[i]
    return (
        math.sqrt(v / t),
        skew[i - 1] + w * (skew[i] - skew[i - 1]),
        curvature[i - 1] + w * (curvature[i] - curvature[i - 1]),
    )


def read(f: tuple[float, float, float], x: real.Expiry, strike: float) -> float:
    y = math.log(strike / x.forward) / math.sqrt(x.ttm)
    return f[0] + y * (f[1] + y * f[2])


@dataclass
class Surfaces:
    """The vols a contract has on the surfaces of each close, kept."""

    parabolas: dict = field(default_factory=dict)
    smooth: dict = field(default_factory=dict)
    curves: dict = field(default_factory=dict)

    def parabola(self, d: real.Day, e: date):
        key = (d.date, e)
        if key not in self.parabolas:
            self.parabolas[key] = parabola(d, e)
        return self.parabolas[key]

    def curve(self, d: real.Day, shared: tuple[date, ...]) -> dict | None:
        key = (d.date, shared)
        if key not in self.curves:
            self.curves[key] = real.factors(d, list(shared))
        return self.curves[key]

    def smoothed(self, d: real.Day, e: date, strike: float) -> float:
        key = (d.date, e, strike)
        if key not in self.smooth:
            self.smooth[key] = float(smooth_vols(d.expiries[e], np.array([strike]))[0])
        return self.smooth[key]

    def vols(self, d: real.Day, shared: tuple[date, ...], line: Line) -> np.ndarray:
        """base, expiry, smooth, own. An expiry without a parabola of its own is
        read off the factors."""
        x = d.expiries[line.expiry]
        base = read(curve_at(self.curve(d, shared), x.ttm), x, line.strike)
        own = self.parabola(d, line.expiry)
        return np.array(
            [
                base,
                read(own, x, line.strike) if own else base,
                self.smoothed(d, line.expiry, line.strike),
                real.mark(x, line.strike)[0],
            ]
        )


def parts(vols: np.ndarray) -> np.ndarray:
    """maturity, strike, local and their sum, of (..., 4) vols."""
    steps = np.diff(vols, axis=-1)
    return np.concatenate([steps, steps.sum(axis=-1, keepdims=True)], axis=-1)


# ── What stays and what goes ─────────────────────────────────────────────────


def black_greeks(d: real.Day, line: Line) -> tuple[float, float]:
    """Dollars per 1.00 of vol, and per 1.00 of ln F at a fixed discount and vol."""
    x = d.expiries[line.expiry]
    vol = real.mark(x, line.strike)[0]
    sd = vol * math.sqrt(x.ttm)
    d1 = math.log(x.forward / line.strike) / sd + 0.5 * sd
    size = MULTIPLIER * line.quantity * x.discount * x.forward
    density = math.exp(-0.5 * d1 * d1) / math.sqrt(2 * math.pi)
    cdf = 0.5 * math.erfc(-d1 / math.sqrt(2.0))
    return (
        size * density * math.sqrt(x.ttm),
        size * (cdf if line.call else cdf - 1.0),
    )


@dataclass
class Windows:
    """The changes of a book's sums over the days of each window: one row a
    window, one column a day, for each part."""

    changes: dict[str, list[np.ndarray]] = field(default_factory=dict)

    def add(self, name: str, daily: np.ndarray) -> None:
        self.changes.setdefault(name, []).append(daily)


def transitory(changes: np.ndarray) -> float:
    """(h V(1) - V(h)) / ((h - 1) V(1)), of (windows, h) daily changes."""
    h = changes.shape[1]
    one = float(np.mean(changes**2))
    several = float(np.mean(changes.sum(axis=1) ** 2))
    return (h * one - several) / ((h - 1) * one) if one > 0.0 else math.nan


def transitory_by_rank(changes: np.ndarray) -> float:
    """The same over two days, -2 x the correlation of the two changes, by ranks:
    no single day weighs on it."""
    a, b = (np.argsort(np.argsort(v)) for v in changes.T)
    return -2.0 * float(np.corrcoef(a, b)[0, 1])


def window(
    closes: list[real.Day], book: list[Line], surfaces: Surfaces, out: dict
) -> tuple[float, float]:
    """Adds what the books' sums do over these consecutive closes, the contracts
    and the weights of the first held. Only the contracts quoted at every one count.
    Returns their share of the book's vega: used, all (absolute values)."""
    a, last = closes[0], closes[-1]
    shared = tuple(
        e
        for e in sorted(a.expiries)
        if all(e in d.expiries for d in closes) and real.days_to(last, e) >= 7
    )
    option = next((e for e in shared if real.days_to(a, e) >= 85), None)
    future = next(
        (e for e in shared if real.days_to(a, e) >= 30 and e.month % 3 == 0), None
    )
    every = sum(abs(black_greeks(a, x)[0]) for x in book if x.expiry in a.expiries)
    if option is None or future is None:
        return 0.0, every
    if any(surfaces.curve(d, shared) is None for d in closes):
        return 0.0, every

    def quoted(line: Line) -> bool:
        return line.expiry in shared and all(
            real.mark(d.expiries[line.expiry], line.strike)[1] is not None
            for d in closes
        )

    held = [x for x in book if quoted(x)]
    # The hedge: the strike nearest the money among those quoted all along.
    strikes = a.expiries[option].strikes
    near = strikes[np.argsort(np.abs(strikes - a.spot))][:20].tolist()
    hedge = next(
        (h for k in near if quoted(h := Line("H", option, k, True, 1.0))), None
    )
    if not held or hedge is None:
        return 0.0, every
    lines = held + [hedge]
    greeks = np.array([black_greeks(a, x) for x in lines])
    u = np.array([[parts(surfaces.vols(d, shared, x)) for x in lines] for d in closes])
    carry = np.array(
        [
            [
                math.log(d.expiries[e].forward / d.spot)
                for e in [x.expiry for x in lines]
            ]
            for d in closes
        ]
    )
    ahead = np.array([math.log(d.expiries[future].forward / d.spot) for d in closes])
    for b in HEDGED:
        q = np.ones(len(lines))
        q[-1] = -(greeks[:-1, 0].sum()) / greeks[-1, 0] if b == HEDGED[1] else 0.0
        sums = np.einsum("i,tic->tc", q * greeks[:, 0], u)
        for name, column in zip((*PARTS, WHOLE), np.diff(sums, axis=0).T):
            out[b].add(name, column)
        # The delta is hedged with the forward of another expiry.
        slope = q * greeks[:, 1]
        out[b].add(FORWARDS, np.diff(carry @ slope - ahead * slope.sum()))
    return float(np.abs(greeks[:-1, 0]).sum()), every


# ── The books ────────────────────────────────────────────────────────────────


def books_held(seed: list[int], pairs: list[real.Pair]) -> list[list[Line]]:
    """The book at the open of each pair: `pnl_explain_real.run_book`'s."""
    rng = np.random.default_rng(seed)
    book, k, out = [], 0, []
    for pair in pairs:
        book = [x for x in book if real.days_to(pair.opened, x.expiry) > 10]
        while len(book) < real.LINES:
            book.append(real.new_line(rng, k, pair.opened))
            k += 1
        out.append(list(book))
    return out


def persistence(
    sessions: list[date], days: dict, pairs: list[real.Pair], books, surfaces
) -> dict:
    """For each horizon and hedged book: the variance shares and transitory shares."""
    place = {d: i for i, d in enumerate(sessions)}
    result = {}
    for h in HORIZONS:
        out = {b: Windows() for b in HEDGED}
        used = every = 0.0
        for pair, book in zip(pairs, books):
            i = place[pair.opened.date]
            dates = sessions[i : i + h + 1]
            if len(dates) <= h or not all(d in days for d in dates):
                continue
            lines = [x for x in book if (x.expiry - dates[-1]).days > 10]
            u, v = window([days[d] for d in dates], lines, surfaces, out)
            used, every = used + u, every + v
        summary = {}
        for b, w in out.items():
            changes = {k: np.array(v) for k, v in w.changes.items()}
            if not changes:
                continue
            whole = changes[WHOLE]
            summary[b] = {
                "windows": len(whole),
                "share": {
                    p: float(np.sum(changes[p] * whole) / np.sum(whole**2))
                    for p in PARTS
                },
                "transitory": {k: transitory(v) for k, v in changes.items()},
            }
            if h == 2:
                summary[b]["by_rank"] = {
                    k: transitory_by_rank(v) for k, v in changes.items()
                }
        result[str(h)] = {"covered": used / every if every else math.nan, **summary}
    return result


def explains(pairs: list[real.Pair], books, surfaces: Surfaces) -> dict:
    """The attribution test, on each explain: {book: {explain: metrics}}."""
    series = {b: {e: ([], []) for e in EXPLAINS} for b in HEDGED}
    whole = {b: ([], []) for b in HEDGED}  # the library's gap, and the one here
    for pair, book in zip(pairs, books):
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
        actual, explained, marks = (
            np.array([p[n][f] for n in keys])
            for f in ("actual", "explained", "unexplained_marks")
        )
        delta = np.array([greeks[n]["dollars"]["delta_shares"] for n in keys])
        vega = np.array([greeks[n]["dollars"]["vega_dollars"] for n in keys])
        shared = tuple(
            e for e in sorted(a.expiries) if e in b.expiries and real.days_to(b, e) >= 7
        )
        gap = np.zeros((len(keys), 4))  # the change of each part, the future's nil
        for i, x in enumerate(lines):
            if x.expiry in shared:
                gap[i] = parts(surfaces.vols(b, shared, x)) - parts(
                    surfaces.vols(a, shared, x)
                )
        dollars = 100.0 * vega[:, None] * gap  # vega_dollars is for one vol point
        for name in HEDGED:
            q = np.ones(len(keys))
            q[-2:] = 0.0
            if name == HEDGED[1]:
                q[-2] = -(q @ vega) / vega[-2]
            q[-1] = -(q @ delta) / delta[-1]
            maturity, strike, local, every = q @ dollars
            act, exp = float(q @ actual), float(q @ explained)
            for e, move, less in (
                ("base", 0.0, 0.0),
                ("expiry", maturity, 0.0),
                ("smooth", maturity + strike, 0.0),
                ("base, smooth marks", 0.0, local),
                ("expiry, smooth marks", maturity, local),
            ):
                series[name][e][0].append(act - less)
                series[name][e][1].append(exp + move)
            whole[name][0].append(float(q @ marks))
            whole[name][1].append(every)
    out = {}
    for b in HEDGED:
        out[b] = {e: attribution(*series[b][e]) for e in EXPLAINS}
        out[b]["first order"] = float(np.corrcoef(*whole[b])[0, 1])
    return out


# ── A year ───────────────────────────────────────────────────────────────────


def study(sessions: list[date], days: dict, year: int, books: int) -> dict:
    pairs = real.pairs_of(sessions, days, date(year, 1, 1))[0][-DAYS:]
    if len(pairs) < 2:
        raise RuntimeError(f"{year}: no two consecutive sessions are stored")
    surfaces, results = Surfaces(), []
    for b in range(books):
        held = books_held([year, b], pairs)
        results.append(
            {
                "persistence": persistence(sessions, days, pairs, held, surfaces),
                "explains": explains(pairs, held, surfaces),
            }
        )
    return {"year": year, "pairs": len(pairs), "books": results}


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


# ── The tables ───────────────────────────────────────────────────────────────


def median(results: list[dict], *path: str) -> float:
    """Over the books of a year; NaN when none has it."""
    values = []
    for r in results:
        for k in path:
            r = r.get(k, {}) if isinstance(r, dict) else {}
        if isinstance(r, float) and math.isfinite(r):
            values.append(r)
    return float(np.median(values)) if values else math.nan


def reading(share: float) -> str:
    if not math.isfinite(share):
        return "not measured"
    if share >= ERRORS_FROM:
        return "errors"
    return "moves" if share <= MOVES_UNTIL else "both"


def middle(values: list[float]) -> str:
    v = [x for x in values if math.isfinite(x)]
    if not v:
        return "not measured"
    return f"{np.median(v):.2f} ({min(v):.2f} to {max(v):.2f})"


def report(results: list[dict]) -> str:
    out = [f"\n{r['year']} FAILED: {r['error']}" for r in results if "error" in r]
    years = [r for r in results if "error" not in r]
    if not years:
        return "\n".join(out)
    for b in HEDGED:

        def at(r: dict, h: int, *path: str) -> float:
            return median(r["books"], "persistence", str(h), *path)

        out += [
            f"\n{b[0].upper() + b[1:]} book: the vol gap, year by year (medians of the books)\n",
            "| Year | Quoted throughout, 2 and 5 days | Share: maturity | strike | local "
            "| Transitory, 2 days | by ranks | 5 days | maturity | strike | local "
            "| Forwards, 2 days | Reading |",
            "|---" * 13 + "|",
        ]
        for r in years:
            whole = at(r, 2, b, "transitory", WHOLE)
            out.append(
                f"| {r['year']} | {100 * at(r, 2, 'covered'):.0f} %, {100 * at(r, 5, 'covered'):.0f} % | "
                + " | ".join(f"{at(r, 2, b, 'share', p):.2f}" for p in PARTS)
                + f" | {whole:.2f} | {at(r, 2, b, 'by_rank', WHOLE):.2f} "
                f"| {at(r, 5, b, 'transitory', WHOLE):.2f} | "
                + " | ".join(f"{at(r, 2, b, 'transitory', p):.2f}" for p in PARTS)
                + f" | {at(r, 2, b, 'transitory', FORWARDS):.2f} | {reading(whole)} |"
            )
        of = {
            "two days": [at(r, 2, b, "transitory", WHOLE) for r in years],
            "by ranks": [at(r, 2, b, "by_rank", WHOLE) for r in years],
            "five days": [at(r, 5, b, "transitory", WHOLE) for r in years],
        }
        said = {k: reading(float(np.nanmedian(v))) for k, v in of.items()}
        out.append(
            "\nTransitory share, median year (lowest to highest): "
            + "; ".join(f"{k} {middle(v)}" for k, v in of.items())
        )
        out.append(
            f"Reading: {said['two days']}"
            + (
                ""
                if len(set(said.values())) == 1
                else " (fragile: "
                + ", ".join(f"{k} {v}" for k, v in said.items())
                + ")"
            )
        )
        judged = [r for r in years if r["pairs"] >= real.MIN_DAYS]
        out += [
            f"\n{b[0].upper() + b[1:]} book: the attribution test on other factors and other marks\n",
            "| Explain | Rank correlation, median | Distance, median | Unexplained / actual (sd) | Years met |",
            "|---|---|---|---|---|",
        ]
        for e in EXPLAINS:
            values = [
                [median(r["books"], "explains", b, e, k) for r in judged]
                for k in ("correlation", "distance", "unexplained")
            ]
            met = sum(
                c > MIN_CORRELATION and d < MAX_DISTANCE for c, d in zip(*values[:2])
            )
            c, d, u = (float(np.median(v)) if v else math.nan for v in values)
            out.append(
                f"| {e} | {c:.3f} | {d:.3f} | {100 * u:.0f} % | {met} of {len(judged)} |"
            )
        out.append(
            "\nThe gap here against the library's `unexplained_marks`, correlation: "
            + middle([median(r["books"], "explains", b, "first order") for r in years])
        )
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
