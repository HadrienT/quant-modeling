"""The sensitivities under initial margin, of the KVA and under wrong-way risk
(WP 23, « #154 X8-A6 »), through the API: the fake store of the xVA tests and
the real library.

Oracles: the valuation endpoint for the adjustments, bumped quotes for the
sensitivities (the curve, the model and everything the scenarios solve are
computed again).
"""

from __future__ import annotations

from dataclasses import replace

import pytest

from api.app import portfolio_xva, xva_fx
from api.app.xva import calculation
from api.app.xva_schemas import XvaSensitivitiesRequest
from api.tests import test_xva
from api.tests.test_portfolio_xva import AS_OF, RateFxSpec, _pf, _swap, add_years
from api.tests.test_xva import PATHS, client, run, sensitivities, store  # noqa: F401

MARGIN = {"initial_margin": True, "initial_margin_model": "regression"}
SPREADS = {"borrowing_spread": 0.004, "lending_spread": 0.002}


def refused(**body) -> str:
    r = client.post("/api/xva/sensitivities", json={"paths": PATHS, **body})
    assert r.status_code == 422, r.text
    return r.text


@pytest.mark.parametrize(
    "scenario",
    [
        {"csa": MARGIN},
        {"csa": {**MARGIN, "initial_margin_today": 300_000}, "wrong_way_risk": 10},
        {"csa": MARGIN, "wrong_way_risk": 10, "wrong_way_everywhere": True},
        {"capital": {"method": "internal_model"}, "wrong_way_risk": 10},
    ],
)
def test_the_adjustments_are_those_of_the_valuation(scenario):
    request = {"portfolio": "directional", **SPREADS, **scenario}
    body = sensitivities(**{"capital": {}, **request})
    valued = run(**request)["adjustments"]
    everywhere = "wrong_way_everywhere" in scenario
    if everywhere:
        valued = valued["wrong_way"]
    mine = body["adjustments"]
    names = ["cva", "dva", "fca", "fba", "kva"] + ["mva"] * ("csa" in scenario)
    for name in names:
        expected = valued[name]
        expected = expected["value"] if isinstance(expected, dict) else expected
        assert expected != 0.0
        # One spread at five tenors here, one hazard rate there; the margin is
        # smoothed here, which few scenarios feel (WP 23).
        tolerance = max(0.02 * abs(expected), 0.5 * mine[name]["error"])
        assert mine[name]["value"] == pytest.approx(expected, abs=tolerance), name
    assert ("mva" in names) == (mine["mva"] is not None)


def test_a_swaption_under_wrong_way_risk_says_how_far_it_is_from_the_valuation():
    request = {"portfolio": "sold_swaption", **SPREADS}
    for b, said in ((0.0, False), (10.0, True)):
        body = sensitivities(**request, wrong_way_risk=b)
        assert said == any("with a European swaption" in w for w in body["warnings"])
        # The exercise is smoothed: under the valuation's, by a few percent.
        valued = run(**request, wrong_way_risk=b)["adjustments"]["cva"]
        valued = valued["value"] if isinstance(valued, dict) else valued
        assert body["adjustments"]["cva"]["value"] == pytest.approx(valued, rel=0.05)


def test_every_sensitivity_is_the_bump_of_its_quote(monkeypatch):
    # The bank's own hazard is an input of the run: the curve that reprices its
    # five-year CDS moves with the rates in the API, not in the sensitivities.
    hazard, kept_own = calculation._hazard_curve, {}
    monkeypatch.setattr(
        calculation,
        "_hazard_curve",
        lambda credit, horizon: kept_own.setdefault("own", hazard(credit, horizon)),
    )
    # Contracts written in numbers: the page's trades are struck at par and
    # would move with the quote.
    pf = _pf(_swap(0.047), _swap(0.040, years=7, payer=False), quantity=1.0)
    book = portfolio_xva._book(pf, "example-corporate-isda")

    def computed():
        request = XvaSensitivitiesRequest(
            portfolio="ledger",
            csa=MARGIN,
            capital={"method": "sa_ccr"},
            wrong_way_risk=10,
            wrong_way_everywhere=True,
            own_wrong_way_risk=5,
            paths=PATHS,
            seed=3,
            **SPREADS,
        )
        return calculation.compute_sensitivities(request, None, book)

    base, h = computed(), 1e-7
    names = ("cva", "dva", "fca", "fba", "cva_unilateral", "mva", "kva")
    checks = [
        (row, test_xva.PAR, row.tenor)
        for row in base.swap_rates
        if row.tenor in (5, 7, 10)
    ]
    assert len(checks) == 3
    for row, quotes, tenor in checks:
        kept, valued = quotes[tenor], {}
        try:
            for sign in (+1, -1):
                quotes[tenor] = kept + sign * h
                valued[sign] = computed().adjustments
        finally:
            quotes[tenor] = kept
        for name in names:
            up, down = (getattr(valued[s], name).value for s in (+1, -1))
            bump = (up - down) / (2 * h)
            assert bump != 0.0, (tenor, name)
            # 5Y: the effects through the curve and the model nearly cancel.
            assert getattr(row, name).value == pytest.approx(
                bump, rel=1e-3 if tenor == 5 else 1e-4
            ), (tenor, name)


def test_what_the_new_inputs_are_and_their_units():
    body = sensitivities(
        portfolio="single_swap",
        csa=MARGIN,
        capital={"cost_of_capital": 0.08},
        wrong_way_risk=10,
        wrong_way_everywhere=True,
        own_wrong_way_risk=5,
        **SPREADS,
    )
    adj, others = body["adjustments"], {q["label"]: q for q in body["others"]}
    # The MVA is linear in the margin's spread, the KVA in the cost of capital.
    spread, cost = others["initial margin spread"], others["cost of capital"]
    assert spread["level"] == 0.004 and cost["level"] == 0.08
    assert spread["mva"]["value"] == pytest.approx(
        adj["mva"]["value"] / 0.004, rel=1e-9
    )
    assert cost["kva"]["value"] == pytest.approx(adj["kva"]["value"] / 0.08, rel=1e-9)
    # The wrong-way parameters are in the request's unit, for a move of one.
    mine = others["counterparty wrong-way parameter"]
    assert (mine["level"], mine["move"]) == (pytest.approx(10), 1.0)
    assert others["own wrong-way parameter"]["level"] == pytest.approx(5)
    up, down = (
        sensitivities(
            portfolio="single_swap",
            csa=MARGIN,
            wrong_way_risk=b,
            wrong_way_everywhere=True,
            own_wrong_way_risk=5,
            **SPREADS,
        )["adjustments"]["cva"]["value"]
        for b in (10.01, 9.99)
    )
    assert mine["cva"]["value"] == pytest.approx((up - down) / 0.02, rel=1e-3)
    said = " ".join(body["warnings"])
    assert "come out too large" in said and "SA-CVA capital" in said
    titles = [s["title"] for s in body["methodology"]]
    assert "Margin, capital and wrong-way risk" in titles


def test_a_request_without_them_gets_what_it_did():
    body = sensitivities(portfolio="balanced", csa={}, **SPREADS)
    assert body["adjustments"]["mva"] is None and body["adjustments"]["kva"] is None
    assert all(q["mva"] is None and q["kva"] is None for q in body["swap_rates"])
    assert [q["label"] for q in body["others"]] == [
        "counterparty loss given default",
        "own loss given default",
        "borrowing spread",
        "lending spread",
    ]
    titles = [s["title"] for s in body["methodology"]]
    assert "Margin, capital and wrong-way risk" not in titles


def test_a_bermudan_has_them_by_the_internal_model():
    body = sensitivities(
        portfolio="bermudan",
        csa=MARGIN,
        capital={"method": "internal_model"},
        **SPREADS,
    )
    assert body["adjustments"]["mva"]["value"] < 0
    assert body["adjustments"]["kva"]["value"] < 0
    assert any(q["kva"]["value"] != 0.0 for q in body["swaption_vols"])


def test_two_currencies_have_them_too():
    body = sensitivities(
        portfolio="two_currencies",
        csa={"initial_margin": True},  # auto: the regression, as in the valuation
        capital={"method": "internal_model"},
        **SPREADS,
    )
    rows = {q["label"]: q for q in body["second_factor"]}
    assert all(q["mva"] is not None for q in rows.values())
    assert any(q["kva"]["value"] != 0.0 for q in body["foreign_swap_rates"])


@pytest.mark.parametrize("csa", [None, MARGIN])
def test_the_exchange_rate_moves_the_capital_of_the_trades_in_euros(monkeypatch, csa):
    # SA-CCR takes their notionals in dollars, at the exchange rate of today.
    market = xva_fx.market
    pf = _pf(
        RateFxSpec(
            product="fx_forward",
            currency="EUR",
            notional=1e7,
            payer=True,
            start=AS_OF,
            maturity=add_years(AS_OF, 2),
            fixed_rate=1.10,
        )
    )
    book = portfolio_xva._book(pf, "example-corporate-isda")

    def computed(shift=0.0):
        def shifted(*args, **kwargs):
            out = market(*args, **kwargs)
            return replace(out, spot=out.spot + shift)

        monkeypatch.setattr(xva_fx, "market", shifted)
        request = XvaSensitivitiesRequest(
            portfolio="ledger", csa=csa, capital={}, paths=PATHS, seed=3, **SPREADS
        )
        return calculation.compute_sensitivities(request, None, book)

    (row,) = [q for q in computed().second_factor if q.label.endswith("spot")]
    up, down = computed(1e-6).adjustments, computed(-1e-6).adjustments
    for name in ("cva", "dva", "fca", "kva") + (("mva",) if csa else ()):
        bump = (getattr(up, name).value - getattr(down, name).value) / 2e-6
        assert getattr(row, name).value == pytest.approx(bump, rel=1e-3), name


def test_a_kva_that_is_not_covered_is_left_out_and_the_rest_does_not_move():
    # `auto` is SA-CCR for a Bermudan, whose add-on moves with its underlying.
    without = sensitivities(portfolio="bermudan", **SPREADS)
    body = sensitivities(portfolio="bermudan", capital={}, **SPREADS)
    assert any("KVA is left out" in w for w in body["warnings"])
    assert body["adjustments"] == without["adjustments"]
    # Asked for on a swap, it comes on top: no other figure moves, but for the
    # last digit of a sum.
    without = sensitivities(**SPREADS)
    body = sensitivities(capital={}, **SPREADS)
    assert body["adjustments"]["kva"]["value"] < 0.0
    for name in ("cva", "dva", "fca", "fba", "cva_unilateral"):
        rows = [(body["adjustments"], without["adjustments"])]
        rows += list(zip(body["swap_rates"], without["swap_rates"], strict=True))
        for mine, before in rows:
            assert mine[name] == pytest.approx(before[name], rel=1e-9), name


def test_what_is_not_differentiated_is_refused_and_says_what_to_ask():
    # auto: SIMM on every path.
    for portfolio in ("single_swap", "bermudan"):
        said = refused(portfolio=portfolio, csa={"initial_margin": True})
        assert "initial_margin_model `regression`" in said
    internal = {"method": "internal_model"}
    assert "stressed" in refused(capital={**internal, "stressed": {"sigma": 0.02}})
    assert "path by path" in refused(capital={**internal, "future_ead": "path_by_path"})
    assert "or use sa_ccr" in refused(
        capital=internal, wrong_way_risk=10, wrong_way_everywhere=True
    )
    assert "`internal_model`" in refused(
        portfolio="bermudan", capital={"method": "sa_ccr"}
    )
    assert "wrong_way_everywhere" in refused(own_wrong_way_risk=5)


@pytest.mark.parametrize("portfolio", ["bought_swaption", "sold_swaption"])
def test_swaptions_alone_have_the_kva_of_the_standardised_approach(portfolio):
    # About to expire out of the money, their add-on underflows: its slope was
    # not a number.
    request = {"portfolio": portfolio, "csa": MARGIN, "capital": {}, **SPREADS}
    body = sensitivities(**request)
    assert body["sa_cva"]["capital"] > 0.0
    kva = body["adjustments"]["kva"]
    expected = run(**request)["adjustments"]["kva"]
    expected = expected["value"] if isinstance(expected, dict) else expected
    assert expected < 0.0
    # The margin is smoothed here: about 1.5 % on this book (WP 23).
    assert kva["value"] == pytest.approx(expected, rel=0.025)


def test_a_scenario_on_the_bank_alone_and_one_at_zero():
    own = sensitivities(wrong_way_everywhere=True, own_wrong_way_risk=10, **SPREADS)
    said = " ".join(own["warnings"])
    assert "the unilateral CVA and the SA-CVA capital are not" in said
    titles = [s["title"] for s in own["methodology"]]
    assert "Margin, capital and wrong-way risk" in titles
    plain = sensitivities(capital={"method": "internal_model"}, **SPREADS)
    zero = sensitivities(
        capital={"method": "internal_model"}, wrong_way_everywhere=True, **SPREADS
    )
    assert zero["adjustments"] == plain["adjustments"]
    assert "wrong-way scenario" not in " ".join(zero["warnings"])
