"""The volatility of the exchange rate and of each share by period
(blueprint/wp/23-xva.md §20, M1): the request's `volatility_term_structure`."""

from __future__ import annotations

import math
from dataclasses import replace

import pytest
import quantmodeling as qm

from api.app import portfolio_models, spot_volatility, vol_smile, xva_fx
from api.app.util import norm_cdf
from api.tests.test_portfolio_xva import (  # noqa: F401 — fixtures
    AS_OF,
    _forward,
    _option,
    _pf,
    _swap,
    euro_history,
    ledger,
    post,
    risks,
    shares,
)
from api.tests.test_portfolio_xva_shares import _book, _pf_of
from api.tests.test_xva import PATHS, client, run, store  # noqa: F401

#: A volatility that rises, and one that falls, with the expiry.
RISING = {0.25: 0.055, 0.5: 0.060, 1.0: 0.068, 2.0: 0.080}
#: Total variances at the money: a volatility from 40 % at a month to 26 %.
SLICES = {1 / 12: 0.40, 0.26: 0.34, 0.51: 0.31, 1.02: 0.28, 2.05: 0.26}


def smile(shift: float = 0.0) -> vol_smile.Smile:
    """SVI slices with the skew of a share, every volatility up by `shift`
    in proportion."""
    slices = []
    for t, vol in SLICES.items():
        w = (vol * (1.0 + shift)) ** 2 * t
        # b (rho x + sqrt(x² + s²)) + a, worth w at the money.
        b, s = 0.25 * w, 0.2
        slices.append(
            {"ttm": t, "a": w - b * s, "b": b, "rho": -0.6, "m": 0.0, "sigma": s}
        )
    return vol_smile.Smile("AAA", AS_OF, 100.0, 0.04, 0.015, tuple(slices), (), (), ())


@pytest.fixture
def smiles(monkeypatch):
    state = {"smile": smile()}
    monkeypatch.setattr(portfolio_models, "_smile", lambda *a: state["smile"])
    return state


@pytest.fixture
def fx_vols(monkeypatch, store):  # noqa: F811
    """The EUR/USD market of test_xva with the volatilities of the test."""
    original = xva_fx.market
    state = {"vols": dict(RISING), "straddles": 40}

    def market(*args, **more):
        m = original(*args, **more)
        points = [
            xva_fx.FxVolatility(t, v, v, v, state["straddles"], v)
            for t, v in state["vols"].items()
        ]
        longest = max(state["vols"])
        vol = qm.cross_currency_fx_volatility(
            args[3],
            (m.rates.mean_reversion, m.rates.sigma),
            m.correlations(),
            longest,
            state["vols"][longest],
            [],
        )["spot_volatility"]
        return replace(
            m,
            fx_volatilities=points,
            calibration_expiry=longest,
            spot_volatility=vol,
        )

    monkeypatch.setattr(xva_fx, "market", market)
    return state


ON = {"volatility_term_structure": True}


def without_time(body: dict) -> dict:
    return {k: v for k, v in body.items() if k != "compute_ms"}


def test_off_is_the_default_and_changes_nothing(fx_vols):
    body = run(portfolio="cross_currency")
    same = run(portfolio="cross_currency", volatility_term_structure=False)
    assert without_time(body) == without_time(same)
    assert body["market"]["foreign"]["volatility_term_structure"] == []
    assert not any("changes with time" in s["title"] for s in body["methodology"])


def test_every_expiry_of_the_exchange_rate_is_repriced(fx_vols):
    off, on = run(portfolio="cross_currency"), run(portfolio="cross_currency", **ON)
    market = on["market"]["foreign"]
    points = market["volatility_term_structure"]
    assert [p["expiry"] for p in points] == list(RISING)
    for p, v in zip(points, market["fx_volatilities"], strict=True):
        assert p["market"] == RISING[p["expiry"]]
        assert p["model"] == pytest.approx(p["market"], abs=1e-10)
        assert v["model"] == pytest.approx(v["market"], abs=1e-10)
        assert p["lowest"] is None
    # The average is close to the single volatility (the rates apart).
    single = off["market"]["foreign"]["spot_volatility"]
    assert market["spot_volatility"] == pytest.approx(single, rel=0.02)
    periods = [p["spot_volatility"] for p in points]
    assert periods == sorted(periods) and periods[-1] > single
    # The trades are worth the same today, and so is SA-CCR's exposure: its
    # deltas and add-ons read no volatility of the model.
    assert on["value_today"] == off["value_today"]
    assert on["capital"]["ead_today"] == pytest.approx(off["capital"]["ead_today"])
    assert on["adjustments"]["cva"]["value"] != off["adjustments"]["cva"]["value"]
    assert any("changes with time" in s["title"] for s in on["methodology"])


def test_an_expiry_that_needs_a_negative_variance_is_left_out_and_named(fx_vols):
    fx_vols["vols"] = {0.5: 0.09, 1.0: 0.05, 2.0: 0.08}
    body = run(portfolio="cross_currency", **ON)
    half, year, two = body["market"]["foreign"]["volatility_term_structure"]
    assert year["spot_volatility"] is None and year["lowest"] > 0.05
    assert year["model"] > year["lowest"]
    for p in (half, two):
        assert p["model"] == pytest.approx(p["market"], abs=1e-10)
    (said,) = [w for w in body["warnings"] if "left out of the calibration" in w]
    assert "EUR/USD at 1 year, 5.0 %" in said
    # The longest one out: the trades are extrapolated from the one before.
    fx_vols["vols"] = {0.5: 0.09, 1.0: 0.05}
    body = run(portfolio="cross_currency", **ON)
    assert body["market"]["foreign"]["calibration_expiry"] == 0.5


def test_a_dollar_netting_set_says_that_it_has_no_volatility_to_change(
    store,
):  # noqa: F811
    on, off = run(portfolio="single_swap", **ON), run(portfolio="single_swap")
    assert on["adjustments"] == off["adjustments"]
    assert any("changes nothing here" in w for w in on["warnings"])


def black(forward, strike, deviation, call):
    d1 = math.log(forward / strike) / deviation + 0.5 * deviation
    d2 = d1 - deviation
    if call:
        return forward * norm_cdf(d1) - strike * norm_cdf(d2)
    return strike * norm_cdf(-d2) - forward * norm_cdf(-d1)


def test_the_options_of_a_share_are_at_the_smiles_term_structure(smiles):
    pf = _pf(_option(100.0), _option(98.0, call=False, years=1), quantity=1000.0)
    off, on = ledger(pf), ledger(pf, **ON)
    (share,) = on["market"]["equities"]
    points = share["volatility_term_structure"]
    expiries = [p["expiry"] for p in points]
    assert expiries == sorted(expiries) and len(points) >= 5
    for p in points:
        assert p["model"] == pytest.approx(p["market"], abs=1e-10)
        # On the smile, all as far from the forward.
        s = smiles["smile"]
        assert p["market"] == pytest.approx(s.implied_vol(p["strike"], p["expiry"]))
        assert p["strike"] / s.forward(p["expiry"]) == pytest.approx(
            points[-1]["strike"] / s.forward(points[-1]["expiry"])
        )
    # The options are worth what they were, each at its own volatility of the
    # smile (test_option_smiles.py): only the exposure in between moves.
    (long_on, short_on), (long_off, short_off) = on["trades"], off["trades"]
    assert long_on["value_today"] == pytest.approx(long_off["value_today"], rel=1e-9)
    assert short_on["value_today"] == pytest.approx(short_off["value_today"], rel=1e-4)
    assert on["adjustments"]["cva"]["value"] != off["adjustments"]["cva"]["value"]
    (one_year,) = [p for p in points if abs(p["expiry"] - short_on["tenor"]) < 1e-9]
    ratio = one_year["market"] / points[-1]["market"]
    assert ratio > 1.05
    assert any("one volatility per period" in w for w in on["warnings"])
    assert not any("one volatility per period" in w for w in off["warnings"])


def test_a_short_option_is_worth_black_at_its_volatility(smiles):
    """The forward and the discount come from two call-put parities, so
    nothing but the volatility is under test."""
    legs = [_option(k, call=c, years=1) for k in (90.0, 110.0) for c in (True, False)]
    body = ledger(_pf(_option(100.0), *legs, quantity=1.0), **ON)
    c90, p90, c110, p110 = (t["value_today"] for t in body["trades"][1:])
    discount = ((c90 - p90) - (c110 - p110)) / 20.0
    forward = 90.0 + (c90 - p90) / discount
    tenor = body["trades"][1]["tenor"]
    for strike, call, value in ((90.0, True, c90), (110.0, False, p110)):
        deviation = smiles["smile"].implied_vol(strike, tenor) * math.sqrt(tenor)
        expected = discount * black(forward, strike, deviation, call)
        assert value == pytest.approx(expected, rel=1e-3)


def test_without_a_chain_the_volatility_stays_constant_and_it_is_said():
    pf = _pf(_option(100.0))
    off, on = ledger(pf), ledger(pf, **ON)
    assert on["adjustments"] == off["adjustments"]
    assert on["market"]["equities"][0]["volatility_term_structure"] == []
    assert any("no term structure" in w for w in on["warnings"])


def test_with_an_american_a_jump_and_a_margin(smiles):
    pf = _pf(_option(100.0), quantity=1000.0)
    for extra in ({}, {"jump_at_default": {"AAA": -0.3}}):
        body = ledger(pf, **ON, **extra)
        assert body["market"]["equities"][0]["volatility_term_structure"]
        assert body["adjustments"]["cva"]["value"] < 0
    # An American put takes it too, and is dearer than its European.
    american = _option(110.0, call=False, product="american_vanilla")
    european = _option(110.0, call=False)
    r = post(_pf(american, european, quantity=1000.0), **ON)
    assert r.status_code == 200, r.text
    a, e = (t["value_today"] for t in r.json()["trades"])
    assert a > e > 0


def test_the_sensitivities_are_to_the_volatility_of_each_expiry(smiles):
    pf = _pf(_option(100.0), _option(98.0, call=False, years=1), quantity=1000.0)
    body = risks(pf, seed=5, **ON).json()
    rows = [
        q
        for q in body["second_factor"]
        if q["label"].startswith("market volatility of AAA at ")
    ]
    points = ledger(pf, **ON)["market"]["equities"][0]["volatility_term_structure"]
    assert [q["expiry"] for q in rows] == [p["expiry"] for p in points]
    assert [q["level"] for q in rows] == [p["market"] for p in points]
    assert len({q["label"] for q in rows}) == len(rows)
    assert all(q["move_label"] == "+1 volatility point" for q in rows)
    # SA-CVA: every volatility by the same relative amount.
    (aaa,) = body["sa_cva"]["equities"]
    vega = sum(q["level"] * q["cva_unilateral"]["value"] for q in rows)
    assert vega < 0
    assert aaa["vega"] == pytest.approx(vega, rel=1e-9)
    # And it is the CVA of a smile moved by that amount, on the same draws.
    h, moved = 1e-5, {}
    for sign in (+1, -1):
        smiles["smile"] = smile(sign * h)
        moved[sign] = risks(pf, seed=5, **ON).json()["adjustments"]["cva_unilateral"]
    finite = (moved[1]["value"] - moved[-1]["value"]) / (2 * h)
    assert aaa["vega"] == pytest.approx(finite, rel=2e-3)


def test_the_euro_sensitivities_keep_one_row_per_expiry(fx_vols):
    r = client.post(
        "/api/xva/sensitivities",
        json={"portfolio": "two_currencies", "paths": PATHS, **ON},
    )
    assert r.status_code == 200, r.text
    body = r.json()
    rows = [q for q in body["second_factor"] if "market volatility" in q["label"]]
    assert [q["label"] for q in rows] == [
        "market volatility of EUR/USD at " + at
        for at in ("3 months", "6 months", "1 year", "2 years")
    ]
    (euro,) = body["sa_cva"]["currencies"]
    assert euro["fx_vega"] == pytest.approx(
        sum(q["level"] * q["cva_unilateral"]["value"] for q in rows), rel=1e-9
    )


def test_the_audit_record_names_the_volatilities(fx_vols, store):  # noqa: F811
    run(portfolio="cross_currency", **ON)
    _, payload = store["events"][-1]
    names = [m.name for m in payload.market_inputs]
    assert "volatility_term_structure:EURUSD" in names


def test_quotes_too_close_are_one_and_those_past_the_smile_are_not_read(smiles):
    from api.app import xva_equity

    share = xva_equity.AssetMarket(
        **{f: None for f in xva_equity.AssetMarket.__dataclass_fields__}
        | {
            "smile": smiles["smile"],
            "market_volatility": 0.26,
            "calibration_strike": 100.0,
            "calibration_expiry": 3.0,
        }
    )
    got = [q.expiry for q in share.volatility_quotes([1.0, 1.01, 2.5, 0.01])]
    # 1.02 is listed, but the option at 1.0 is there first; 0.01 is under the
    # first listed expiry.
    assert got == [1 / 12, 0.26, 0.51, 1.0, 2.05, 2.5, 3.0]


def test_the_binding_refuses_two_ways_to_say_it():
    with pytest.raises(RuntimeError, match="not both"):
        from api.tests import test_sa_cva as t

        market = t.with_euros()
        market["foreign"]["market_volatilities"] = [(1.0, 0.08)]
        t.run(market)
    assert spot_volatility.years(0.25) == "3 months"
    assert spot_volatility.years(1.0) == "1 year"
    assert spot_volatility.years(1.25) == "1.25 years"


def test_with_several_shares_a_margin_and_a_wrong_way_hazard(smiles, fx_vols):
    pf = _pf(
        _option(100.0),
        _option(100.0, underlying="BBB", years=1),
        netting_set="example-dealer-im",
        quantity=1000.0,
    )
    r = post(pf, netting_set="example-dealer-im", **ON)
    assert r.status_code == 200, r.text
    body = r.json()
    assert body["initial_margin"] is not None
    assert all(e["volatility_term_structure"] for e in body["market"]["equities"])
    # The euros, with a margin and with a hazard that follows the exposure.
    for more in (
        {"csa": {"initial_margin": True}},
        {"wrong_way_risk": 5.0},
        {"jump_at_default": {"EUR": -0.2}},
    ):
        off = run(portfolio="cross_currency", **more)
        on = run(portfolio="cross_currency", **more, **ON)
        assert on["market"]["foreign"]["volatility_term_structure"]
        assert on["adjustments"]["cva"] != off["adjustments"]["cva"]
        assert on["value_today"] == off["value_today"]


def test_the_stressed_calibration_is_refused_as_without_the_option(fx_vols):
    body = {
        "portfolio": "cross_currency",
        "paths": PATHS,
        "capital": {"method": "internal_model", "stressed": {}},
    }
    off = client.post("/api/xva/netting-set", json=body)
    on = client.post("/api/xva/netting-set", json={**body, **ON})
    assert (on.status_code, on.json()) == (off.status_code, off.json())
    assert on.status_code == 422


# ── Beside the other lots: euros and shares, regressions, scripts ────────────


def _euros_and_shares(*options):
    pf = _pf(_swap(0.047), _forward(), *options)
    for t in pf.transactions[2:]:
        t.quantity = 20_000.0
    return pf


def test_euros_and_shares_each_have_their_term_structure(
    euro_history, smiles, fx_vols  # noqa: F811
):
    pf = _euros_and_shares(_option(100.0), _option(98.0, underlying="BBB", years=1))
    off, on = ledger(pf), ledger(pf, **ON)
    foreign, equities = on["market"]["foreign"], on["market"]["equities"]
    assert [p["expiry"] for p in foreign["volatility_term_structure"]] == list(RISING)
    for points in [foreign["volatility_term_structure"]] + [
        e["volatility_term_structure"] for e in equities
    ]:
        assert len(points) >= 4
        for p in points:
            assert p["model"] == pytest.approx(p["market"], abs=1e-10)
    # The correlations are the same sample's, and the euro keeps its value.
    for key in ("correlation", "correlation_foreign_rate", "correlation_fx"):
        assert [e[key] for e in equities] == [e[key] for e in off["market"]["equities"]]
    for t, u in zip(on["trades"][:2], off["trades"][:2], strict=True):
        assert t["value_today"] == u["value_today"]
    assert on["trades"][1]["standalone_cva"] != off["trades"][1]["standalone_cva"]
    assert on["trades"][0]["standalone_cva"] == off["trades"][0]["standalone_cva"]
    # The options are what they are without the euros.
    apart = ledger(
        _pf(_option(100.0), _option(98.0, underlying="BBB", years=1), quantity=2e4),
        **ON,
    )
    for t, u in zip(on["trades"][2:], apart["trades"], strict=True):
        assert t["value_today"] == pytest.approx(u["value_today"], rel=1e-3)
    # With what the other lots add to a run.
    more = ledger(
        pf,
        **ON,
        jump_at_default={"EUR": -0.2, "AAA": -0.4},
        wrong_way_everywhere=True,
        funding_detail=True,
    )
    assert more["adjustments"]["wrong_way"] and more["adjustments"]["funding"]
    assert more["trades"][0]["value_today"] == on["trades"][0]["value_today"]


def test_the_sensitivities_of_euros_and_shares_have_a_row_per_expiry(
    euro_history, smiles, fx_vols  # noqa: F811
):
    pf = _euros_and_shares(_option(100.0), _option(98.0, underlying="BBB", years=1))
    r = risks(pf, **ON)
    assert r.status_code == 200, r.text
    body = r.json()
    vegas = {}
    for name in ("EUR/USD", "AAA", "BBB"):
        rows = [
            q
            for q in body["second_factor"]
            if q["label"].startswith(f"market volatility of {name} at ")
        ]
        assert len(rows) >= 4 and len({q["label"] for q in rows}) == len(rows)
        vegas[name] = sum(q["level"] * q["cva_unilateral"]["value"] for q in rows)
    (euro,) = body["sa_cva"]["currencies"]
    assert euro["fx_vega"] == pytest.approx(vegas["EUR/USD"], rel=1e-9)
    for e, name in zip(body["sa_cva"]["equities"], ("AAA", "BBB"), strict=True):
        assert e["vega"] == pytest.approx(vegas[name], rel=1e-9)
        assert e["vega"] < 0


def test_an_american_has_a_sensitivity_to_the_volatility_of_each_expiry(
    euro_history, smiles, fx_vols  # noqa: F811
):
    american = _option(110.0, call=False, product="american_vanilla")
    for pf in (_pf(american, quantity=20_000.0), _euros_and_shares(american)):
        r = risks(pf, **ON)
        assert r.status_code == 200, r.text
        body = r.json()
        rows = [
            q
            for q in body["second_factor"]
            if q["label"].startswith("market volatility of AAA at ")
        ]
        assert len(rows) >= 4
        assert all(q["cva_unilateral"]["value"] != 0.0 for q in rows)
        (e,) = body["sa_cva"]["equities"]
        assert e["vega"] == pytest.approx(
            sum(q["level"] * q["cva_unilateral"]["value"] for q in rows), rel=1e-9
        )
        assert any("early exercise" in w for w in body["warnings"])


def test_a_digital_and_a_script_read_the_volatility_of_each_period(smiles, monkeypatch):
    """Without the smile between the options (test_option_smiles.py), a barrier
    never reached is the European of its own expiry, a digital the slope of the
    Europeans at the volatility of its expiry."""
    monkeypatch.setattr(
        "api.app.xva.calculation._on_their_smiles",
        lambda specs, rates, equity, *rest: equity,
    )
    call = _book("european-call", {"strike": 1.0}, start=AS_OF)
    far = _book("up-and-out-call", {"strike": 1.0, "barrier": 50.0}, start=AS_OF)
    digital = _book("digital-call", {"strike": 1.02, "payout": 1.0})
    (alone,) = ledger(_pf_of(digital))["trades"]
    assert alone["kind"] == "equity_digital"
    beside = [
        _option(alone["fixed_rate"] + h, expiry=digital.expiry) for h in (-0.05, 0.05)
    ]
    pf = _pf_of(call, far, digital, *beside, _option(100.0, years=2), quantity=1000.0)
    off, on = ledger(pf), ledger(pf, **ON)
    for body in (off, on):
        european, barrier, digit, low, high, _ = body["trades"]
        assert barrier["kind"] == "equity_script"
        assert barrier["value_today"] == pytest.approx(
            european["value_today"], abs=4 * barrier["value_today_error"]
        )
        assert digit["value_today"] == pytest.approx(
            (low["value_today"] - high["value_today"]) / 0.1, rel=1e-4
        )
    # A year is dearer than the longest option says.
    assert on["trades"][0]["value_today"] > 1.02 * off["trades"][0]["value_today"]
    assert on["trades"][5]["value_today"] == pytest.approx(
        off["trades"][5]["value_today"], rel=1e-9
    )
    # What they are refused is refused by the same name.
    r = post(_pf_of(far), jump_at_default={"AAA": -0.4}, **ON)
    assert r.status_code == 422 and "script" in r.json()["message"]
    r = risks(_pf_of(far), **ON)
    assert r.status_code == 422 and "a script on a share" in r.text


def test_the_sensitivities_are_on_the_volatility_of_the_valuation(smiles):
    """What they leave out still sets a period of the share's volatility."""
    pf = _pf_of(_option(100.0, years=2), _book("digital-call"), quantity=1000.0)
    share = ledger(pf, **ON)["market"]["equities"][0]
    points = [(p["expiry"], p["market"]) for p in share["volatility_term_structure"]]
    rows = [
        (q["expiry"], q["level"])
        for q in risks(pf, **ON).json()["second_factor"]
        if q["label"].startswith("market volatility of AAA at ")
    ]
    assert rows == points and len(points) > 3


def test_a_product_longer_than_the_options_has_the_volatility_of_its_life(smiles):
    """The periods up to the option's expiry, hence its value, do not move."""
    option, note = _option(100.0, years=1), _book("athena-autocall", start=AS_OF)
    alone, beside = (
        ledger(_pf_of(*specs), **ON) for specs in ((option,), (option, note))
    )
    assert beside["trades"][0]["value_today"] == alone["trades"][0]["value_today"]
    one, two = (
        [
            (p["expiry"], p["spot_volatility"])
            for p in body["market"]["equities"][0]["volatility_term_structure"]
        ]
        for body in (alone, beside)
    )
    assert two[: len(one)] == one and two[-1][0] > 2.9
    assert (
        beside["market"]["equities"][0]["spot_volatility"]
        == alone["market"]["equities"][0]["spot_volatility"]
    )


def test_a_digital_and_a_script_stand_next_to_euros(
    euro_history, smiles, fx_vols  # noqa: F811
):
    far = _book("up-and-out-call", {"strike": 1.0, "barrier": 50.0}, start=AS_OF)
    call = _book("european-call", {"strike": 1.0}, start=AS_OF)
    digital = _book("digital-call", {"strike": 1.02, "payout": 1.0})
    trades = (_forward(), call, far, digital, _option(100.0, years=2))
    pf = _pf_of(*trades, quantity=1000.0)
    alone = ledger(_pf_of(*trades[1:], quantity=1000.0), **ON)["trades"]
    body = ledger(pf, **ON)
    assert [t["kind"] for t in body["trades"]] == [
        "fx_forward",
        "equity_option",
        "equity_script",
        "equity_digital",
        "equity_option",
    ]
    assert body["market"]["foreign"]["volatility_term_structure"]
    # The correlation of the share with the rate rests on other weeks here.
    for t, u in zip(body["trades"][1:], alone, strict=True):
        error = math.hypot(t["value_today_error"] or 0, u["value_today_error"] or 0)
        assert t["value_today"] == pytest.approx(
            u["value_today"], rel=1e-3, abs=4 * error
        )
    said = risks(pf, **ON).json()["warnings"]
    assert sum("Left out of these sensitivities" in w for w in said) == 2
