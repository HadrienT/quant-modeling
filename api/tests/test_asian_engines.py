"""POST /price/option/asian engines (issue #493): Vecer's PDE by default, exact
on the Monte Carlo's fixing dates; Turnbull-Wakeman only when asked by name."""

import pytest

from app import pricing_service as ps
from app.schemas import AsianAverageType, AsianRequest, EngineType


def _req(**kw) -> AsianRequest:
    terms = dict(
        spot=100.0, strike=100.0, maturity=1.0, rate=0.05, dividend=0.02, vol=0.25
    )
    terms.update(kw)
    return AsianRequest(is_call=terms.pop("is_call", True), **terms)


def test_the_default_is_the_pde_and_it_agrees_with_the_monte_carlo():
    req = _req()
    assert req.engine == EngineType.pde
    assert ps.asian_engine(req) == "pde"
    pde = ps.price_asian(req)
    mc = ps.price_asian(_req(engine=EngineType.mc, n_paths=400_000, seed=7))
    # The same contract (round(252 T) fixings): within the Monte Carlo's error.
    assert abs(pde.npv - mc.npv) < 4 * mc.mc_std_error
    assert "Vecer" in pde.diagnostics
    g = pde.greeks
    assert all(
        v is not None for v in (g.delta, g.gamma, g.vega, g.rho, g.theta)
    ), "the PDE returns its own greeks"


def test_turnbull_wakeman_only_by_name_and_labelled_an_approximation():
    req = _req(engine=EngineType.analytic, vol=0.5, maturity=2.0)
    assert ps.asian_engine(req) == "analytic"
    tw = ps.price_asian(req)
    pde = ps.price_asian(_req(vol=0.5, maturity=2.0))
    assert "approximation" in tw.diagnostics
    # Turnbull-Wakeman is high, the more so as sigma^2 T grows (Linetsky 2004).
    assert tw.npv > pde.npv


def test_a_geometric_asian_takes_its_closed_form():
    req = _req(average_type=AsianAverageType.geometric)
    assert ps.asian_engine(req) == "analytic"
    assert ps.price_asian(req).npv == pytest.approx(
        ps.price_asian(
            _req(average_type=AsianAverageType.geometric, engine=EngineType.analytic)
        ).npv,
        rel=0.0,
    )
