"""A library product's smoothing width relative to its initial level (#376).

`# eps:` is a fraction of the product's s0, the ramp's half-width eps * s0.
Properties: at s0 = 100 the width is the absolute one the headers held
before, to the bit, and the greeks are those of a run smoothed at that
absolute width; the smoothed greeks are homogeneous -- the same relative
delta and vega on a spot of 100 and of 700, every level scaling with it --
which an absolute width breaks; s0 is the first date's fixing when the
product started in the past.
"""

from datetime import date

import pytest

from app import pricing_service as ps
from app import product_templates as pt
from app.schemas import ScriptedProductRequest

V = date(2026, 6, 1)


def _req(product, spot=100.0, **kw):
    base = dict(
        product=product,
        valuation_date=V,
        model="black_scholes",
        spot=spot,
        vol=0.25,
        rate=0.03,
        dividend=0.0,
        n_paths=20_000,
        seed=3,
        greeks_method="aad",
    )
    return ScriptedProductRequest(**{**base, **kw})


@pytest.mark.parametrize(
    "relative, absolute",
    [(0.00001, 0.001), (0.003, 0.3), (0.01, 1.0), (0.03, 3.0), (0.001, 0.1)],
)
def test_at_100_the_width_is_the_former_absolute_one_to_the_bit(relative, absolute):
    assert pt.width(relative, 100.0) == absolute


def test_the_width_needs_a_level():
    with pytest.raises(ValueError):
        pt.width(0.01, 0.0)


@pytest.mark.parametrize("slug", ["one-touch", "ladder-call"])
def test_at_100_the_greeks_are_those_of_the_absolute_width(slug):
    # the library's run (separate or joint) against a request that asks for
    # the absolute width itself: the same smoothed run, the same bits
    t = pt.get(slug)
    r = ps.price_scripted_product(_req(slug))
    asked = ps.price_scripted_product(_req(slug, fuzzy=True, default_eps=t.eps * 100))
    assert r.greeks.delta == asked.greeks.delta
    assert r.greeks.vega == asked.greeks.vega


@pytest.mark.parametrize("slug", ["one-touch", "ladder-call", "down-and-in-put"])
def test_the_smoothed_greeks_are_homogeneous_in_the_level(slug):
    # Under Black-Scholes a product whose levels are fractions of s0 sees a
    # spot of 700 as a spot of 100 rescaled: the same draws give the same
    # paths in proportion, so delta * S / price and vega / price do not move
    # (to rounding) -- with the width a fraction of s0. One-touch pays a cash
    # amount (its price does not scale), the ladder call and the put pay in
    # the spot's units (theirs does): the ratios hold for both.
    def ratios(spot, **kw):
        r = ps.price_scripted_product(_req(slug, spot=spot, **kw))
        return r.greeks.delta * spot / r.npv, r.greeks.vega / r.npv

    low, high = ratios(100.0), ratios(700.0)
    assert high[0] == pytest.approx(low[0], rel=1e-9)
    assert high[1] == pytest.approx(low[1], rel=1e-9)
    # an absolute width (the former header on any spot) is not homogeneous
    width = pt.width(pt.get(slug).eps, 100.0)
    absolute = ratios(700.0, fuzzy=True, default_eps=width)
    assert absolute[0] != pytest.approx(low[0], rel=1e-6)


def test_the_initial_level_is_the_first_dates_fixing_when_past():
    script = "2026-01-05\n    s0 = spot()\n2027-01-05\n    pays spot() / s0\n"
    fields = dict(
        valuation_date=V,
        model="black_scholes",
        spot=100.0,
        vol=0.25,
        rate=0.03,
        historical_fixings={"2026-01-05": [87.5]},
    )
    assert ps._initial_level(None, script, fields, False) == 87.5
    # started today: the spot it is priced on
    fields.pop("historical_fixings")
    assert ps._initial_level(None, script, fields, True) == 100.0
