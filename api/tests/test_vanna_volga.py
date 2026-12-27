"""Vanna and volga of the Analytic and PDE engines on /price (issue 549),
per unit of spot and of vol as the Monte Carlo's second order gives them.

Properties: the Black-Scholes vanilla's are the textbook formulas (vanna =
-e^{-qT} phi(d1) d2 / sigma, volga = vega d1 d2 / sigma) and a finite
difference of its price; every typed closed form's are the vol derivatives
of its own delta and vega; on the smile, of a parallel shift of it; the
PDE's agree with the closed form's on a Black-Scholes vanilla, within the
bump's truncation and the grid's error measured below; the PDE bumps the
vol (flat, or the local-vol grid in parallel) exactly as its C++ vega does,
and without greeks asked it does not bump.
"""

import math
from datetime import timedelta
from types import SimpleNamespace

import pytest
from test_forward_curve import SNAP as LV_SNAP, store  # noqa: F401 (fixture)
from test_market_vega import RATE, SNAP, _market
from test_scripted_typed import V

from app import market_snapshot, method_coverage, pde_library
from app import pricing_service as ps
from app import product_templates
from app.schemas import ScriptedProductRequest

TYPED = dict(valuation_date=V, spot=80.0, vol=0.3, dividend=0.02, rate=0.05)


def _typed(product, **kw) -> ScriptedProductRequest:
    return ScriptedProductRequest(**{"product": product, **TYPED, **kw})


def _phi(x: float) -> float:
    return math.exp(-0.5 * x * x) / math.sqrt(2.0 * math.pi)


@pytest.mark.parametrize("k", [0.7, 0.95, 1.0, 1.1, 1.4])
@pytest.mark.parametrize("product", ["european-call", "european-put"])
def test_the_vanillas_are_the_textbook_formulas_and_the_prices_differences(product, k):
    S, r, q, sigma, T = 80.0, 0.05, 0.02, 0.3, 0.75
    npv, g, _ = ps._black_scholes(product, {"strike": k}, S, r, q, sigma, T)
    sd = sigma * math.sqrt(T)
    d1 = (math.log(1.0 / k) + (r - q + 0.5 * sigma * sigma) * T) / sd
    d2 = d1 - sd
    # Haug, ch. 2: the same for a call and a put
    assert g["vanna"] == pytest.approx(
        -math.exp(-q * T) * _phi(d1) * d2 / sigma, rel=1e-12, abs=1e-15
    )
    assert g["volga"] == pytest.approx(g["vega"] * d1 * d2 / sigma, rel=1e-12)

    def v(s, vol):
        # the strike held in money: k x S fixed
        return ps._black_scholes(product, {"strike": k * S / s}, s, r, q, vol, T)[0]

    hs, hv = 1e-3 * S, 1e-3
    vanna = (
        v(S + hs, sigma + hv)
        - v(S + hs, sigma - hv)
        - v(S - hs, sigma + hv)
        + v(S - hs, sigma - hv)
    ) / (4 * hs * hv)
    volga = (v(S, sigma + hv) - 2 * npv + v(S, sigma - hv)) / (hv * hv)
    # truncation h^2 and cancellation 1e-16 x price / h^2: both near 1e-6
    assert g["vanna"] == pytest.approx(vanna, abs=1e-5)
    assert g["volga"] == pytest.approx(volga, rel=1e-5, abs=1e-4)


#: Every typed closed form today, and the forward-start vanillas
#: (Rubinstein) of a start three months on.
LATER = V + timedelta(days=91)
TYPED_CASES = [
    (slug, terms, None)
    for slug in method_coverage.ANALYTIC
    if product_templates.get(slug).market != "rates"
    and product_templates.get(slug).underlyings == 1
    for terms in (
        [{}]
        if slug in ("equity-forward", "variance-swap")
        else [{"strike": 0.9}, {"strike": 1.2}]
    )
] + [(slug, {"strike": 1.05}, LATER) for slug in ("european-call", "european-put")]


@pytest.mark.parametrize("product,terms,start", TYPED_CASES)
def test_each_closed_form_s_are_its_delta_and_vega_s_vol_derivatives(
    product, terms, start
):
    def priced(vol):
        kw = {"terms": terms, "vol": vol, "engine": "analytic"}
        if start is not None:
            kw["start"] = start
        return ps.price_scripted_product(_typed(product, **kw)).greeks

    g, h = priced(0.3), 1e-4
    up, down = priced(0.3 + h), priced(0.3 - h)
    assert g.vanna is not None and g.volga is not None
    scale = abs(g.vega) + 1.0
    # the delta and vega are exact: an h^2 truncation, below 1e-6 relative
    # (1.4e-7 measured on the digital call at 120 %)
    assert g.vanna == pytest.approx(
        (up.delta - down.delta) / (2 * h), rel=1e-6, abs=1e-7 * scale
    )
    assert g.volga == pytest.approx(
        (up.vega - down.vega) / (2 * h), rel=1e-6, abs=1e-7 * scale
    )
    if product == "equity-forward":
        assert g.vanna == 0.0 and g.volga == 0.0


@pytest.fixture
def chain(monkeypatch):
    m = _market()
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a: m)
    return m


@pytest.mark.parametrize(
    "product", ["european-call", "european-put", "digital-call", "digital-put"]
)
@pytest.mark.parametrize("k", [0.9, 1.1])
def test_on_the_smile_they_are_a_parallel_shift_s(chain, product, k, monkeypatch):
    # The smile-read closed form: each strike's own vol (sticky strike), a
    # digital the strike derivative of the vanilla; vega, vanna and volga
    # move the whole smile by one amount, its skew held.
    def req():
        return ScriptedProductRequest(
            product=product,
            ticker="TEST",
            rate=RATE,
            valuation_date=SNAP,
            engine="analytic",
            terms={"strike": k},
        )

    base = ps.price_scripted_product(req())
    timing = SimpleNamespace(script=base.script, day_count="ACT/365F")
    original = ps._atm_implied_vol

    def shifted(shift):
        monkeypatch.setattr(
            ps,
            "_atm_implied_vol",
            lambda *a, strike=None, **kw: original(
                timing, chain, SNAP, True, strike=strike
            )
            + shift,
        )
        return ps.price_scripted_product(req()).greeks

    h = 1e-4
    up, down = shifted(h), shifted(-h)
    g = base.greeks
    scale = abs(g.vega) + 1.0
    assert g.vanna == pytest.approx(
        (up.delta - down.delta) / (2 * h), rel=1e-6, abs=1e-7 * scale
    )
    assert g.volga == pytest.approx(
        (up.vega - down.vega) / (2 * h), rel=1e-6, abs=1e-7 * scale
    )


@pytest.mark.parametrize(
    "product,k",
    [("european-call", 1.0), ("european-call", 1.2), ("european-put", 0.8)],
)
def test_the_pde_s_are_the_closed_form_s(product, k):
    pde = ps.price_scripted_product(
        _typed(product, engine="pde", greeks_method="aad", terms={"strike": k})
    )
    exact = ps.price_scripted_product(
        _typed(product, engine="analytic", terms={"strike": k})
    )
    g, e = pde.greeks, exact.greeks
    # Two errors. The bump of +-1 vol point: a central difference, so its
    # truncation is h^2/6 of the third vol derivative, measured from the
    # closed form at the same h (2026-12-13) at most 5e-4 on the vanna and
    # 0.026 on the volga (1e-3 of it). The grid's (400 x 400, about 1e-4 of
    # the price): its error moves smoothly with the vol, so it nearly
    # cancels in the differences, measured at most 4e-5 on the vanna and
    # 5e-4 on the volga against the closed form's own bumps.
    h = 0.01
    bumped = [
        ps.price_scripted_product(
            _typed(product, engine="analytic", terms={"strike": k}, vol=0.3 + s)
        )
        for s in (h, -h)
    ]
    fd_vanna = (bumped[0].greeks.delta - bumped[1].greeks.delta) / (2 * h)
    fd_volga = (bumped[0].npv - 2 * exact.npv + bumped[1].npv) / (h * h)
    # the grid alone, against the same bumps of the closed form
    assert g.vanna == pytest.approx(fd_vanna, abs=2e-4)
    assert g.volga == pytest.approx(fd_volga, abs=2e-3)
    # both errors, against the exact derivatives
    assert g.vanna == pytest.approx(e.vanna, abs=1e-3)
    assert g.volga == pytest.approx(e.volga, rel=2e-3, abs=2e-3)
    assert "Vanna and volga by central bumps" in pde.model_choice.reason


def test_without_greeks_the_pde_skips_the_bumps():
    pde = ps.price_scripted_product(
        _typed("european-call", engine="pde", greeks_method="none")
    )
    assert pde.greeks.vanna is None and pde.greeks.volga is None
    assert "Vanna and volga" not in pde.model_choice.reason


def _spied(monkeypatch):
    """The PDE's calls, recorded: the priced one, then the two bumped."""
    calls = []
    solve = pde_library.qm.price_pde_local_vol

    def spy(inp):
        out = solve(inp)
        calls.append(out)
        return out

    monkeypatch.setattr(pde_library.qm, "price_pde_local_vol", spy)
    return calls


@pytest.mark.parametrize("market", ["typed", "local vol"])
def test_the_pde_bumps_the_vol_as_its_vega_does(
    market, store, monkeypatch  # noqa: F811
):
    # The vega (C++, by adjoint since issue 568: the derivative along
    # pde::shifted_vol's shift, the flat vol or the local-vol grid in
    # parallel) is what the two solves of the vanna and volga difference:
    # the Python shift is the C++ one. The +-1 point central difference
    # misses the exact derivative by its own O(h^2), measured on European
    # puts (T = 0.75, vol 0.15 to 0.4, K/S 0.8 to 1.2) at most 1.7e-3
    # relative in the wings and 7e-5 at the money; a wrong shift (relative
    # instead of parallel, another sign) misses by a factor.
    if market == "typed":
        req = _typed("european-put", engine="pde", greeks_method="aad")
    else:
        req = ScriptedProductRequest(
            product="european-put",
            ticker="AAA",
            valuation_date=LV_SNAP,
            maturity=0.75,
            engine="pde",
            greeks_method="aad",
        )
    calls = _spied(monkeypatch)
    pde = ps.price_scripted_product(req)
    assert pde.model_choice.model == (
        "black_scholes" if market == "typed" else "local_vol"
    )
    assert len(calls) == 3
    _, up, down = calls
    h = pde_library.VOL_BUMP
    g = pde.greeks
    assert (up["npv"] - down["npv"]) / (2 * h) == pytest.approx(g.vega, rel=2e-3)
    assert g.volga == pytest.approx(
        (up["npv"] - 2 * pde.npv + down["npv"]) / (h * h), rel=1e-12
    )
    assert math.isfinite(g.vanna) and g.vanna != 0.0
