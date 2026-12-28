"""How many factors across the strikes the P&L explain needs
(scripts/pnl_smile_nodes_real.py, WP 40, #929), on closes made here, where the answer
is known: no database, no market data."""

import importlib.util
import math
import sys
from pathlib import Path

import numpy as np
import pytest
import quantmodeling as qm

from test_pnl_explain_real import black, market, real
from test_pnl_unexplained_real import un

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "pnl_smile_nodes_real.py"
spec = importlib.util.spec_from_file_location("pnl_smile_nodes_real", SCRIPT)
sm = importlib.util.module_from_spec(spec)
sys.modules["pnl_smile_nodes_real"] = sm
spec.loader.exec_module(sm)

DELTA, VEGA = sm.HEDGED


def world(kind, n=90):
    """The market of the explain's tests, with humps that come and go between the
    strikes, or an independent error of 40 bp on every quote."""
    sessions, days = market(n, 1.0, seed=5)
    rng, size = np.random.default_rng(7), np.zeros(2)
    for d in sessions:
        size = 0.97 * size + 0.003 * rng.standard_normal(2)
        for x in days[d].expiries.values():
            y = np.log(x.strikes / x.forward) / math.sqrt(x.ttm)
            if kind == "shape":
                x.vols = x.vols + size[0] * np.tanh(6 * (y + 0.1)) ** 2
                x.vols = x.vols + size[1] * np.exp(-(((y + 0.25) / 0.12) ** 2))
            else:
                x.vols = x.vols + 0.004 * rng.standard_normal(len(y))
            sd = x.vols * math.sqrt(x.ttm)
            x.mids = black(x.forward, x.strikes, sd, x.discount, x.calls)
    return sessions, days


def test_nodes_follow_a_smile_and_not_the_errors():
    def left(kind, book, explain):
        return un.median(studied[kind]["books"], book, explain, "unexplained")

    studied = {k: sm.study(*world(k), 2021, books=2) for k in ("shape", "errors")}
    for k in sm.NODES:
        assert left("shape", DELTA, k) < 0.6 * left("shape", DELTA, "base")
        assert left("shape", VEGA, k) < 0.75 * left("shape", VEGA, "base")
    # Were a contract's own quote in its fit, its error would pass for explained.
    for e in sm.EXPLAINS:
        assert left("errors", VEGA, e) > 0.9
    r = {**studied["shape"], "pairs": real.MIN_DAYS}
    text = sm.report([r, {"year": 2020, "error": "no data"}])
    assert "2020 FAILED: no data" in text and "Not judged" in text


def test_the_base_explain_is_the_study_s():
    sessions, days = market(40, 20.0, seed=2)
    pairs = real.pairs_of(sessions, days, sessions[0])[0]
    theirs, _ = real.run_book([2021, 0], pairs)
    ours = sm.run_book([2021, 0], pairs, sm.Smiles())
    assert ours["without"] == 0.0
    for b in sm.HEDGED:
        actual, explained = ours["series"][b]["base"]
        assert actual == pytest.approx(theirs[b].actual, rel=1e-9)
        assert explained == pytest.approx(np.sum(theirs[b].terms, axis=1), abs=1e-6)


def test_the_vol_terms_are_the_library_s():
    sessions, days = market(2, 0.0, seed=1)
    a, b = (days[d] for d in sessions)
    e = [x for x in a.expiries if x in b.expiries and real.days_to(a, x) > 60][1]
    c0, c1 = real.both_factors(a, b)
    strikes = a.expiries[e].strikes[::9].tolist()
    lines = [real.Line(str(k), e, k, True, 3.0) for k in strikes]
    at_open, at_close = (real.side(d, lines, e) for d in (a, b))
    factors = {n: {"open": c0, "close": c1} for n in at_open["underlyings"]}
    p = qm.explain_book({"open": at_open, "close": at_close, "vol_factors": factors})
    for x in lines:
        one = p["positions"][x.key]
        names = ("vega_roll", "vega_level", "vega_skew", "vega_curvature")
        want = sum(one["terms"][t] for t in (*names, "vanna", "volga"))
        move = np.array([one["factor_vol_move"]])
        got = sm.vol_terms(a, x, b.spot - a.spot, move)[0]
        assert got == pytest.approx(want, rel=5e-3, abs=0.02)


def test_the_library_s_nodes_are_the_study_s():
    """Its fits, its vols between the pillars and its explain, a contract's own quote
    in the fit: `without` is the study's alone."""
    sessions, days = world("shape", 2)
    a, b = (days[d] for d in sessions)
    shared = [
        e for e in sorted(a.expiries) if e in b.expiries and real.days_to(b, e) >= 7
    ]
    shape = sm.SHAPES["7 nodes"]

    def surface(d, pillars):
        slices = [
            {
                "expiry": x.ttm,
                "forward": x.forward,
                "strikes": x.strikes,
                "vols": x.vols,
            }
            for x in (d.expiries[e] for e in shared)
        ]
        return qm.smile_node_curve(slices, pillars)

    def vol(d, line):
        x, values = d.expiries[line.expiry], surface(d, [])["vols"]
        ts, vols = [d.expiries[e].ttm for e in shared], np.ones(7, dtype=bool)
        pillars = sm.in_time(ts, np.array(values), vols, sm.PILLARS)
        y = math.log(line.strike / x.forward) / math.sqrt(x.ttm)
        return (shape.rows(y) @ sm.in_time(sm.PILLARS, pillars, vols, x.ttm)[0])[0]

    for d in (a, b):
        got = surface(d, [])
        assert got["nodes"] == list(shape.nodes) and got["range"] == list(sm.RANGE)
        for e, values in zip(shared, got["vols"]):
            want = sm.fit(d.expiries[e], shape).values
            assert values == pytest.approx(want, abs=1e-9)
    e = [x for x in shared if real.days_to(a, x) > 60][1]
    strikes = a.expiries[e].strikes[::9].tolist()
    lines = [real.Line(str(k), e, k, True, 3.0) for k in strikes]
    at_open, at_close = (real.side(d, lines, e) for d in (a, b))
    keys = at_open["underlyings"]

    def explained(c0, c1):
        factors = {n: {"open": c0, "close": c1} for n in keys}
        request = {"open": at_open, "close": at_close, "vol_factors": factors}
        return qm.explain_book(request)["positions"]

    nodes = explained(*(surface(d, list(sm.PILLARS)) for d in (a, b)))
    base = explained(*real.both_factors(a, b))
    for x in lines:
        one, other = nodes[x.key], base[x.key]
        move = one["factor_vol_move"]
        assert move == pytest.approx(vol(b, x) - vol(a, x), abs=1e-9)
        moves = np.array([move, other["factor_vol_move"]])
        ours = sm.vol_terms(a, x, b.spot - a.spot, moves)
        got = one["explained"] - other["explained"]
        assert got == pytest.approx(ours[0] - ours[1], rel=5e-3, abs=0.05)
    slices = [{"expiry": 1.0, "forward": 1.0, "strikes": [1.0], "vols": [0.2]}]
    with pytest.raises(qm.InvalidInput, match="five quotes"):
        qm.smile_node_curve(slices)
    with pytest.raises(ValueError, match="lowest, highest"):
        qm.smile_node_curve([], range=[1.0])


def test_the_spline_is_a_natural_cubic():
    for shape in sm.SHAPES.values():
        if shape.nodes is None:
            continue
        nodes = shape.nodes
        assert shape.rows(nodes) == pytest.approx(np.eye(len(nodes)), abs=1e-12)
        x = np.linspace(-1.45, 0.75, 400)
        line = 0.2 - 0.1 * nodes
        assert shape.rows(x) @ line == pytest.approx(0.2 - 0.1 * x, abs=1e-12)
        # Zero but for rounding, which grows with the terms that cancel.
        terms = np.abs(line) @ np.abs(shape.penalty()) @ np.abs(line)
        assert abs(line @ shape.penalty() @ line) < 1e-13 * terms
        # Smooth where the pieces meet, straight outside: against differences.
        values = np.cos(3 * nodes)
        h, f = 1e-4, lambda at: shape.rows(at) @ values
        for side in (-1.5 * h, 1.5 * h):
            bend = (
                f(nodes + side + h) - 2 * f(nodes + side) + f(nodes + side - h)
            ) / h**2
            assert bend == pytest.approx(shape.bend @ values, abs=0.05)
        fine = np.linspace(nodes[0], nodes[-1], 20001)
        second = np.gradient(np.gradient(f(fine), fine), fine)[2:-2]
        roughness = np.sum(second**2) * (fine[1] - fine[0])
        assert values @ shape.penalty() @ values == pytest.approx(roughness, rel=1e-3)


def test_a_quote_left_out_is_as_if_it_had_not_been_there():
    sessions, days = market(1, 30.0)
    x = [v for v in days[sessions[0]].expiries.values() if v.ttm > 0.2][0]
    for shape in sm.SHAPES.values():
        whole = sm.fit(x, shape)
        for strike in (whole.strikes[1], whole.strikes[len(whole.strikes) // 2]):
            keep = x.strikes != strike
            columns = (x.strikes, x.vols, x.calls, x.mids, x.half_spreads)
            less = real.Expiry(
                x.ttm, x.forward, x.discount, *(c[keep] for c in columns)
            )
            want = sm.fit(less, shape).values
            assert whole.without(strike) == pytest.approx(want, abs=1e-9)
            assert np.max(np.abs(whole.values - want)) > 1e-6
        assert whole.without(1.0) is whole.values


def test_a_surface_made_of_nodes_is_read_back():
    sessions, days = market(1, 0.0)
    d = days[sessions[0]]
    shared = tuple(e for e in sorted(d.expiries) if real.days_to(d, e) >= 7)
    for name, shape in sm.SHAPES.items():
        n = 3 if shape.nodes is None else len(shape.nodes)
        values = (
            np.array([0.2, -0.1, 0.1]) if n == 3 else 0.2 + 0.02 * np.cos(np.arange(n))
        )
        for x in d.expiries.values():
            y = np.log(x.strikes / x.forward) / math.sqrt(x.ttm)
            x.vols = shape.rows(y) @ values
        smiles = sm.Smiles()
        for e in shared:
            x = d.expiries[e]
            for i in range(5, len(x.strikes) - 5, 9):
                line = real.Line("L", e, float(x.strikes[i]), True, 1.0)
                got = smiles.nodes_vol(d, shared, line, name)
                assert got == pytest.approx(x.vols[i], abs=1e-3), (name, e)


def years(passing):
    """Seventeen years where each explain passes in the years given."""

    def book(ok):
        return {"correlation": 0.9 if ok else 0.7, "distance": 0.05}

    return [
        {
            "year": y,
            "pairs": 250,
            "books": [
                {
                    DELTA: {e: book(True) for e in sm.EXPLAINS},
                    VEGA: {e: book(passing(e, y)) for e in sm.EXPLAINS},
                }
            ],
        }
        for y in range(2010, 2027)
    ]


def test_the_green_books_are_counted_by_the_thresholds():
    """Whatever the days of the year: `pla_test` names a zone on 250 of them only."""
    some = years(lambda e, y: e == "7 nodes" and y != 2015)
    for r in some:
        x = r["books"][0]
        for m in (m for b in sm.HEDGED for m in x[b].values()):
            m.update(zone=None, unexplained=0.3, worst=0.2)
        x["without"] = 0.0
        dates = {e: [("2020-01-02", 1)] for e in sm.EXPLAINS}
        r["dates"] = {b: dates for b in sm.HEDGED}
    text = sm.report(some)
    assert "| 0.900 | 0.050 | 30 % | 7 of 8 | 9 of 9 | 16 of 17 |" in text
    assert "| 0.700 | 0.050 | 30 % | 0 of 8 | 0 of 9 | 0 of 17 |" in text


def test_the_rule():
    assert "Chosen on the odd years: 5 nodes." in sm.verdict(
        years(lambda e, y: e != "3, all")
    )
    late = sm.verdict(years(lambda e, y: e == "9 nodes" and y not in (2011, 2012)))
    assert "9 nodes" in late and late.endswith(". REPAIRED")
    # Chosen on one half and failing on the other: another is not tried.
    lucky = sm.verdict(years(lambda e, y: e == "9 nodes" or y % 2 == 1))
    assert "Chosen on the odd years: 3, all" in lucky and lucky.endswith("NOT REPAIRED")
    assert "No candidate" in sm.verdict(years(lambda e, y: e == "smooth"))
    worse = years(lambda e, y: True)
    worse[3]["books"][0][DELTA]["3, all"]["distance"] = 0.2
    assert sm.verdict(worse).endswith("NOT REPAIRED")
