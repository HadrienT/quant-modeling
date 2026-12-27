"""The model validation files (docs/validation/): the document says what its
results say, and the results are still what the library gives."""

import math

import pytest

from validation import render
from validation.autocall_slv import challenger as ch
from validation.autocall_slv import run, tables


@pytest.mark.parametrize("name", render.FILES)
def test_the_document_is_what_its_results_give(name):
    written = (render.DOCS / render.FILES[name]).read_text()
    assert written == render.render(name), "run python -m validation.render"


def test_a_changed_result_changes_the_document(monkeypatch):
    before = render.render("autocall_slv")
    data = render.results("autocall_slv")
    data["reserve"]["athena"]["to_local_vol"] += 1.0
    monkeypatch.setattr(render, "results", lambda name: data)
    assert render.render("autocall_slv") != before


def test_a_missed_limit_is_written_as_a_failure():
    data = render.results("autocall_slv")
    data["black_scholes"]["max_gap"] = 1.0
    first = tables.criteria(data)[0]
    assert not first["ok"]
    assert "**fail**" in tables.criteria_table(data).splitlines()[2]


def test_the_challenger_does_not_use_the_library():
    text = open(ch.__file__).read()
    imports = [x for x in text.splitlines() if x.startswith(("import ", "from "))]
    assert imports
    assert not any(w in x for x in imports for w in ("quantmodeling", "api", "common"))


def test_the_challenger_prices_a_certain_note_exactly():
    curve = ch.Curve.flat(100.0, 0.03, 0.01)
    sure = ch.athena([1.0, 2.0, 3.0], autocall=0.001)
    assert ch.black_scholes(sure, curve, 0.2) == pytest.approx(
        1080 * math.exp(-0.03), abs=1e-6
    )
    pde = ch.local_vol_pde(sure, curve, lambda S, t: 0.04 + 0 * S, n_x=400, max_dt=0.02)
    assert pde == pytest.approx(1080 * math.exp(-0.03), abs=0.01)


@pytest.mark.parametrize("name", run.NOTES)
def test_the_library_still_gives_the_recorded_price(name):
    """The same run at production's settings, seed included. A change that
    moves it makes the file out of date: run `python -m
    validation.autocall_slv.run` again, then render. The tolerance leaves room
    for a few paths that another compiler sends across a barrier (one path is
    worth 0.03), and sees the planted mistakes that move the price."""
    assert run.pinned_price(name) == pytest.approx(run.saved("pinned")[name], abs=0.15)
