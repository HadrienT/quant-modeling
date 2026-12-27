"""The daily P&L explain through the wheel (blueprint/wp/40-exotic-desk.md), and
one simulated year of its study: the delta-hedged book is in the green zone of
the P&L attribution test, and explains with a part missing are not.

The arithmetic of the explain (third-order residual, one factor at a time,
dividends) is tested in tests/testPnlExplain.cpp.
"""

import copy
import importlib.util
import math
import sys
from pathlib import Path

import numpy as np
import pytest
import quantmodeling as qm
from scipy.stats import ks_2samp, spearmanr

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "pnl_explain_study.py"
spec = importlib.util.spec_from_file_location("pnl_explain_study", SCRIPT)
study = importlib.util.module_from_spec(spec)
sys.modules["pnl_explain_study"] = study  # its dataclasses look themselves up
spec.loader.exec_module(study)


def surface(spot, level):
    slices = []
    for t in (0.1, 0.5, 1.5):
        forward = spot * math.exp(0.03 * t)
        strikes = [forward * math.exp(x * math.sqrt(t)) for x in (-0.4, -0.2, 0, 0.2)]
        vols = [level - 0.1 * x + 0.05 * x * x for x in (-0.4, -0.2, 0, 0.2)]
        slices.append(
            {"expiry": t, "forward": forward, "strikes": strikes, "vols": vols}
        )
    return qm.smile_factor_curve(slices, [0.25, 1.0])


def request():
    def side(day, spot, vol):
        return {
            "as_of": f"2026-12-{day}T21:00:00Z",
            "underlyings": {"IDX": spot},
            "market": {
                "rate": "0.04",
                "underlyings": {"IDX": {"dividend_yield": "0.01"}},
            },
            "positions": [
                {
                    "key": "put",
                    "underlying": "IDX",
                    "right": "P",
                    "strike": "4800",
                    "expiry": "2027-06-18",
                    "exercise_style": "european",
                    "settlement_time": "PM",
                    "multiplier": "100",
                    "quantity": -10,
                    "vol": vol,
                },
                {
                    "key": "future",
                    "underlying": "IDX",
                    "instrument": "future",
                    "expiry": "2027-03-19",
                    "settlement_time": "PM",
                    "multiplier": "50",
                    "quantity": -5,
                },
            ],
            "strict": True,  # no grid is asked for: the explain has no use for one
        }

    return {
        "open": side(17, "5000", "0.205"),
        "close": side(18, "4950", "0.210"),
        "vol_factors": {
            "IDX": {"open": surface(5000, 0.2), "close": surface(4950, 0.206)}
        },
    }


def test_smile_factor_curve_reads_a_parabola_back():
    f = surface(5000, 0.2)
    assert f["expiries"] == [0.25, 1.0]
    assert f["level"] == pytest.approx([0.2, 0.2], abs=1e-12)
    assert f["skew"] == pytest.approx([-0.1, -0.1], abs=1e-12)
    assert f["curvature"] == pytest.approx([0.05, 0.05], abs=1e-12)


def test_the_answer_adds_up_to_value_book():
    r = request()
    out = qm.explain_book(r)
    assert out["elapsed"] == pytest.approx(1 / 365)
    before = qm.value_book({**r["open"], "strict": False})["total"]
    after = qm.value_book({**r["close"], "strict": False})["total"]
    total = out["total"]
    assert total["actual"] == pytest.approx(after["value"] - before["value"], rel=1e-9)
    assert sum(total["terms"].values()) == pytest.approx(total["explained"], rel=1e-12)
    assert total["explained"] + total["unexplained"] == pytest.approx(
        total["actual"], rel=1e-12
    )
    assert out["underlyings"]["IDX"]["spot_move"] == -50.0
    put = out["positions"]["put"]
    assert (
        put["terms"]["delta"] < 0 and put["terms"]["theta"] > 0
    )  # a short put, a fall
    assert put["vol_close"] - put["vol_open"] == pytest.approx(0.005)
    assert abs(put["unexplained"]) < 0.1 * abs(put["actual"])
    assert out["positions"]["future"]["unexplained"] == pytest.approx(0.0, abs=5.0)


@pytest.mark.parametrize(
    "break_it, message",
    [
        (lambda r: r["close"]["positions"].pop(), "same number of positions"),
        (lambda r: r["close"]["positions"][0].update(quantity=-9), "held still"),
        (lambda r: r["close"].update(as_of=r["open"]["as_of"]), "after the open"),
        (lambda r: r.pop("vol_factors"), "no vol factors"),
        (
            lambda r: r["vol_factors"]["IDX"]["close"].pop("skew"),
            "one level, skew and curvature",
        ),
        (
            lambda r: r["open"]["positions"][0].pop("exercise_style"),
            "exercise_style is missing",
        ),
    ],
)
def test_an_incomplete_request_is_refused(break_it, message):
    r = copy.deepcopy(request())
    break_it(r)
    with pytest.raises((ValueError, qm.InvalidInput), match=message):
        qm.explain_book(r)


@pytest.fixture(scope="module")
def year():
    """The first year of the study, at its baseline."""
    return study.run_year(1, broken=True)


def test_the_hedged_book_is_in_the_green_zone(year):
    s = year["delta-hedged"]
    assert len(s.actual) == study.DAYS == 250
    explained = study.explained_without(s)
    got = study.attribution(s.actual, explained)
    assert got["correlation"] > study.MIN_CORRELATION
    assert got["distance"] < study.MAX_DISTANCE
    assert got["zone"] == "green"
    # The same two metrics by another implementation.
    assert got["correlation"] == pytest.approx(
        spearmanr(s.actual, explained)[0], abs=1e-12
    )
    assert got["distance"] == pytest.approx(
        ks_2samp(s.actual, explained).statistic, abs=1e-12
    )


def test_a_broken_explain_is_caught(year):
    v = study.variants(year["delta-hedged"])
    assert v["no vol terms"]["zone"] == "red"
    assert v["vols a day late"]["zone"] == "red"
    assert v["no smile"]["unexplained"] > 1.5 * v["full"]["unexplained"]
    assert v["no gamma"]["unexplained"] > v["full"]["unexplained"]


def test_a_year_is_reproducible():
    a, b = (study.simulate(np.random.default_rng([3, 0])) for _ in range(2))
    assert a.heston == b.heston and np.array_equal(a.spot, b.spot)
