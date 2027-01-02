"""The validation file of local vol (docs/validation/local-vol.md): a missed
limit shows, the challenger is right where the answer is known, and the results
are still what the library gives. test_validation_files.py compares the
document with its results."""

import numpy as np
import pytest

from validation import render
from validation.local_vol import challenger as ch
from validation.local_vol import run, site, tables

FLAT = ch.Curve.flat(100.0, 0.05, 0.01)
GRID = (1000, 8, 200)


def constant(x, t):
    return np.full(np.shape(x), 0.04)


def test_a_missed_limit_is_written_as_a_failure():
    data = render.results("local_vol")

    def result():
        rows = tables.criteria_table(data).splitlines()
        return next(x for x in rows if "Plain options against the surface" in x)

    assert result().endswith("| pass |")
    data["vanillas"]["worst"] = 1000.0
    assert result().endswith("| **fail** |")


def test_the_challenger_does_not_use_the_library():
    text = open(ch.__file__).read()
    imports = [x for x in text.splitlines() if x.startswith(("import ", "from "))]
    assert imports
    assert not any(w in x for x in imports for w in ("quantmodeling", "api", "common"))


def test_the_challenger_prices_a_knock_out_under_a_flat_vol():
    days = (0.25, 0.5, 0.75, 1.0)
    pay = run.call(1.0)
    exact = ch.chained(days, 0.2, FLAT, pay, [1.0, 1.3], upper=1.3)
    found = ch.value(ch.Product(days, pay, upper=1.3), FLAT, constant, grid=GRID)
    assert found == pytest.approx(exact, abs=5e-6)


def test_the_challenger_american_put_is_worth_more_than_the_european():
    days = tuple((np.arange(12) + 1) / 12)
    pay = run.put(1.0)
    european = ch.value(ch.Product(days[-1:], pay), FLAT, constant, grid=GRID)
    american = ch.value(ch.Product(days, pay, exercise=pay), FLAT, constant, grid=GRID)
    forward = float(FLAT.forward(1.0)) / FLAT.spot
    exact = ch.black(forward, 1.0, 0.2, float(FLAT.discount(1.0)), False)
    assert european == pytest.approx(exact, abs=1e-6)
    assert american > european + 0.002


def test_the_challenger_gives_the_surface_back():
    """Our local vol, then our equation, on an option of the smile."""
    m = run.market()
    c, s, t, k = run.curve(m), run.surface(m), 1.0, 0.8
    forward, df = float(c.forward(t)) / m.spot, float(c.discount(t))
    p = ch.Product((t,), run.put(k))
    price = ch.value(p, c, run.own_var(m), run.cuts(m), grid=GRID)
    found = ch.implied_vol(price, forward, k, t, df, False)
    exact = float(s.svi.implied_vol(np.log(k / forward), t))
    assert found == pytest.approx(exact, abs=1e-5)


def test_the_library_grid_is_the_formula():
    gap = run._grid_gap(run.rebuilt(run.market()))
    assert max(gap["nodes_worst"], gap["past_band_worst"]) < 1e-3


@pytest.mark.parametrize("name", run.PRODUCTS)
def test_the_library_still_gives_the_recorded_price(name):
    """A change that moves it makes the file out of date: run `python -m
    validation.local_vol.run` again, then render."""
    recorded = run.saved("pinned")[name]
    assert run.pinned_price(name) == pytest.approx(recorded, abs=0.01)


def test_the_site_prices_what_the_file_says():
    """The site's route, from the product's name, against the recorded one."""
    m = run.market()
    price = site.unit(m, "up_out") * site.price(m, "up_out").npv
    assert price == pytest.approx(run.saved("products")["up_out"]["site"], abs=0.01)
