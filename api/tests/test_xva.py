"""xVA of a netting set — `xva.py` and `/api/xva/*`, on the real C++ library
and a fake store.

The properties are those of blueprint/wp/23-xva.md §15, seen through the API:
signs, a bought option's constant exposure, a sold option's absence of
exposure, netting and the shares of each trade, what a CSA is worth, the two
measures, determinism, explicit errors and the audit record.
"""

from __future__ import annotations

import math
import os
from dataclasses import replace
from datetime import date, timedelta

os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

import pandas as pd
import pytest
import quantmodeling as qm
from fastapi.testclient import TestClient

from api.app import (
    auth,
    credit,
    db,
    rates_derivatives,
    storage,
    swaption_market,
    xva,
    xva_fx,
    xva_record,
    xva_schemas,
)
from api.app import replay as valuation_replay
from api.app.audit.store import set_store_for_testing
from api.app.main import app
from api.app.routers import xva as xva_router
from api.app.xva import calculation
from api.app.xva_schemas import XvaResponse

client = TestClient(app)

AS_OF = date(2026, 9, 30)
PAR = {
    1: 0.0455,
    2: 0.0473,
    3: 0.0477,
    5: 0.0478,
    7: 0.0481,
    10: 0.0486,
    15: 0.0500,
    20: 0.0503,
    30: 0.0494,
}
VOLS = [
    (0.5, 10, 0.0100),
    (1, 2, 0.0117),
    (1, 5, 0.0111),
    (1, 10, 0.0103),
    (2, 5, 0.0114),
    (2, 10, 0.0107),
]
#: ICE BofA OAS by rating, percent.
SPREADS_PCT = {
    "AAA": 0.38,
    "AA": 0.52,
    "A": 0.71,
    "BBB": 1.02,
    "BB": 1.85,
    "B": 2.95,
    "CCC and lower": 7.9,
}
#: S&P's yearly default rates by category, percent, with the defaults of the
#: year: three of the years CEREP holds (2008, 2009, 2024), repeated to make a
#: history.
DEFAULT_RATES = {
    "AAA": [(0, 0.0), (0, 0.0), (0, 0.0)],
    "AA": [(2, 0.24), (0, 0.0), (0, 0.0)],
    "A": [(6, 0.34), (0, 0.0), (0, 0.0)],
    "BBB": [(5, 0.32), (11, 0.69), (0, 0.0)],
    "BB": [(8, 0.71), (7, 0.78), (2, 0.21)],
    "B": [(46, 3.95), (124, 11.7), (30, 1.88)],
    "CCC": [(24, 27.59), (70, 45.64), (92, 28.52)],
}
#: The euro side's quotes: Euribor par rates (a flat 3.5 % curve, continuously
#: compounded), and swaption vols two parameters do not fit exactly, each with
#: the number of trades behind it.
EUR_PAR = {t: math.exp(0.035) - 1.0 for t in (1, 2, 5, 10, 30)}
#: The €STR swaps, 20 bp lower: with euro_two_curves they discount.
ESTR_PAR = {t: math.exp(0.033) - 1.0 for t in EUR_PAR}
EUR_VOLS = {
    (0.5, 5): (0.0098, 14),
    (1, 2): (0.0106, 7),
    (1, 5): (0.0097, 31),
    (2, 5): (0.0095, 9),
    (2, 10): (0.0086, 5),
    (5, 5): (0.0084, 3),
}
PATHS = 2000


def _history() -> pd.Series:
    """Ten years of a mean-reverting daily rate around 2.5 %, in percent."""
    values, r = [], 4.0
    for k in range(2600):
        shock = math.sin(12.9898 * k) * 43758.5453
        r += 0.0012 * (2.5 - r) + 0.05 * (2.0 * (shock - math.floor(shock)) - 1.0)
        values.append(r)
    index = pd.to_datetime([date(2016, 1, 4) + timedelta(days=k) for k in range(2600)])
    return pd.Series(values, index=index)


def _noise(k: int, salt: float) -> float:
    x = math.sin(12.9898 * k + salt) * 43758.5453
    return 2.0 * (x - math.floor(x)) - 1.0


def stub_euro_history(monkeypatch, dollar=None) -> None:
    """The euro rate, which follows the dollar one in part around 1.5 %, and
    dollars per euro, on the days of the dollar history."""
    dollar = _history() if dollar is None else dollar
    euro, spot, own, level = [], {}, 0.0, math.log(1.1)
    for k, (d, r) in enumerate(dollar.items()):
        own = 0.998 * own + 0.03 * _noise(k, 1.7)
        level += 0.004 * _noise(k, 4.1) + 0.0004
        euro.append((d.date(), 0.6 * r + own))
        spot[d.date()] = math.exp(level)
    monkeypatch.setattr(
        db,
        "rates_history",
        lambda table, series, since: [x for x in euro if x[0] >= since],
    )
    monkeypatch.setattr(
        xva_fx.fx,
        "pair_history",
        lambda base, quote, since=None: pd.Series(
            {d: v for d, v in spot.items() if since is None or d >= since}
        ),
    )


@pytest.fixture(autouse=True)
def store(monkeypatch):
    state = {"market": True}

    def market_request(today=None):
        if not state["market"]:
            raise rates_derivatives.RatesMarketUnavailable(
                "No SOFR swap curve in the store"
            )
        quotes = [{"tenor": float(t), "rate": r} for t, r in PAR.items()]
        return {
            "as_of": AS_OF,
            "label": "USD SOFR, from traded prices",
            "ois": quotes,
            "swaption_vols": [
                {"expiry": e, "tenor": float(t), "normal_vol": v} for e, t, v in VOLS
            ],
            "market_vols": [
                {"expiry": e, "tenor": float(t), "normal_vol": v, "trades": 10 + k}
                for k, (e, t, v) in enumerate(VOLS)
            ],
            "trades_used": 180,
        }

    monkeypatch.setattr(rates_derivatives, "market_request", market_request)
    by_series = {r.series_id: SPREADS_PCT[r.label] for r in credit.RATINGS}
    monkeypatch.setattr(
        db,
        "rates_curve_snapshot",
        lambda table, ids: (date.today(), {i: by_series[i] for i in ids}),
    )
    monkeypatch.setattr(db, "fred_series", lambda series_id, since=None: _history())
    stub_euro_history(monkeypatch)

    def default_rates(agency, rating):
        if not state["default_rates"]:
            return []
        assert agency == "S&P"
        return [
            (date(2000 + k, 1, 1), *DEFAULT_RATES[rating][k % 3]) for k in range(12)
        ]

    state["default_rates"] = True
    monkeypatch.setattr(db, "rating_default_rates", default_rates)

    def two_currency_market(
        as_of,
        usd_times,
        usd_dfs,
        usd_hull_white,
        correlations=None,
        two_curves=False,
    ):
        if not state["euro"]:
            raise xva_fx.TwoCurrencyUnavailable("No Euribor swap curve in the store")
        estimate = xva_fx.Estimate
        rho = correlations or xva_fx.Correlations(
            estimate(0.72, 0.64, 0.79, 156),
            estimate(-0.14, -0.29, 0.02, 156),
            estimate(0.01, -0.15, 0.16, 156),
            as_of - timedelta(days=1095),
            as_of,
        )
        # Built from the quotes, as xva_fx._foreign_rates does.
        quotes = [(float(t), r) for t, r in EUR_PAR.items()]
        vols = [(float(e), float(t), v) for (e, t), (v, _) in EUR_VOLS.items()]
        trades = [n for _, n in EUR_VOLS.values()]
        discounting = [(float(t), r) for t, r in ESTR_PAR.items()]
        curve = qm.bootstrap_ois_curve([], discounting if two_curves else quotes)
        times, dfs = list(curve["times"]), list(curve["discount_factors"])
        index = (
            swaption_market.projection_curve(times, dfs, quotes)
            if two_curves
            else (times, dfs)
        )
        hw = qm.calibrate_hull_white(times, dfs, *index, vols, 1, 1, None)
        return xva_fx.TwoCurrencyMarket(
            rates=xva_fx.ForeignRates(
                as_of,
                "EUR Euribor, from traded prices",
                times,
                dfs,
                hw["mean_reversion"],
                hw["sigma"],
                hw["rmse_bp"],
                len(vols),
                sum(trades),
                quotes,
                vols,
                trades,
                hw["mean_reversion_free"],
                index if two_curves else None,
                "EUR €STR, from traded prices" if two_curves else None,
                30.0 if two_curves else None,
            ),
            spot=1.1225,
            spot_as_of=as_of,
            spot_volatility=0.069,
            calibration_expiry=1.0,
            fx_volatilities=[
                xva_fx.FxVolatility(0.25, 0.061, 0.059, 0.063, 60, 0.069),
                xva_fx.FxVolatility(1.0, 0.068, 0.067, 0.069, 73, 0.068),
            ],
            fx_window_start=as_of - timedelta(days=10),
            domestic_foreign=rho.domestic_foreign,
            domestic_fx=rho.domestic_fx,
            foreign_fx=rho.foreign_fx,
            correlation_start=rho.start,
            correlation_end=rho.end,
        )

    state["euro"] = True
    monkeypatch.setattr(xva_fx, "market", two_currency_market)
    # Every curve is stored on the day of the dollar one (test_xva_dates.py has
    # the other case).
    monkeypatch.setattr(
        xva_fx, "common_day", lambda as_of, today, two_curves: (as_of, None)
    )
    events = []
    monkeypatch.setattr(
        xva_router,
        "emit",
        lambda event_type, payload: events.append((event_type, payload)),
    )
    state["events"] = events
    return state


def run(**body) -> dict:
    r = client.post("/api/xva/netting-set", json={"paths": PATHS, **body})
    assert r.status_code == 200, r.text
    return r.json()


def test_the_portfolios_and_ratings_are_listed():
    body = client.get("/api/xva/portfolios").json()
    assert [p["id"] for p in body["portfolios"]] == list(xva.PORTFOLIOS)
    assert all(p["lesson"] for p in body["portfolios"])
    assert body["ratings"] == ["AAA", "AA", "A", "BBB", "BB", "B", "CCC"]
    # The wrong-way parameter is offered as scenarios, each with what it
    # assumes; the figures of the text are those of the parameter.
    scenarios = {s["id"]: s for s in body["wrong_way_scenarios"]}
    assert list(scenarios) == [
        "independent",
        "wrong_way",
        "strong_wrong_way",
        "right_way",
    ]
    assert scenarios["independent"]["wrong_way_risk"] == 0.0
    assert "rises by 65 %" in scenarios["wrong_way"]["explanation"]  # e^0.5
    assert "multiplied by 2.7" in scenarios["strong_wrong_way"]["explanation"]  # e^1
    assert "falls by 39 %" in scenarios["right_way"]["explanation"]  # e^-0.5
    assert all(s["explanation"] for s in scenarios.values())
    # Each one is a value the endpoint takes.
    bounds = xva_router.XvaRequest.model_fields["wrong_way_risk"].metadata
    assert all(-30 <= s["wrong_way_risk"] <= 30 for s in scenarios.values()) and bounds


def test_a_swap_at_par_costs_a_cva_and_earns_a_dva():
    body = run(portfolio="single_swap")
    (trade,) = body["trades"]
    assert (
        abs(trade["value_today"]) < 1e-6 * trade["notional"]
    )  # struck at the par rate
    adj = body["adjustments"]
    # Cash-flow convention: a cost is negative.
    assert adj["cva"]["value"] < 0 < adj["dva"]["value"]
    assert 0 < adj["cva"]["error"] < 0.1 * abs(adj["cva"]["value"])
    # First to default removes scenarios; the rule of thumb gives the order.
    assert adj["cva_unilateral"] < adj["cva"]["value"]
    assert adj["cva_rule_of_thumb"] / adj["cva"]["value"] == pytest.approx(
        1.0, abs=0.25
    )
    # Alone, stand-alone, incremental and marginal CVA are the same number.
    assert trade["standalone_cva"] == pytest.approx(adj["cva"]["value"], rel=1e-9)
    assert trade["incremental_cva"] == pytest.approx(adj["cva"]["value"], rel=1e-9)
    assert trade["marginal_cva"] == pytest.approx(adj["cva"]["value"], rel=1e-9)
    # ...with the same Monte-Carlo error, read off the CVA of each path
    # (#154 P1); the unilateral CVA has one too.
    for key in ("standalone_cva_error", "incremental_cva_error", "marginal_cva_error"):
        assert trade[key] == pytest.approx(adj["cva"]["error"], rel=1e-9)
    assert 0 < adj["cva_unilateral_error"] < 0.1 * abs(adj["cva_unilateral"])
    # The profile is a hump that ends at zero.
    ee = body["exposure"]["ee"]
    assert ee[-1] == 0.0 and max(ee) > 10 * ee[0] > 0
    # The distribution behind the profile: quantiles of the value, increasing
    # in their level, the PFE being the positive part of its own.
    exposure = body["exposure"]
    levels, quantiles = exposure["quantile_levels"], exposure["value_quantiles"]
    assert levels == sorted(levels) and 0.95 in levels
    assert all(len(q) == len(exposure["times"]) for q in quantiles)
    assert all(
        low[i] <= high[i]
        for low, high in zip(quantiles, quantiles[1:])
        for i in range(len(low))
    )
    assert exposure["pfe"] == pytest.approx(
        [max(v, 0.0) for v in quantiles[levels.index(0.95)]]
    )
    # Every figure of the profile has its Monte-Carlo error.
    assert 0 < exposure["epe_error"] < 0.1 * exposure["epe"]
    assert 0 < exposure["eepe_error"] < 0.1 * exposure["eepe"]
    peak = max(range(len(exposure["pfe"])), key=exposure["pfe"].__getitem__)
    assert 0 < exposure["pfe_error"][peak] < 0.1 * exposure["pfe"][peak]
    assert 0 < body["risk"]["epe_error"] and len(body["risk"]["pfe_error"]) == len(
        body["risk"]["times"]
    )


def test_every_adjustment_has_its_monte_carlo_error():
    adj = run(
        portfolio="balanced",
        csa={"initial_margin": True, "collateral_rate_spread": 0.002},
        borrowing_spread=0.006,
        lending_spread=0.003,
    )["adjustments"]
    for name in ("fca", "fba", "colva", "mva", "kva"):
        assert adj[name] != 0.0
        assert 0 < adj[name + "_error"] < abs(adj[name]), name
    # The cost and the benefit come from opposite scenarios.
    assert adj["fva_error"] < adj["fca_error"] + adj["fba_error"]
    # Nothing to fund, nothing to estimate.
    free = run(portfolio="single_swap", borrowing_spread=0.0, lending_spread=0.0)
    assert free["adjustments"]["fca_error"] == 0.0
    assert free["adjustments"]["mva_error"] == 0.0


def test_what_the_computation_rests_on_is_returned():
    m = run()["market"]
    assert m["curve_as_of"] == AS_OF.isoformat() and m["currency"] == "USD"
    hw = m["hull_white"]
    assert hw["vol_points"] == len(VOLS) and hw["swaption_trades"] == 180
    assert 0.008 < hw["sigma"] < 0.016 and hw["rmse_bp"] < 5
    cp = m["counterparty"]
    assert cp["rating"] == "BBB" and cp["spread"] == pytest.approx(0.0102)
    # Credit triangle: hazard ≈ spread / (1 − recovery).
    assert cp["hazard"] == pytest.approx(0.0102 / 0.6, rel=0.05)
    assert m["own"]["rating"] == "A"
    h = m["historical"]
    assert (
        h["series"] == "DGS3MO" and h["observations"] == 2600 and h["overridden"] == []
    )
    assert h["sigma"] == h["estimated_sigma"] > 0


def test_a_riskier_counterparty_costs_more_and_a_safer_bank_earns_less():
    cva = [
        run(counterparty_rating=r)["adjustments"]["cva"]["value"]
        for r in ("AA", "BBB", "B", "CCC")
    ]
    assert cva == sorted(cva, reverse=True) and cva[-1] < 3 * cva[1] < 0
    risky_bank = run(own_rating="BB")["adjustments"]["dva"]["value"]
    safe_bank = run(own_rating="AAA")["adjustments"]["dva"]["value"]
    assert risky_bank > safe_bank > 0


def test_a_bought_option_is_never_a_liability_until_it_expires():
    body = run(portfolio="bought_swaption", paths=10000)
    e = body["exposure"]
    v0 = body["value_today"]
    assert v0 > 0
    for t, ee, ene, err in zip(
        e["times"], e["discounted_ee"], e["discounted_ene"], e["discounted_ee_error"]
    ):
        if t <= 1.0 + 1e-9:
            assert ene == 0.0
            assert ee == pytest.approx(v0, abs=4 * err)  # EE* = V0: a martingale


def test_a_sold_option_has_no_exposure_until_it_expires():
    body = run(portfolio="sold_swaption")
    e = body["exposure"]
    assert body["value_today"] < 0
    assert all(ee == 0.0 for t, ee in zip(e["times"], e["ee"]) if t <= 1.0 + 1e-9)
    assert body["adjustments"]["dva"]["value"] > 0


def test_netting_and_the_share_of_each_trade():
    directional = run(portfolio="directional")
    balanced = run(portfolio="balanced")

    def netting_ratio(body):
        return body["adjustments"]["cva"]["value"] / sum(
            t["standalone_cva"] for t in body["trades"]
        )

    # Trades that move together barely net; trades that offset do.
    assert netting_ratio(directional) > 0.9
    assert netting_ratio(balanced) < 0.5
    # Euler shares add up to the CVA of the set.
    for body in (directional, balanced):
        assert sum(t["marginal_cva"] for t in body["trades"]) == pytest.approx(
            body["adjustments"]["cva"]["value"], rel=1e-9
        )
    # In the directional book every trade costs; in the balanced one a hedge
    # has a positive incremental CVA.
    assert all(t["incremental_cva"] < 0 for t in directional["trades"])
    assert any(t["incremental_cva"] > 0 for t in balanced["trades"])
    assert all(
        t["incremental_cva"] >= t["standalone_cva"] - 1e-6 for t in balanced["trades"]
    )


def test_a_csa_shrinks_exposure_and_cva_on_the_same_paths():
    body = run(portfolio="single_swap", csa={})
    open_cva = body["adjustments_uncollateralised"]["cva"]["value"]
    assert open_cva < 3 * body["adjustments"]["cva"]["value"] < 0
    assert max(body["exposure"]["pfe"]) < 0.5 * max(
        body["exposure_uncollateralised"]["pfe"]
    )
    # No exact allocation under a CSA.
    assert body["trades"][0]["marginal_cva"] is None
    # A threshold lets exposure build up again.
    with_threshold = run(
        portfolio="single_swap", csa={"threshold_counterparty": 200_000}
    )
    assert (
        with_threshold["adjustments"]["cva"]["value"]
        < body["adjustments"]["cva"]["value"]
    )
    # Without a CSA there is nothing to compare with.
    plain = run(portfolio="single_swap")
    assert (
        plain["exposure_uncollateralised"] is None
        and plain["adjustments_uncollateralised"] is None
    )


def test_risk_measures_follow_the_historical_dynamics_the_user_sets():
    low = run(historical={"long_run_rate": 0.02, "mean_reversion": 0.3})
    high = run(historical={"long_run_rate": 0.07, "mean_reversion": 0.3})
    # A payer swap gains when rates revert to a level above the forwards.
    assert high["risk"]["epe"] > 2 * low["risk"]["epe"]
    assert set(high["market"]["historical"]["overridden"]) == {
        "long_run_rate",
        "mean_reversion",
    }
    assert high["market"]["historical"]["long_run_rate"] == 0.07
    # The estimate is still reported next to what replaced it.
    assert high["market"]["historical"]["estimated_long_run_rate"] != 0.07
    # Prices do not depend on the historical measure.
    assert high["adjustments"]["cva"] == low["adjustments"]["cva"]
    calm = run(
        historical={"sigma": 0.004, "long_run_rate": 0.045, "mean_reversion": 0.3}
    )
    wild = run(
        historical={"sigma": 0.012, "long_run_rate": 0.045, "mean_reversion": 0.3}
    )
    assert max(wild["risk"]["pfe"]) > 2 * max(calm["risk"]["pfe"])


def test_the_seed_makes_the_run_reproducible():
    a, b = run(seed=7), run(seed=7)
    assert a["adjustments"] == b["adjustments"] and a["exposure"] == b["exposure"]
    c = run(seed=8)
    assert c["adjustments"]["cva"]["value"] != a["adjustments"]["cva"]["value"]
    errors = math.hypot(
        a["adjustments"]["cva"]["error"], c["adjustments"]["cva"]["error"]
    )
    assert (
        abs(a["adjustments"]["cva"]["value"] - c["adjustments"]["cva"]["value"])
        < 4 * errors
    )


def test_the_page_explains_itself_and_says_what_is_a_proxy():
    body = run()
    titles = [s["title"] for s in body["methodology"]]
    assert titles[0] == "What is computed" and titles[-1] == "Sources"
    text = " ".join(p for s in body["methodology"] for p in s["paragraphs"])
    assert (
        "Gregory" in text
        and "negative when it is a cost" in text
        and "first default" in text
    )
    assert any("rating proxies" in w for w in body["warnings"])
    assert any("change with the window" in w for w in body["warnings"])
    assert body["lesson"] and body["portfolio_label"]


def test_missing_inputs_are_explicit_errors_not_fallbacks(store, monkeypatch):
    store["market"] = False
    r = client.post("/api/xva/netting-set", json={"paths": PATHS})
    assert r.status_code == 503 and "No SOFR swap curve" in r.json()["message"]
    store["market"] = True

    monkeypatch.setattr(db, "rates_curve_snapshot", lambda table, ids: None)
    r = client.post("/api/xva/netting-set", json={"paths": PATHS})
    assert r.status_code == 503 and "rating spread" in r.json()["message"]
    monkeypatch.undo()


def test_without_default_rates_the_capital_needs_a_pd(store):
    store["default_rates"] = False
    r = client.post("/api/xva/netting-set", json={"paths": PATHS})
    assert r.status_code == 503 and "rating-default-rates" in r.text
    # Nothing is read when the request brings its own.
    assert run(capital={"pd": 0.01})["capital"]["pd_source"] == "entered"


def test_no_history_or_an_unreachable_store(monkeypatch):
    monkeypatch.setattr(
        db, "fred_series", lambda series_id, since=None: pd.Series(dtype="float64")
    )
    r = client.post("/api/xva/netting-set", json={"paths": PATHS})
    assert r.status_code == 503 and "history of DGS3MO" in r.json()["message"]

    def down(*_, **__):
        raise db.StoreUnavailable("connection refused")

    monkeypatch.setattr(db, "fred_series", down)
    r = client.post("/api/xva/netting-set", json={"paths": PATHS})
    assert (
        r.status_code == 503 and r.json()["message"] == "Market data store unavailable"
    )


def test_a_trending_history_needs_the_user_to_set_the_reversion(monkeypatch):
    trend = pd.Series(
        [
            1.0005**k + 0.0001 * math.sin(k) for k in range(2600)
        ],  # ever faster: no level to revert to
        index=pd.to_datetime(
            [date(2016, 1, 4) + timedelta(days=k) for k in range(2600)]
        ),
    )
    monkeypatch.setattr(db, "fred_series", lambda series_id, since=None: trend)
    r = client.post("/api/xva/netting-set", json={"paths": PATHS})
    assert r.status_code == 503 and "set the mean reversion" in r.json()["message"]
    body = run(historical={"mean_reversion": 0.2, "long_run_rate": 0.03})
    h = body["market"]["historical"]
    assert (
        h["estimated_mean_reversion"] is None
        and h["mean_reversion"] == 0.2
        and h["sigma"] > 0
    )


def test_invalid_requests_are_rejected():
    assert (
        client.post(
            "/api/xva/netting-set", json={"counterparty_rating": "ZZZ"}
        ).status_code
        == 422
    )
    assert (
        client.post(
            "/api/xva/netting-set", json={"portfolio": "everything"}
        ).status_code
        == 422
    )
    assert client.post("/api/xva/netting-set", json={"paths": 10}).status_code == 422
    assert (
        client.post("/api/xva/netting-set", json={"recovery": 1.0}).status_code == 422
    )


def test_every_run_leaves_an_audit_record_that_can_be_run_again(store):
    body = run(portfolio="balanced", seed=11, counterparty_rating="BB")
    ((event_type, payload),) = store["events"]
    assert event_type == "xva.valuation"
    assert payload.request["portfolio"] == "balanced" and payload.request["seed"] == 11
    assert payload.request_hash.startswith("sha256:")
    assert payload.engine.seed == 11 and payload.engine.n_paths == PATHS
    assert payload.model.params["sigma"] == body["market"]["hull_white"]["sigma"]
    names = [m.name for m in payload.market_inputs]
    assert names == [
        "sofr_swap_curve",
        "hull_white_calibration",
        "credit_spread:BB",
        "credit_spread:A",
        "rate_history:DGS3MO",
        "default_rate:BB",
    ]
    assert all(m.value_hash.startswith("sha256:") for m in payload.market_inputs)
    assert payload.result.cva == body["adjustments"]["cva"]["value"]
    # Nothing but the request, the model and hashes: no credential can be here.
    assert set(payload.request) == set(xva_router.XvaRequest.model_fields)
    # A failed run emits nothing.
    store["events"].clear()
    store["market"] = False
    client.post("/api/xva/netting-set", json={"paths": PATHS})
    assert store["events"] == []


# ── The replay of that record (issue #141) ────────────────────────────────────


def _recorded(store, **body) -> dict:
    """The event a run leaves, as the audit database returns it."""
    run(**body)
    event_type, payload = store["events"][-1]
    return {
        "event_id": "xva-1",
        "type": event_type,
        "payload": payload.model_dump(mode="json"),
    }


def test_a_recorded_xva_is_reproduced_at_its_seed(store):
    event = _recorded(store, portfolio="balanced", seed=11, counterparty_rating="BB")
    result = xva_record.replay(event)
    assert result.outcome == valuation_replay.ReplayOutcome.REPRODUCED
    assert result.differences == [] and result.drifted_inputs == []
    assert result.replayed == result.recorded
    assert result.portfolio == "balanced"
    assert result.recorded_device == result.replayed_device


def test_the_replay_of_an_xva_names_a_revised_market_input(store, monkeypatch):
    event = _recorded(store, counterparty_rating="BB")
    by_series = {r.series_id: SPREADS_PCT[r.label] for r in credit.RATINGS}
    by_series[xva._RATING_SERIES["BB"]] *= 1.1  # data-ingest revised one spread
    monkeypatch.setattr(
        db,
        "rates_curve_snapshot",
        lambda table, ids: (date.today(), {i: by_series[i] for i in ids}),
    )
    result = xva_record.replay(event)
    assert result.outcome == valuation_replay.ReplayOutcome.DRIFTED_INPUTS
    assert [d.name for d in result.drifted_inputs] == ["credit_spread:BB"]
    # The figures that moved are given too. The exposure is not one of them:
    # it does not read the credit spreads.
    moved = {d.name for d in result.differences}
    assert "cva" in moved and not moved & {"epe", "peak_pfe"}


def test_the_replay_of_an_xva_reports_a_code_change_or_a_different_result(store):
    event = _recorded(store)
    other_build = {**event, "payload": {**event["payload"]}}
    other_build["payload"]["code"] = {"api_sha": "0ld", "lib_build": "0ld"}
    changed = xva_record.replay(other_build)
    assert changed.outcome == valuation_replay.ReplayOutcome.DRIFTED_CODE
    assert changed.recorded_code.api_sha == "0ld" and changed.differences == []

    # Same inputs, same code, another CVA: never passed silently.
    tampered = {**event, "payload": {**event["payload"]}}
    result = dict(event["payload"]["result"])
    result["cva"] += 1.0
    tampered["payload"]["result"] = result
    different = xva_record.replay(tampered)
    assert different.outcome == valuation_replay.ReplayOutcome.NOT_REPRODUCED
    assert [d.name for d in different.differences] == ["cva"]
    assert different.differences[0].replayed - different.differences[0].recorded == (
        pytest.approx(-1.0)
    )


def test_a_record_from_before_the_two_sided_margin_says_what_it_cannot_give(store):
    # #824: the engine posted what it received. #825: it scaled the curvature at
    # the option's own expiry. Both matter on options only.
    csa = {"cashflows": "withheld", "initial_margin": True}
    event = _recorded(store, portfolio="sold_swaption", csa=csa)
    assert event["payload"]["engine"]["scheme"] == (
        "exact, mean exposure of each period, two-sided margin at standard expiries"
    )
    assert xva_record.replay(event).limits == []

    def before(event) -> dict:
        event["payload"]["engine"]["scheme"] = "exact"
        event["payload"]["code"] = {"api_sha": "0ld", "lib_build": "0ld"}
        return event

    # The figure the engine gave then, under the margin received.
    old = before(event)
    old["payload"]["result"]["dva"] *= 1.5
    result = xva_record.replay(old)
    assert result.outcome == valuation_replay.ReplayOutcome.DRIFTED_CODE
    assert [d.name for d in result.differences] == ["dva"]
    _, limit = result.limits
    assert "margin posted" in limit and "may differ" in limit

    # Swaps alone, or no initial margin: nothing changed, nothing to say of it.
    for body in (
        {"portfolio": "directional", "csa": csa},
        {"portfolio": "sold_swaption"},
    ):
        result = xva_record.replay(before(_recorded(store, **body)))
        assert len(result.limits) == 1 and "margin posted" not in result.limits[0]
        assert result.differences == []


def test_a_record_from_before_the_jump_dates_says_what_it_cannot_give(store):
    # #886: a period counted for its last date, the one that carries the jump.
    event = _recorded(store, csa={})
    assert "mean exposure of each period" in event["payload"]["engine"]["scheme"]
    assert xva_record.replay(event).limits == []
    event["payload"]["engine"]["scheme"] = "exact"
    (limit,) = xva_record.replay(event).limits
    assert "last date" in limit and "cannot give it back" in limit


def test_a_record_from_before_the_hazard_repriced_the_cds_says_so(store):
    # #896: the hazard was solved on the plain mean of the survivals.
    event = _recorded(store, wrong_way_risk=10.0)
    scheme = event["payload"]["engine"]["scheme"]
    assert scheme == (
        "exact, mean exposure of each period, hazard solved on the CDS of each period"
    )
    assert xva_record.replay(event).limits == []
    event["payload"]["engine"]["scheme"] = "exact, mean exposure of each period"
    (limit,) = xva_record.replay(event).limits
    assert "wrong-way" in limit and "cannot give it back" in limit

    # Without the scenario nothing changed, and nothing is said of it.
    assert "hazard" not in _recorded(store)["payload"]["engine"]["scheme"]


def test_an_xva_of_a_portfolios_netting_set_is_not_replayable(store):
    event = _recorded(store)
    event["payload"]["request"]["portfolio"] = "ledger"
    with pytest.raises(valuation_replay.NotAValuation, match="ledger"):
        xva_record.replay(event)
    # A request the API no longer accepts is refused too, not guessed.
    event["payload"]["request"] = {"portfolio": "no such portfolio"}
    with pytest.raises(valuation_replay.NotAValuation, match="no longer valid"):
        xva_record.replay(event)


def test_the_admin_endpoint_replays_an_xva(store, monkeypatch, tmp_path):
    class FakeStore:
        def __init__(self, event):
            self.event = event

        def get(self, event_id):
            return self.event if event_id == self.event["event_id"] else None

    event = _recorded(store, seed=7)
    monkeypatch.setenv("QM_ADMIN_USERS", "boss")
    monkeypatch.setattr(storage, "_INSTANCE", storage.LocalJsonStorage(tmp_path))
    users = auth._load_users()
    users["boss"] = auth.UserRecord(username="boss", hashed_password="")
    auth._save_users(users)
    headers = {"Authorization": f"Bearer {auth._create_token('boss')}"}
    set_store_for_testing(FakeStore(event))
    try:
        r = client.post("/api/admin/replay/xva-1", headers=headers)
        assert r.status_code == 200, r.text
        assert r.json()["outcome"] == "reproduced"
        assert r.json()["replayed"]["cva"] == event["payload"]["result"]["cva"]
        # Without the market the xVA needs, the replay says so.
        store["market"] = False
        assert (
            client.post("/api/admin/replay/xva-1", headers=headers).status_code == 503
        )
    finally:
        set_store_for_testing(None)


# ── Lots X4 and A10: a Bermudan, on the lattice's values ─────────────────────


def test_a_bermudan_is_an_asset_until_exercised():
    body = run(portfolio="bermudan")
    (trade,) = body["trades"]
    assert trade["kind"] == "bermudan" and trade["start"] == 1.0
    assert trade["value_today"] > 0  # the lattice price
    # Read off the lattice: no pilot, which a script needs.
    assert body["pilot_paths"] == 0
    assert run(portfolio="scripted_swap")["pilot_paths"] >= 20_000

    e = body["exposure"]
    before = [i for i, t in enumerate(e["times"]) if t < 1.0 - 1e-9]
    assert before
    for i in before:
        # A bought option: nothing is owed, and its discounted expected
        # exposure is its price, up to the noise of the paths.
        assert e["discounted_ene"][i] == 0.0
        assert e["discounted_ee"][i] == pytest.approx(trade["value_today"], rel=0.06)
    # Once exercised it is a swap, which can turn against the bank.
    assert min(e["discounted_ene"]) < 0.0
    adj = body["adjustments"]
    assert adj["cva"]["value"] < 0 < adj["dva"]["value"]
    # The risk measures run under the historical measure, regression included.
    assert max(body["risk"]["pfe"]) > 0
    assert "Bermudans: value and exercise" in [s["title"] for s in body["methodology"]]


def test_the_right_to_cancel_a_swap_removes_what_the_bank_would_owe():
    swap = run(portfolio="single_swap")
    cancellable = run(portfolio="cancellable")
    payer, right = cancellable["trades"]
    assert (payer["kind"], right["kind"]) == ("swap", "bermudan")
    # The right is struck at the swap's own fixed rate, and it is a receiver:
    # exercising it cancels the payer swap.
    assert right["fixed_rate"] == pytest.approx(payer["fixed_rate"])
    assert not right["payer"]
    assert cancellable["value_today"] == pytest.approx(right["value_today"], rel=1e-6)

    # The bank cancels when the swap has turned against it: less to owe...
    assert (
        cancellable["adjustments"]["dva"]["value"]
        < 0.6 * swap["adjustments"]["dva"]["value"]
    )
    # ...while what it is owed is still there, plus the option's own value.
    assert (
        cancellable["adjustments"]["cva"]["value"] < swap["adjustments"]["cva"]["value"]
    )
    assert max(cancellable["exposure"]["ee"]) > max(swap["exposure"]["ee"])


# ── Lot X5: margin and capital ───────────────────────────────────────────────


def test_initial_margin_turns_the_cva_into_an_mva():
    csa = {"cashflows": "withheld"}
    vm = run(portfolio="single_swap", csa=csa, borrowing_spread=0.005)
    im = run(
        portfolio="single_swap",
        csa={**csa, "initial_margin": True, "initial_margin_model": "regression"},
        borrowing_spread=0.005,
    )
    assert im["initial_margin"]["model"] == "regression"
    assert im["initial_margin"]["simm_today"] is None
    assert vm["initial_margin"] is None and vm["adjustments"]["mva"] == 0.0
    margin = im["initial_margin"]
    assert margin["today"] > 0
    assert (
        len(margin["expected"]) == len(margin["times"]) == len(im["exposure"]["times"])
    )
    # Its Monte-Carlo error, date by date (#154 P1; given the margin model).
    assert len(margin["expected_error"]) == len(margin["expected"])
    # The floor is for the last year, where next to no margin is left: a
    # hundredth of its peak, known to 5 %.
    peak = max(margin["expected"])
    assert all(
        0 <= e < 0.05 * v + 0.0005 * peak
        for e, v in zip(margin["expected_error"], margin["expected"])
        if v > 0
    )
    # A 10-year swap of 10 M: ten days of rate moves at 99 % is a few
    # hundred thousand.
    assert 50_000 < margin["today"] < 1_000_000
    # The margin covers 99 % of the move: almost no CVA left...
    assert abs(im["adjustments"]["cva"]["value"]) < 0.1 * abs(
        vm["adjustments"]["cva"]["value"]
    )
    # ...and a cost of funding the margin posted, larger than the CVA removed.
    removed = im["adjustments"]["cva"]["value"] - vm["adjustments"]["cva"]["value"]
    assert im["adjustments"]["mva"] < -removed < 0
    # Segregated margin funds nothing.
    assert im["adjustments"]["fca"] == pytest.approx(vm["adjustments"]["fca"])

    # Anchored on today's actual margin, the profile and the MVA scale.
    anchored = run(
        portfolio="single_swap",
        csa={
            **csa,
            "initial_margin": True,
            "initial_margin_today": 2 * margin["today"],
        },
        borrowing_spread=0.005,
    )
    assert anchored["initial_margin"]["today"] == pytest.approx(2 * margin["today"])
    assert anchored["adjustments"]["mva"] == pytest.approx(2 * im["adjustments"]["mva"])
    assert "Initial margin and MVA" in [s["title"] for s in im["methodology"]]


def test_colva_is_the_rate_paid_on_the_collateral():
    flat = run(portfolio="bought_swaption", csa={})
    assert flat["adjustments"]["colva"] == 0.0
    # The bank holds collateral against the option it bought; the agreement
    # pays 25 bp more than the discount rate on it: a cost.
    costly = run(portfolio="bought_swaption", csa={"collateral_rate_spread": 0.0025})
    cheap = run(portfolio="bought_swaption", csa={"collateral_rate_spread": -0.0025})
    assert costly["adjustments"]["colva"] < 0
    assert cheap["adjustments"]["colva"] == pytest.approx(
        -costly["adjustments"]["colva"]
    )
    assert run(portfolio="bought_swaption")["adjustments"]["colva"] == 0.0


def test_capital_and_its_cost():
    body = run(portfolio="single_swap")
    k = body["capital"]
    assert k["ead_today"] > 0 and not k["margined"]
    assert k["default_capital_today"] > 0 and k["cva_capital_today"] > 0
    assert k["expected_ead"][-1] == 0.0  # nothing left at maturity
    # Each date's EAD with its Monte-Carlo error (#154 P1).
    errors = k["expected_ead_error"]
    assert len(errors) == len(k["expected_ead"]) and errors[-1] == 0.0
    assert (
        all(0 <= e < 0.1 * v for e, v in zip(errors, k["expected_ead"]) if v > 0)
        and max(errors) > 0
    )
    assert body["adjustments"]["kva"] < 0
    # No PD given: the historical default rate of the rating, with what it
    # rests on -- far below what the spread implies.
    assert k["pd_source"] == "historical"
    basis = body["market"]["default_rate"]
    assert (basis["agency"], basis["rating"]) == ("S&P", "BBB")
    assert (basis["first_year"], basis["last_year"], basis["years"]) == (2000, 2011, 12)
    assert basis["defaults"] == 4 * (5 + 11)
    assert basis["rate"] == pytest.approx((0.32 + 0.69 + 0.0) / 3 / 100)
    assert k["pd"] == pytest.approx(basis["rate"])
    assert k["pd"] < 0.25 * body["market"]["counterparty"]["hazard"]
    assert "S&P's BBB corporate ratings from 2000 to 2011" in k["pd_reason"]
    assert "0.34 % (64 defaults in 12 years" in k["pd_reason"]
    assert (k["lgd"], k["sector"], k["investment_grade"]) == (0.40, "other", True)

    # A bank's own PD, higher: more default capital, and nothing read.
    own = run(portfolio="single_swap", capital={"pd": 0.02})
    assert own["capital"]["pd_source"] == "entered"
    assert own["market"]["default_rate"] is None
    assert own["capital"]["default_capital_today"] > k["default_capital_today"]
    assert own["capital"]["cva_capital_today"] == pytest.approx(k["cva_capital_today"])
    # A rating that never defaulted on record: the regulatory floor.
    safe = run(portfolio="single_swap", counterparty_rating="AAA")["capital"]
    assert safe["pd"] == 0.0005 and "floor" in safe["pd_reason"]
    # A financial counterparty: 45 % LGD (CRE32.6).
    assert run(capital={"sector": "financial"})["capital"]["lgd"] == 0.45
    # KVA is linear in the cost of capital.
    dear = run(portfolio="single_swap", capital={"cost_of_capital": 0.15})
    assert dear["adjustments"]["kva"] == pytest.approx(1.5 * body["adjustments"]["kva"])

    # Under a CSA the netting set is margined: less capital, and the same
    # paths without the CSA are reported next to it.
    margined = run(portfolio="single_swap", csa={})
    assert margined["capital"]["margined"]
    assert margined["capital"]["ead_today"] < k["ead_today"]
    assert margined["capital_uncollateralised"]["ead_today"] == pytest.approx(
        k["ead_today"]
    )
    assert margined["adjustments"]["kva"] > body["adjustments"]["kva"]
    assert "Capital and KVA" in [s["title"] for s in body["methodology"]]


# ── Lot X4b: a trade written as a script ─────────────────────────────────────


def test_a_scripted_trade_has_an_exposure_in_the_library():
    """The binding takes a rates-only payoff script as a trade: a zero-coupon
    bond bought is an asset worth its discount factor until it pays."""
    import quantmodeling as qm

    times = [1.0, 2.0, 5.0, 10.0]
    dfs = [math.exp(-0.04 * t) for t in times]
    flat = ([10.0], [0.02])
    result = qm.xva_netting_set(
        times,
        dfs,
        (0.03, 0.01),
        [
            {
                "kind": "script",
                "script": "2028-10-01\n    pays 1000000\n",
                "valuation_date": "2026-10-02",
            }
        ],
        flat,
        flat,
        paths=2000,
    )
    assert result["pilot_paths"] >= 20_000
    assert result["trade_values_today"][0] == pytest.approx(
        1_000_000 * math.exp(-0.04 * 2.0), rel=2e-3
    )
    assert result["cva"]["value"] < 0 and result["dva"]["value"] == 0.0
    # No SA-CCR description of a script: the standardised approach says so
    # instead of guessing; the internal models method needs none.
    bond = [
        {
            "kind": "script",
            "script": "2028-10-01\n    pays 1000000\n",
            "valuation_date": "2026-10-02",
        }
    ]
    with pytest.raises(Exception, match="SA-CCR description of a scripted trade"):
        qm.xva_netting_set(
            times, dfs, (0.03, 0.01), bond, flat, flat, paths=1000, capital={"pd": 0.01}
        )
    modelled = qm.xva_netting_set(
        times,
        dfs,
        (0.03, 0.01),
        bond,
        flat,
        flat,
        paths=2000,
        capital={"pd": 0.01, "method": "internal_model"},
    )
    # A bond bought is an exposure of about its value all along: the EAD is
    # 1.4 times it, a little more as it accretes over the year.
    value = modelled["trade_values_today"][0]
    assert 1.4 * value < modelled["capital"]["ead_today"] < 1.4 * 1.06 * value
    assert modelled["kva"] < 0


def test_the_capital_takes_each_paths_moneyness():
    """#154 B5: a European swaption's supervisory delta is read at each path's
    forward swap rate, and past its expiry it is gone where it ended out of the
    money. A Bermudan with one exercise date is the same option, but keeps
    today's moneyness and is carried as its swap on every path: after the
    expiry its EAD is the higher one."""
    import quantmodeling as qm

    times = [1.0, 2.0, 5.0, 10.0]
    dfs = [math.exp(-0.04 * t) for t in times]
    flat = ([10.0], [0.02])
    option = {
        "expiry": 1.0,
        "tenor": 1.0,
        "fixed_rate": 0.04,
        "notional": 1_000_000,
        "payer": True,
    }

    def capital(kind):
        out = qm.xva_netting_set(
            times,
            dfs,
            (0.03, 0.01),
            [{"kind": kind, **option}],
            flat,
            flat,
            paths=2000,
            capital={"pd": 0.01},
        )
        return out["capital"]

    european, bermudan = capital("swaption"), capital("bermudan")
    assert european["ead_today"] == pytest.approx(bermudan["ead_today"], rel=1e-2)
    assert all(math.isfinite(e) for e in european["expected_ead"])
    after = [i for i, t in enumerate(european["times"]) if 1.0 + 1e-9 < t < 2.0 - 1e-9]
    assert after
    for i in after:
        assert european["expected_ead"][i] < bermudan["expected_ead"][i]


# ── Lot X6: wrong-way risk ───────────────────────────────────────────────────


def test_wrong_way_risk_raises_the_cva_and_leaves_the_independent_one_alone():
    plain = run(portfolio="single_swap")
    adj = plain["adjustments"]
    # No dependence asked for: the two are the same numbers.
    assert adj["cva"] == adj["cva_independent"] and adj["dva"] == adj["dva_independent"]

    body = run(portfolio="single_swap", wrong_way_risk=10.0)
    wrong = body["adjustments"]
    # The only trade carries the whole CVA (#154 C4).
    (trade,) = body["trades"]
    assert trade["marginal_cva"] == pytest.approx(wrong["cva"]["value"], rel=1e-9)
    assert trade["marginal_cva_error"] == pytest.approx(wrong["cva"]["error"], rel=1e-9)
    right = run(portfolio="single_swap", wrong_way_risk=-10.0)["adjustments"]
    for a in (wrong, right):
        assert a["cva_independent"] == adj["cva"]
    # Default where the swap is an asset: a dearer CVA. And a larger DVA:
    # where the bank owes, the counterparty now survives longer, so the
    # bank's own default is more often the first.
    assert wrong["cva"]["value"] < 1.3 * adj["cva"]["value"] < 0
    assert wrong["dva"]["value"] > adj["dva"]["value"]
    # The other way round for right-way risk.
    assert adj["cva"]["value"] < 0.8 * adj["cva"]["value"] < right["cva"]["value"] < 0
    assert right["dva"]["value"] < adj["dva"]["value"]
    assert "Wrong-way risk" in [s["title"] for s in plain["methodology"]]

    # Under a CSA the exposure is a ten-day move: the level of the value, and
    # so this hazard, hardly matters.
    csa = run(portfolio="single_swap", csa={}, wrong_way_risk=10.0)["adjustments"]
    ratio = csa["cva"]["value"] / csa["cva_independent"]["value"]
    assert 0.6 < ratio < 1.1
    assert (
        client.post(
            "/api/xva/netting-set", json={"paths": PATHS, "wrong_way_risk": 100}
        ).status_code
        == 422
    )


def test_a_hazard_on_the_level_of_rates_with_the_other_options(store):
    # In every adjustment, under a CSA, and beside the hazard on the value.
    asked = {
        "portfolio": "single_swap",
        "csa": {"initial_margin": True},
        "borrowing_spread": 0.005,
        "wrong_way_rates": 0.5,
    }
    alone = run(**asked)
    body = run(**asked, wrong_way_everywhere=True)
    for name in ("adjustments", "adjustments_uncollateralised"):
        a, w = body[name], body[name]["wrong_way"]
        assert {**a, "wrong_way": None} == alone[name]
        assert w["cva"] == a["cva"] and w["dva"] == a["dva"]
        for cost in ("cva_unilateral", "fca", "kva"):
            assert w[cost]["value"] != a[cost] and w[cost]["error"] > 0
    both = run(**asked, wrong_way_risk=10.0)["adjustments_uncollateralised"]
    assert both["cva"]["value"] < alone["adjustments_uncollateralised"]["cva"]["value"]
    # Dollar rates also drive a set in two currencies.
    fx = run(portfolio="fx_forward", wrong_way_rates=0.5)["adjustments"]
    assert fx["cva"]["value"] != fx["cva_independent"]["value"]


def test_a_hazard_on_the_level_of_rates_holds_at_its_bounds_and_not_beyond(store):
    for bound in (-1.5, 1.5):
        cva = run(portfolio="single_swap", wrong_way_rates=bound)["adjustments"]["cva"]
        assert cva["value"] < 0 < cva["error"]

    def refused(**body) -> str:
        r = client.post("/api/xva/netting-set", json={"paths": PATHS, **body})
        assert r.status_code == 422, r.text
        return r.json()["message"]

    refused(portfolio="single_swap", wrong_way_rates=1.6)
    refused(portfolio="single_swap", wrong_way_rates=-1.6)
    assert "one at a time" in refused(
        portfolio="fx_forward", wrong_way_rates=0.5, jump_at_default={"EUR": -0.2}
    )


def test_a_hazard_on_the_level_of_rates_reaches_the_library_in_its_units(monkeypatch):
    seen, valued = [], calculation.qm.xva_netting_set

    def watched(*args, **kwargs):
        # The whole cube is kept: one such run at a time.
        seen.append((kwargs, calculation._LARGE_RUN.locked()))
        return valued(*args, **kwargs)

    monkeypatch.setattr(calculation.qm, "xva_netting_set", watched)
    run(portfolio="single_swap", wrong_way_rates=0.5)
    ((kwargs, alone),) = seen
    # Half a unit per percentage point is 50 per unit of rate, on 5 years.
    assert kwargs["wrong_way_rates"] == pytest.approx(50.0)
    assert kwargs["rate_level_tenor"] == 5.0
    assert kwargs["wrong_way_b"] == 0.0 and alone


def test_an_option_under_a_csa_keeps_the_hazard_on_the_level_of_rates(store):
    """What the methodology says of collateral, for swaps and for options."""

    def ratio(portfolio: str) -> float:
        a = run(portfolio=portfolio, csa={}, wrong_way_rates=0.5)["adjustments"]
        return a["cva"]["value"] / a["cva_independent"]["value"]

    assert ratio("single_swap") == pytest.approx(1.0, abs=0.1)
    assert ratio("bermudan") > 1.2


def test_a_hazard_on_the_level_of_rates_is_recorded_and_replayed(store):
    event = _recorded(store, portfolio="single_swap", wrong_way_rates=0.5)
    assert xva_record.HAZARD_SCHEME in event["payload"]["engine"]["scheme"]
    assert event["payload"]["request"]["wrong_way_rates"] == 0.5
    assert xva_record.replay(event).differences == []


# ── Lot X5b: the margin from ISDA SIMM ───────────────────────────────────────


def test_the_margin_is_simm_when_every_trade_can_give_its_sensitivities():
    csa = {"cashflows": "withheld", "initial_margin": True}
    simm = run(portfolio="single_swap", csa=csa, borrowing_spread=0.005)
    margin = simm["initial_margin"]
    # Chosen for the user, and said.
    assert (margin["requested"], margin["model"]) == ("auto", "simm")
    assert "ISDA SIMM itself" in margin["reason"]
    today = margin["simm_today"]
    assert margin["today"] == pytest.approx(today["total"])
    # A swap: delta margin only. 60 bp on the PV01 of 10 M over 10 years.
    assert today["vega"] == 0.0 and today["curvature"] == 0.0
    assert 300_000 < today["delta"] < 700_000

    regression = run(
        portfolio="single_swap",
        csa={**csa, "initial_margin_model": "regression"},
        borrowing_spread=0.005,
    )
    # ISDA's risk weights are calibrated on stress: more margin than this
    # model's own 99 %, so a larger MVA and even less CVA.
    assert 1.2 < margin["today"] / regression["initial_margin"]["today"] < 2.2
    assert simm["adjustments"]["mva"] < regression["adjustments"]["mva"] < 0
    assert abs(simm["adjustments"]["cva"]["value"]) <= abs(
        regression["adjustments"]["cva"]["value"]
    )

    # One amount both ways without options.
    assert margin["posted_today"] == margin["today"]
    assert margin["expected_posted"] == margin["expected"]

    # An option adds vega and curvature.
    option = run(portfolio="bought_swaption", csa=csa)["initial_margin"]["simm_today"]
    assert option["delta"] > 0 and option["vega"] > 0 and option["curvature"] > 0


def test_the_simm_version_is_named_in_the_result_and_kept_for_the_replay(store):
    """WP 38: the version is part of what a margin is. The default is the
    library's and moves only when the maintainer moves it; an xVA recorded
    under a version is replayed under it."""
    csa = {"cashflows": "withheld", "initial_margin": True}
    older = run(csa=csa, borrowing_spread=0.005)
    before = older["initial_margin"]
    assert before["simm_today"]["version"] == "2.8+2512"
    newer = run(csa=csa, borrowing_spread=0.005, simm_version="2.9+2606")
    margin = newer["initial_margin"]
    assert margin["simm_today"]["version"] == "2.9+2606"
    # The text beside the figures names the version of the figures.
    for body, version in ((older, "2.8+2512"), (newer, "2.9+2606")):
        text = str(body["methodology"])
        assert f"methodology version {version}," in text
        assert text.count("methodology version") == 1
    # Lower risk weights at the long end (49 bp at 10y against 60).
    assert 0.75 < margin["today"] / before["today"] < 0.9
    assert store["events"][-1][1].request["simm_version"] == "2.9+2606"

    event = _recorded(
        store,
        portfolio="bought_swaption",
        csa=csa,
        borrowing_spread=0.005,
        simm_version="2.9+2606",
    )
    result = xva_record.replay(event)
    assert result.outcome == valuation_replay.ReplayOutcome.REPRODUCED
    # A run recorded before versions were named was computed under 2.8+2512,
    # whatever the default is by then: here, another one.
    event = _recorded(store, csa=csa, borrowing_spread=0.005)
    del event["payload"]["request"]["simm_version"]
    seen = []
    with pytest.MonkeyPatch.context() as patch:
        compute = xva.compute
        patch.setattr(xva, "compute", lambda req: seen.append(req) or compute(req))
        patch.setattr(xva_schemas, "DEFAULT_SIMM_VERSION", "2.9+2606")
        assert xva_schemas.XvaRequest().simm_version == "2.9+2606"
        result = xva_record.replay(event)
    assert seen[0].simm_version == xva_record.FIRST_RECORDED_SIMM_VERSION == "2.8+2512"
    assert result.outcome == valuation_replay.ReplayOutcome.REPRODUCED

    unknown = client.post("/api/xva/netting-set", json={"simm_version": "2.7"})
    assert unknown.status_code == 422


def test_a_sold_swaption_posts_what_the_bought_one_receives():
    # #824: SIMM's curvature charges the side facing the holder's gains.
    csa = {"cashflows": "withheld", "initial_margin": True}
    bought, sold = (
        run(portfolio=p, csa=csa, borrowing_spread=0.005)
        for p in ("bought_swaption", "sold_swaption")
    )
    ours, theirs = bought["initial_margin"], sold["initial_margin"]
    assert ours["today"] > 1.1 * ours["posted_today"] > 0
    assert theirs["posted_today"] == pytest.approx(ours["today"])
    assert theirs["today"] == pytest.approx(ours["posted_today"])
    assert theirs["expected_posted"] == pytest.approx(ours["expected"])
    assert theirs["simm_today"]["total_posted"] == pytest.approx(ours["today"])
    assert theirs["simm_today"]["curvature_posted"] == pytest.approx(
        ours["simm_today"]["curvature"]
    )
    # What is posted is what is funded: the seller pays more, over the
    # option's year (a swap follows, the same margin both ways).
    assert sold["adjustments"]["mva"] < 1.04 * bought["adjustments"]["mva"] < 0


def test_a_script_takes_the_regression_model_unless_simm_is_asked_for():
    csa = {"cashflows": "withheld", "initial_margin": True}
    body = run(portfolio="scripted_swap", csa=csa)
    margin = body["initial_margin"]
    assert (margin["requested"], margin["model"]) == ("auto", "regression")
    assert "script" in margin["reason"] and margin["simm_today"] is None
    assert margin["today"] > 0
    # Asked for by name, SIMM is that of the same swap as an instrument.
    simm = {**csa, "initial_margin_model": "simm"}
    script, native = (
        run(portfolio=name, csa=simm, borrowing_spread=0.005)
        for name in ("scripted_swap", "single_swap")
    )
    assert script["initial_margin"]["model"] == "simm"
    # The script has its first coupon as a number from today on, the instrument
    # until its fixing as a rate: from there on the margins are the same.
    a, b = script["initial_margin"], native["initial_margin"]
    assert a["times"] == b["times"]
    for t, x, y in zip(a["times"], a["expected"], b["expected"]):
        if t > 0.1:
            assert x == pytest.approx(y, rel=0.01, abs=5e-3 * b["today"]), t
    assert script["adjustments"]["mva"] == pytest.approx(
        native["adjustments"]["mva"], rel=0.005
    )
    # A margin given for today scales the regression; SIMM computes its own.
    r = client.post(
        "/api/xva/netting-set",
        json={
            "paths": PATHS,
            "csa": {
                **csa,
                "initial_margin_model": "simm",
                "initial_margin_today": 100_000,
            },
        },
    )
    assert r.status_code == 422 and "SIMM computes today" in r.text


def test_a_bermudan_takes_simm(store):
    """#154 S1: the sensitivities of a Bermudan on every path."""
    csa = {"cashflows": "withheld", "initial_margin": True}
    body = run(portfolio="bermudan", csa=csa, borrowing_spread=0.005)
    margin = body["initial_margin"]
    assert (margin["requested"], margin["model"]) == ("auto", "simm")
    assert body["device"] == "cpu"
    today = margin["simm_today"]
    assert min(today["delta"], today["vega"], today["curvature"]) > 0
    # A bought option: more is received than posted.
    assert today["total_posted"] < today["total"] == pytest.approx(margin["today"])
    # ISDA's weights are those of a stress: more margin than the regression.
    regression = {**csa, "initial_margin_model": "regression"}
    model = run(portfolio="bermudan", csa=regression, borrowing_spread=0.005)
    assert margin["today"] > 1.5 * model["initial_margin"]["today"]
    assert body["adjustments"]["mva"] < model["adjustments"]["mva"] < 0

    # A run recorded when `auto` was the regression replays as such.
    for portfolio in ("bermudan", "cancellable"):
        event = _recorded(store, portfolio=portfolio, csa=regression)
        del event["payload"]["request"]["simm_rates"]
        event["payload"]["request"]["csa"]["initial_margin_model"] = "auto"
        result = xva_record.replay(event)
        assert result.outcome == valuation_replay.ReplayOutcome.REPRODUCED, portfolio


def test_simm_to_market_rates_is_a_choice_kept_for_the_replay(store):
    """#154 S2."""
    csa = {"cashflows": "withheld", "initial_margin": True}
    zero, market = (
        run(csa=csa, borrowing_spread=0.005, simm_rates=rates)
        for rates in ("zero", "market")
    )
    assert (
        run(csa=csa, borrowing_spread=0.005)["initial_margin"]
        == market["initial_margin"]
    )
    before, after = (b["initial_margin"]["simm_today"] for b in (zero, market))
    assert (before["rates"], after["rates"]) == ("zero", "market")
    assert before["total"] != after["total"]
    assert after["total"] == pytest.approx(before["total"], rel=0.15)
    assert "par swap rates from one year on" in str(market["methodology"])
    assert "zero rates are used here" in str(zero["methodology"])
    assert "{simm" not in str(market["methodology"])

    event = _recorded(store, csa=csa, borrowing_spread=0.005)
    result = xva_record.replay(event)
    assert result.outcome == valuation_replay.ReplayOutcome.REPRODUCED
    # A run recorded before the choice existed was to zero rates.
    event = _recorded(store, csa=csa, borrowing_spread=0.005, simm_rates="zero")
    del event["payload"]["request"]["simm_rates"]
    assert xva_record.replay(event).outcome == valuation_replay.ReplayOutcome.REPRODUCED


# ── Lot X7: where the paths are valued ───────────────────────────────────────


def test_the_response_says_where_the_paths_ran_and_why(store):
    import quantmodeling as qm

    cards = len(qm.gpu_devices())
    cpu = run(device="cpu")
    assert (cpu["device"], cpu["gpus"]) == ("cpu", 0)
    assert cpu["device_reason"] == "The CPU was requested."
    assert store["events"][-1][1].engine.device == "cpu"

    # Left free, a swap goes to the cards when the server has some.
    auto = run()
    if cards:
        assert auto["device"] == "gpu" and 1 <= auto["gpus"] <= cards
        assert "closed form" in auto["device_reason"]
        # The same scenarios: the numbers of the CPU, to the last digits.
        assert auto["adjustments"]["cva"]["value"] == pytest.approx(
            cpu["adjustments"]["cva"]["value"], rel=1e-9
        )
        assert auto["exposure"]["ee"] == pytest.approx(cpu["exposure"]["ee"], rel=1e-9)
    else:
        assert (auto["device"], auto["gpus"]) == ("cpu", 0)
        assert auto["device_reason"].startswith("On the CPU: ")
        assert auto["adjustments"] == cpu["adjustments"]
    assert store["events"][-1][1].engine.device == auto["device"]

    # A Bermudan's value is tabulated on the CPU and evaluated on the card.
    bermudan = run(portfolio="bermudan")
    assert bermudan["device"] == auto["device"]
    assert bermudan["pilot_paths"] == 0
    if cards:
        assert "tabulated" in bermudan["device_reason"]

    # A script is replayed: on the CPU, whatever the server.
    scripted = run(portfolio="scripted_swap")
    assert scripted["device"] == "cpu"
    assert scripted["device_reason"].startswith("On the CPU: ")
    if cards:
        assert "regression" in scripted["device_reason"]

    # Asked for by name, the GPU is not replaced by the CPU.
    r = client.post(
        "/api/xva/netting-set",
        json={"paths": PATHS, "portfolio": "scripted_swap", "device": "gpu"},
    )
    assert r.status_code == 422 and "GPU requested" in r.text
    r = client.post("/api/xva/netting-set", json={"paths": PATHS, "device": "tpu"})
    assert r.status_code == 422


#: What says where and how long, and not what was found.
_ROUTE_FIELDS = {
    "device",
    "gpus",
    "device_reason",
    "evaluation",
    "evaluation_reason",
    "compute_ms",
}


def _expect_same_figures(got, want, path="response", rel=1e-9, abs=1e-6):
    """Every figure of two responses, to 1e-9 of its value (a millionth of a
    currency unit for one that is zero to rounding), everything else equal."""
    if isinstance(want, dict):
        assert set(got) == set(want), path
        for key in want:
            if path != "response" or key not in _ROUTE_FIELDS:
                _expect_same_figures(got[key], want[key], f"{path}.{key}", rel, abs)
    elif isinstance(want, list):
        assert len(got) == len(want), path
        for k, (a, b) in enumerate(zip(got, want)):
            _expect_same_figures(a, b, f"{path}[{k}]", rel, abs)
    elif isinstance(want, float) and got is not None:
        assert got == pytest.approx(want, rel=rel, abs=abs), path
    else:
        assert got == want, path


def _expect_unmoved(got, want, body, plain):
    """Figures of `body` that its options leave as in `plain`: to the bit when
    both responses come from the same device by the same route. An option that
    the card does not reduce sends its request to the cube, whose sums are the
    reduction's to the last bits only (#1012)."""
    if all(body[route] == plain[route] for route in ("device", "evaluation")):
        assert got == want
    else:
        _expect_same_figures(got, want, "figures", rel=1e-12, abs=1e-9)


@pytest.mark.parametrize(
    "body",
    [
        {
            "portfolio": "single_swap",
            "borrowing_spread": 0.012,
            "lending_spread": 0.007,
        },
        {"portfolio": "sold_swaption"},
        {"portfolio": "bought_swaption", "csa": {"cashflows": "withheld"}},
        {"portfolio": "balanced", "csa": {"threshold_counterparty": 50_000}},
        {"portfolio": "balanced", "wrong_way_risk": 10.0},
        {
            "portfolio": "balanced",
            "wrong_way_risk": 10.0,
            "csa": {"collateral_rate_spread": 0.002},
        },
        {"portfolio": "balanced", "capital": {"method": "internal_model"}},
        {"portfolio": "bermudan"},
        {"portfolio": "cancellable", "csa": {"threshold_counterparty": 50_000}},
    ],
)
def test_the_figures_reduced_on_the_card_are_those_of_the_cube(store, body):
    """#281 step 7: which route read the figures off the paths, never what
    they are."""
    import quantmodeling as qm

    cpu = run(device="cpu", **body)
    assert cpu["evaluation"] == "cube"
    assert "the CPU was requested" in cpu["evaluation_reason"]
    auto = run(**body)
    assert auto["evaluation"] == ("reduction" if qm.gpu_devices() else "cube"), auto[
        "evaluation_reason"
    ]
    _expect_same_figures(auto, cpu)
    # The same bits at every run.
    again = run(**body)
    assert {k: v for k, v in again.items() if k != "compute_ms"} == {
        k: v for k, v in auto.items() if k != "compute_ms"
    }


@pytest.mark.parametrize(
    "csa",
    [
        {"initial_margin_model": "regression"},
        {"initial_margin_model": "regression", "initial_margin_today": 400_000},
        {"initial_margin_model": "regression", "cashflows": "paid"},
        {"initial_margin_model": "simm"},
    ],
)
@pytest.mark.parametrize("wrong_way_risk", [0.0, 10.0])
def test_the_initial_margin_reduced_on_the_card_is_the_cubes(
    store, csa, wrong_way_risk
):
    """#281: the margin fitted on the card's own paths, for the netting set
    and for each trade's share, and SIMM on every path."""
    import quantmodeling as qm

    body = {
        "portfolio": "balanced",
        "csa": {"initial_margin": True, **csa},
        "borrowing_spread": 0.005,
        "wrong_way_risk": wrong_way_risk,
        # To market rates SIMM is on the CPU.
        "simm_rates": "zero",
    }
    cpu = run(device="cpu", **body)
    assert cpu["evaluation"] == "cube"
    auto = run(**body)
    assert auto["evaluation"] == ("reduction" if qm.gpu_devices() else "cube"), auto[
        "evaluation_reason"
    ]
    assert auto["initial_margin"]["model"] == csa["initial_margin_model"]
    assert auto["initial_margin"]["today"] > 0
    _expect_same_figures(auto, cpu)


def test_a_request_the_card_does_not_reduce_says_why(store):
    scripted = run(portfolio="scripted_swap")
    assert scripted["evaluation"] == "cube"
    import quantmodeling as qm

    if qm.gpu_devices():
        assert "regression" in scripted["evaluation_reason"]


# ── Decision D4: scripted trades in the portfolios, and their capital ────────


def test_a_swap_written_as_a_script_is_the_swap():
    native = run(portfolio="single_swap", capital={"method": "internal_model"})
    scripted = run(portfolio="scripted_swap")
    (trade,) = scripted["trades"]
    assert trade["kind"] == "script" and "pays 10000000 * (" in trade["script"]
    assert "libor = 1 / df(" in trade["script"]
    # The terms it was written from are kept, and it is struck at par.
    assert trade["fixed_rate"] == pytest.approx(native["trades"][0]["fixed_rate"])
    assert (trade["tenor"], trade["maturity"]) == (10.0, 10.0)
    assert abs(trade["value_today"]) < 2e-3 * 10_000_000
    assert scripted["pilot_paths"] >= 20_000

    # Same exposure and CVA as the native swap, to the regression's accuracy.
    a, b = native["adjustments"], scripted["adjustments"]
    assert b["cva"]["value"] == pytest.approx(a["cva"]["value"], rel=0.06)
    assert b["dva"]["value"] == pytest.approx(a["dva"]["value"], rel=0.06)
    assert max(scripted["exposure"]["ee"]) == pytest.approx(
        max(native["exposure"]["ee"]), rel=0.06
    )

    # No supervisory description: the capital is read off the simulation, and
    # the page is told why.
    k = scripted["capital"]
    assert k["method"] == "internal_model" and "script" in k["method_reason"]
    assert k["ead_today"] == pytest.approx(native["capital"]["ead_today"], rel=0.06)
    # 1.4 × the Effective EPE of the pricing simulation's own profile.
    assert k["ead_today"] == pytest.approx(1.4 * scripted["exposure"]["eepe"], rel=1e-6)
    assert b["kva"] < 0
    assert b["kva"] == pytest.approx(a["kva"], rel=0.08)
    # A script is valued by regression: on the CPU, and no SIMM by default.
    assert scripted["device"] == "cpu"
    margined = run(portfolio="scripted_swap", csa={"initial_margin": True})
    assert margined["initial_margin"]["model"] == "regression"
    assert "script" in margined["initial_margin"]["reason"]
    assert margined["capital"]["ead_today"] < 0.3 * k["ead_today"]


def test_the_capital_method_is_chosen_announced_and_can_be_set():
    standard = run(portfolio="single_swap")["capital"]
    assert standard["method"] == "sa_ccr" and "SA-CCR" in standard["method_reason"]
    modelled = run(portfolio="single_swap", capital={"method": "internal_model"})
    k = modelled["capital"]
    assert (k["method"], k["method_reason"]) == ("internal_model", "Chosen by hand.")
    # The internal model: 1.4 × the Effective EPE of the pricing simulation,
    # below the standardised figure, which is built to be conservative.
    assert 0.2 * standard["ead_today"] < k["ead_today"] < standard["ead_today"]
    assert modelled["adjustments"]["kva"] < 0
    # Asked for by name on a script, the standardised approach is refused.
    r = client.post(
        "/api/xva/netting-set",
        json={
            "paths": PATHS,
            "portfolio": "scripted_swap",
            "capital": {"method": "sa_ccr"},
        },
    )
    assert r.status_code == 422 and "supervisory description" in r.text


# ── #154 K1 and K2: stressed calibration, exposure at default path by path ───


def _stress_history(stressed_spreads: bool = True, years: int = 13) -> dict:
    """Daily rates and yields in percent: the rate moves by 4 bp a day, 12 bp
    in years 3 to 5 and 20 bp in years 9 to 11; the Baa spread is 2 % but for
    4 % in years 3 to 5. The widest moves are not a period of credit stress."""
    index = pd.bdate_range(date(2010, 1, 4), periods=260 * years)
    rate, rates, spreads = 5.0, [], []
    for k in range(len(index)):
        year = k / 260
        step = 0.12 if 3 <= year < 6 else 0.20 if 9 <= year < 12 else 0.04
        rate += step if k % 2 else -step
        rates.append(rate)
        spreads.append(4.0 if stressed_spreads and 3 <= year < 6 else 2.0)
    treasury = pd.Series(3.0, index=index)
    return {
        "DGS3MO": pd.Series(rates, index=index),
        "DGS10": treasury,
        "DBAA": treasury + pd.Series(spreads, index=index),
    }


def test_the_stressed_calibration_is_the_most_volatile_period_of_credit_stress(
    monkeypatch,
):
    history = _stress_history()
    monkeypatch.setattr(db, "fred_series", lambda s, since=None: history[s])
    asked = {"method": "internal_model", "stressed": {}}
    historical = {"mean_reversion": 0.1, "long_run_rate": 0.03}
    body = run(capital=asked, historical=historical)
    k = body["capital"]
    window = k["stressed"]["window"]
    # Years 3 to 5, not the wider moves of years 9 to 11, when spreads were low.
    assert "2012-12" <= window["start"][:7] <= "2013-02"
    assert "2015-12" <= window["end"][:7] <= "2016-01"
    assert window["average_spread"] > 0.038 and window["long_run_spread"] < 0.027
    # Alternating moves of 12 bp: 12 bp × √250.
    assert k["stressed"]["sigma"] == pytest.approx(0.0012 * math.sqrt(250), rel=0.03)
    assert k["stressed"]["sigma_source"] == "historical"
    assert window["start"] in k["stressed"]["sigma_reason"]
    assert any("CRE53.51" in w for w in body["warnings"])

    # Both figures are there, and the larger is held.
    s = k["stressed"]
    assert s["sigma"] > s["current_sigma"] and s["retained_today"] == "stressed"
    assert s["ead_today_stressed"] == k["ead_today"] > s["ead_today_current"]
    alone = run(capital={"method": "internal_model"}, historical=historical)
    _expect_unmoved(
        [s["ead_today_current"], s["kva_current"]["value"]],
        [alone["capital"]["ead_today"], alone["adjustments"]["kva"]],
        body,
        alone,
    )
    assert body["adjustments"]["kva"] <= s["kva_stressed"]["value"] + 1e-9
    assert body["adjustments"]["kva"] < s["kva_current"]["value"]
    # Off by default, and nothing but the capital moves.
    assert alone["capital"]["stressed"] is None
    _expect_unmoved(
        [body["adjustments"]["cva"], body["exposure"]],
        [alone["adjustments"]["cva"], alone["exposure"]],
        body,
        alone,
    )
    # The window is a market input of the audit record.
    names = [n for n, *_ in xva.market_inputs(xva_schemas.XvaResponse(**body))]
    assert "stressed_volatility:DGS3MO" in names


def test_a_history_without_a_stress_period_is_said_not_assumed(monkeypatch):
    def asked(history):
        monkeypatch.setattr(db, "fred_series", lambda s, since=None: history[s])
        return client.post(
            "/api/xva/netting-set",
            json={
                "paths": PATHS,
                "historical": {"mean_reversion": 0.1, "long_run_rate": 0.03},
                "capital": {"method": "internal_model", "stressed": {}},
            },
        )

    # Spreads that never moved: no window is a period of stress.
    calm = asked(_stress_history(stressed_spreads=False))
    assert calm.status_code == 503 and "does not cover a stress period" in calm.text
    short = asked(_stress_history(years=2))
    assert short.status_code == 503 and "does not cover 3 years" in short.text
    unspread = _stress_history()
    unspread["DBAA"] = unspread["DBAA"].iloc[:100]
    r = asked(unspread)
    assert r.status_code == 503 and "credit spread DBAA" in r.text


def test_a_stressed_volatility_can_be_entered_and_may_not_bite():
    low = run(capital={"method": "internal_model", "stressed": {"sigma": 0.004}})
    s = low["capital"]["stressed"]
    assert s["retained_today"] == "current" and s["window"] is None
    assert s["sigma_source"] == "entered" and not any(s["stressed_dates"])
    assert low["capital"]["ead_today"] == s["ead_today_current"]
    assert any("does not raise the capital" in w for w in low["warnings"])
    # Under a CSA both netting sets carry the comparison.
    margined = run(
        capital={"method": "internal_model", "stressed": {"sigma": 0.02}}, csa={}
    )
    for name in ("capital", "capital_uncollateralised"):
        assert margined[name]["stressed"]["retained_today"] == "stressed"
    assert margined["evaluation"] == "cube"


def test_the_ead_path_by_path_keeps_today_and_says_what_it_adds_to_the_kva():
    profile = run(capital={"method": "internal_model"})
    by_path = run(capital={"method": "internal_model", "future_ead": "path_by_path"})
    a, b = profile["capital"], by_path["capital"]
    assert (a["future_ead"], b["future_ead"]) == ("expected_profile", "path_by_path")
    assert a["kva_dispersion"] is None and b["stressed"] is None
    kva = by_path["adjustments"]["kva"]
    _expect_unmoved(
        [b["ead_today"], b["kva_expected_profile"]["value"]],
        [a["ead_today"], profile["adjustments"]["kva"]],
        by_path,
        profile,
    )
    assert b["kva_dispersion"]["value"] == pytest.approx(
        kva - profile["adjustments"]["kva"]
    )
    assert kva < profile["adjustments"]["kva"] < 0
    assert b["kva_dispersion"]["error"] > 0


def test_the_options_of_the_internal_model_are_refused_elsewhere():
    for options in ({"stressed": {}}, {"future_ead": "path_by_path"}):
        r = client.post(
            "/api/xva/netting-set", json={"paths": PATHS, "capital": options}
        )
        assert r.status_code == 422 and "internal_model" in r.text
    assert run()["capital"]["future_ead"] is None
    r = client.post(
        "/api/xva/netting-set",
        json={
            "paths": PATHS,
            "portfolio": "fx_forward",
            "capital": {"method": "internal_model", "stressed": {"sigma": 0.02}},
        },
    )
    assert r.status_code == 422 and "one currency" in r.text


def test_the_scripts_of_the_request_are_trades_of_the_netting_set():
    end = (AS_OF.replace(year=AS_OF.year + 3)).isoformat()
    bond = {"script": f"{end}\n    pays 1000000\n", "label": "Zero-coupon bond 3Y"}
    alone = run(portfolio="custom", scripts=[bond])
    (trade,) = alone["trades"]
    assert (trade["kind"], trade["description"]) == ("script", "Zero-coupon bond 3Y")
    assert trade["notional"] is None and trade["script"] == bond["script"]
    assert trade["maturity"] == pytest.approx(3.0, abs=0.01)
    # A bond bought: an asset until it pays, so a CVA and no DVA.
    assert 800_000 < trade["value_today"] < 1_000_000
    # Its value today is simulated, with its error (#154 A6).
    assert 0 < trade["value_today_error"] < 1e-3 * trade["value_today"]
    assert alone["value_today_error"] == trade["value_today_error"]
    assert alone["adjustments"]["cva"]["value"] < 0
    assert alone["adjustments"]["dva"]["value"] == 0.0
    assert alone["capital"]["method"] == "internal_model"

    # Added to a portfolio, it nets with it; sold, it is the other side.
    both = run(portfolio="single_swap", scripts=[{**bond, "quantity": -1.0}])
    assert [t["kind"] for t in both["trades"]] == ["swap", "script"]
    assert both["trades"][0]["value_today_error"] is None  # a closed form
    assert both["value_today_error"] == both["trades"][1]["value_today_error"]
    assert both["trades"][1]["value_today"] == pytest.approx(
        -trade["value_today"], rel=5e-3
    )
    assert both["capital"]["method"] == "internal_model"

    # What cannot be priced is the request's error, with the reason.
    def refused(**body):
        r = client.post("/api/xva/netting-set", json={"paths": PATHS, **body})
        assert r.status_code == 422, r.text
        return r.text

    assert "at least one" in refused(portfolio="custom")
    assert "Script 1" in refused(portfolio="custom", scripts=[{"script": "pays 1 +"}])
    past = {"script": "2020-01-01\n    pays 1\n"}
    assert "historical fixing for 2020-01-01" in refused(
        portfolio="custom", scripts=[past]
    )
    equity = {"script": f"{end}\n    pays max(spot() - 100, 0)\n"}
    assert "spot" in refused(portfolio="custom", scripts=[equity])
    assert refused(portfolio="custom", scripts=[bond] * 4)


# ── Lot X8: sensitivities by adjoint differentiation, and SA-CVA ─────────────


def sensitivities(**body) -> dict:
    r = client.post("/api/xva/sensitivities", json={"paths": PATHS, **body})
    assert r.status_code == 200, r.text
    return r.json()


def test_the_sensitivities_of_a_swaps_cva_to_every_quote():
    body = sensitivities(portfolio="single_swap", borrowing_spread=0.004)
    adj = body["adjustments"]
    assert adj["cva"]["value"] < 0 < adj["dva"]["value"] and adj["fca"]["value"] < 0
    # The bank's own default removes scenarios: the bilateral CVA is smaller.
    assert adj["cva_unilateral"]["value"] < adj["cva"]["value"]
    # The same netting set as the valuation endpoint, to the credit curve
    # (one spread at five tenors here, one hazard rate there).
    valued = run(portfolio="single_swap")["adjustments"]["cva"]["value"]
    assert adj["cva"]["value"] == pytest.approx(valued, rel=0.02)

    # One sensitivity per quote, each with its error.
    assert [q["tenor"] for q in body["swap_rates"]] == [float(t) for t in PAR]
    assert [(q["expiry"], q["tenor"]) for q in body["swaption_vols"]] == [
        (float(e), float(t)) for e, t, _ in VOLS
    ]
    assert [q["tenor"] for q in body["counterparty_spreads"]] == [0.5, 1, 3, 5, 10]
    assert body["swap_rates"][5]["label"] == "swap rate 10Y"
    ten = body["swap_rates"][5]["cva"]
    # A payer swap at par: a higher 10-year rate puts it in the money, so the
    # CVA, a cost, grows. It is the largest of the swap-rate sensitivities.
    assert ten["value"] < 0 and 0 < ten["error"] < 0.1 * abs(ten["value"])
    assert abs(ten["value"]) == max(abs(q["cva"]["value"]) for q in body["swap_rates"])
    # Nothing is paid after ten years: the longer rates do not matter.
    assert body["swap_rates"][-1]["cva"]["value"] == 0.0
    # More volatility, more exposure; a wider counterparty spread, more CVA.
    assert sum(q["cva"]["value"] for q in body["swaption_vols"]) < 0
    assert sum(q["cva"]["value"] for q in body["counterparty_spreads"]) < 0
    assert sum(q["dva"]["value"] for q in body["counterparty_spreads"]) < 0
    # CVA is linear in the loss given default, FCA in the borrowing spread.
    others = {q["label"]: q for q in body["others"]}
    lgd = others["counterparty loss given default"]
    assert lgd["cva"]["value"] == pytest.approx(adj["cva"]["value"] / 0.6, rel=1e-9)
    assert others["borrowing spread"]["fca"]["value"] == pytest.approx(
        adj["fca"]["value"] / 0.004, rel=1e-9
    )
    # The model's own inputs are there too.
    labels = [m["label"] for m in body["model_risks"]]
    assert "Hull-White volatility" in labels and "zero rate 10Y" in labels
    assert body["inputs"] == len(labels)

    # What it cost: one run for everything, against two per input by bumping.
    assert body["bump_valuations"] == 2 * body["inputs"]
    assert 1 < body["cost_ratio"] < body["bump_valuations"]
    assert body["hull_white"]["sigma"] > 0 and body["market_as_of"] == AS_OF.isoformat()
    titles = [s["title"] for s in body["methodology"]]
    assert "Adjoint differentiation" in titles and "SA-CVA" in titles


def test_sa_cva_from_the_sensitivities():
    body = sensitivities(portfolio="directional", sector="financial")
    sa = body["sa_cva"]
    assert sa["interest_rate_tenors"] == [1, 2, 5, 10, 30]
    assert sa["interest_rate_risk_weights"] == [0.0111, 0.0093, 0.0074, 0.0074, 0.0074]
    assert sa["credit_spread_tenors"] == [0.5, 1, 3, 5, 10]
    # BBB, a financial: investment grade, bucket 2 of MAR50.65.
    assert (sa["sector"], sa["investment_grade"]) == ("financial", True)
    assert sa["credit_spread_risk_weight"] == 0.05
    # The swap-rate sensitivities of the unilateral CVA, spread over the five
    # tenors, add up to their sum; the vega is every vol moved by the same share.
    unilateral = [q["cva_unilateral"]["value"] for q in body["swap_rates"]]
    assert sum(sa["interest_rate_delta"]) == pytest.approx(sum(unilateral), rel=1e-9)
    assert sa["interest_rate_vega"] == pytest.approx(
        sum(q["level"] * q["cva_unilateral"]["value"] for q in body["swaption_vols"]),
        rel=1e-9,
    )
    assert sa["capital_interest_rate_vega"] == pytest.approx(
        abs(sa["interest_rate_vega"])
    )
    # The classes add up, and the counterparty's spread dominates.
    parts = (
        sa["capital_interest_rate_delta"]
        + sa["capital_interest_rate_vega"]
        + sa["capital_credit_spread_delta"]
    )
    assert sa["capital"] == pytest.approx(parts) and sa["capital"] > 0
    assert sa["capital_credit_spread_delta"] > sa["capital_interest_rate_delta"]
    # A high-yield counterparty: 12 % instead of 5 %.
    risky = sensitivities(
        portfolio="directional", sector="financial", counterparty_rating="B"
    )["sa_cva"]
    assert not risky["investment_grade"] and risky["credit_spread_risk_weight"] == 0.12


def test_sensitivities_under_a_csa_and_what_is_not_differentiated():
    open_set = sensitivities(portfolio="balanced")
    margined = sensitivities(portfolio="balanced", csa={})
    # Variation margin leaves a fraction of the CVA and of its sensitivities.
    assert abs(margined["adjustments"]["cva"]["value"]) < 0.5 * abs(
        open_set["adjustments"]["cva"]["value"]
    )
    spread = lambda b: sum(q["cva"]["value"] for q in b["counterparty_spreads"])
    assert abs(spread(margined)) < 0.5 * abs(spread(open_set))
    assert not any("minimum transfer" in w for w in margined["warnings"])
    with_mta = sensitivities(portfolio="balanced", csa={"minimum_transfer_amount": 5e4})
    assert any("minimum transfer" in w for w in with_mta["warnings"])

    def refused(**body):
        r = client.post("/api/xva/sensitivities", json={"paths": PATHS, **body})
        assert r.status_code == 422, r.text
        return r.text

    assert "not differentiated" in refused(portfolio="scripted_swap")
    assert "scripts" in refused(portfolio="custom")
    assert "initial margin" in refused(csa={"initial_margin": True})
    assert refused(paths=50_000)


def test_the_page_differentiates_a_bermudan_and_says_how():
    """X8-A1 of WP 23 §20: before, a refusal. Its figures are checked in
    test_portfolio_xva.py, where its strike is a contract's."""
    body = sensitivities(portfolio="bermudan")
    said = " ".join(body["warnings"])
    assert "exact lattice" in said and "exercise dates" in said
    assert "American" not in said
    assert any("early exercise" in s["title"] for s in body["methodology"])
    assert body["cost_ratio"] > 1.0
    # The bank bought it: more volatility, more exposure, more CVA.
    assert sum(v["cva"]["value"] for v in body["swaption_vols"]) < 0
    assert body["sa_cva"]["capital_interest_rate_vega"] > 0


# ── Lot X10: two currencies ──────────────────────────────────────────────────


def _peak_time(exposure: dict) -> float:
    ee = exposure["ee"]
    return exposure["times"][max(range(len(ee)), key=ee.__getitem__)]


def test_an_fx_forward_is_struck_at_parity_and_its_exposure_rises_to_delivery():
    body = run(portfolio="fx_forward")
    (trade,) = body["trades"]
    assert (trade["kind"], trade["currency"]) == ("fx_forward", "EUR")
    # Covered interest parity: the euro yields less, so it is dearer forward.
    foreign = body["market"]["foreign"]
    assert trade["fixed_rate"] > foreign["spot"]
    assert abs(trade["value_today"]) < 1e-6 * trade["notional"]
    # Nothing amortises: the exposure peaks at the end, not in the first half.
    assert _peak_time(body["exposure"]) > 0.9 * trade["maturity"]
    assert body["adjustments"]["cva"]["value"] < 0 < body["adjustments"]["dva"]["value"]
    # Everything in dollars, on the CPU, and it says so.
    assert body["market"]["currency"] == "USD" and body["device"] == "cpu"
    assert "two-currency" in body["device_reason"]


def test_a_cross_currency_swap_has_several_times_the_exposure_of_a_rate_swap():
    swap = run(portfolio="single_swap")
    ccs = run(portfolio="cross_currency")
    (trade,) = ccs["trades"]
    assert trade["kind"] == "cross_currency_swap"
    # Both legs at par, notionals at the spot: worth nothing today.
    assert abs(trade["value_today"]) < 1e-6 * trade["notional"]
    assert trade["foreign_rate"] < trade["fixed_rate"]  # euro coupon, dollar coupon
    # A swap's exposure is a hump; this one keeps rising to the final exchange.
    assert _peak_time(swap["exposure"]) < 5.0
    assert _peak_time(ccs["exposure"]) > 9.0
    assert ccs["exposure"]["epe"] > 2.0 * swap["exposure"]["epe"]
    assert (
        ccs["adjustments"]["cva"]["value"] < 2.0 * swap["adjustments"]["cva"]["value"]
    )


def test_two_currencies_say_what_they_rest_on_and_what_they_cannot_do():
    body = run(portfolio="two_currencies")
    assert [(t["kind"], t["currency"]) for t in body["trades"]] == [
        ("swap", "USD"),
        ("swap", "USD"),
        ("swap", "EUR"),
        ("cross_currency_swap", "EUR"),
        ("fx_forward", "EUR"),
    ]
    # The euro swap is at the par rate of the euro curve, not the dollar one.
    assert body["trades"][2]["fixed_rate"] == pytest.approx(0.0356, abs=5e-4)
    assert all(abs(t["value_today"]) < 1e-6 * xva.NOTIONAL for t in body["trades"])
    # Netted together: the set costs less than its trades one by one.
    assert body["adjustments"]["cva"]["value"] > sum(
        t["standalone_cva"] for t in body["trades"]
    )
    foreign = body["market"]["foreign"]
    assert foreign["currency"] == "EUR"
    # Fitted to the euro vols, which sit between 84 and 106 bp.
    assert 0.0084 < foreign["hull_white"]["sigma"] < 0.0130
    assert foreign["calibration_expiry"] == 1.0
    assert foreign["correlation_rates"]["low"] < foreign["correlation_rates"]["value"]
    assert any("historical estimates" in w for w in body["warnings"])
    assert any("extrapolation" in w for w in body["warnings"])
    assert [s["title"] for s in body["methodology"]][-4:] == [
        "Two currencies",
        "The volatility of the exchange rate",
        "The correlations",
        "The real-world measure in two currencies",
    ]
    assert body["risk"] is not None and body["risk_unavailable"] is None
    # The dynamics of one rate are those of a netting set in dollars.
    assert body["market"]["historical"] is None
    # The standardised approach describes every trade.
    assert body["capital"]["method"] == "sa_ccr"
    assert "foreign-exchange trades" in body["capital"]["method_reason"]
    # One currency: nothing of this, and the measure is there.
    usd = run(portfolio="single_swap")
    assert usd["market"]["foreign"] is None and usd["risk"] is not None
    assert usd["risk_unavailable"] is None


def test_the_risk_measures_of_two_currencies_follow_the_joint_history():
    """#154 M2: before, the pricing measure alone."""
    body = run(portfolio="two_currencies")
    h = body["market"]["historical_currencies"]
    domestic, foreign = h["domestic"], h["foreign"]
    assert (domestic["currency"], foreign["currency"]) == ("USD", "EUR")
    # The histories: 2.5 % and 0.6 times that, moving together.
    assert domestic["long_run_rate"] == pytest.approx(0.025, abs=0.01)
    assert foreign["long_run_rate"] == pytest.approx(0.015, abs=0.01)
    assert h["correlation_rates"] > 0.4
    assert abs(h["correlation_domestic_fx"]) < 0.2
    assert h["overridden"] == [] and h["observations"] >= 260
    # Whole weeks only: the series ends on a Tuesday.
    assert date.fromisoformat(h["until"]).weekday() == 4
    # The drift is reported, and not used.
    assert h["fx_drift"] == 0.0 and h["estimated_fx_drift"] != 0.0
    said = " ".join(body["warnings"])
    assert "expected to stay where it is" in said and "is not used" in said
    assert any(
        i[0].startswith("rate_history:DGS3MO:EUR.AAA_SPOT_3M")
        for i in xva.market_inputs(XvaResponse.model_validate(body))
    )

    # What the request sets replaces the estimate, and moves the risk measures.
    wild = run(portfolio="cross_currency", historical={"fx_volatility": 0.20})
    calm = run(portfolio="cross_currency", historical={"fx_volatility": 0.05})
    assert max(wild["risk"]["pfe"]) > 2 * max(calm["risk"]["pfe"])
    # Prices do not depend on the historical measure.
    assert wild["adjustments"] == calm["adjustments"]
    assert wild["exposure"] == calm["exposure"]
    # The bank receives the euro leg or pays it: a drift moves one tail up.
    up = run(portfolio="fx_forward", historical={"fx_drift": 0.05})
    down = run(portfolio="fx_forward", historical={"fx_drift": -0.05})
    assert up["market"]["historical_currencies"]["overridden"] == ["fx_drift"]
    assert "is not used" not in " ".join(up["warnings"])
    assert up["risk"]["epe"] != pytest.approx(down["risk"]["epe"], rel=0.5)


def test_two_currencies_without_a_usable_history_keep_their_prices(monkeypatch):
    full = run(portfolio="two_currencies")
    monkeypatch.setattr(
        db,
        "rates_history",
        lambda *a: [(date(2022, 1, 3) + timedelta(days=k), 1.0 + k) for k in range(90)],
    )
    body = run(portfolio="two_currencies")
    assert body["risk"] is None
    assert "weeks" in body["risk_unavailable"] and "260" in body["risk_unavailable"]
    assert body["market"]["historical_currencies"] is None
    assert body["adjustments"] == full["adjustments"]
    assert body["exposure"] == full["exposure"]
    assert not any("real-world" in s["title"] for s in body["methodology"])


def _weekdays(first: date, days: int) -> list:
    found = [first + timedelta(days=k) for k in range(days)]
    return [d for d in found if d.weekday() < 5]


def test_the_weekly_levels_are_whole_weeks_in_a_row_up_to_the_date(monkeypatch):
    days = _weekdays(date(2024, 1, 1), 400)
    monkeypatch.setattr(
        db,
        "fred_series",
        lambda s, since=None: pd.Series(
            [100.0 * k for k in range(len(days))], index=pd.to_datetime(days)
        ),
    )
    missing = (date(2024, 6, 3), date(2024, 6, 14))  # two weeks without a euro rate
    monkeypatch.setattr(
        db,
        "rates_history",
        lambda *a: [
            (d, 200.0 + k)
            for k, d in enumerate(days)
            if not missing[0] <= d <= missing[1]
        ],
    )
    monkeypatch.setattr(
        xva_fx.fx,
        "pair_history",
        lambda base, quote, since: pd.Series(
            {d: 1.0 + k / 1000 for k, d in enumerate(days)}
        ),
    )
    as_of = date(2024, 12, 18)  # a Wednesday
    levels = xva_fx.weekly_levels("USD3M", "EUR3M", date(1990, 1, 1), as_of)
    # From the week after the gap to the last whole week before the date.
    assert levels.index[0].date() == date(2024, 6, 21)
    assert levels.index[-1].date() == date(2024, 12, 13)
    assert set(levels.index.to_series().diff().dropna().dt.days) == {7}
    # Friday's own values: rates as decimals, dollars per euro.
    k = days.index(date(2024, 12, 13))
    assert levels.iloc[-1].to_list() == pytest.approx(
        [float(k), (200.0 + k) / 100.0, 1.0 + k / 1000]
    )


def test_each_estimate_goes_to_its_own_factor():
    from api.app.xva import market
    from api.app.xva_schemas import XvaRequest

    req = XvaRequest(
        portfolio="two_currencies",
        historical={"sigma": 0.011, "foreign_sigma": 0.022, "fx_drift": 0.01},
    )
    h = market._historical_currencies(req, date(2024, 1, 1))
    given = market._currencies_argument(h)
    assert given["domestic"] == (
        h.domestic.estimated_mean_reversion,
        h.domestic.estimated_long_run_rate,
        0.011,
    )
    assert given["foreign"] == (
        h.foreign.estimated_mean_reversion,
        h.foreign.estimated_long_run_rate,
        0.022,
    )
    assert (given["spot_drift"], given["spot_volatility"]) == (0.01, h.fx_volatility)
    # Nothing after the date asked for, which falls inside the history here.
    early = market._historical_currencies(req, date(2022, 6, 1))
    assert early.until == date(2022, 5, 27)
    # A history that stops long before the curves is said to.
    stale = calculation._real_world_warning
    assert "36 days before" in stale(h, h.until + timedelta(days=36))
    assert "days before" not in stale(h, h.until + timedelta(days=35))
    # What the library estimates, in its order.
    levels = xva_fx.weekly_levels(
        "DGS3MO", "EUR.AAA_SPOT_3M", date(1990, 1, 1), date(2024, 1, 1)
    )
    e = qm.estimate_historical_currency_dynamics(
        *(levels[c].to_list() for c in ("domestic", "foreign", "spot")), 7 / 365.25
    )
    assert given["correlations"] == e["correlations"]
    assert h.domestic.estimated_sigma == e["domestic"]["sigma"]
    assert h.foreign.estimated_sigma == e["foreign"]["sigma"]


def test_the_risk_measures_never_take_the_prices_away(monkeypatch):
    full = run(portfolio="two_currencies")
    given = calculation._currencies_argument

    def broken(h):
        return {**given(h), "correlations": (0.9, 0.9, -0.9)}

    monkeypatch.setattr(calculation, "_currencies_argument", broken)
    failing = client.post(
        "/api/xva/netting-set", json={"paths": PATHS, "portfolio": "two_currencies"}
    )
    assert failing.status_code == 200
    assert failing.json()["adjustments"] == full["adjustments"]
    assert failing.json()["risk"] is None
    assert "positive definite" in failing.json()["risk_unavailable"]
    assert any("real-world measure" in w for w in full["warnings"])
    assert not any("real-world measure" in w for w in failing.json()["warnings"])
    # What a netting set in dollars does not read, it says.
    body = run(portfolio="single_swap", historical={"foreign_sigma": 0.01})
    assert any(w.startswith("foreign_sigma: read") for w in body["warnings"])


def test_a_euro_rate_without_mean_reversion_moves_around_todays(monkeypatch):
    history = [
        (d.date(), 0.5 + 0.001 * k + 0.03 * _noise(k, 1.7))
        for k, d in enumerate(_history().index)
    ]
    monkeypatch.setattr(db, "rates_history", lambda *a: history)
    body = run(portfolio="two_currencies")
    foreign = body["market"]["historical_currencies"]["foreign"]
    assert foreign["mean_reversion"] == 0.0 and foreign["long_run_rate"] is None
    assert foreign["estimated_mean_reversion"] is None
    assert body["risk"] is not None
    assert "EUR rate shows no mean reversion" in " ".join(body["warnings"])
    # Its level and its speed go together.
    asked = {"foreign_mean_reversion": 0.2, "foreign_long_run_rate": 0.03}
    both = run(portfolio="two_currencies", historical=asked)
    foreign = both["market"]["historical_currencies"]["foreign"]
    assert (foreign["mean_reversion"], foreign["long_run_rate"]) == (0.2, 0.03)
    half = run(portfolio="two_currencies", historical={"foreign_long_run_rate": 0.03})
    assert half["risk"] is None and "foreign_mean_reversion" in half["risk_unavailable"]
    assert half["adjustments"] == body["adjustments"]


@pytest.mark.parametrize("portfolio", ["single_swap", "two_currencies"])
def test_the_real_world_measure_has_its_fan(portfolio):
    """#154 P2: the quantiles of the value, under both measures."""
    body = run(portfolio=portfolio, csa={"initial_margin": True})
    risk, levels = body["risk"], body["exposure"]["quantile_levels"]
    assert risk["quantile_levels"] == levels and len(levels) == 15
    fan = risk["value_quantiles"]
    assert len(fan) == 15 and all(len(q) == len(risk["times"]) for q in fan)
    for low, high in zip(fan, fan[1:], strict=False):
        assert all(a <= b for a, b in zip(low, high, strict=True))
    # The PFE is one of its lines.
    assert [max(v, 0.0) for v in fan[levels.index(0.95)]] == risk["pfe"]
    assert fan != body["exposure"]["value_quantiles"]


def test_two_currencies_under_a_csa_take_the_regression_margin():
    body = run(
        portfolio="two_currencies", csa={"initial_margin": True}, borrowing_spread=0.005
    )
    margin = body["initial_margin"]
    assert margin["model"] == "regression" and "two currencies" in margin["reason"]
    assert margin["today"] > 0 and body["adjustments"]["mva"] < 0
    open_cva = body["adjustments_uncollateralised"]["cva"]["value"]
    assert open_cva < body["adjustments"]["cva"]["value"] < 0


def test_two_currencies_refuse_what_the_lot_does_not_cover(store):
    def refused(**body) -> str:
        r = client.post("/api/xva/netting-set", json={"paths": PATHS, **body})
        assert r.status_code == 422, r.text
        return r.json()["message"]

    assert "runs on the CPU" in refused(portfolio="cross_currency", device="gpu")
    assert "one currency" in refused(
        portfolio="fx_forward",
        csa={"initial_margin": True, "initial_margin_model": "simm"},
    )
    script = {"label": "A script", "script": "pay 1 on 2027-09-30", "quantity": 1.0}
    assert "valued by regression" in refused(portfolio="fx_forward", scripts=[script])
    # A euro market that is not in the store is a 503, not a fallback.
    store["euro"] = False
    r = client.post("/api/xva/netting-set", json={"portfolio": "fx_forward"})
    assert r.status_code == 503 and "Euribor" in r.json()["message"]


def test_a_jump_at_default_moves_the_cva_and_leaves_the_rest_alone(store):
    plain = run(portfolio="fx_forward", csa={})
    body = run(portfolio="fx_forward", csa={}, jump_at_default={"EUR": 0.2})
    a, before = body["adjustments"], plain["adjustments"]
    # Who buys euros forward gains when the euro jumps: the collateral called
    # before the jump covers none of it.
    assert a["cva"]["value"] < 10.0 * before["cva"]["value"] < 0
    assert a["cva_independent"] == before["cva"] == before["cva_independent"]
    for name in ("cva_unilateral", "fca", "fba", "colva", "mva", "kva"):
        assert a[name] == before[name]
    assert body["exposure"] == plain["exposure"]
    # Where the counterparty is alive the euro only drifts.
    assert a["dva"]["value"] == pytest.approx(before["dva"]["value"], rel=0.1)
    jump = body["jump_at_default"]
    assert jump["jumps"] == {"EUR": 0.2} and "EUR gains 20 %" in jump["explanation"]
    # From the first day; at delivery both exposures are the collateral to return.
    assert jump["exposure"]["ee"][0] > 20 * body["exposure"]["ee"][0]
    # Without the agreement the jump costs what it adds to the value.
    open_set = body["adjustments_uncollateralised"]
    assert open_set["cva"]["value"] < open_set["cva_independent"]["value"] < 0
    assert max(jump["exposure_uncollateralised"]["ee"]) > max(
        body["exposure_uncollateralised"]["ee"]
    )
    assert any("jump at the counterparty" in s["title"] for s in body["methodology"])
    # A devaluation is right-way for the same trade.
    down = run(portfolio="fx_forward", csa={}, jump_at_default={"EUR": -0.2})
    assert 0 >= down["adjustments"]["cva"]["value"] > 0.1 * before["cva"]["value"]
    # Not asked for: nothing about it, and the figures of a jump of zero.
    assert plain["jump_at_default"] is None
    assert not any("jump at the" in s["title"] for s in plain["methodology"])
    zero = run(portfolio="fx_forward", csa={}, jump_at_default={"EUR": 0.0})
    assert zero["adjustments"] == before and zero["trades"] == plain["trades"]


def test_a_jump_at_default_is_refused_where_nothing_can_jump(store):
    def refused(**body) -> str:
        r = client.post("/api/xva/netting-set", json={"paths": PATHS, **body})
        assert r.status_code == 422, r.text
        return r.json()["message"]

    jump = {"jump_at_default": {"EUR": -0.2}}
    assert "in dollars alone" in refused(portfolio="single_swap", **jump)
    assert "one at a time" in refused(
        portfolio="fx_forward", wrong_way_risk=10.0, **jump
    )
    assert "names GBP" in refused(portfolio="fx_forward", jump_at_default={"GBP": -0.2})
    r = client.post(
        "/api/xva/netting-set",
        json={"portfolio": "fx_forward", "jump_at_default": {"EUR": -1.0}},
    )
    assert r.status_code == 422


def test_a_jump_at_default_is_replayed(store):
    event = _recorded(store, portfolio="fx_forward", jump_at_default={"EUR": 0.2})
    assert event["payload"]["request"]["jump_at_default"] == {"EUR": 0.2}
    assert xva_record.replay(event).differences == []


def test_wrong_way_risk_in_every_adjustment_is_given_beside_the_others(store):
    asked = {
        "portfolio": "single_swap",
        "csa": {"initial_margin": True, "collateral_rate_spread": 0.002},
        "borrowing_spread": 0.005,
        "lending_spread": 0.005,
        "wrong_way_risk": 10.0,
    }
    plain = run(**asked)
    body = run(**asked, wrong_way_everywhere=True)
    assert plain["adjustments"]["wrong_way"] is None
    for name in ("adjustments", "adjustments_uncollateralised"):
        a, w = body[name], body[name]["wrong_way"]
        # Nothing that was there moves.
        _expect_unmoved({**a, "wrong_way": None}, plain[name], body, plain)
        assert w["cva"] == a["cva"] and w["dva"] == a["dva"]
        assert w["fva"]["value"] == pytest.approx(
            w["fca"]["value"] + w["fba"]["value"], rel=1e-12
        )
        for cost in ("cva_unilateral", "fca", "fba", "kva"):
            assert w[cost]["value"] != a[cost] and w[cost]["error"] > 0
    a = body["adjustments"]
    assert a["wrong_way"]["mva"]["value"] == pytest.approx(a["mva"], rel=0.05)
    assert a["wrong_way"]["colva"]["value"] != a["colva"]
    # Without collateral: more CVA, less funding of what is owed, less capital.
    a = body["adjustments_uncollateralised"]
    w = a["wrong_way"]
    assert w["cva_unilateral"]["value"] < 1.5 * a["cva_unilateral"] < 0
    assert a["fca"] < w["fca"]["value"] < 0
    assert a["kva"] < w["kva"]["value"] < 0
    # The bank's own hazard raises the DVA, there alone.
    own = run(**asked, wrong_way_everywhere=True, own_wrong_way_risk=10.0)
    a = own["adjustments_uncollateralised"]
    assert a["dva"] == body["adjustments_uncollateralised"]["dva"]
    assert a["wrong_way"]["dva"]["value"] > 1.2 * a["dva"]["value"] > 0
    # No scenario: the figures of the report.
    none = run(portfolio="single_swap", wrong_way_everywhere=True)["adjustments"]
    assert none["wrong_way"]["kva"] == {
        "value": none["kva"],
        "error": none["kva_error"],
    }


def test_a_jump_in_every_adjustment(store):
    body = run(
        portfolio="fx_forward",
        borrowing_spread=0.005,
        jump_at_default={"EUR": 0.2},
        wrong_way_everywhere=True,
    )
    a = body["adjustments"]
    w = a["wrong_way"]
    assert w["cva"] == a["cva"] and w["dva"] == a["dva"]
    assert w["cva_unilateral"]["value"] < 1.5 * a["cva_unilateral"] < 0
    # Until the default the euro drifts down: who buys it forward funds less.
    assert a["fca"] < w["fca"]["value"] < 0
    assert w["kva"]["value"] != a["kva"]


def test_wrong_way_risk_everywhere_says_what_it_cannot_do(store):
    def refused(**body) -> str:
        r = client.post("/api/xva/netting-set", json={"paths": PATHS, **body})
        assert r.status_code == 422, r.text
        return r.json()["message"]

    own = {"own_wrong_way_risk": 5.0}
    assert "ask for wrong_way_everywhere" in refused(portfolio="single_swap", **own)
    everywhere = {"wrong_way_everywhere": True}
    assert "one at a time" in refused(
        portfolio="fx_forward", jump_at_default={"EUR": 0.1}, **own, **everywhere
    )
    stressed = {"method": "internal_model", "stressed": {}}
    assert "stressed calibration" in refused(
        portfolio="single_swap", capital=stressed, wrong_way_risk=10.0, **everywhere
    )


def test_wrong_way_risk_everywhere_is_replayed(store):
    event = _recorded(
        store, portfolio="single_swap", wrong_way_risk=10.0, wrong_way_everywhere=True
    )
    assert event["payload"]["request"]["wrong_way_everywhere"] is True
    assert xva_record.replay(event).differences == []


def test_the_funding_of_the_collateral_of_the_day(store):
    asked = {
        "portfolio": "single_swap",
        "csa": {"threshold_counterparty": 1e5, "threshold_bank": 1e5},
        "borrowing_spread": 0.01,
        "lending_spread": 0.002,
    }
    plain, body = run(**asked), run(**asked, funding_detail=True)
    for name in ("adjustments", "adjustments_uncollateralised"):
        assert plain[name]["funding"] is None
        _expect_unmoved({**body[name], "funding": None}, plain[name], body, plain)
    a = body["adjustments_uncollateralised"]
    f = a["funding"]
    # Without collateral there is no lag to leave out.
    assert f["fca"] == {"value": a["fca"], "error": a["fca_error"]}
    # A cost that is funded in turn is a smaller value to fund.
    assert f["fva_recursive"]["value"] == pytest.approx(f["fva"]["value"], rel=0.1)
    assert f["fva_recursive"]["value"] > f["fva"]["value"]
    # The agreement leaves no more than the threshold to fund.
    f = body["adjustments"]["funding"]
    assert a["fca"] < f["fca"]["value"] < 0 < f["fba"]["value"] < a["fba"]
    assert f["fca"]["value"] != body["adjustments"]["fca"]


def test_the_leverage_ratio_moves_no_other_figure():
    asked = {
        "portfolio": "single_swap",
        "csa": {"threshold_counterparty": 1e5, "threshold_bank": 1e5},
    }
    plain = run(**asked)
    body = run(**asked, capital={"leverage_ratio": 0.03})
    _expect_unmoved(body["adjustments"], plain["adjustments"], body, plain)
    for name, adjustments in (
        ("capital", "adjustments"),
        ("capital_uncollateralised", "adjustments_uncollateralised"),
    ):
        k = body[name]
        leverage = k["leverage"]
        assert plain[name]["leverage"] is None
        _expect_unmoved({**k, "leverage": None}, plain[name], body, plain)
        # LEV20.7: 3 % of the exposure, in Tier 1.
        assert leverage["tier1_today"] == pytest.approx(
            0.03 * leverage["exposure_today"]
        )
        assert leverage["risk_based_tier1_today"] == pytest.approx(
            0.75 * (k["default_capital_today"] + k["cva_capital_today"])
        )
        assert leverage["risk_based_cost"]["value"] == pytest.approx(
            0.75 * body[adjustments]["kva"]
        )
        assert leverage["cost"]["value"] < 0 < leverage["exposure_today"]
        assert len(leverage["times"]) == len(leverage["expected_exposure"])
        assert min(leverage["expected_exposure"]) >= 0
    # Twice the minimum, twice the cost.
    doubled = run(**asked, capital={"leverage_ratio": 0.06})["capital"]["leverage"]
    assert doubled["cost"]["value"] == pytest.approx(
        2 * body["capital"]["leverage"]["cost"]["value"]
    )


def test_the_leverage_ratio_is_refused_where_it_cannot_be_computed():
    for capital, paths, reason in (
        ({"leverage_ratio": 0.03, "method": "internal_model"}, PATHS, "SA-CCR"),
        ({"leverage_ratio": 0.03}, 50_000, "leverage_ratio"),
    ):
        r = client.post(
            "/api/xva/netting-set",
            json={"portfolio": "single_swap", "paths": paths, "capital": capital},
        )
        assert r.status_code == 422, r.text
        assert reason in r.text


def test_the_capital_of_the_hedged_cva():
    asked = {"portfolio": "two_currencies"}
    plain = sensitivities(**asked)["sa_cva"]
    assert plain["hedged"] is None
    unhedged = sensitivities(**asked, cva_hedges={})["sa_cva"]
    hedged = unhedged.pop("hedged")
    del plain["hedged"]
    assert unhedged == plain
    # No hedge: the same capital, and nothing for the trading book.
    assert hedged["market_risk_if_ineligible"] == 0.0
    classes = [k for k in hedged if k.startswith("capital")]
    assert len(classes) == 8
    for name in classes:
        assert hedged[name] == pytest.approx(plain[name])
    rates = sensitivities(**asked, cva_hedges={"interest_rate_delta": 1.0})["sa_cva"]
    hedged = rates["hedged"]
    # What is left of a perfect hedge is the disallowance of MAR50.53: 1 % of
    # the sum of the squares, tenor by tenor, in each currency.
    euro = plain["currencies"][0]
    weights = plain["interest_rate_risk_weights"]
    left = sum(
        0.01 * (w * s) ** 2
        for side in (plain["interest_rate_delta"], euro["interest_rate_delta"])
        for w, s in zip(weights, side, strict=True)
    )
    assert hedged["capital_interest_rate_delta"] == pytest.approx(math.sqrt(left))
    # Only the hedged class moves.
    for name in classes:
        if name not in ("capital", "capital_interest_rate_delta"):
            assert hedged[name] == pytest.approx(plain[name])
    assert hedged["market_risk_if_ineligible"] > 0
    # Protection on the counterparty is eligible under both approaches.
    credit = sensitivities(**asked, cva_hedges={"credit_spread": 1.0})["sa_cva"]
    assert credit["hedged"]["market_risk_if_ineligible"] == 0.0
    assert (
        credit["hedged"]["capital_credit_spread_delta"]
        < plain["capital_credit_spread_delta"]
    )


def test_the_leverage_ratio_has_no_sensitivities():
    r = client.post(
        "/api/xva/sensitivities",
        json={"paths": PATHS, "capital": {"leverage_ratio": 0.03}},
    )
    assert r.status_code == 422
    assert "leverage_ratio" in r.text


def test_a_hedge_that_does_not_exist_is_refused():
    r = client.post(
        "/api/xva/sensitivities",
        json={"paths": PATHS, "cva_hedges": {"credit_spred": 1.0}},
    )
    assert r.status_code == 422
    assert "credit_spred" in r.text


def test_two_currencies_have_their_sensitivities_too():
    body = sensitivities(portfolio="two_currencies", borrowing_spread=0.004)
    adj = body["adjustments"]
    assert adj["cva"]["value"] < 0 < adj["dva"]["value"]
    # The same netting set as the valuation endpoint, to the credit curve.
    valued = run(portfolio="two_currencies")["adjustments"]["cva"]["value"]
    assert adj["cva"]["value"] == pytest.approx(valued, rel=0.03)
    # The dollar side, to its quotes, as with one currency.
    assert [q["tenor"] for q in body["swap_rates"]] == [float(t) for t in PAR]
    assert len(body["swaption_vols"]) == len(VOLS)
    assert [q["trades"] for q in body["swaption_vols"]] == [
        10 + k for k in range(len(VOLS))
    ]
    # The euro side, to its own quotes, each volatility with its trades.
    assert [q["tenor"] for q in body["foreign_swap_rates"]] == [
        float(t) for t in EUR_PAR
    ]
    assert body["foreign_swap_rates"][3]["label"] == "euro swap rate 10Y"
    assert [
        (q["expiry"], q["tenor"], q["level"], q["trades"])
        for q in body["foreign_swaption_vols"]
    ] == [(e, t, v, n) for (e, t), (v, n) in EUR_VOLS.items()]
    assert body["foreign_swaption_vols"][0]["label"] == "euro swaption vol 6M into 5Y"
    assert body["foreign_swap_rates"][0]["trades"] is None
    assert any(q["cva"]["value"] != 0.0 for q in body["foreign_swaption_vols"])
    # The second factor: the exchange rate, its market volatility and the three
    # correlations. The euro zero rates and rate model gave way to the quotes.
    assert [q["label"] for q in body["second_factor"]] == [
        "EUR/USD spot",
        "market volatility of EUR/USD",
        "correlation of dollar and euro rates",
        "correlation of the dollar rate and EUR/USD",
        "correlation of the euro rate and EUR/USD",
    ]
    by_label = {q["label"]: q for q in body["second_factor"]}
    assert by_label["market volatility of EUR/USD"]["level"] == 0.068
    spot = by_label["EUR/USD spot"]["cva"]
    assert spot["value"] != 0.0 and 0 < spot["error"] < abs(spot["value"])
    # SA-CVA counts the euro: a bucket of rates and one of the FX class.
    sa = body["sa_cva"]
    (euro,) = sa["currencies"]
    level = by_label["EUR/USD spot"]["level"]
    assert euro["currency"] == "EUR" and sa["equities"] == []
    assert euro["fx_delta"] == pytest.approx(
        level * by_label["EUR/USD spot"]["cva_unilateral"]["value"], rel=1e-9
    )
    assert euro["fx_vega"] == pytest.approx(
        0.068 * by_label["market volatility of EUR/USD"]["cva_unilateral"]["value"],
        rel=1e-9,
    )
    assert sum(euro["interest_rate_delta"]) == pytest.approx(
        sum(q["cva_unilateral"]["value"] for q in body["foreign_swap_rates"]), rel=1e-9
    )
    assert sa["capital_fx_delta"] == pytest.approx(0.11 * abs(euro["fx_delta"]))
    assert sa["capital_fx_vega"] == pytest.approx(abs(euro["fx_vega"]))
    assert sa["capital"] == pytest.approx(
        sum(v for k, v in sa.items() if k.startswith("capital_"))
    )
    assert any("SA-CVA has no risk factor" in w for w in body["warnings"])
    assert not any("dividend yield" in w for w in body["warnings"])
    titles = [s["title"] for s in body["methodology"]]
    assert "With a second currency or a share" in titles
    assert "SA-CVA with a second currency or a share" in titles
    one = sensitivities(portfolio="single_swap")
    assert one["sa_cva"]["currencies"] == [] == one["second_factor"]
    assert one["sa_cva"]["capital_fx_delta"] == 0
    assert one["foreign_swap_rates"] == [] and one["foreign_swaption_vols"] == []


@pytest.mark.parametrize("at_bound", [False, True])
def test_a_mean_reversion_at_its_bound_is_said_beside_the_sensitivities(
    monkeypatch, at_bound
):
    if at_bound:  # vols that rise with the tenor ask for no mean reversion
        rising = {
            (0.5, 5): (0.0080, 14),
            (1, 2): (0.0075, 7),
            (1, 5): (0.0080, 31),
            (2, 5): (0.0082, 9),
            (2, 10): (0.0088, 5),
            (5, 5): (0.0085, 3),
        }
        monkeypatch.setitem(globals(), "EUR_VOLS", rising)
    body = sensitivities(portfolio="two_currencies")
    said = [w for w in body["warnings"] if "limit of the range" in w]
    # The dollar fit is inside its bounds: never named.
    assert len(said) == at_bound and all("EUR mean reversion" in w for w in said)
    rows = [q["cva"]["value"] for q in body["foreign_swaption_vols"]]
    spread = (max(rows) - min(rows)) / abs(sum(rows) / len(rows))
    assert (spread < 0.2) == at_bound


def test_a_dollar_mean_reversion_at_its_bound_is_said_too(monkeypatch):
    rising = [(1, 2, 0.0095), (1, 10, 0.0110), (5, 5, 0.0105), (5, 10, 0.0112)]
    monkeypatch.setitem(globals(), "VOLS", rising)
    body = sensitivities(portfolio="single_swap")
    assert body["hull_white"]["mean_reversion"] == pytest.approx(1e-4)
    said = [w for w in body["warnings"] if "limit of the range" in w]
    assert len(said) == 1 and "The USD mean reversion (0.01%)" in said[0]


def test_euro_quotes_that_are_not_those_of_the_model_are_refused(monkeypatch):
    market = xva_fx.market

    def other_quotes(*args, **kwargs):
        m = market(*args)
        moved = [(t, r + 1e-3) for t, r in m.rates.quotes]
        return replace(m, rates=replace(m.rates, quotes=moved))

    monkeypatch.setattr(xva_fx, "market", other_quotes)
    r = client.post(
        "/api/xva/sensitivities", json={"portfolio": "two_currencies", "paths": PATHS}
    )
    assert r.status_code == 422 and "not the bootstrap" in r.json()["message"]


def test_the_audit_record_names_the_inputs_of_both_currencies(store):
    run(portfolio="cross_currency")
    _, payload = store["events"][-1]
    names = [m.name for m in payload.market_inputs]
    assert {"sofr_swap_curve", "euribor_swap_curve", "fx_spot:EURUSD"} <= set(names)
    assert "fx_volatility:EURUSD" in names and "correlations:USD_EUR_EURUSD" in names
    # The joint history of the three factors, not that of the dollar rate alone.
    assert [n for n in names if n.startswith("rate_history")] == [
        "rate_history:DGS3MO:EUR.AAA_SPOT_3M:EURUSD"
    ]
