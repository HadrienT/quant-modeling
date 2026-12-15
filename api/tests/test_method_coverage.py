"""The coverage of the Analytic and PDE methods (blueprint/wp/36-term-sheet-
schedules.md, D4 to D6, lot 3).

Each (template, method) entry of method_coverage, in each start case it
declares, prices the same term sheet as the Monte Carlo of its script within
the Monte Carlo's error (D6): both read one term sheet, so a disagreement can
only come from the method. A case it does not declare is refused with its
reason, never priced by another method. The catalog carries the same
declarations for the page.

Started cases run on the synthetic smile of test_market_vega (ticker TEST)
and a fake close history; typed cases on a flat Black-Scholes market.
"""

import math
from datetime import date, timedelta

import pytest
from test_market_vega import RATE, SNAP, SPOT, _market

from app import fixings, market_snapshot, method_coverage as mc_cov
from app import pricing_service as ps
from app import product_templates
from app.schemas import ScriptedProductRequest

NOW, LATER, ALREADY = mc_cov.NOW, mc_cov.LATER, mc_cov.ALREADY
#: started 150 days before the market date, on a close of S0
START = SNAP - timedelta(days=150)
S0 = SPOT / 1.05

TYPED = dict(
    spot=80.0, vol=0.3, dividend=0.02, rate=0.05, valuation_date=date(2026, 6, 1)
)


def _calm(d: date) -> float:
    """From S0 on the start to today's spot, linearly: no barrier crossed."""
    w = (d - START).days / (SNAP - START).days
    return S0 * (1 - w) + SPOT * w


def _dip(d: date) -> float:
    """The calm path with a fall to 60 % of S0 two months in."""
    return 0.6 * S0 if 55 <= (d - START).days <= 60 else _calm(d)


def _closes(path):
    return fixings.OnOrBefore(
        (date.fromordinal(o), path(date.fromordinal(o)))
        for o in range(START.toordinal(), SNAP.toordinal())
        if date.fromordinal(o).weekday() < 5
    )


@pytest.fixture
def market(monkeypatch):
    m = _market()
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a: m)
    return m


@pytest.fixture(params=[_calm])
def history(request, monkeypatch, market):
    monkeypatch.setattr(fixings, "stored", lambda ticker, since: _closes(request.param))
    return request.param


def _started(product, **kw) -> ScriptedProductRequest:
    base = dict(
        product=product,
        ticker="TEST",
        rate=RATE,
        valuation_date=SNAP,
        start=START,
        maturity=1.0,
        model="black_scholes",
        n_paths=200_000,
        seed=11,
        greeks_method="none",
    )
    return ScriptedProductRequest(**{**base, **kw})


def _typed(product, **kw) -> ScriptedProductRequest:
    base = dict(product=product, **TYPED, n_paths=200_000, seed=4, greeks_method="none")
    return ScriptedProductRequest(**{**base, **kw})


def _agree(method, mc, rel=0.0):
    tol = 4 * mc.mc_std_error + rel * abs(method.npv) + 1e-9
    assert abs(method.npv - mc.npv) < tol, (method.npv, mc.npv, mc.mc_std_error)


def _covered(table, case, typed):
    return [
        slug
        for slug in table
        if mc_cov.refusal(
            slug, "analytic" if table is mc_cov.ANALYTIC else "pde", case, typed
        )
        is None
        and product_templates.get(slug).market != "rates"
        # the multi-asset closed forms: test_multi_asset_closed_form.py
        and product_templates.get(slug).underlyings == 1
    ]


# --- the declarations -------------------------------------------------------


def test_the_catalog_carries_the_declarations():
    for p in product_templates.catalog():
        methods = p["methods"]
        assert set(methods) == {"analytic", "pde", "mc"}
        for m, cases in methods.items():
            for case in mc_cov.CASES:
                for typed, key in ((False, "market"), (True, "typed")):
                    assert cases[case][key] == mc_cov.refusal(p["slug"], m, case, typed)
        assert p["defaultMethod"] == ("pde" if p["slug"] in mc_cov.PDE else "mc"), p[
            "slug"
        ]


def test_every_entry_is_a_template_its_method_prices():
    from app import pde_library

    assert set(mc_cov.PDE) == set(pde_library.PDE_PRODUCTS)
    for slug in mc_cov.ANALYTIC:
        product_templates.get(slug)


def test_a_method_never_stands_in_for_another():
    # outside its coverage a method answers with the reason (D4)
    with pytest.raises(ValueError, match="no closed form for"):
        ps.price_scripted_product(_typed("athena-autocall", engine="analytic"))
    with pytest.raises(ValueError, match="no PDE for"):
        ps.price_scripted_product(_typed("asian-call", engine="pde"))
    later = TYPED["valuation_date"] + timedelta(days=91)
    with pytest.raises(ValueError, match="starting later"):
        ps.price_scripted_product(_typed("european-call", engine="pde", start=later))
    with pytest.raises(ValueError, match="starting later"):
        ps.price_scripted_product(
            _typed("digital-call", engine="analytic", start=later)
        )


def test_a_forward_start_on_a_market_is_refused_by_the_closed_form(market):
    with pytest.raises(ValueError, match="forward smile"):
        ps.price_scripted_product(
            _started(
                "european-call", engine="analytic", start=SNAP + timedelta(days=60)
            )
        )


def test_the_variance_swap_closed_form_takes_typed_inputs(market):
    with pytest.raises(ValueError, match="log-contract"):
        ps.price_scripted_product(
            _started("variance-swap", engine="analytic", start=None)
        )


# --- D6: each entry against the Monte Carlo of its script -------------------


@pytest.mark.parametrize("product", _covered(mc_cov.ANALYTIC, NOW, True))
def test_analytic_now_is_the_monte_carlo(product):
    exact = ps.price_scripted_product(_typed(product, engine="analytic"))
    mc = ps.price_scripted_product(_typed(product, model="black_scholes"))
    assert exact.script == mc.script
    _agrees_with_mc(product, exact, mc)


@pytest.mark.parametrize("product", _covered(mc_cov.ANALYTIC, LATER, True))
@pytest.mark.parametrize("strike", [0.9, 1.0, 1.15])
def test_analytic_later_is_rubinsteins_forward_start(product, strike):
    later = TYPED["valuation_date"] + timedelta(days=91)
    req = dict(start=later, terms={"strike": strike})
    exact = ps.price_scripted_product(_typed(product, engine="analytic", **req))
    mc = ps.price_scripted_product(_typed(product, model="black_scholes", **req))
    assert "Rubinstein" in exact.diagnostics
    assert exact.script == mc.script
    _agree(exact, mc)
    # linear in today's spot: delta = price / spot, no gamma
    assert exact.greeks.delta == pytest.approx(exact.npv / TYPED["spot"], rel=1e-12)
    assert exact.greeks.gamma == 0.0


def test_a_forward_start_struck_at_the_money_is_today_s_option_scaled():
    # Rubinstein: S e^{-q t1} BS(1, k, T - t1); with no dividend nor rate
    # carry it is the option of the same length started today
    later = TYPED["valuation_date"] + timedelta(days=91)
    f = ps.price_scripted_product(
        _typed("european-call", engine="analytic", start=later, dividend=0.0)
    )
    t1 = (later - TYPED["valuation_date"]).days / 365.0
    T = float(f.diagnostics.split("T = ")[1].split(" ")[0])
    unit, _, _ = ps._black_scholes(
        "european-call", {"strike": 1.0}, 1.0, 0.05, 0.0, 0.3, T - t1
    )
    # (T read off the diagnostics, to 4 decimals)
    assert f.npv == pytest.approx(TYPED["spot"] * unit, rel=1e-4)


def test_the_variance_swap_closed_form_is_its_monte_carlo():
    exact = ps.price_scripted_product(
        _typed("variance-swap", engine="analytic", greeks_method="aad")
    )
    mc = ps.price_scripted_product(_typed("variance-swap", model="black_scholes"))
    _agree(exact, mc)
    # fair strike under a flat vol: E[252/n sum ln^2] = sigma^2 + O(dt) terms
    n = exact.diagnostics.split(" of ")[1].split(" ")[0]
    assert int(n) > 200
    assert exact.greeks.vega > 0


@pytest.fixture
def flat_smile(monkeypatch):
    """Every strike at one vol: the closed form's vol (the smile's at its
    strike) is then the Black-Scholes Monte Carlo's at any strike."""
    monkeypatch.setattr(ps, "_atm_implied_vol", lambda *a, **k: 0.22)


@pytest.mark.parametrize("product", _covered(mc_cov.ANALYTIC, ALREADY, False))
@pytest.mark.parametrize("strike", [0.9, 1.0, 1.1])
def test_analytic_already_is_the_monte_carlo(history, flat_smile, product, strike):
    # the state the past fixed: the strike k of the start's close S0
    terms = {"strike": strike}
    exact = ps.price_scripted_product(_started(product, engine="analytic", terms=terms))
    mc = ps.price_scripted_product(_started(product, terms=terms))
    assert exact.script == mc.script
    assert f"close {S0:.4f}" in exact.diagnostics
    # a digital's last step is exact in the Monte Carlo (no error), the
    # closed form a strike spread's limit
    _agrees_with_mc(product, exact, mc, rel=1e-7)


@pytest.mark.parametrize("product", _covered(mc_cov.PDE, NOW, True))
def test_pde_now_is_the_monte_carlo(product):
    pde = ps.price_scripted_product(_typed(product, engine="pde"))
    mc = ps.price_scripted_product(_typed(product, model="black_scholes"))
    _agrees_with_mc(product, pde, mc, rel=2e-3)


def _agrees_with_mc(product, method, mc, rel=0.0):
    if product.startswith("american"):
        # Longstaff-Schwartz is a lower bound of the script's weekly
        # (Bermudan) exercise, which the PDE prices and the Analytic method's
        # continuous exercise (issue 629) bounds from above: the American
        # only from above, within 2 % of its price
        assert mc.npv - 4 * mc.mc_std_error < method.npv < mc.npv + 0.02 * method.npv
    else:
        _agree(method, mc, rel=rel)


@pytest.mark.parametrize("product", _covered(mc_cov.PDE, ALREADY, False))
def test_pde_already_is_the_monte_carlo(history, product):
    pde = ps.price_scripted_product(_started(product, engine="pde"))
    mc = ps.price_scripted_product(_started(product))
    assert pde.script == mc.script
    assert pde.npv > 0
    _agrees_with_mc(product, pde, mc, rel=2e-3)


@pytest.mark.parametrize("history", [_dip], indirect=True)
@pytest.mark.parametrize(
    "product, left",
    [
        ("double-barrier-call", 0.0),  # knocked out at its low barrier
        ("double-no-touch", 0.0),
        ("down-and-in-put", None),  # knocked in: the put
        ("one-touch", None),  # touched: its payout at the end
    ],
)
def test_a_barrier_crossed_in_the_past_is_read_off_the_closes(history, product, left):
    pde = ps.price_scripted_product(_started(product, engine="pde"))
    mc = ps.price_scripted_product(_started(product))
    if left is not None:
        assert pde.npv == left and "knocked out" in pde.diagnostics
        assert abs(mc.npv) <= 4 * mc.mc_std_error + 1e-12
        return
    assert "barrier touched" in pde.model_choice.reason
    _agree(pde, mc, rel=2e-3)
    if product == "one-touch":
        # touched: its payout at the end, whatever the spot does
        assert pde.greeks.delta == pytest.approx(0.0, abs=1e-6)
