"""The Pricing page's PDE engine for library products (blueprint/wp/33-pde.md
lot P1, decision D6): the products PDE_PRODUCTS lists, priced by the 1D
finite-difference engine on the script's own dates.

Properties: on typed inputs the European is Black-Scholes; the American,
the barriers and the touches agree with the Monte Carlo of the same script
within its error; on the market's curve and local vol (the synthetic chain
of test_forward_curve) the European is the Monte Carlo's; the PDE refuses
the models it does not price, and its choice is announced.
"""

import math

import pytest
from test_forward_curve import SNAP, store  # noqa: F401 (fixture)
from test_scripted_typed import V, _bs_call

from app import pde_library
from app import pricing_service as ps
from app import product_templates as pt
from app.schemas import ScriptedProductRequest


def _typed(product, **kw):
    base = dict(
        product=product,
        valuation_date=V,
        spot=80.0,
        vol=0.3,
        dividend=0.02,
        rate=0.05,
        n_paths=200_000,
        seed=4,
    )
    return ScriptedProductRequest(**{**base, **kw})


def test_every_pde_product_is_in_the_library_with_its_terms():
    for slug, spec in pde_library.PDE_PRODUCTS.items():
        names = {p.name for p in pt.get(slug).params}
        for level in (spec.lower, spec.upper):
            assert level is None or level in names, slug
        if spec.payoff != "payout":
            assert "strike" in names, slug
        if spec.payoff != "vanilla":
            assert "payout" in names, slug


def test_the_typed_european_is_black_scholes():
    pde = ps.price_scripted_product(
        _typed("european-call", engine="pde", greeks_method="aad")
    )
    exact = ps.price_scripted_product(_typed("european-call", engine="analytic"))
    T = float(exact.diagnostics.split("T = ")[1].split(" ")[0])
    # both price to the script's last date from the valuation date
    assert pde.npv == pytest.approx(_bs_call(80, 80, 0.05, 0.02, 0.3, T), rel=2e-4)
    assert pde.mc_std_error == 0.0
    assert pde.discretisation_bias is not None
    assert abs(pde.discretisation_bias) < 1e-3 * pde.npv
    assert pde.greeks.gamma is not None and pde.greeks.vega is not None
    assert pde.model_choice.code == "pde_default"
    assert "Monte Carlo stays available" in pde.model_choice.reason


@pytest.mark.parametrize(
    "product",
    [
        "american-put",
        "up-and-out-call",
        "down-and-in-put",
        "one-touch",
        "double-no-touch",
        "double-barrier-call",
    ],
)
def test_the_pde_is_the_scripts_monte_carlo(product):
    # The double knock-outs too (#467): the conditioned step into a close
    # with both barriers is unbiased (see the double no-touch's test below)
    pde = ps.price_scripted_product(_typed(product, engine="pde", greeks_method="none"))
    mc = ps.price_scripted_product(
        _typed(product, model="black_scholes", greeks_method="none")
    )
    # Longstaff-Schwartz is a lower bound: the American only from above.
    tol = 4 * mc.mc_std_error + 2e-3 * abs(pde.npv) + 1e-3
    if product == "american-put":
        assert mc.npv - 4 * mc.mc_std_error < pde.npv < mc.npv + 0.02 * pde.npv
    else:
        assert abs(pde.npv - mc.npv) < tol, (pde.npv, mc.npv, mc.mc_std_error)


def test_the_double_no_touch_is_its_exact_simulation():
    # The reference simulates Black-Scholes exactly on the script's 123
    # closes, as times from the valuation date (numpy, 16,000,000 paths,
    # seed 11, 2026-12-13): 15.3463 +- 0.0089; a 1600 x 8000 PDE gives
    # 15.3577. The library's Monte Carlo, conditioned on both knock-outs of
    # each close, agrees (15.354 +- 0.011 at seed 4, 15.333 +- 0.009 at
    # seed 5). #467 had it 1.6 % above references that, until WP 36 lot 3,
    # moved every date a day on: the Monte Carlo was right, they were low.
    pde = ps.price_scripted_product(
        _typed("double-no-touch", engine="pde", greeks_method="none")
    )
    assert abs(pde.npv - 15.3463) < 4 * 0.0089
    assert abs(pde.npv - 15.3577) < 0.01
    mc = ps.price_scripted_product(
        _typed("double-no-touch", model="black_scholes", greeks_method="none")
    )
    assert abs(mc.npv - 15.3463) < 4 * math.hypot(mc.mc_std_error, 0.0089)


def test_the_pde_refuses_a_model_it_does_not_price():
    with pytest.raises(ValueError, match="engine='mc'"):
        ps.price_scripted_product(
            _typed("european-call", engine="pde").model_copy(update={"model": "heston"})
        )
    with pytest.raises(ValueError, match="no PDE for"):
        ps.price_scripted_product(_typed("asian-call", engine="pde"))


def test_on_the_market_the_european_is_the_local_vol_monte_carlo(store):  # noqa: F811
    req = dict(product="european-put", ticker="AAA", valuation_date=SNAP, maturity=0.75)
    pde = ps.price_scripted_product(ScriptedProductRequest(**req, engine="pde"))
    mc = ps.price_scripted_product(
        ScriptedProductRequest(**req, model="local_vol", n_paths=200_000, seed=3)
    )
    assert pde.model_choice.model == "local_vol"
    assert abs(pde.npv - mc.npv) < 4 * mc.mc_std_error + 1e-3 * pde.npv
    assert math.isfinite(pde.greeks.gamma)


@pytest.fixture
def smile(monkeypatch):
    from test_market_vega import _market

    from app import market_snapshot

    m = _market()
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a: m)
    return m


@pytest.mark.parametrize("product", ["european-call", "european-put"])
@pytest.mark.parametrize("strike", [0.85, 1.0, 1.2])
def test_flat_black_scholes_reads_the_smile_at_the_strike(smile, product, strike):
    # #558: the PDE's Black-Scholes is the analytic tab's, the smile's vol at
    # the option's strike (sticky strike), not the at-the-money vol
    from test_market_vega import RATE, SNAP

    req = dict(
        product=product,
        ticker="TEST",
        rate=RATE,
        valuation_date=SNAP,
        terms={"strike": strike},
        greeks_method="none",
    )
    pde = ps.price_scripted_product(
        ScriptedProductRequest(**req, engine="pde", model="black_scholes")
    )
    exact = ps.price_scripted_product(ScriptedProductRequest(**req, engine="analytic"))
    assert pde.model_choice.model == "black_scholes"
    assert "at the option's strike" in pde.model_choice.reason
    assert pde.npv == pytest.approx(exact.npv, rel=2e-4)


def test_flat_black_scholes_reads_a_touch_at_its_level(smile):
    from test_market_vega import RATE, SNAP

    req = dict(product="one-touch", ticker="TEST", rate=RATE, valuation_date=SNAP)
    pde = ps.price_scripted_product(
        ScriptedProductRequest(**req, engine="pde", model="black_scholes")
    )
    level = pt.get("one-touch").params
    level = next(p.default for p in level if p.name == "level")
    assert f"at the touch level {level * smile.spot:.4f}" in pde.model_choice.reason


@pytest.mark.parametrize("product", ["european-put", "digital-call"])
def test_the_three_engines_price_one_black_scholes(smile, product):
    # #595: the Monte Carlo's black_scholes reads the smile where the analytic
    # and PDE tabs do (pde_library.smile_point), not at the money: a K = 85 %
    # put agrees on all three within the MC's error, a 110 % digital on the
    # PDE and the MC (the analytic digital is the smile's call spread, skew
    # included since #555, which one flat vol does not price)
    from test_market_vega import RATE, SNAP

    strike = 0.85 if product == "european-put" else 1.1
    req = dict(
        product=product,
        ticker="TEST",
        rate=RATE,
        valuation_date=SNAP,
        terms={"strike": strike},
        greeks_method="none",
        model="black_scholes",
    )
    pde = ps.price_scripted_product(ScriptedProductRequest(**req, engine="pde"))
    mc = ps.price_scripted_product(
        ScriptedProductRequest(**req, engine="mc", n_paths=400_000, seed=5)
    )
    if product == "european-put":
        exact = ps.price_scripted_product(
            ScriptedProductRequest(**req, engine="analytic")
        )
        assert pde.npv == pytest.approx(exact.npv, rel=2e-4)
    assert abs(mc.npv - pde.npv) < 4 * mc.mc_std_error + 2e-4 * pde.npv
    where = mc.model_choice.calibration.flat_vol_point
    assert where == f"at the option's strike {strike * smile.spot:.4f} and expiry"


def test_the_smile_point_of_each_kind_of_product():
    # #595: strike, touch level, the money, or undefined (a product the list
    # does not hold, priced at the money by the Monte Carlo)
    assert pde_library.smile_point("asian-call", {}) is None
    assert pde_library.smile_point("double-no-touch", {})[1] is None
    assert pde_library.smile_point("one-touch", {"level": 0.9})[1] == 0.9
    assert pde_library.smile_point("european-call", {"strike": 1.2})[1] == 1.2
