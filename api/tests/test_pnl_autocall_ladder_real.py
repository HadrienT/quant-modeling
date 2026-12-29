"""The ladder of autocallables (scripts/pnl_autocall_ladder_real.py, WP 40 section
13, #929), on closes made here: no database, no market data."""

import importlib.util
import math
import sys
from datetime import date, datetime, timezone
from pathlib import Path

import numpy as np
import pytest
import quantmodeling as qm

from test_pnl_explain_real import black, real, sim

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "pnl_autocall_ladder_real.py"
spec = importlib.util.spec_from_file_location("pnl_autocall_ladder_real", SCRIPT)
ladder = importlib.util.module_from_spec(spec)
sys.modules["pnl_autocall_ladder_real"] = ladder
spec.loader.exec_module(ladder)


def world(months, step, skew=-0.12, vol_moves=True, seed=0, half_spread=0.5):
    """A close every `step` business days: a geometric Brownian spot at a vol of 20 %,
    under a surface that is flat and still, or slopes and moves."""
    rng = np.random.default_rng(seed)
    sessions = sim.business_days(date(2021, 1, 4), 21 * months)[::step]
    s, level, rate, dividend = 4000.0, 0.20, 0.02, 0.015
    days, before = {}, None
    for d in sessions:
        as_of = datetime(d.year, d.month, d.day, 21, tzinfo=timezone.utc)
        if before is not None:
            dt = (as_of - before).total_seconds() / ladder.SECONDS
            z = rng.standard_normal()
            s *= math.exp((rate - dividend - 0.02) * dt + 0.2 * math.sqrt(dt) * z)
            if vol_moves:
                level = max(level - 0.02 * z + 0.004 * rng.standard_normal(), 0.12)
        before = as_of
        expiries = {}
        for e in sim.listed(d):
            settles = datetime(e.year, e.month, e.day, 14, 30, tzinfo=timezone.utc)
            t = (settles - as_of).total_seconds() / ladder.SECONDS
            forward = s * math.exp((rate - dividend) * t)
            strikes = np.arange(round(0.5 * s / 50) * 50, 1.4 * s, 50.0)
            x = np.log(strikes / forward) / math.sqrt(t)
            strikes, x = strikes[np.abs(x) < 0.9], x[np.abs(x) < 0.9]
            vols, calls = level + skew * x, strikes >= forward
            discount = math.exp(-rate * t)
            mids = black(forward, strikes, vols * math.sqrt(t), discount, calls)
            expiries[e] = real.Expiry(
                t, forward, discount, strikes, vols, calls, mids, half_spread + 0 * mids
            )
        days[d] = real.Day(d, as_of, expiries)
    return sessions, days


@pytest.fixture(scope="module")
def run():
    """Notes of six months, on three pillars: each node is a fit of the local vol."""
    patch = pytest.MonkeyPatch()
    patch.setattr(ladder, "PILLARS", (0.25, 1.0, 2.0))
    patch.setattr(ladder, "PERIODS", 2)
    patch.setattr(ladder, "MONTHS", 3)
    yield ladder.replay(*world(10, 10, seed=3), workers=4)
    patch.undo()


def test_a_note_ends_as_its_terms_say(run):
    pairs, notes = run["pairs"], run["notes"]
    assert run["refused"] == run["skipped"] == 0
    assert len(notes) >= 9
    over = [n for n in notes if n.last is not None]
    assert 4 <= len(over) < len(notes)
    assert len({n.recalled for n in over}) == 2
    for n in over:
        k = n.observed.index(n.last)
        level = pairs[n.last].b.spot / n.initial
        assert all(pairs[j].b.spot < n.initial for j in n.observed[:k])
        want = 1 + n.coupon * (k + 1) if level >= 1 else 1 if level >= 0.7 else level
        assert n.paid == pytest.approx(100 * want)
    for n in notes:
        assert 0.01 < n.coupon < 0.08
        first = run["accounts"][notes.index(n)]["none"].daily
        assert min(first) == n.first


def test_the_cash_is_the_sum_of_the_days(run):
    """Without interest between the days, an account is what it sold the note for,
    plus every day's P&L of the note and of its hedge."""
    pairs = run["pairs"]
    for n, accounts in zip(run["notes"], run["accounts"]):
        if n.last is None:
            continue
        none = accounts["none"]
        grown = math.exp(
            sum(
                ladder.curve_value(p.open, "rates", 0.25) * p.elapsed
                for p in pairs[n.first : n.last + 1]
            )
        )
        assert none.cash == pytest.approx(100 * grown - n.paid, abs=1e-9)
        assert none.costs == 0.0
        # The marks of a note on both sides of a close differ a little: its
        # surface is drawn from the expiries each pair shares.
        assert sum(v[0] for v in none.daily.values()) == pytest.approx(
            100 - n.paid, abs=0.15
        )
        for h in ("spot", "vega", "term", "skew"):
            hedged = accounts[h].cash - none.cash
            daily = sum(accounts[h].daily[i][0] - none.daily[i][0] for i in none.daily)
            assert hedged == pytest.approx(daily, abs=0.2)
            assert accounts[h].costs > 0.0
            assert not accounts[h].options and accounts[h].forward is None


def test_each_hedge_cancels_what_it_looks_at(run):
    pairs, notes = run["pairs"], run["notes"]
    p, g = pairs[0], ladder.GREEKS[0][0]
    vega = np.array(g["vega"])
    assert vega.sum() > 0  # the note sold gains when vols rise
    got = {h: ladder.options_for(h, p, vega) for h in ladder.HEDGES}
    assert got["none"] == got["spot"] == {}
    assert [len(got[h]) for h in ("vega", "term", "skew")] == [1, 3, 2]

    def moved(held, pillar=None, tilt=False):
        total = 0.0
        for x, q in held.items():
            c = ladder.contract(p, "open", x)
            w = ladder.pillar_weights(p.open["vols"], c.ttm)
            share = 1.0 if pillar is None else w[pillar]
            total += q * c.vega * share * (c.x if tilt else 1.0)
        return total

    assert moved(got["vega"]) == pytest.approx(-vega.sum(), rel=1e-9)
    for j in range(3):
        assert moved(got["term"], j) == pytest.approx(-vega[j].sum(), rel=1e-6)
    tilt = float((vega @ np.array(ladder.NODES)).sum())
    assert moved(got["skew"]) == pytest.approx(-vega.sum(), rel=1e-6)
    assert moved(got["skew"], tilt=True) == pytest.approx(-tilt, rel=1e-6)
    assert notes[0].first == 0


def test_a_contract_is_what_the_library_says(run):
    p = run["pairs"][0]
    x = ladder.choose(p, 1.0, 0.85)
    assert not x.call and ladder.real.days_to(p.a, x.expiry) > 200
    c = ladder.contract(p, "open", x)
    request = real.side(p.a, [x], x.expiry)
    want = qm.value_book(request)["positions"][x.key]
    assert c.price == pytest.approx(want["price"], rel=1e-6)
    assert c.delta == pytest.approx(want["delta"], rel=1e-4)
    assert c.vega == pytest.approx(100 * want["vega"], rel=1e-4)
    # Its expiry gone from the close: the surface's vol, nearly the same mark.
    end = ladder.contract(p, "close", x)
    kept = p.b.expiries.pop(x.expiry)
    try:
        missing = ladder.contract(p, "close", x)
    finally:
        p.b.expiries[x.expiry] = kept
    assert end.stored and not missing.stored and missing.half_spread is None
    assert missing.price == pytest.approx(end.price, rel=2e-2)


def test_the_ladder_is_explained_and_reported(run, monkeypatch):
    s = ladder.summary(run)
    assert "ratio" not in s["hedges"]["vega"]  # six notes tell nothing apart
    monkeypatch.setattr(ladder, "BLOCK", 3)
    s = ladder.summary(run)
    vega, spot = s["hedges"]["vega"], s["hedges"]["spot"]
    assert vega["sd"] < spot["sd"] < 0.7 * s["hedges"]["none"]["sd"]
    assert vega["left out"] < 0.1 and vega["costs"] > spot["costs"] > 0.0
    assert set(vega) >= {"ratio", "verdict"} and "ratio" not in spot
    # What is left of the hedged ladder is not left of the bare one.
    left = {h: x["with"]["unexplained"] for h, x in s["years"][2021].items()}
    assert left["none"] < 0.15 and left["none"] < left["spot"] < left["vega"] < 0.6
    zones = {x["with"]["zone"] for y in s["years"].values() for x in y.values()}
    assert zones <= {"green", "not green"} and s["whole"] < s["over"] + 1
    text = ladder.report(s)
    assert "refused by the model" in text and "| term |" in text
    for k in range(3, 8):
        e = ladder.GREEKS[0].get(k)
        if e and e["event"] == 0.0:  # two weeks at once
            assert abs(e["unexplained"]) < 0.1 * abs(e["actual"]) + 0.15


def test_sessions_that_cannot_be_used_are_skipped():
    sessions, days = world(3, 5)
    del days[sessions[2]]
    d = days[sessions[4]]
    d.expiries = dict(list(d.expiries.items())[:2])
    pairs, skipped = ladder.chain(sessions, days)
    assert skipped == 2
    assert [p.one_session for p in pairs[:4]] == [True, False, False, True]
    assert pairs[1].a.date == sessions[1] and pairs[1].b.date == sessions[3]


def test_one_poor_close_does_not_hold_up_the_rest():
    """A close with three expiries, whose long one the next ones lack."""
    sessions, days = world(3, 5)
    poor = days[sessions[1]]
    longest = max(poor.expiries)
    first = sorted(poor.expiries)[2:4]
    poor.expiries = {e: poor.expiries[e] for e in (*first, longest)}
    for d in sessions[2:]:
        days[d].expiries.pop(longest, None)
    pairs, skipped = ladder.chain(sessions, days)
    assert skipped == 1
    assert pairs[0].a.date == sessions[0] and pairs[0].b.date == sessions[2]
    assert pairs[-1].b.date == sessions[-1]


def test_a_hedge_leaves_no_delta_and_pays_its_spreads(run):
    """The first day of a note, traded again by hand."""
    n, p = run["notes"][0], run["pairs"][0]
    g = ladder.GREEKS[0][0]
    options = ladder.options_for("skew", p, np.array(g["vega"]))
    lines = {x: ladder.contract(p, "open", x) for x in options}
    delta = g["delta"] + sum(q * lines[x].delta for x, q in options.items())
    e = ladder.forward_expiry(p)
    f0, f1 = p.a.expiries[e].forward, p.b.expiries[e].forward
    q = -delta * p.a.spot / f0
    ends = {x: ladder.contract(p, "close", x) for x in options}

    one = ladder.Note(0, n.initial, [], n.dates, n.coupon)
    account = ladder.run_account(one, "skew", [p], {0: g})
    grown = math.exp(ladder.curve_value(p.open, "rates", 0.25) * p.elapsed)
    cash = (100 - sum(k * lines[x].price for x, k in options.items())) * grown
    cash += q * (f1 - f0) + sum(k * ends[x].price for x, k in options.items())
    assert account.cash == pytest.approx(cash, abs=1e-9)
    # Half a point an option, a quarter of a basis point of the forward, twice.
    half = 0.5 * sum(abs(k) for k in options.values())
    costs = (half + 0.25e-4 * abs(q) * f0) * grown + half + 0.25e-4 * abs(q) * f1
    assert half > 0 and account.costs == pytest.approx(costs, rel=1e-9)


def test_the_event_line_is_taken_out(run):
    seen = 0
    for k, n in enumerate(run["notes"]):
        for i, (_, explained, without) in run["accounts"][k]["vega"].daily.items():
            event = ladder.GREEKS[k][i]["event"]
            assert explained - without == pytest.approx(event, abs=1e-12)
            assert (event != 0.0) == (i in n.observed)
            seen += event != 0.0
    assert seen >= 4


def test_a_local_vol_that_misses_its_surface_is_not_used(run, monkeypatch):
    pairs, notes = run["pairs"], run["notes"]
    monkeypatch.setattr(ladder, "PAIRS", pairs)
    monkeypatch.setattr(ladder, "NOTES", notes)
    i = 1
    bad = {}
    monkeypatch.setattr(ladder, "misfit", lambda m: bad.get(id(m), 0.0))
    good = ladder._explain(i)[1].notes
    assert good and all(g["marked"] for g in good.values())
    # At the close: hedged all the same, out of the attribution.
    bad[id(pairs[i].close)] = 0.02
    out = ladder._explain(i)[1].notes
    assert out.keys() == good.keys() and not any(g["marked"] for g in out.values())
    key = notes[0].key
    assert out[key]["delta"] == good[key]["delta"]
    greeks = dict(ladder.GREEKS[0])
    whole = ladder.run_account(notes[0], "spot", pairs, greeks)
    less = ladder.run_account(notes[0], "spot", pairs, greeks | {i: out[key]})
    assert less.cash == whole.cash
    assert set(whole.daily) - set(less.daily) == {i}
    # At the open: nothing is read of it, and no note is issued on it.
    bad[id(pairs[i].open)] = bad[id(pairs[0].open)] = 0.02
    assert not ladder._explain(i)[1].notes
    coupon = notes[0].coupon
    assert math.isnan(ladder._coupon(0))
    notes[0].coupon = coupon


def test_a_close_the_model_refuses_leaves_the_open_s_hedge(run, monkeypatch):
    pairs, notes = run["pairs"], run["notes"]
    monkeypatch.setattr(ladder, "PAIRS", pairs)
    monkeypatch.setattr(ladder, "NOTES", notes)
    i, key = 1, notes[0].key
    good = ladder._explain(i)[1].notes[key]
    refused, was = [pairs[i].close], ladder.misfit

    def misfit(m):
        if any(m is r for r in refused):
            raise qm.InvalidInput("refused")
        return was(m)

    monkeypatch.setattr(ladder, "misfit", misfit)
    out = ladder._explain(i)[1]
    assert out.refused and not out.notes[key]["marked"]
    for greek in ("delta", "gamma", "vega"):
        assert np.array_equal(out.notes[key][greek], good[greek])
    with monkeypatch.context() as patch:
        patch.setattr(ladder, "steady", lambda *_: set())  # nor its vega usable
        assert not ladder._explain(i)[1].notes
    refused.append(pairs[i].open)
    out = ladder._explain(i)[1]
    assert out.refused and not out.notes


def test_a_day_without_ratios_takes_those_of_the_day_before(run):
    pairs, note = run["pairs"], run["notes"][0]
    greeks, i = dict(ladder.GREEKS[0]), note.first + 1
    missing = {k: g for k, g in greeks.items() if k != i}
    out = ladder.run_account(note, "spot", pairs, missing)
    old = greeks[i - 1] | {"marked": False}
    same = ladder.run_account(note, "spot", pairs, greeks | {i: old})
    whole = ladder.run_account(note, "spot", pairs, greeks)
    assert out.cash == same.cash != whole.cash
    assert out.seen["kept"] == 1 and out.seen["not hedged"] == 0
    assert whole.seen["kept"] == whole.seen["not hedged"] == 0
    # No earlier day: nothing to hedge on, and it is said.
    missing = {k: g for k, g in greeks.items() if k != note.first}
    out = ladder.run_account(note, "spot", pairs, missing)
    assert out.seen["not hedged"] == 1 and out.seen["kept"] == 0


def test_a_fit_that_jumps_is_not_used(run, monkeypatch):
    pairs, notes = run["pairs"], run["notes"]
    monkeypatch.setattr(ladder, "PAIRS", pairs)
    monkeypatch.setattr(ladder, "NOTES", notes)
    assert not run["jumps"] and not run["not hedged"]
    i = notes[1].first + 1
    p, good = pairs[i], ladder._explain(i)[1].notes
    key, others = notes[0].key, set(good) - {notes[0].key}
    assert key in good and others  # one note's jump leaves the others alone
    was, wrong, asked = qm.note_vol_shift, {}, {}

    def note_vol_shift(requests, m, *rest):
        asked[id(m)] = requests
        out = was(requests, m, *rest)
        if key in out:
            out[key]["vega"] *= wrong.get(("vega", id(m)), 1.0)
            out[key]["bend"] += wrong.get(("bend", id(m)), 0.0)
        return out

    monkeypatch.setattr(qm, "note_vol_shift", note_vol_shift)
    one = was([notes[0].request(i, pairs)], p.open)[key]
    assert one["vega"] == pytest.approx(float(np.sum(good[key]["vega"])), rel=0.05)
    assert abs(one["bend"]) < 0.01
    for what, by in (("vega", 3.0), ("bend", 0.1), ("bend", -0.1)):
        wrong[(what, id(p.open))] = by
        out = ladder._explain(i)[1]
        assert out.jumped == 1 and set(out.notes) == others
        assert all(out.notes[k]["marked"] for k in others)
        wrong.clear()
        # Nor is a note issued that would have no ratio to start with.
        wrong[(what, id(pairs[0].open))] = by
        coupon = notes[0].coupon
        assert math.isnan(ladder._coupon(0))
        notes[0].coupon = coupon
        wrong.clear()
    assert ladder._coupon(0) == pytest.approx(coupon)
    ladder._explain(i)  # each end is checked on the notes as they are there
    assert asked[id(p.open)][0] == notes[0].request(i, pairs)
    assert asked[id(p.close)][0] == notes[0].request(i + 1, pairs)
    notes[0].coupon = coupon
    wrong[("bend", id(p.close))] = 0.1  # hedged all the same
    out = ladder._explain(i)[1]
    assert out.jumped == 1 and set(out.notes) == set(good)
    assert {k for k, g in out.notes.items() if not g["marked"]} == {key}
    wrong[("vega", id(p.open))] = 3.0
    for name in ("FIT_LIMIT", "VEGA_FLOOR", "BEND_LIMIT"):
        monkeypatch.setattr(ladder, name, getattr(ladder, name))
    ladder.unchecked()
    out = ladder._explain(i)[1]
    assert not out.jumped and all(g["marked"] for g in out.notes.values())


def test_an_account_is_kept_without_the_quotes(run):
    kept = run | {"pairs": [ladder.bare(p) for p in run["pairs"]]}
    assert ladder.summary(kept) == ladder.summary(run)
    assert not any(p.a.expiries or p.open for p in kept["pairs"])


def test_the_interval_of_a_ratio():
    rng = np.random.default_rng(1)
    base = rng.standard_normal(200)
    lo, hi = ladder.ratio_interval(0.5 * base + 0.1 * rng.standard_normal(200), base)
    assert 0.4 < lo < 0.52 < hi < 0.65
    lo, hi = ladder.ratio_interval(rng.standard_normal(200), base)
    assert lo < 1.0 < hi


def test_an_observation_falls_on_the_next_usable_session():
    sessions, days = world(8, 5)
    pairs, _ = ladder.chain(sessions, days)
    n = ladder.issue(pairs)[0]
    due = ladder.add_months(pairs[0].a.date, ladder.MONTHS)
    want = next(d for d in sessions if d >= due)
    assert pairs[n.observed[0]].b.date == want
    assert n.dates[0] == days[want].as_of
    assert ladder.add_months(date(2020, 8, 31), 6) == date(2021, 2, 28)
    assert ladder.add_months(date(2020, 1, 2), 24) == date(2022, 1, 2)
