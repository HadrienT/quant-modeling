#!/usr/bin/env python3
"""Does the daily P&L explain see the P&L of a vanilla book? (WP 40, lot 1)

A simulated market, a book of index options held over 250 business days, and
the P&L attribution test of the Basel framework (MAR32) between the actual P&L
(every position revalued at its own mark) and the explained one (the greeks of
the evening before times the moves of the risk factors, `qm.explain_book`).
Nothing here is market data: the test on real closes remains to be done.

The market is not the explain's own model, otherwise the test would prove
nothing. The marks are Heston prices whose five parameters all move from day to
day, with jumps in the spot and in the variance, plus an error on every quote.
The explain never sees any of that: it reads quoted vols, reduces them to a
level, a skew and a curvature on five constant maturities, and uses
Black-Scholes greeks.

Fixed before the first run: the parameters of `World`, the books, the baseline
error of 10 bp of vol, and the criterion, read on the delta-hedged book.

    python scripts/pnl_explain_study.py                 # 100 years, all tables
    python scripts/pnl_explain_study.py --years 8       # a quick look
    python scripts/pnl_explain_study.py --json out.json
"""

from __future__ import annotations

import argparse
import json
import math
from concurrent.futures import ProcessPoolExecutor
from dataclasses import dataclass, field
from datetime import date, timedelta

import numpy as np
import quantmodeling as qm

DAYS = 250  # the sample of MAR32: the most recent 250 trading days
MIN_CORRELATION, MAX_DISTANCE = 0.80, 0.09  # its green zone
PILLARS = [1 / 12, 0.25, 0.5, 1.0, 2.0]  # years
BASELINE_NOISE = 10.0  # bp of vol
MULTIPLIER = 100.0
TERMS = (
    "theta",
    "delta",
    "gamma",
    "vega_roll",
    "vega_level",
    "vega_skew",
    "vega_curvature",
    "vanna",
    "volga",
    "rate",
    "dividend",
)
VOL_TERMS = tuple(t for t in TERMS if t.startswith("vega")) + ("vanna", "volga")
BOOKS = ("unhedged", "delta-hedged", "delta- and vega-hedged")


# ── The market ───────────────────────────────────────────────────────────────


@dataclass
class World:
    """One path of the market, a value per business day (DAYS + 2 of them: the
    first is only there for the explain that runs on late vols)."""

    dates: list[date]
    spot: np.ndarray
    rate: np.ndarray
    dividend: np.ndarray
    heston: list[dict[str, float]]


def business_days(start: date, n: int) -> list[date]:
    out, d = [], start
    while len(out) < n:
        if d.weekday() < 5:
            out.append(d)
        d += timedelta(days=1)
    return out


def simulate(rng: np.random.Generator) -> World:
    """Orders of magnitude of an equity index, not a calibration. The variance
    diffuses with the parameters of the day; the long-run variance, the vol of
    vol, the correlation, the rate and the dividend yield are mean-reverting
    walks around their first value."""
    n, sub = DAYS + 2, 10
    dt = 1.0 / 252.0
    s, v = 5000.0, 0.03
    theta0, xi0, rho0, kappa0, r0, q0 = 0.045, 0.9, -0.72, 2.5, 0.04, 0.013
    x = np.zeros(6)  # deviations: ln theta, ln xi, rho, ln kappa, r, q
    sd = np.array([0.02, 0.02, 0.006, 0.02, 0.0005, 0.0002])
    pull = np.array([0.02, 0.05, 0.05, 0.05, 0.01, 0.05])
    spot, rate, dividend, heston = [], [], [], []
    for _ in range(n):
        h = {
            "v0": v,
            "kappa": kappa0 * math.exp(x[3]),
            "theta": theta0 * math.exp(x[0]),
            "xi": xi0 * math.exp(x[1]),
            "rho": float(np.clip(rho0 + x[2], -0.95, -0.3)),
        }
        spot.append(s)
        rate.append(r0 + x[4])
        dividend.append(q0 + x[5])
        heston.append(h)
        for _ in range(sub):
            z = rng.standard_normal(2)
            w = h["rho"] * z[0] + math.sqrt(1.0 - h["rho"] ** 2) * z[1]
            step = dt / sub
            s *= math.exp((0.06 - 0.5 * v) * step + math.sqrt(v * step) * z[0])
            v += (
                h["kappa"] * (h["theta"] - v) * step + h["xi"] * math.sqrt(v * step) * w
            )
            v = max(v, 0.004)
        if rng.random() < 4.0 * dt:  # four jumps a year, the variance up with them
            s *= math.exp(rng.normal(-0.02, 0.025))
            v += rng.exponential(0.015)
        x += -pull * x + sd * rng.standard_normal(6)
    return World(
        business_days(date(2025, 1, 2), n),
        np.array(spot),
        np.array(rate),
        np.array(dividend),
        heston,
    )


def third_friday(year: int, month: int) -> date:
    first = date(year, month, 1)
    return first + timedelta(days=(4 - first.weekday()) % 7 + 14)


def listed(d: date) -> list[date]:
    """Monthly expiries out to a year, quarterly to 27 months, a week away at
    least."""
    out = []
    for k in range(28):
        m = d.month - 1 + k
        e = third_friday(d.year + m // 12, m % 12 + 1)
        if (e - d).days >= 7 and (k <= 12 or e.month % 3 == 0):
            out.append(e)
    return out


def years(d: date, e: date) -> float:
    return (e - d).days / 365.0


# ── The book ─────────────────────────────────────────────────────────────────


@dataclass
class Line:
    key: str
    expiry: date
    strike: float
    call: bool
    quantity: float


def new_line(rng: np.random.Generator, k: int, d: date, spot: float) -> Line:
    """What an index options desk ends up with: mostly short, puts below the
    spot and calls above, 80 % to 115 % of it, expiries out to two years."""
    expiries = [e for e in listed(d) if 25 <= (e - d).days <= 730]
    strike = round(spot * rng.uniform(0.80, 1.15) / 50.0) * 50.0
    sign = -1.0 if rng.random() < 0.7 else 1.0
    return Line(
        f"L{k}",
        expiries[rng.integers(len(expiries))],
        strike,
        strike >= spot,
        sign * float(rng.integers(5, 51)),
    )


def holdings(rng: np.random.Generator, w: World, lines: int) -> list[list[Line]]:
    """The lines held from the close of each day to the next: a line is replaced
    ten days before it expires."""
    k, book, out = 0, [], []
    for d, spot in zip(w.dates[:-1], w.spot):
        book = [x for x in book if (x.expiry - d).days > 10]
        while len(book) < lines:
            book.append(new_line(rng, k, d, float(spot)))
            k += 1
        out.append(list(book))
    return out


# ── A day's marks and factors ────────────────────────────────────────────────


@dataclass
class Close:
    """What the desk sees at a close: quoted vols, and the factors it draws."""

    vols: dict[tuple[date, float], float]
    factors: dict


def close(
    rng: np.random.Generator, w: World, i: int, needed: set, noise_bp: float
) -> Close:
    """`needed`: the contracts of the book, quoted wherever the spot has gone."""
    d, s = w.dates[i], float(w.spot[i])
    r, q = float(w.rate[i]), float(w.dividend[i])
    keys = []
    for e in listed(d):
        width = 2.5 * 0.2 * math.sqrt(years(d, e))
        grid = s * np.exp(np.linspace(-width, width, 17))
        keys += [(e, k) for k in sorted({round(x / 25.0) * 25.0 for x in grid})]
    book = sorted(needed - set(keys))
    every = keys + book
    guess = 0.2
    errors = qm.heston_iv_errors(
        [k for _, k in every],
        [years(d, e) for e, _ in every],
        [guess] * len(every),
        s,
        r,
        q,
        w.heston[i],
    )["iv_errors"]
    # One draw per contract whatever the noise, so that levels are compared on
    # the same errors.
    vols = guess + np.array(errors) + noise_bp * 1e-4 * rng.standard_normal(len(every))
    # Far enough from the money, a price has no time value left above rounding,
    # hence no implied vol. Such a strike is not quoted; a contract of the book
    # that has drifted there is marked at the vol of the nearest strike that is.
    quoted = {k: v for k, v in zip(keys, vols.tolist()) if math.isfinite(v)}
    keys = [k for k in keys if k in quoted]
    for (e, k), v in zip(every, vols.tolist()):
        if (e, k) in needed and not math.isfinite(v):
            v = quoted[
                (e, min((x for y, x in keys if y == e), key=lambda x: abs(x - k)))
            ]
        if math.isfinite(v):
            quoted[(e, k)] = v
    if min(quoted.values()) < 0.02:
        raise RuntimeError(f"day {i}: a quote has no usable vol")
    slices = []
    for e in listed(d):
        strikes = [k for x, k in keys if x == e]
        t = years(d, e)
        slices.append(
            {
                "expiry": t,
                "forward": s * math.exp((r - q) * t),
                "strikes": strikes,
                "vols": [quoted[(e, k)] for k in strikes],
            }
        )
    return Close(quoted, qm.smile_factor_curve(slices, PILLARS))


# ── The explain of one day ───────────────────────────────────────────────────


def hedges(d: date, spot: float) -> tuple[Line, date]:
    """The hedge instruments: the option nearest the money three months out or
    more, and the first quarterly future a month away or more."""
    option = min(e for e in listed(d) if (e - d).days >= 85)
    future = min(e for e in listed(d) if (e - d).days >= 30 and e.month % 3 == 0)
    return Line("H", option, round(spot / 50.0) * 50.0, True, 1.0), future


def side(w: World, i: int, c: Close, lines: list[Line], future: date) -> dict:
    def instant(d: date) -> str:
        return f"{d.isoformat()}T21:00:00Z"

    positions = [
        {
            "key": x.key,
            "underlying": "IDX",
            "right": "C" if x.call else "P",
            "strike": x.strike,
            "expiry_time": instant(x.expiry),
            "multiplier": MULTIPLIER,
            "quantity": x.quantity,
            "vol": c.vols[(x.expiry, x.strike)],
        }
        for x in lines
    ]
    positions.append(
        {
            "key": "F",
            "underlying": "IDX",
            "instrument": "future",
            "expiry_time": instant(future),
            "multiplier": MULTIPLIER,
            "quantity": 1.0,
        }
    )
    return {
        "as_of": instant(w.dates[i]),
        "underlyings": {"IDX": float(w.spot[i])},
        "market": {
            "rate": float(w.rate[i]),
            "underlyings": {"IDX": {"dividend_yield": float(w.dividend[i])}},
        },
        "positions": positions,
        "grid": {"spot_shocks": [], "vol_shocks": []},
    }


@dataclass
class Series:
    """A book's daily P&L over the year."""

    actual: list[float] = field(default_factory=list)
    terms: list[list[float]] = field(default_factory=list)
    marks: list[float] = field(default_factory=list)
    # Explained on other factors than the day's: vols a day late, a flat smile.
    late: list[float] = field(default_factory=list)
    flat: list[float] = field(default_factory=list)


def run_year(
    seed: int, noise_bp: float = BASELINE_NOISE, lines: int = 30, broken: bool = False
) -> dict[str, Series]:
    """One simulated year. The three books hold the same options; the hedges are
    set at each close from value_book's greeks and held to the next. `broken`:
    also explain on wrong vol factors, for the test to catch."""
    market_rng, book_rng, noise_rng = (
        np.random.default_rng([seed, k]) for k in range(3)
    )
    w = simulate(market_rng)
    held = holdings(book_rng, w, lines)
    out = {b: Series() for b in BOOKS}
    days = [(*hedges(w.dates[i], float(w.spot[i])),) for i in range(DAYS + 1)]

    def contracts(i: int) -> set:
        return {(x.expiry, x.strike) for x in held[i] + [days[i][0]]}

    closes = []
    for i in range(DAYS + 2):
        needed = (contracts(i) if i <= DAYS else set()) | (
            contracts(i - 1) if i else set()
        )
        closes.append(close(noise_rng, w, i, needed, noise_bp))

    for i in range(1, DAYS + 1):
        option, future = days[i]
        lines_i = held[i] + [option]
        opened = side(w, i, closes[i], lines_i, future)
        request = {
            "open": opened,
            "close": side(w, i + 1, closes[i + 1], lines_i, future),
            "vol_factors": {
                "IDX": {"open": closes[i].factors, "close": closes[i + 1].factors}
            },
        }
        explained = qm.explain_book(request)["positions"]
        greeks = qm.value_book(opened)["positions"]
        keys = [x.key for x in lines_i] + ["F"]
        actual = np.array([explained[k]["actual"] for k in keys])
        terms = np.array([[explained[k]["terms"][t] for t in TERMS] for k in keys])
        marks = np.array([explained[k]["unexplained_marks"] for k in keys])
        delta = np.array([greeks[k]["dollars"]["delta_shares"] for k in keys])
        vega = np.array([greeks[k]["dollars"]["vega_dollars"] for k in keys])
        if broken:
            idx = request["vol_factors"]
            # The vol factors of the evening before, at both ends.
            idx["IDX"] = {"open": closes[i - 1].factors, "close": closes[i].factors}
            stale = qm.explain_book(request)["positions"]
            stale_total = np.array([stale[k]["explained"] for k in keys])
            # No smile at all: the level alone, for every strike.
            zero = [0.0] * len(PILLARS)
            idx["IDX"] = {
                end: {**closes[k].factors, "skew": zero, "curvature": zero}
                for end, k in (("open", i), ("close", i + 1))
            }
            flat = qm.explain_book(request)["positions"]
            flat_total = np.array([flat[k]["explained"] for k in keys])
        weights = np.ones(len(keys))  # of each contract, as quantities of its line
        weights[-2:] = 0.0
        for b in BOOKS:
            x = weights.copy()
            if b == "delta- and vega-hedged":
                x[-2] = -(x @ vega) / vega[-2]
            if b != "unhedged":
                x[-1] = -(x @ delta) / delta[-1]
            out[b].actual.append(float(x @ actual))
            out[b].terms.append((x @ terms).tolist())
            out[b].marks.append(float(x @ marks))
            if broken:
                out[b].late.append(float(x @ stale_total))
                out[b].flat.append(float(x @ flat_total))
    return out


# ── The test ─────────────────────────────────────────────────────────────────


def attribution(actual, explained) -> dict:
    """The two metrics of MAR32, by the backtest engine that owns them."""
    import quantbacktest

    a, e = np.asarray(actual, dtype=float), np.asarray(explained, dtype=float)
    t = quantbacktest.pla_test(a, e)
    return {
        "correlation": t["spearman"],
        "distance": t["kolmogorov_smirnov"],
        "zone": t["zone"],
        "unexplained": float(np.std(a - e) / np.std(a)),
    }


def explained_without(s: Series, *dropped: str) -> np.ndarray:
    keep = [k for k, t in enumerate(TERMS) if t not in dropped]
    return np.array(s.terms)[:, keep].sum(axis=1)


def variants(s: Series) -> dict[str, dict]:
    """The explain, and broken ones the test should catch."""
    out = {
        "full": attribution(s.actual, explained_without(s)),
        "no vol terms": attribution(s.actual, explained_without(s, *VOL_TERMS)),
        "no gamma": attribution(s.actual, explained_without(s, "gamma")),
        "no theta": attribution(s.actual, explained_without(s, "theta")),
        "no moves of skew and curvature": attribution(
            s.actual, explained_without(s, "vega_skew", "vega_curvature")
        ),
    }
    if s.late:
        out["no smile"] = attribution(s.actual, s.flat)
        out["vols a day late"] = attribution(s.actual, s.late)
    return out


def _job(args: tuple[int, float, bool]) -> tuple[int, float, dict]:
    seed, noise, broken = args
    series = run_year(seed, noise, broken=broken)
    summary = {}
    for b, s in series.items():
        terms = np.array(s.terms)
        summary[b] = {
            "variants": (
                variants(s)
                if broken
                else {"full": attribution(s.actual, explained_without(s))}
            ),
            "sd": float(np.std(s.actual)),
            "term_sd": dict(zip(TERMS, np.std(terms, axis=0).tolist())),
            "unexplained_marks_sd": float(np.std(s.marks)),
            "unexplained_sd": float(np.std(np.array(s.actual) - terms.sum(axis=1))),
        }
    return seed, noise, summary


def rank_correlation(a, b) -> float:
    ranks = [np.argsort(np.argsort(x)) for x in (a, b)]
    return float(np.corrcoef(*ranks)[0, 1])


def wilson(k: int, n: int) -> tuple[float, float]:
    z, p = 1.959964, k / n
    c, h = p + z * z / (2 * n), z * math.sqrt(p * (1 - p) / n + z * z / (4 * n * n))
    return (c - h) / (1 + z * z / n), (c + h) / (1 + z * z / n)


def row(name: str, results: list[dict]) -> str:
    c = np.array([r["correlation"] for r in results])
    d = np.array([r["distance"] for r in results])
    u = np.array([r["unexplained"] for r in results])
    green = sum(r["zone"] == "green" for r in results)
    lo, hi = wilson(green, len(results))
    return (
        f"| {name} | {np.median(c):.3f} | {c.min():.3f} | {np.median(d):.3f} | {d.max():.3f} "
        f"| {100 * np.median(u):.0f} % | {green} of {len(results)} ({100 * lo:.0f} to {100 * hi:.0f} %) |"
    )


HEAD = (
    "| {} | Rank correlation, median | lowest | Distance, median | highest | Unexplained / actual (sd) | Green years (95 %) |\n"
    "|---|---|---|---|---|---|---|"
)


def main() -> None:
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument(
        "--years", type=int, default=100, help="simulated years at the baseline"
    )
    ap.add_argument(
        "--noise",
        type=float,
        nargs="*",
        default=[0.0, 20.0, 40.0, 80.0],
        help="other mark errors, bp of vol",
    )
    ap.add_argument(
        "--noise-years",
        type=int,
        default=None,
        help="years per other mark error (a fifth of --years)",
    )
    ap.add_argument("--workers", type=int, default=4)
    ap.add_argument("--json", help="write every year's figures here")
    a = ap.parse_args()
    fewer = a.noise_years or max(a.years // 5, 1)
    jobs = [(s, BASELINE_NOISE, True) for s in range(1, a.years + 1)]
    jobs += [(s, x, False) for x in a.noise for s in range(1, fewer + 1)]
    with ProcessPoolExecutor(a.workers) as pool:
        results = list(pool.map(_job, jobs))
    if a.json:
        with open(a.json, "w") as f:
            json.dump(
                [{"seed": s, "noise_bp": x, "books": r} for s, x, r in results], f
            )

    base = [r for (_, _, broken), (_, _, r) in zip(jobs, results) if broken]
    print(
        f"\nBaseline: {len(base)} years of {DAYS} days, marks {BASELINE_NOISE:g} bp of vol off\n"
    )
    print(HEAD.format("Book"))
    for b in BOOKS:
        print(row(b, [r[b]["variants"]["full"] for r in base]))
    for b in BOOKS[1:]:
        print(f"\nBroken explains, {b} book\n")
        print(HEAD.format("Explain"))
        for v in base[0][b]["variants"]:
            print(row(v, [r[b]["variants"][v] for r in base]))
    print("\nWhat goes with a year that is not green\n")
    print(
        "| Book | sd of the actual P&L, median (kUSD) | in the years not green | Years with an sd in or below that range: green "
        "| sd of the unexplained, median (kUSD) | in the years not green | Rank correlation over the years of the test's "
        "correlation with the sd of the actual | with the sd of the unexplained |\n"
        + "|---" * 8
        + "|"
    )
    for b in BOOKS[1:]:
        full = [r[b]["variants"]["full"] for r in base]
        corr = [x["correlation"] for x in full]
        failed = np.array([x["zone"] != "green" for x in full])
        sd, un = (
            np.array([r[b][k] for r in base]) / 1e3 for k in ("sd", "unexplained_sd")
        )
        cells = ["none", "none", "none"]
        if failed.any():
            below = sd <= sd[failed].max()
            cells = [
                f"{sd[failed].min():.0f} to {sd[failed].max():.0f}",
                f"{(below & ~failed).sum()} of {below.sum()}",
                f"{un[failed].min():.0f} to {un[failed].max():.0f}",
            ]
        print(
            f"| {b} | {np.median(sd):.0f} | {cells[0]} | {cells[1]} | {np.median(un):.0f} | {cells[2]} "
            f"| {rank_correlation(corr, sd):.2f} | {rank_correlation(corr, un):.2f} |"
        )
    print(f"\nError of the marks ({fewer} years each)\n")
    print(HEAD.format("Book, error"))
    for b in BOOKS[1:]:
        for x in sorted({*a.noise, BASELINE_NOISE}):
            rs = [
                r[b]["variants"]["full"]
                for (s, n, r) in results
                if n == x and s <= fewer
            ]
            print(row(f"{b}, {x:g} bp", rs))
    print(
        "\nSize of each term: its daily sd over the sd of the actual P&L, median of the years\n"
    )
    print("| Term | " + " | ".join(BOOKS) + " |\n|---|" + "---|" * len(BOOKS))
    for t in TERMS + ("unexplained", "of which marks"):

        def size(r: dict) -> float:
            sd = {
                "unexplained": r["unexplained_sd"],
                "of which marks": r["unexplained_marks_sd"],
            }
            return (sd[t] if t in sd else r["term_sd"][t]) / r["sd"]

        print(
            f"| {t} | "
            + " | ".join(f"{np.median([size(r[b]) for r in base]):.3f}" for b in BOOKS)
            + " |"
        )


if __name__ == "__main__":
    main()
