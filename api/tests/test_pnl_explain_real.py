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
from option_history_data import (  # noqa: F401 -- a fixture
    fill_expiries,
    fill_postgres,
    needs_postgres,
    postgres,
    registry_of,
    write_files,
)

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
    m = real.mark_errors(real.pairs_of(sessions, days, sessions[0])[0])
    assert m["quotes"] > 3000 and m["measured"] > 0.9
    for k in ("daily", "level", "typical"):
        assert m[k] == pytest.approx(noise, rel=0.06, abs=0.3)


def test_a_quarter_is_explained_and_broken_explains_are_not(quarter):
    r = real.study(*quarter, 2021, books=2)
    # The first two sessions have no evening before.
    assert (r["pairs"], len(r["missing"])) == (78, 2)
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
    assert "| 2 of 2 |" in text
    # Too short a year is shown, not judged; a failed one is said to have failed.
    assert "met in 0 years of 0; not judged, under 200 days: 2021" in text
    text = real.report([{"source": "x", **r}, {"year": 2022, "error": "no data"}])
    assert "2022 FAILED: no data" in text


def test_a_long_year_is_cut_to_the_250_days_of_the_rule():
    r = real.study(*market(258, 10.0, seed=1), 2021, books=1)
    assert (r["pairs"], len(r["missing"])) == (250, 2)
    v = r["books"][0]["delta-hedged"]["variants"]
    assert v["full"]["zone"] == "green"  # pla_test's own, on 250 days
    assert v["no vol terms"]["zone"] == "red"
    assert "met in 1 years of 1" in real.report([{"source": "made here", **r}])


def test_what_is_missing_is_counted(quarter):
    sessions, days = quarter
    days = dict(days)
    # A session not stored takes away the pairs it opens and closes, and the one
    # it is the evening before of.
    del days[sessions[40]]
    pairs, missing = real.pairs_of(sessions, days, sessions[0])
    assert len(pairs) == 75
    assert missing == [*sessions[:2], *sessions[40:43]]
    # So does a close without an expiry far enough to hedge on.
    d = days[sessions[60]]
    near = {e: x for e, x in d.expiries.items() if real.days_to(d, e) < 80}
    days[sessions[60]] = real.Day(d.date, d.as_of, near)
    assert len(real.pairs_of(sessions, days, sessions[0])[0]) == 73
    # And a close whose quotes draw no smile: its strikes are all far away.
    e = sessions[20]
    far = {
        k: real.Expiry(
            x.ttm,
            x.forward,
            x.discount,
            *(v[:5] for v in (x.strikes, x.vols, x.calls, x.mids, x.half_spreads)),
        )
        for k, x in days[e].expiries.items()
        if real.days_to(days[e], k) > 25
    }
    days[e] = real.Day(e, days[e].as_of, far)
    assert len(real.pairs_of(sessions, days, sessions[0])[0]) == 70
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
    pairs, _ = real.pairs_of(sessions[:12], days, sessions[0])
    series, seen = real.run_book([1], pairs)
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


def test_an_expiry_rejected_at_a_close_does_not_move_the_factors():
    """Two closes with the same term structure, one without its far expiries."""
    sessions, days = market(2, 0.0)
    a = days[sessions[0]]
    for x in a.expiries.values():
        x.vols = x.vols + 0.03 * math.sqrt(x.ttm)
    b = real.Day(
        a.date,
        a.as_of,
        {e: x for e, x in a.expiries.items() if not 200 < real.days_to(a, e) < 600},
    )
    alone = [real.factors(d, sorted(d.expiries))["level"][3] for d in (a, b)]
    assert abs(alone[0] - alone[1]) > 5e-4
    start, end = real.both_factors(a, b)
    assert start == end


def test_sparse_quotes_are_said_not_to_be_measured():
    sessions, days = market(4, 10.0)
    pairs, _ = real.pairs_of(sessions, days, sessions[0])
    for d in days.values():
        for x in d.expiries.values():  # 200 points apart, on a spot near 4000
            for f in ("strikes", "vols", "calls", "mids", "half_spreads"):
                setattr(x, f, getattr(x, f)[::8])
    m = real.mark_errors(pairs)
    assert m["measured"] < m["measured_long"] < 1.0
    for d in days.values():
        d.expiries = {e: x for e, x in d.expiries.items() if real.days_to(d, e) < 90}
    m = real.mark_errors(pairs)
    assert m["measured"] == 0.0 and math.isnan(m["daily"])


class Answers:
    """A connection that answers from a list, and keeps what it was asked."""

    def __init__(self, *answers):
        self.answers, self.asked = list(answers), []

    def execute(self, query, params):
        self.asked.append((query, params))
        return Rows(self.answers.pop(0))


class Rows(list):
    def fetchall(self):
        return list(self)


def test_what_is_asked_of_the_database_and_how_it_is_read():
    d, unstored, e = date(2020, 3, 2), date(2020, 3, 3), date(2020, 6, 19)
    at = datetime(2020, 3, 2, 21, tzinfo=timezone.utc)
    quotes = [(e, 3000.0 + 5 * i, 0.3, i > 2, 100.0 + i, 0.5) for i in range(5)]
    thin = [(date(2020, 9, 18), 3000.0, 0.3, True, 100.0, 0.5)]
    conn = Answers(
        [(d,), (unstored,)],
        [(d, at, 9)],
        [(d, e, 0.3, 3005.0, 0.99), (d, thin[0][0], 0.55, 3010.0, 0.98)],
        quotes + thin,
    )
    sessions, days = real.read_days(conn, "optionsdx", d, unstored)
    assert sessions == [d, unstored] and list(days) == [d]
    assert (days[d].as_of, days[d].method) == (at, 9)
    assert list(days[d].expiries) == [e]  # the other has a single quote
    x = days[d].expiries[e]
    assert (x.ttm, x.forward, x.discount) == (0.3, 3005.0, 0.99)
    assert x.strikes.tolist() == [3000.0, 3005.0, 3010.0, 3015.0, 3020.0]
    assert x.vols.tolist() == [0.3] * 5
    assert x.calls.tolist() == [False, False, False, True, True]
    assert x.mids.tolist() == [100.0, 101.0, 102.0, 103.0, 104.0]
    assert x.half_spreads.tolist() == [0.5] * 5
    _, loads, terms, chain = conn.asked
    assert loads[1] == ("optionsdx", "^SPX", d, unstored)
    assert "status = 'accepted'" in terms[0] and terms[1][:3] == loads[1][:2] + ("SPX",)
    # data-ingest's recommended filter, on one root, on the listed grid.
    assert "flags & 247 = 0" in chain[0] and "mod(strike::numeric, 5) = 0" in chain[0]
    assert chain[1][:4] == ("optionsdx", "^SPX", d, "SPX")


def vols():
    """Rows of chain_history_iv over two months: quotes the filter drops, for their
    flags, their grid, their maturity, their root or their source, NULLs, and a
    session of which nothing is left."""
    rows = []
    for d in (date(2020, 1, 30), date(2020, 1, 31), date(2020, 2, 3), date(2020, 2, 4)):
        for e in (date(2020, 3, 20), date(2020, 6, 19), date(2023, 6, 16)):
            for i in range(12):
                strike = 3000.0 + 5 * i
                rows.append(
                    dict(
                        source="optionsdx",
                        date=d,
                        ticker="^SPX",
                        expiry=e,
                        root="SPX",
                        option_type="call" if i % 3 else "put",
                        strike=strike + (0.8 if i == 4 else 0.0),
                        ttm=(e - d).days / 365.0,
                        mid=100.0 + i / 7,
                        bid=None if i == 6 else 99.0 + i / 11,
                        ask=101.0 + i / 13,
                        implied_vol=None if i == 8 else 0.2 + i / 1000,
                        flags={1: 512, 2: 8, 3: 1}.get(i, 0)
                        | (128 if d == date(2020, 2, 4) else 0),
                    )
                )
    rows += [{**r, "root": "SPXW"} for r in rows]
    return rows + [{**r, "source": "thetadata"} for r in rows]


def check_vols(days):
    # The last session has no usable quote; the last expiry is too far.
    assert [d.isoformat() for d in days] == ["2020-01-30", "2020-01-31", "2020-02-03"]
    for d in days.values():
        assert list(d.expiries) == [date(2020, 3, 20), date(2020, 6, 19)]
        x = d.expiries[date(2020, 3, 20)]
        kept = [0, 1, 2, 5, 6, 7, 8, 9, 10, 11]
        assert x.strikes.tolist() == [3000.0 + 5 * i for i in kept]
        assert x.calls.tolist() == [i % 3 > 0 for i in kept]
        assert np.flatnonzero(np.isnan(x.vols)).tolist() == [kept.index(8)]
        assert np.flatnonzero(np.isnan(x.half_spreads)).tolist() == [kept.index(6)]


def test_the_quotes_of_the_files_need_no_table(tmp_path):
    rows = vols()
    write_files(tmp_path, "chain_history_iv", rows)
    sessions = sorted({r["date"] for r in rows})
    loads = [
        (d, *counted)
        for (source, _, d), counted in registry_of(rows).items()
        if source == "optionsdx"
    ]
    at = datetime(2020, 3, 2, 21, tzinfo=timezone.utc)

    conn = Answers(
        [(d,) for d in sessions],
        [(d, at, 9) for d in sessions],
        [
            (d, e, 0.3, 3005.0, 0.99)
            for d in sessions
            for e in (date(2020, 3, 20), date(2020, 6, 19))
        ],
        loads,
    )
    _, days = real.read_days(conn, "optionsdx", sessions[0], sessions[-1], tmp_path)
    check_vols(days)


@needs_postgres
def test_the_table_and_the_files_give_the_same_closes(postgres, tmp_path):  # noqa: F811
    rows = vols()
    fill_postgres(postgres, "chain_history_iv", rows)
    write_files(tmp_path, "chain_history_iv", rows)
    keys = {(r["source"], r["ticker"], r["root"], r["date"], r["expiry"]) for r in rows}
    fill_expiries(postgres, [(*k, 3005.0, 0.99, "accepted") for k in sorted(keys)])
    sessions = sorted({r["date"] for r in rows})
    postgres.execute(
        "CREATE TABLE prices.sp500_daily (ticker text, date date, close float)"
    )
    for d in sessions:
        postgres.execute("INSERT INTO prices.sp500_daily VALUES ('^GSPC', %s, 1)", (d,))
    window = (postgres, "optionsdx", sessions[0], sessions[-1])
    listed, table = real.read_days(*window)
    postgres.execute("DROP TABLE options.chain_history_iv")
    assert (listed, listed) == (sessions, real.read_days(*window, tmp_path)[0])
    files = real.read_days(*window, tmp_path)[1]
    check_vols(table)
    assert list(files) == list(table)
    for d, day in table.items():
        other = files[d]
        assert (day.as_of, day.method, day.spot) == (
            other.as_of,
            other.method,
            other.spot,
        )
        assert list(day.expiries) == list(other.expiries)
        for e, x in day.expiries.items():
            for name, value in vars(x).items():
                np.testing.assert_array_equal(value, getattr(other.expiries[e], name))


def test_the_source_of_a_year():
    assert [real.source_of(y) for y in (2010, 2023, 2024)] == [
        "optionsdx",
        "optionsdx",
        "thetadata",
    ]
