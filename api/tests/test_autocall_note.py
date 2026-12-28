"""The ladder's note through the wheel (blueprint/wp/40-exotic-desk.md, section 13):
it is the site's Athena, priced by another method. Its explain is tested in
tests/testAutocallNote.cpp.
"""

from datetime import date
from pathlib import Path

import pytest
import quantmodeling as qm

ATHENA = Path(__file__).resolve().parents[1] / "app/product_library/athena-autocall.qms"
NODES = [-1.0, -0.6, -0.35, -0.15, 0.0, 0.15, 0.35]
ISSUE = date(2027, 1, 4)
DATES = [date(2028, 1, 4), date(2029, 1, 4), date(2030, 1, 4)]


def market(spot, vol, rate, dividend):
    pillars = [0.25, 1.0, 3.0]
    vols = {"expiries": pillars, "nodes": NODES, "range": [-1.5, 0.8]}
    vols["vols"] = [[vol] * len(NODES) for _ in pillars]
    curve = {"times": [1.0, 4.0], "rates": [rate] * 2, "dividends": [dividend] * 2}
    return {"spot": spot, "curve": curve, "vols": vols}


def test_the_note_is_the_athena_of_the_library():
    spot, rate, dividend, vol = 100.0, 0.03, 0.015, 0.22
    script = qm.price_script(
        ATHENA.read_text(),
        spot,
        rate,
        dividend,
        vol,
        ISSUE.isoformat(),
        n_paths=400_000,
        historical_fixings={ISSUE.isoformat(): [spot]},
    )
    note = {
        "key": "athena",
        "initial": spot,
        "coupon": 0.08,
        "protection": 0.6,
        "notional": 1000.0,
        "observations": [(d - ISSUE).days / 365 for d in DATES],
    }
    answer = qm.value_notes([note], market(spot, vol, rate, dividend))
    assert answer["fit_error"] < 3e-4
    # The error of 400,000 paths, and that of the grid: 0.01 % of the notional.
    error = 4 * script["mc_std_error"] + 0.1
    assert answer["values"]["athena"] == pytest.approx(script["npv"], abs=error)


def test_a_ladder_is_valued_and_explained_note_by_note():
    m0 = market(5000.0, 0.2, 0.03, 0.015)
    m1 = market(4960.0, 0.205, 0.03, 0.015)
    day = 1 / 365
    m1["curve"]["times"] = [t - day for t in m0["curve"]["times"]]
    note = {"initial": 4900.0, "observations": [0.5, 1.0, 1.5, 2.0], "coupon": 0.05}
    notes = [
        {"key": "long", **note},
        {"key": "short", **note, "notional": -200.0},
        {"key": "due", **note, "observations": [day, 0.5], "past": 2},
    ]
    values = qm.value_notes(notes, m0, 100, 50)["values"]
    assert values["short"] == pytest.approx(-2 * values["long"], rel=1e-12)
    out = qm.explain_notes(notes, m0, m1, day, 100, 50)
    for key, e in out.items():
        assert e["value_open"] == pytest.approx(values[key], rel=1e-12)
        total = sum(e["terms"].values()) + e["event"] + e["unexplained"]
        assert total == pytest.approx(e["actual"], abs=1e-9)
    assert out["short"]["delta"] == pytest.approx(-2 * out["long"]["delta"], rel=1e-9)
    assert [len(row) for row in out["long"]["vega"]] == [7, 7, 7]
    assert out["due"]["ended"] and out["due"]["cash"] == pytest.approx(115.0)
    fair = qm.note_fair_coupon({**note, "initial": 5000.0}, m0, 100.0)
    again = {"key": "n", **note, "initial": 5000.0, "coupon": fair}
    assert qm.value_notes([again], m0)["values"]["n"] == pytest.approx(100.0, abs=1e-8)


def test_a_note_needs_nodes():
    m = market(5000.0, 0.2, 0.03, 0.015)
    m["vols"] = {"expiries": [1.0], "level": [0.2], "skew": [0.0], "curvature": [0.0]}
    with pytest.raises(ValueError, match="smile_node_curve"):
        qm.value_notes([{"initial": 5000.0, "observations": [1.0]}], m)
