"""model='hull_white' on the scripting endpoint: the equity under stochastic
Hull-White rates fitted to the currency's government curve from the
database. The real native module prices; only the curve lookup is replaced."""

import math
from datetime import date

import pytest
from pydantic import ValidationError

from app import pricing_service, rates
from app.schemas import ScriptRequest

TODAY = date(2026, 9, 29)
ZERO = 0.035  # a flat continuously compounded curve, for the checks below


@pytest.fixture
def curve(monkeypatch):
    times = [0.25, 0.5, 1, 2, 3, 5, 7, 10, 20, 30]
    snap = rates.DiscountCurveSnapshot(
        "USD", TODAY, times, [math.exp(-ZERO * t) for t in times]
    )
    monkeypatch.setattr(rates, "currency_discount_curve", lambda c: snap)
    return snap


def _req(script: str, **kw) -> ScriptRequest:
    base = dict(
        script=script,
        model="hull_white",
        spot=100.0,
        vol=0.2,
        rate=0.0,  # ignored: the curve is the database's
        valuation_date=TODAY,
        n_paths=100_000,
        seed=5,
    )
    return ScriptRequest(**{**base, **kw})


def test_a_zero_coupon_bond_is_the_curve_whatever_the_rate_vol(curve):
    for sigma in (0.005, 0.02):
        r = pricing_service.price_script(
            _req("2031-09-29\n    pays 1\n", hull_white={"sigma": sigma})
        )
        T = (date(2031, 9, 29) - TODAY).days / 365.0
        assert r.npv == pytest.approx(
            math.exp(-ZERO * T), abs=4 * r.mc_std_error + 1e-9
        )
    assert r.model_choice.model == "hull_white"
    assert "hull_white" in r.diagnostics


def test_a_correlated_call_gains_from_positive_rho(curve):
    call = "2036-09-29\n    pays max(spot() - 150, 0)\n"
    lo = pricing_service.price_script(
        _req(call, hull_white={"rho": -0.6, "sigma": 0.015})
    )
    hi = pricing_service.price_script(
        _req(call, hull_white={"rho": 0.6, "sigma": 0.015})
    )
    assert hi.npv - lo.npv > 4 * math.hypot(hi.mc_std_error, lo.mc_std_error)


def test_a_currency_without_a_curve_is_an_error_not_a_flat_rate(monkeypatch):
    def unavailable(c):
        raise rates.RatesUnavailable("CHF: no free curve")

    monkeypatch.setattr(rates, "currency_discount_curve", unavailable)
    with pytest.raises(ValueError, match="needs the CHF discount curve"):
        pricing_service.price_script(
            _req("2027-09-29\n    pays 1\n", hull_white={"currency": "CHF"})
        )


def test_hull_white_without_spot_and_vol_needs_a_ticker():
    with pytest.raises(ValidationError, match="requires spot and vol"):
        ScriptRequest(script="2027-09-29\n    pays 1\n", model="hull_white", rate=0.0)


# ── The library's digitals and knock-outs (#975) ─────────────────────────────


def _library(product: str, greeks: str = "aad", **kw):
    from app.schemas import ScriptedProductRequest

    base = dict(
        product=product,
        model="hull_white",
        spot=100.0,
        vol=0.25,
        rate=0.0,
        hull_white={"sigma": 0.01, "rho": 0.2},
        valuation_date=TODAY,
        n_paths=50_000,
        seed=3,
        greeks_method=greeks,
    )
    return pricing_service.price_scripted_product(
        ScriptedProductRequest(**{**base, **kw})
    )


@pytest.mark.parametrize("product", ["digital-call", "digital-put", "phoenix-autocall"])
def test_a_library_jump_has_the_vega_of_its_bumped_price(curve, product):
    """The model has no closed form over its last step, so lastStepDigital's
    own greeks read zero there: the library takes them from the smoothed
    threshold. Before, the digitals showed a delta and a vega of 0 and the
    phoenix, whose redemption is a digital, a vega of -130 for -488."""
    r = _library(product)
    assert "greeks from a second run" in r.diagnostics
    assert not any(w.code == "greeks_hard_threshold" for w in r.warnings)
    assert len({w.code for w in r.warnings}) == len(r.warnings)
    up, dn = (_library(product, "none", vol=v).npv for v in (0.26, 0.24))
    vega = next(x for x in r.risks if x.label == "vol")
    assert vega.value == pytest.approx((up - dn) / 0.02, rel=0.05)
    assert vega.std_error > 0


def test_a_library_digital_priced_as_the_user_asks_is_warned_about(curve):
    r = _library("digital-call", fuzzy=True)
    assert r.greeks.delta == 0.0
    assert any(w.code == "greeks_hard_threshold" for w in r.warnings)
