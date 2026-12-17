"""Discrete dividends on the market's forward curve (blueprint/wp/33-pde.md
§4.6, decision D2): the schedule data-ingest stored with the forwards
(options.chain_iv_dividends) becomes a proportional jump of the forward at
each ex-date, two pillars a second apart, shared by the PDE and the Monte
Carlo.

Properties: the expiries' forwards and discounts are unchanged; each jump is
1 - D / F(t-) of the forward just before; the C++ curve reads the same
forwards; a European between expiries prices the same under the PDE and the
Monte Carlo on that curve; the market says which dividends applied.
"""

import math

import pytest
import quantmodeling as qm
from test_forward_curve import EXPIRIES, SNAP, SPOT, forward, store  # noqa: F401

from app import chain_iv, db
from app import market_snapshot as ms
from app import pricing_service as ps
from app.schemas import ScriptedProductRequest

DIVS = [(0.1, 1.2), (0.35, 1.25), (0.6, 1.3), (0.85, 1.3), (1.6, 1.4)]


def test_the_expiries_are_unchanged_and_each_dividend_is_a_jump():
    plain = chain_iv.MarketCurve.of(EXPIRIES, SPOT, None)
    curve = chain_iv.MarketCurve.of(EXPIRIES, SPOT, None, DIVS)
    assert len(curve.dividends) == len(DIVS)
    assert curve.n_expiries == len(plain.times)
    by_t = dict(zip(curve.times, zip(curve.forwards, curve.discounts)))
    for t, f, df in zip(plain.times, plain.forwards, plain.discounts):
        assert by_t[t][0] == pytest.approx(f, rel=1e-14)
        assert by_t[t][1] == pytest.approx(df, rel=1e-14)
    for t, d, delta in curve.dividends:
        i = curve.times.index(t)
        f_before, f_after = curve.forwards[i], curve.forwards[i + 1]
        assert curve.times[i + 1] - t == pytest.approx(chain_iv.DIVIDEND_GAP)
        # the second pillar also carries a second of the carry: ~1e-9
        assert f_after / f_before == pytest.approx(1.0 - d / f_before, rel=1e-7)
        assert delta == pytest.approx(d / f_before, rel=1e-10)
    # A typed rate keeps the forwards and drops the discounts.
    typed = chain_iv.MarketCurve.of(EXPIRIES, SPOT, 0.03, DIVS)
    assert typed.forwards == curve.forwards and typed.discounts == ()


def test_the_cpp_curve_reads_the_jumps():
    curve = chain_iv.MarketCurve.of(EXPIRIES, SPOT, None, DIVS)
    kw = curve.kwargs()
    # A closed form at an expiry reads the expiry's forward, at a date
    # between them the dropped one.
    for t in (0.5, 1.0):
        v = qm.closed_form_on_curve("forward", SPOT, 0.0, 0.2, SPOT, t, **kw)
        assert v["forward"] == pytest.approx(forward(t), rel=1e-12)
    i = curve.times.index(0.6)
    v = qm.closed_form_on_curve("forward", SPOT, 0.0, 0.2, SPOT, 0.6 + 1e-3, **kw)
    assert v["forward"] < curve.forwards[i] * (1 - 1.29 / curve.forwards[i]) * 1.001


@pytest.fixture
def with_dividends(store, monkeypatch):  # noqa: F811
    monkeypatch.setattr(db, "options_chain_iv_dividends", lambda t, d: DIVS)
    ms.clear_caches()
    yield
    ms.clear_caches()


def test_the_market_says_which_dividends_applied(with_dividends):
    m = ms.local_vol_market("AAA", None, SNAP, 2.0)
    assert len(m.curve.dividends) == len(DIVS)
    codes = {w["code"] for w in m.warnings}
    assert "discrete_dividends" in codes and "continuous_dividends" not in codes


def test_without_a_schedule_the_market_says_so(store, monkeypatch):  # noqa: F811
    monkeypatch.setattr(db, "options_chain_iv_dividends", lambda t, d: [])
    ms.clear_caches()
    m = ms.local_vol_market("AAA", None, SNAP, 2.0)
    assert m.curve.dividends == ()
    assert "continuous_dividends" in {w["code"] for w in m.warnings}


def test_pde_and_monte_carlo_share_the_drop(with_dividends):
    # 0.75 y: two dividends inside, between the 0.5 and 1 y expiries.
    req = dict(product="european-put", ticker="AAA", valuation_date=SNAP, maturity=0.75)
    pde = ps.price_scripted_product(ScriptedProductRequest(**req, engine="pde"))
    mc = ps.price_scripted_product(
        ScriptedProductRequest(**req, model="local_vol", n_paths=200_000, seed=5)
    )
    assert abs(pde.npv - mc.npv) < 4 * mc.mc_std_error + 1e-3 * pde.npv
    assert math.isfinite(pde.greeks.delta)
