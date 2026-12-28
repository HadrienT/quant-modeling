"""The P&L explain on real closes (scripts/pnl_explain_real.py, WP 40, #929), on
closes made here: no database, no market data.

What a run on the database rests on: a contract is worth its stored mid, the
forward and discount of each expiry are the stored ones, the error of the marks
is measured, and what is missing is counted rather than filled in silently."""

import importlib.util
import math
import sys
from datetime import date, datetime, timedelta, timezone
from pathlib import Path

import numpy as np
import pytest
import quantmodeling as qm

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "pnl_explain_real.py"
sys.path.insert(0, str(SCRIPT.parent))
spec = importlib.util.spec_from_file_location("pnl_explain_real", SCRIPT)
real = importlib.util.module_from_spec(spec)
sys.modules["pnl_explain_real"] = real
spec.loader.exec_module(real)
sim = sys.modules["pnl_explain_study"]


def black(forward, strikes, sd, discount, calls):
    d1 = np.log(forward / strikes) / sd + 0.5 * sd
    cdf = np.vectorize(lambda z: 0.5 * math.erfc(-z / math.sqrt(2.0)))
    call = discount * (forward * cdf(d1) - strikes * cdf(d1 - sd))
    return np.where(calls, call, call - discount * (forward - strikes))


def market(n, noise_bp, seed=0):
    """n sessions of a smile that is no parabola, moving every day, with a yield
    of its own for each expiry, and an independent error on every vol."""
    rng = np.random.default_rng(seed)
    sessions = sim.business_days(date(2021, 1, 4), n)
    s, level, skew = 4000.0, 0.20, -0.12
    days = {}
    for d in sessions:
        as_of = datetime(d.year, d.month, d.day, 21, tzinfo=timezone.utc)
        expiries = {}
        for i, e in enumerate(sim.listed(d)):
            # AM settlement, 09:30 New York in winter.
            settles = datetime(e.year, e.month, e.day, 14, 30, tzinfo=timezone.utc)
            t = (settles - as_of).total_seconds() / (365 * 86400)
            forward = s * math.exp((0.02 - 0.015 - 0.0005 * (i % 3)) * t)
            strikes = np.arange(round(0.6 * s / 25) * 25, 1.4 * s, 25.0)
            x = np.log(strikes / forward) / math.sqrt(t)
            strikes = strikes[np.abs(x) < 0.6]
            x = x[np.abs(x) < 0.6]
            vols = level + skew * x + 0.1 * x**2 - 0.05 * x**3
            vols = vols + noise_bp * 1e-4 * rng.standard_normal(len(x))
            calls = strikes >= forward
            discount = math.exp(-0.02 * t)
            mids = black(forward, strikes, vols * math.sqrt(t), discount, calls)
            expiries[e] = real.Expiry(
                t, forward, discount, strikes, vols, calls, mids, 0.5 + 0 * mids
            )
        days[d] = real.Day(d, as_of, expiries)
        move = 0.011 * rng.standard_normal()
        s *= math.exp(move)
        level = max(level - 0.8 * move + 0.003 * rng.standard_normal(), 0.1)
        skew += 0.002 * rng.standard_normal()
    return sessions, days


@pytest.fixture(scope="module")
def quarter():
    return market(80, 10.0)


def test_the_requests_reproduce_the_stored_forwards_and_mids(quarter):
    sessions, days = quarter
    d = days[sessions[0]]
    e = [x for x in d.expiries if real.days_to(d, x) > 60][2]
    x = d.expiries[e]
    lines = [
        real.Line(str(k), e, k, bool(c), 1.0)
        for k, c in zip(x.strikes[::10].tolist(), x.calls[::10])
    ]
    priced = qm.value_book(real.side(d, lines, e))["positions"]
    assert priced["F"]["price"] == pytest.approx(x.forward, rel=1e-9)
    for line, mid in zip(lines, x.mids[::10]):
        assert priced[line.key]["price"] == pytest.approx(mid, rel=1e-6, abs=1e-6)
    real.check_prices(d, lines, priced)
    priced[lines[3].key]["price"] += 1.0
    with pytest.raises(RuntimeError, match="stored mid"):
        real.check_prices(d, lines, priced)


@pytest.mark.parametrize("noise", [0.0, 10.0, 40.0])
def test_the_error_of_the_marks_is_measured(noise):
    sessions, days = market(12, noise, seed=3)
    m = real.mark_errors(real.pairs_of(sessions, days, sessions[0]))
    assert m["quotes"] > 3000
    for k in ("daily", "level", "typical"):
        assert m[k] == pytest.approx(noise, rel=0.06, abs=0.3)


def test_a_quarter_is_explained_and_broken_explains_are_not(quarter):
    r = real.study(*quarter, 2021, books=2)
    # The first two sessions have no evening before.
    assert (r["pairs"], r["missing"]) == (78, 2)
    assert r["left_out"] == 0.0
    for book in r["books"]:
        v = book["delta-hedged"]["variants"]
        assert v["full"]["correlation"] > sim.MIN_CORRELATION
        assert v["full"]["zone"] == "green"
        assert v["full"]["unexplained"] < 0.3
        for broken in ("no vol terms", "vols a day late"):
            assert v[broken]["zone"] == "not green"
    text = real.report([{"source": "made here", **r}])
    assert "| 2021 | made here | 78 | 2 |" in text
    assert "met in 1 years of 1" in text and "| 2 of 2 |" in text


def test_a_long_year_is_cut_to_the_250_days_of_the_rule():
    r = real.study(*market(258, 10.0, seed=1), 2021, books=1)
    assert (r["pairs"], r["missing"]) == (250, 2)
    v = r["books"][0]["delta-hedged"]["variants"]
    assert v["full"]["zone"] == "green"  # pla_test's own, on 250 days
    assert v["no vol terms"]["zone"] == "red"


def test_what_is_missing_is_counted(quarter):
    sessions, days = quarter
    days = dict(days)
    # A session not stored takes away the pairs it opens and closes, and the one
    # it is the evening before of.
    del days[sessions[40]]
    assert len(real.pairs_of(sessions, days, sessions[0])) == 75
    # So does a close without an expiry far enough to hedge on.
    d = days[sessions[60]]
    near = {e: x for e, x in d.expiries.items() if real.days_to(d, e) < 80}
    days[sessions[60]] = real.Day(d.date, d.as_of, near)
    assert len(real.pairs_of(sessions, days, sessions[0])) == 73
    # A strike without a quote is marked between its neighbours, and says so.
    x = d.expiries[max(d.expiries)]
    between = 0.5 * (x.strikes[4] + x.strikes[5])
    vol, quote = real.mark(x, between)
    assert quote is None
    assert vol == pytest.approx(0.5 * (x.vols[4] + x.vols[5]))
    assert real.mark(x, 1.0) == (x.vols[0], None)
    assert real.mark(x, float(x.strikes[4])) == (x.vols[4], 4)


def test_an_expiry_rejected_at_a_close_leaves_its_lines_out(quarter):
    sessions, days = quarter
    days = {d: days[d] for d in sessions[:12]}
    d = days[sessions[6]]
    for e in [e for e in d.expiries if 100 < real.days_to(d, e) < 400]:
        d = real.Day(d.date, d.as_of, {k: x for k, x in d.expiries.items() if k != e})
    days[sessions[6]] = d
    pairs = real.pairs_of(sessions[:12], days, sessions[0])
    curves = {k: real.factors(x) for k, x in days.items()}
    series, seen = real.run_book([1], pairs, curves)
    assert 0 < seen.left_out < seen.line_days / 5
    assert len(series["delta-hedged"].actual) == len(pairs) == 10


def test_the_spot_is_the_chain_s_own(quarter):
    sessions, days = quarter
    d = days[sessions[0]]
    near = [
        x.forward * x.discount
        for e, x in d.expiries.items()
        if e - d.date <= timedelta(days=45)
    ]
    assert near and d.spot == pytest.approx(float(np.median(near)))
