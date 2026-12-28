"""The floating cross-currency swap and the two euro curves of the xVA page
(issue #154, M4 and M6), on the real C++ library and the fake store of
test_xva: the €STR swaps are 20 bp below the Euribor ones.
"""

from __future__ import annotations

import math
from dataclasses import replace
from datetime import timedelta

import pytest
import quantmodeling as qm

from api.app import db, swaption_market, xva, xva_fx, xva_record
from api.app.db import SwapRate
from api.app.xva.demos import _Spec
from api.app.xva_schemas import XvaRequest
from api.tests.test_swaption_market import CURVE, DAY, PAR, trade
from api.tests.test_xva import (  # noqa: F401 -- store is a fixture
    EUR_PAR,
    PATHS,
    _recorded,
    client,
    run,
    sensitivities,
    store,
)

TWO = {"euro_two_curves": True}
OVERNIGHT = [SwapRate(t, r - 0.0020, 50) for t, r in PAR.items()]


# ── The curves ───────────────────────────────────────────────────────────────


def _euribor_and_estr(monkeypatch, estr):
    products = {xva_fx.EURIBOR_SWAP: {DAY: CURVE}, xva_fx.ESTR_SWAP: estr}
    monkeypatch.setattr(
        db, "dtcc_swap_curves", lambda product, since: products[product]
    )
    trades = [trade(e, t) for e, t in [(0.5, 10), (1.0, 2), (1.0, 5)] for _ in range(4)]
    monkeypatch.setattr(db, "dtcc_swaption_trades", lambda *_: trades)


def test_the_euribor_swaps_are_worth_zero_discounted_on_estr(monkeypatch):
    _euribor_and_estr(monkeypatch, {DAY: OVERNIGHT})
    r = xva_fx._foreign_rates(DAY, two_curves=True)
    index = r.index_curve()
    assert index != (r.times, r.dfs)
    for tenor, rate in PAR.items():
        swap = qm.price_swap(
            r.times, r.dfs, *index, 0.0, float(tenor), 0.0, 1, 1, 1.0, True, 0.0
        )
        assert swap["par_rate"] == pytest.approx(rate, abs=1e-10)
        # The €STR curve reprices its own swaps.
        assert xva_fx.par_coupon(r.times, r.dfs, tenor) == pytest.approx(
            rate - 0.0020, abs=1e-10
        )
    assert "€STR" in r.discount_label and "Euribor" in r.label
    fit = qm.calibrate_hull_white(r.times, r.dfs, *index, r.vols, 1, 1, None)
    assert (fit["mean_reversion"], fit["sigma"]) == (r.mean_reversion, r.sigma)


def test_one_curve_reads_nothing_of_estr(monkeypatch):
    _euribor_and_estr(monkeypatch, None)  # reading it would fail
    r = xva_fx._foreign_rates(DAY)
    assert r.projection is None and r.discount_label is None
    assert r.index_curve() == (r.times, r.dfs)


@pytest.mark.parametrize(
    "estr", [{}, {DAY: OVERNIGHT[:4]}, {DAY - timedelta(days=1): OVERNIGHT}]
)
def test_a_day_without_an_estr_curve_is_an_error(monkeypatch, estr):
    _euribor_and_estr(monkeypatch, estr)
    with pytest.raises(xva_fx.TwoCurrencyUnavailable, match="No €STR swap curve"):
        xva_fx._foreign_rates(DAY, two_curves=True)


def test_a_euribor_swap_longer_than_every_estr_swap_is_left_out(monkeypatch):
    _euribor_and_estr(monkeypatch, {DAY: OVERNIGHT[:-2]})  # up to 15 years
    r = xva_fx._foreign_rates(DAY, two_curves=True)
    assert [t for t, _ in r.quotes] == [1.0, 2.0, 3.0, 5.0, 7.0, 10.0, 15.0]
    assert (r.discount_end, r.swaps_left_out) == (15.0, True)
    # Both to 30 years: nothing is left out.
    _euribor_and_estr(monkeypatch, {DAY: OVERNIGHT})
    r = xva_fx._foreign_rates(DAY, two_curves=True)
    assert (r.discount_end, r.swaps_left_out) == (30.0, False)
    assert xva_fx._foreign_rates(DAY).discount_end is None


DOLLARS = _Spec("30Y in dollars", "swap", True, 30.0, 1e7, rate=0.05)
EUROS = _Spec("10Y in euros", "swap", True, 10.0, 1e7, currency="EUR")
SWAPTION = _Spec(
    "5Y into 5Y in euros", "swaption", True, 5.0, 1e7, start=5.0, currency="EUR"
)
FORWARD = _Spec("10Y forward", "fx_forward", True, 10.0, 1e7)


@pytest.mark.parametrize("left_out", [False, True])
@pytest.mark.parametrize("trade_in_euros", [EUROS, SWAPTION, FORWARD])
def test_a_trade_beyond_the_estr_curve_is_refused(
    monkeypatch, trade_in_euros, left_out
):
    """All three end in ten years: one more than the last €STR swap is accepted.
    Dollar trades do not count, whether Euribor swaps were left out or not."""
    market = xva_fx.market
    state = {"end": 9.0}

    def cut(*args, **kwargs):
        m = market(*args, **kwargs)
        kept = replace(m.rates, discount_end=state["end"], swaps_left_out=left_out)
        return replace(m, rates=kept)

    monkeypatch.setattr(xva_fx, "market", cut)

    def compute():
        return xva.compute(
            XvaRequest(portfolio="ledger", paths=1000, **TWO),
            book=lambda _: ("", "", [DOLLARS, trade_in_euros], [], None),
        )

    said = [w for w in compute().warnings if "stop at 9 years" in w]
    assert len(said) == (1 if left_out else 0)
    state["end"] = 8.99
    with pytest.raises(xva.XvaUnavailable, match="runs to 10: there is no curve"):
        compute()


def test_a_swaption_is_discounted_on_the_overnight_curve_of_its_day():
    trades = [trade(1.0, 5)] * 4 + [trade(1.0, 10, day=DAY - timedelta(days=1))] * 4
    curves = {DAY: CURVE, DAY - timedelta(days=1): CURVE}
    grid = swaption_market.atm_normal_vols(trades, curves, {DAY: OVERNIGHT})
    # The day without an overnight curve gives nothing.
    assert [(p.expiry, p.tenor) for p in grid.points] == [(1.0, 5)]
    assert grid.rejected == {"no swap curve that day": 4}
    # A swaption whose swap ends beyond the overnight curve is left out.
    short = {DAY: OVERNIGHT[:5]}  # up to 7 years
    far = swaption_market.atm_normal_vols([trade(1.0, 10)] * 4, {DAY: CURVE}, short)
    assert far.points == [] and far.rejected == {"no swap curve that day": 4}
    # The premium is paid at expiry: one more discount factor over the annuity's
    # own. Lower discounting: both rise, the volatility read off falls by the
    # annuity's rise alone.
    one = swaption_market.atm_normal_vols(trades, curves).points[0].normal_vol
    single = swaption_market._Curve(CURVE)
    double = swaption_market._Curve(CURVE, OVERNIGHT)
    expected = (
        one
        * (double.discount(1.0) / double.forward_swap(1.0, 5)[1])
        / (single.discount(1.0) / single.forward_swap(1.0, 5)[1])
    )
    assert grid.points[0].normal_vol == pytest.approx(expected, rel=2e-4)
    assert grid.points[0].normal_vol < one


# ── The option ───────────────────────────────────────────────────────────────


def _figures(body: dict) -> dict:
    return {k: v for k, v in body.items() if k != "compute_ms"}


def test_two_curves_are_off_unless_asked_for():
    off = run(portfolio="two_currencies")
    assert _figures(run(portfolio="two_currencies", euro_two_curves=False)) == (
        _figures(off)
    )
    foreign = off["market"]["foreign"]
    assert foreign["discount_curve_label"] is None
    assert "Two euro curves" not in [s["title"] for s in off["methodology"]]


def test_two_curves_move_the_trades_in_euros():
    off, on = run(portfolio="two_currencies"), run(portfolio="two_currencies", **TWO)
    # The euro swap keeps the traded Euribor rate; the coupon of the cross-currency
    # swap and the forward come from €STR.
    assert on["trades"][2]["fixed_rate"] == pytest.approx(EUR_PAR[10], abs=1e-10)
    assert on["trades"][3]["foreign_rate"] == pytest.approx(
        math.exp(0.033) - 1.0, abs=1e-9
    )
    ratio = on["trades"][4]["fixed_rate"] / off["trades"][4]["fixed_rate"]
    assert ratio == pytest.approx(math.exp(0.002 * 2.0), abs=1e-9)
    assert all(abs(t["value_today"]) < 1e-3 for t in on["trades"])
    assert on["adjustments"]["cva"]["value"] != off["adjustments"]["cva"]["value"]
    # The dollar swaps are what they were.
    assert on["trades"][:2] == [
        {
            **t,
            "incremental_cva": on["trades"][k]["incremental_cva"],
            "incremental_cva_error": on["trades"][k]["incremental_cva_error"],
            "marginal_cva": on["trades"][k]["marginal_cva"],
            "marginal_cva_error": on["trades"][k]["marginal_cva_error"],
        }
        for k, t in enumerate(off["trades"][:2])
    ]
    assert "€STR" in on["market"]["foreign"]["discount_curve_label"]
    assert "Two euro curves" in [s["title"] for s in on["methodology"]]


def test_two_curves_without_euros_change_nothing_and_say_so():
    off, on = run(portfolio="single_swap"), run(portfolio="single_swap", **TWO)
    assert on["adjustments"] == off["adjustments"]
    assert any("euro_two_curves changes nothing" in w for w in on["warnings"])


def test_two_curves_are_recorded_and_replayed(store):  # noqa: F811
    event = _recorded(store, portfolio="cross_currency_resets", **TWO)
    names = [m["name"] for m in event["payload"]["market_inputs"]]
    assert {"euribor_swap_curve", "estr_swap_curve"} <= set(names)
    replayed = xva_record.replay(event)
    assert replayed.differences == [] and replayed.drifted_inputs == []
    # The option decides the figure: without it the replay finds another one.
    del event["payload"]["request"]["euro_two_curves"]
    assert xva_record.replay(event).differences != []
    # A record from before the option had one curve, and names one.
    old = _recorded(store, portfolio="fx_forward")
    assert "estr_swap_curve" not in [m["name"] for m in old["payload"]["market_inputs"]]
    del old["payload"]["request"]["euro_two_curves"]
    assert xva_record.replay(old).differences == []


# ── The floating cross-currency swap ─────────────────────────────────────────


def test_the_basis_is_the_gap_between_the_two_curves():
    one = run(portfolio="cross_currency_floating")
    two = run(portfolio="cross_currency_floating", **TWO)
    gap = "minus the gap between Euribor and €STR"
    assert not any(gap in w for w in one["warnings"])
    assert any(gap in w for w in two["warnings"])
    (off,), (on,) = one["trades"], two["trades"]
    assert off["foreign_spread"] == pytest.approx(0.0, abs=1e-14)
    assert off["fixed_rate"] is None and off["foreign_rate"] is None
    # What makes the euro leg, Euribor plus the basis discounted on €STR, worth
    # its notional: written out here on the two curves.
    estr = qm.bootstrap_ois_curve(
        [], [(float(t), math.exp(0.033) - 1.0) for t in EUR_PAR]
    )
    t, d = estr["times"], estr["discount_factors"]
    index = swaption_market.projection_curve(
        t, d, [(float(k), r) for k, r in EUR_PAR.items()]
    )
    ends = [0.25 * k for k in range(1, 41)]
    df = qm.rate_curve_discount_factors(t, d, ends)
    p = [1.0, *qm.rate_curve_discount_factors(*index, ends)]
    coupons = sum((p[k] / p[k + 1] - 1.0) * df[k] for k in range(40))
    basis = (1.0 - df[-1] - coupons) / (0.25 * sum(df))
    assert on["foreign_spread"] == pytest.approx(basis, abs=1e-10)
    assert -0.0021 < basis < -0.0019


def test_resetting_the_notional_removes_most_of_the_exposure():
    constant = run(portfolio="cross_currency_floating")
    reset = run(portfolio="cross_currency_resets")
    (a,), (b,) = constant["trades"], reset["trades"]
    assert (a["resets"], b["resets"]) == (False, True)
    for t in (a, b):
        assert t["kind"] == "cross_currency_basis_swap" and t["currency"] == "EUR"
        assert abs(t["value_today"]) < 1e-3 and t["maturity"] == 10.0
    assert max(reset["exposure"]["ee"]) < 0.2 * max(constant["exposure"]["ee"])
    ratio = (
        reset["adjustments"]["cva"]["value"] / constant["adjustments"]["cva"]["value"]
    )
    assert 0.05 < ratio < 0.2
    # The same trade for the standardised approach, which does not see the reset.
    assert reset["capital"]["method"] == "sa_ccr"
    fixed = run(portfolio="cross_currency")
    assert (
        reset["capital"]["ead_today"]
        == pytest.approx(constant["capital"]["ead_today"], rel=1e-9)
        == pytest.approx(fixed["capital"]["ead_today"], rel=1e-9)
    )
    assert any("not at the one the market quotes" in w for w in reset["warnings"])
    assert "The floating cross-currency swap" in [
        s["title"] for s in reset["methodology"]
    ]


def test_the_sensitivities_take_a_constant_notional_and_refuse_a_reset():
    body = sensitivities(portfolio="cross_currency_floating")
    # The euros exchanged back at maturity: the CVA grows with the exchange rate.
    spot = next(r for r in body["second_factor"] if r["label"] == "EUR/USD spot")
    assert spot["cva"]["value"] < 0.0
    r = client.post(
        "/api/xva/sensitivities",
        json={"portfolio": "cross_currency_resets", "paths": PATHS},
    )
    assert r.status_code == 422 and "whose notional is reset" in r.json()["message"]


def test_the_sensitivities_refuse_two_curves():
    body = {"portfolio": "two_currencies", "paths": PATHS, **TWO}
    r = client.post("/api/xva/sensitivities", json=body)
    assert r.status_code == 422 and "one euro curve" in r.json()["message"]
    # Without euros the option means nothing, and that is said.
    said = sensitivities(portfolio="single_swap", **TWO)["warnings"]
    assert any("euro_two_curves changes nothing" in w for w in said)


def test_a_jump_at_default_is_refused_with_a_reset():
    body = {"jump_at_default": {"EUR": -0.2}, "paths": PATHS}
    r = client.post(
        "/api/xva/netting-set", json={"portfolio": "cross_currency_resets", **body}
    )
    assert r.status_code == 422 and "notional is reset" in r.json()["message"]
    jumped = run(portfolio="cross_currency_floating", **body)
    assert jumped["jump_at_default"] is not None


# ── The binding ──────────────────────────────────────────────────────────────


def _netting_set(trades, capital=None, **foreign):
    curve = [1.0, 30.0], [math.exp(-0.04), math.exp(-1.2)]
    second = {
        "discount_times": [1.0, 30.0],
        "discount_factors": [math.exp(-0.03), math.exp(-0.9)],
        "hull_white": (0.04, 0.01),
        "spot": 1.1,
        "fx_volatility": 0.08,
        "correlations": (0.5, 0.0, 0.0),
        **foreign,
    }
    hazard = [30.0], [0.02]
    return qm.xva_netting_set(
        *curve,
        (0.04, 0.01),
        trades,
        hazard,
        hazard,
        foreign=second,
        paths=1000,
        capital=capital,
    )


def test_the_binding_refuses_what_it_cannot_read():
    swap = {
        "kind": "cross_currency_basis_swap",
        "maturity": 5.0,
        "foreign_notional": 1.0,
        "domestic_notional": 1.1,
    }
    assert _netting_set([swap])["trade_values_today"][0] == pytest.approx(
        0.0, abs=1e-12
    )
    # Sold against bought: nothing is left for the capital either.
    back = {**swap, "receive_foreign": False, "resets": True}
    capital = {"pd": 0.01, "lgd": 0.6}
    alone, netted = (
        _netting_set(trades, capital=capital)["capital"]["ead_today"]
        for trades in ([swap], [swap, back])
    )
    assert netted < 0.2 * alone
    with pytest.raises(RuntimeError, match="foreign_index"):
        _netting_set([{**swap, "foreign_index": "euribor"}])
    with pytest.raises(RuntimeError, match="its times and its factors"):
        _netting_set([swap], projection_times=[1.0])
    # On €STR the euro leg is worth its notional whatever Euribor is.
    index = {
        "projection_times": [1.0, 30.0],
        "projection_factors": [math.exp(-0.032), math.exp(-0.96)],
    }
    value = _netting_set([swap], **index)["trade_values_today"][0]
    assert value > 0.005
    overnight = {**swap, "foreign_index": "discount"}
    assert _netting_set([overnight], **index)["trade_values_today"][0] == (
        pytest.approx(0.0, abs=1e-12)
    )
