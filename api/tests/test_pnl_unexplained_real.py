"""What the unexplained P&L is made of (scripts/pnl_unexplained_real.py, WP 40, #929),
on closes made here, where the answer is known: no database, no market data."""

import importlib.util
import math
import sys
from pathlib import Path

import numpy as np
import pytest
import quantmodeling as qm

from test_pnl_explain_real import black, market, real

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "pnl_unexplained_real.py"
spec = importlib.util.spec_from_file_location("pnl_unexplained_real", SCRIPT)
un = importlib.util.module_from_spec(spec)
sys.modules["pnl_unexplained_real"] = un
spec.loader.exec_module(un)

DELTA, VEGA = un.HEDGED


def world(kind, n=250):
    """The market of the explain's tests, with one more thing in every vol."""
    sessions, days = market(n, 1.0, seed=5)
    rng = np.random.default_rng(99)
    walk = {}
    for d in sessions:
        for e, x in days[d].expiries.items():
            if kind == "quote errors":
                x.vols = x.vols + 0.004 * rng.standard_normal(len(x.vols))
            elif kind == "errors an expiry shares":
                x.vols = x.vols + 0.003 * rng.standard_normal()
            else:
                # Back by 2 % a day, so that a year keeps every vol positive.
                walk[e] = 0.98 * walk.get(e, 0.0) + 0.002 * rng.standard_normal()
                x.vols = x.vols + walk[e]
            sd = x.vols * math.sqrt(x.ttm)
            x.mids = black(x.forward, x.strikes, sd, x.discount, x.calls)
    return sessions, days


@pytest.mark.parametrize(
    "kind, says, part, better",
    [
        ("quote errors", "errors", "local", "base, smooth marks"),
        ("errors an expiry shares", "errors", "maturity", "expiry"),
        ("moves of an expiry", "moves", "maturity", "expiry"),
    ],
)
def test_a_known_cause_is_found(kind, says, part, better):
    r = un.study(*world(kind), 2021, books=2)
    for b in (DELTA, VEGA):

        def at(*path):
            return un.median(r["books"], "persistence", *path)

        for h in ("2", "5"):
            assert un.reading(at(h, b, "transitory", un.WHOLE)) == says
            shares = {p: at(h, b, "share", p) for p in un.PARTS}
            assert sum(shares.values()) == pytest.approx(1.0)
            assert max(shares, key=shares.get) == part
        assert un.reading(at("2", b, "by_rank", un.WHOLE)) == says
    base, other = (
        un.median(r["books"], "explains", DELTA, e, "unexplained")
        for e in ("base", better)
    )
    assert base > 0.2 and other < 0.75 * base
    r["pairs"] = real.MIN_DAYS
    text = un.report([r, {"year": 2020, "error": "no data"}])
    assert "2020 FAILED: no data" in text and f"Reading: {says}\n" in text


def test_the_base_explain_is_the_study_s():
    """Same books, same hedges, same figures as pnl_explain_real.py; and the gap
    followed here is the library's unexplained_marks."""
    sessions, days = market(40, 20.0, seed=2)
    pairs = real.pairs_of(sessions, days, sessions[0])[0]
    books = un.books_held([2021, 0], pairs)
    theirs, _ = real.run_book([2021, 0], pairs)
    ours = un.explains(pairs, books, un.Surfaces())
    for b in un.HEDGED:
        s = theirs[b]
        full = un.attribution(s.actual, np.sum(s.terms, axis=1))
        for k in ("correlation", "distance", "unexplained"):
            assert ours[b]["base"][k] == pytest.approx(full[k], abs=1e-9)
        assert ours[b]["first order"] > 0.98


def test_the_surfaces_and_greeks_are_the_library_s():
    sessions, days = market(1, 0.0)
    d = days[sessions[0]]
    e = [x for x in d.expiries if real.days_to(d, x) > 60][1]
    x = d.expiries[e]
    curve = real.factors(d, list(d.expiries))
    finer = [0.05, 0.1, 0.3, 0.7, 1.4, 2.5]
    slices = [
        {"expiry": t, "forward": 1.0, "strikes": k.tolist(), "vols": v.tolist()}
        for t, l, s, c in zip(
            *(curve[n] for n in ("expiries", "level", "skew", "curvature"))
        )
        for y in [np.linspace(-0.3, 0.3, 7)]
        for k, v in [(np.exp(y * math.sqrt(t)), l + s * y + c * y * y)]
    ]
    there = qm.smile_factor_curve(slices, finer)
    for i, t in enumerate(finer):
        want = [there[n][i] for n in ("level", "skew", "curvature")]
        assert un.curve_at(curve, t) == pytest.approx(want, abs=1e-10)

    lines = [
        real.Line(str(k), e, float(k), bool(c), 2.0)
        for k, c in zip(x.strikes[::8], x.calls[::8])
    ]
    priced = qm.value_book(real.side(d, lines, e))["positions"]
    for line in lines:
        vega, slope = un.black_greeks(d, line)
        dollars = priced[line.key]["dollars"]
        assert vega == pytest.approx(100.0 * dollars["vega_dollars"], rel=1e-6)
        assert slope == pytest.approx(dollars["delta_dollars"], rel=1e-6)


def test_smoothing_keeps_a_smile_and_drops_an_error():
    sessions, days = market(1, 0.0)
    d = days[sessions[0]]
    for x in list(d.expiries.values())[2:]:
        assert np.max(np.abs(un.smooth_vols(x, x.strikes) - x.vols)) < 3e-4
        i = len(x.strikes) // 2
        clean = x.vols[i]
        x.vols[i] += 0.01
        assert abs(un.smooth_vols(x, x.strikes[i : i + 1])[0] - clean) < 5e-3


def test_the_transitory_share():
    rng = np.random.default_rng(1)
    error, move = rng.standard_normal((2, 40000, 6))
    for h in un.HORIZONS:
        errors, moves = np.diff(error[:, : h + 1], axis=1), move[:, :h]
        assert un.transitory(errors) == pytest.approx(1.0, abs=0.03)
        assert un.transitory(moves) == pytest.approx(0.0, abs=0.03)
        # Half the variance of a day each.
        assert un.transitory(errors / math.sqrt(2) + moves) == pytest.approx(
            0.5, abs=0.03
        )
    # -2 x a rank correlation, slightly under it for normal changes.
    assert un.transitory_by_rank(np.diff(error[:, :3], axis=1)) == pytest.approx(
        0.96, abs=0.03
    )
    assert un.transitory_by_rank(move[:, :2]) == pytest.approx(0.0, abs=0.03)
    assert [un.reading(v) for v in (0.9, 0.5, 0.1, math.nan)] == [
        "errors",
        "both",
        "moves",
        "not measured",
    ]


def test_a_contract_not_quoted_throughout_is_left_out_and_counted():
    sessions, days = market(12, 5.0, seed=4)
    pairs = real.pairs_of(sessions, days, sessions[0])[0]
    books = un.books_held([1, 0], pairs)
    whole = un.persistence(sessions, days, pairs, books, un.Surfaces())
    assert whole["2"]["covered"] == pytest.approx(1.0)
    windows = whole["2"][DELTA]["windows"]
    line = books[-1][0]
    for d in sessions:
        if line.expiry in days[d].expiries:
            x = days[d].expiries[line.expiry]
            keep = x.strikes != line.strike
            for f in ("strikes", "vols", "calls", "mids", "half_spreads"):
                setattr(x, f, getattr(x, f)[keep])
    less = un.persistence(sessions, days, pairs, books, un.Surfaces())
    assert 0.5 < less["2"]["covered"] < 1.0
    # A missing close removes every window that needs it.
    del days[sessions[6]]
    fewer = un.persistence(sessions, days, pairs, books, un.Surfaces())
    assert fewer["2"][DELTA]["windows"] < windows
