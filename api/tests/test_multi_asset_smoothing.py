"""The smoothed greeks of the library's multi-asset products that compare
spots (issue #721, WP 26 § #721): altiplano, the worst-of autocall and the
worst-of reverse convertible get their greeks from a second run with their
comparisons smoothed at a width measured per product (`# eps:`, on each
underlying's performance), their price from the unsmoothed run; the
himalaya keeps its unsmoothed greeks, measured better than any width.

Properties, under correlated Black-Scholes on typed underlyings (the CI's
CPU): the price is the unsmoothed run's to the bit; the smoothed vega of
each asset agrees with a bump of that asset's vol on the unsmoothed price
where the unsmoothed adjoint misses most of it; the scripts' rewrites
(performances, the `alive` factor, the himalaya's zero) leave the hard
price unchanged to the bit.
"""

from datetime import date

import pytest
import quantmodeling as qm

from app import pricing_service as ps
from app import product_templates as pt
from app.schemas import ScriptedProductRequest

V = date(2026, 6, 1)
VOLS = (0.25, 0.30, 0.35)
SMOOTHED = ("altiplano", "worst-of-autocall", "worst-of-reverse-convertible")


def _req(product, vols=VOLS, **kw):
    base = dict(
        product=product,
        valuation_date=V,
        model="black_scholes",
        underlyings=[
            {"spot": s, "vol": v, "dividend": 0.01}
            for s, v in zip((100.0, 250.0, 40.0), vols)
        ],
        correlation=[[1.0 if i == j else 0.4 for j in range(3)] for i in range(3)],
        rate=0.03,
        n_paths=20_000,
        seed=5,
        greeks_method="aad",
        device="cpu",
    )
    return ScriptedProductRequest(**{**base, **kw})


def _vegas(r):
    risks = {x.label: x for x in r.risks}
    return [risks[f"vol[{i}]"] for i in range(3)]


def test_the_widths_are_read_from_the_headers():
    # measured in WP 26 § #721 (delta rmse among the widths whose vega bias
    # stays below 5 %, under Black-Scholes and local vol)
    widths = {s: (pt.get(s).eps, pt.get(s).greeks) for s in SMOOTHED}
    assert widths == {
        "altiplano": (0.01, "separate"),
        "worst-of-autocall": (0.05, "separate"),
        "worst-of-reverse-convertible": (0.01, "separate"),
    }
    himalaya = pt.get("himalaya")
    assert himalaya.eps is None and himalaya.greeks == "unsmoothed"


def test_a_width_on_several_underlyings_is_a_performances():
    # one width for every asset whatever its price: eps itself, where a
    # one-asset product's is eps times its initial level (#376)
    t = pt.get("worst-of-autocall")
    assert t.on_performances
    assert pt.template_width(t, 718.0) == pt.template_width(t, 20.0) == 0.05
    one = pt.get("one-touch")
    assert not one.on_performances and pt.template_width(one, 200.0) == 2.0


def test_a_multi_asset_template_cannot_smooth_a_level_times_a_fixing():
    text = pt.get("altiplano").text.replace(
        "spot(0) / s0 < barrier", "spot(0) < barrier * s0", 1
    )
    with pytest.raises(ValueError, match="compares performances"):
        pt.parse("altiplano", text)


@pytest.mark.parametrize("slug", SMOOTHED)
def test_separate_prices_unsmoothed_and_differentiates_smoothed(slug):
    r = ps.price_scripted_product(_req(slug))
    hard = ps.price_scripted_product(_req(slug, greeks_method="none"))
    assert r.npv == hard.npv  # the unsmoothed run's price, to the bit
    width = pt.get(slug).eps * 100
    assert (
        f"second run smoothed at +- {width:g} % of each underlying's initial "
        "level (on its performance)" in r.diagnostics
    )
    assert not any(w.code == "greeks_hard_threshold" for w in r.warnings)


@pytest.mark.parametrize("slug", SMOOTHED)
def test_the_smoothed_vegas_see_the_jump(slug):
    # Against a central bump of each asset's vol by +-0.01 on the unsmoothed
    # price, the same draws. The unsmoothed adjoint misses the barriers'
    # share of the vega (here 65 to 80 % of it, and altiplano's has the
    # wrong sign); the smoothed one is within 5 % of the bump -- WP 26 §5's
    # line for a width's vega bias, our own choice as no paper states one --
    # plus four of its own errors (at most 4.5 % here), and far closer
    # than the unsmoothed one.
    r = ps.price_scripted_product(_req(slug, n_paths=50_000))
    hard = ps.price_scripted_product(_req(slug, fuzzy=False, n_paths=50_000))
    for i in range(3):
        up = list(VOLS)
        dn = list(VOLS)
        up[i] += 0.01
        dn[i] -= 0.01
        pu = ps.price_scripted_product(
            _req(slug, vols=up, greeks_method="none", n_paths=50_000)
        )
        pd = ps.price_scripted_product(
            _req(slug, vols=dn, greeks_method="none", n_paths=50_000)
        )
        bump = (pu.npv - pd.npv) / 0.02
        smooth, unsmoothed = _vegas(r)[i], _vegas(hard)[i]
        assert abs(smooth.value - bump) < 0.05 * abs(bump) + 4 * smooth.std_error, i
        assert abs(smooth.value - bump) < 0.25 * abs(unsmoothed.value - bump), i


def test_the_himalaya_keeps_its_measured_unsmoothed_greeks():
    r = ps.price_scripted_product(_req("himalaya"))
    codes = [w.code for w in r.warnings]
    assert "greeks_hard_threshold" not in codes
    assert "greeks_unsmoothed_measured" in codes
    assert "greeks unsmoothed" in r.diagnostics
    # a request that asks for fuzzy itself is priced as it asks
    asked = ps.price_scripted_product(_req("himalaya", fuzzy=False))
    assert "greeks_hard_threshold" in [w.code for w in asked.warnings]


def test_only_the_measured_himalaya_bumps_its_hard_adjoint(monkeypatch):
    # its second order (#744, WP 26 § #744): the engine is told the jumps
    # were measured only for the library's unsmoothed product priced as the
    # library prices it -- not when the request asks for fuzzy itself, nor
    # for a product whose greeks come from a smoothed run
    seen = []
    engine = qm.price_script

    def spy(*a, **k):
        seen.append(k.get("second_order_jumps_measured"))
        return engine(*a, **k)

    monkeypatch.setattr(ps.qm, "price_script", spy)
    ps.price_scripted_product(_req("himalaya", second_order=True))
    assert seen == [True]
    seen.clear()
    ps.price_scripted_product(_req("himalaya", fuzzy=False, second_order=True))
    assert seen == [False]
    seen.clear()
    ps.price_scripted_product(_req("altiplano", second_order=True))
    assert seen and not any(seen)


# The scripts as they were before #721: the comparisons of altiplano on
# levels, the worst-of autocall's flows under `if alive = 1`, the
# himalaya's -1000 for a removed stock.
_BEFORE = {
    "altiplano": [
        (
            "spot(0) / s0 < barrier or spot(1) / s1 < barrier or spot(2) / s2 < barrier",
            "spot(0) < barrier * s0 or spot(1) < barrier * s1 or spot(2) < barrier * s2",
        )
    ],
    "himalaya": [
        (
            f"q{i} = in{i} * spot({i}) / s{i}",
            f"q{i} = in{i} * spot({i}) / s{i} - (1 - in{i}) * 1000",
        )
        for i in range(3)
    ],
    "worst-of-autocall": [
        (
            """    if worst >= autocall then
        pays alive * notional * (1 + coupon)
        alive = 0
    else
        if worst >= coupon_barrier then pays alive * notional * coupon endIf
    endIf""",
            """    if alive = 1 then
        if worst >= autocall then
            pays notional * (1 + coupon)
            alive = 0
        else
            if worst >= coupon_barrier then pays notional * coupon endIf
        endIf
    endIf""",
        ),
        (
            """    if worst >= coupon_barrier then
        pays alive * notional * (1 + coupon)
    else
        if worst < protection then pays alive * notional * worst else pays alive * notional endIf
    endIf""",
            """    if alive = 1 then
        if worst >= coupon_barrier then
            pays notional * (1 + coupon)
        else
            if worst < protection then pays notional * worst else pays notional endIf
        endIf
    endIf""",
        ),
    ],
}


def _before(slug, script):
    for new, old in _BEFORE[slug]:
        assert new in script, slug
        script = script.replace(new, old)
    return script


def _price(script, fuzzy=False, eps=0.01, seed=7):
    return qm.price_script(
        script,
        100.0,
        0.03,
        0.01,
        0.25,
        V.isoformat(),
        fuzzy=fuzzy,
        default_eps=eps,
        n_paths=20_000,
        seed=seed,
        spots=[100.0, 250.0, 40.0],
        dividends=[0.01] * 3,
        vols=list(VOLS),
        correlation=[1.0 if i == j else 0.4 for i in range(3) for j in range(3)],
        model="black_scholes",
    )


@pytest.mark.parametrize("slug", sorted(_BEFORE))
def test_the_rewrites_leave_the_price_unchanged(slug):
    script = pt.render(slug, {}, V)
    assert _price(script)["npv"] == _price(_before(slug, script))["npv"]


def test_the_alive_factor_removes_the_smoothed_autocalls_first_order_bias():
    # Under `if alive = 1`, a fuzzy flag tested in its own condition removes
    # alive^2 d instead of alive d at a redemption, which keeps part of a
    # redeemed path alive: a price bias of the order of the width (measured
    # +18 at 1 % on the page's request, +5.6 at 0.3 %). Paid times `alive`,
    # the smoothed price moves by the width's square (+0.06 at 1 %).
    script = pt.render("worst-of-autocall", {}, V)
    hard = _price(script)
    new = _price(script, fuzzy=True, eps=0.01)
    old = _price(_before("worst-of-autocall", script), fuzzy=True, eps=0.01)
    se = hard["mc_std_error"]
    assert abs(new["npv"] - hard["npv"]) < se
    assert old["npv"] - hard["npv"] > 10 * se
