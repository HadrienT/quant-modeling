"""The validation files of Heston and of the Bermudan swaption under
Hull-White (docs/validation/): the documents say what their results say, the
challengers are right where the answer is known, and the results are still what
the library gives."""

import importlib
import math

import pytest
from scipy.stats import norm

from validation import render
from validation.bermudan_hull_white import challenger as hw
from validation.bermudan_hull_white import run as hw_run
from validation.heston import challenger as he
from validation.heston import run as he_run

FILES = {"heston": "heston.md", "bermudan_hull_white": "bermudan-hull-white.md"}


@pytest.mark.parametrize("name", FILES)
def test_the_document_is_what_its_results_give(name):
    written = (render.DOCS / FILES[name]).read_text()
    assert written == render.render(name), "run python -m validation.render"


@pytest.mark.parametrize(
    "name, section, key, line",
    [
        ("heston", "formula", "spy_gap", "Formula: library against"),
        ("bermudan_hull_white", "calibration", "worst", "Fit to the 11 vols"),
    ],
)
def test_a_missed_limit_is_written_as_a_failure(name, section, key, line):
    tables = importlib.import_module(f"validation.{name}.tables")
    data = render.results(name)

    def result():
        rows = tables.criteria_table(data).splitlines()
        return next(x for x in rows if line in x)

    assert result().endswith("| pass |")
    data[section][key] = 1000.0
    assert result().endswith("| **fail** |")


@pytest.mark.parametrize("module", [he, hw])
def test_the_challenger_does_not_use_the_library(module):
    text = open(module.__file__).read()
    imports = [x for x in text.splitlines() if x.startswith(("import ", "from "))]
    assert imports
    assert not any(w in x for x in imports for w in ("quantmodeling", "api", "common"))


def test_the_heston_challenger_gives_the_published_price():
    """Fang and Oosterlee (2008): one year, at the money, no rates."""
    flat = he.Curve.flat(100.0, 0.0, 0.0)
    price = he.european(flat, he_run.PUBLISHED, 100.0, 1.0, True)[0]
    assert price == pytest.approx(5.785155435, abs=1e-7)


def test_the_heston_cliquet_without_vol_of_vol_is_black_scholes():
    """Four equal quarters, each a call spread at a constant vol of 20 %."""
    flat = he.Curve.flat(100.0, 0.03, 0.01)
    still = dict(v0=0.04, kappa=1.0, theta=0.04, xi=1e-3, rho=0.0)
    price = he.cliquet(flat, still, [0.25, 0.5, 0.75, 1.0], 0.03)
    g, sd = math.exp(0.02 / 4), 0.2 * math.sqrt(0.25)

    def call(k):
        d = math.log(g / k) / sd + sd / 2
        return g * norm.cdf(d) - k * norm.cdf(d - sd)

    exact = 4 * math.exp(-0.03) * (call(1.0) - call(1.03))
    assert price == pytest.approx(exact, abs=1e-6)


def test_the_bermudan_challenger_with_one_date_is_the_european():
    """The finite differences against the closed form."""
    t, c, (a, sigma) = hw_run.Trade(1, 1), hw_run.curve(), hw_run.params()
    K = hw_run.forward(t, c)
    closed = hw_run.BP * hw_run.europeans(t, K, a, sigma, c)[0]
    assert closed > 1
    pde = hw_run.pde(t, K, hw.flat(a, sigma), c)
    assert pde == pytest.approx(closed, abs=0.01)


@pytest.mark.parametrize("name", hw_run.TRADES)
def test_the_library_still_gives_the_recorded_bermudan(name):
    """A change that moves it makes the file out of date: run `python -m
    validation.bermudan_hull_white.run` again, then render."""
    recorded = hw_run.saved("pinned")[name]
    assert hw_run.pinned_price(name) == pytest.approx(recorded, abs=0.01)


@pytest.mark.parametrize(
    "name, tolerance",
    [("call", 1e-6), ("put", 0.15), ("forward", 0.05), ("cliquet", 0.05)],
)
def test_the_library_still_gives_the_recorded_heston_price(name, tolerance):
    """The formula, then three short simulations, seed included. The put's
    tolerance leaves room for a few paths that another compiler sends across the
    barrier."""
    recorded = he_run.saved("pinned")[name]
    assert he_run.pinned_price(name) == pytest.approx(recorded, abs=tolerance)


def test_the_site_still_fits_the_recorded_heston_parameters():
    """The fit behind every number of the Heston file."""
    recorded = he_run.saved("pinned")["fit"]
    assert he_run.pinned_fit() == pytest.approx(recorded, rel=1e-3)
