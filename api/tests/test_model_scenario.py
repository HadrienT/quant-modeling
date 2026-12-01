"""Model scenarios (issue #402): calibrated parameters edited by hand.

The store is a fake holding a synthetic computed chain with a skew (so
Heston has something to fit); the calibrations and the pricing are the real
native ones. The properties: no override is today's price to the bit; an
override at its calibrated value gives the same price; Heston's vanilla is
monotone in v0 and theta; the repricing error of the quotes is the
calibration's under the calibrated parameters and grows away from them; a
correlation that is not positive semi-definite is refused; a scenario is
recorded and replayed."""

import math
from datetime import date, timedelta

import pytest
import quantmodeling as qm

from app import (
    db,
    market_snapshot as ms,
    model_scenario,
    pricing_service,
    replay,
    stochastic_vol,
    valuation,
)
from app.audit.envelope import Event
from app.schemas import ModelOverrides, ScriptRequest

SNAP = date(2026, 11, 26)
SPOT, RATE = 100.0, 0.04
TTMS = (0.1, 0.25, 0.5, 1.0, 1.5)


def smile(k, t):  # a put skew flattening with the maturity
    return 0.20 - 0.25 * k / math.sqrt(t / 0.25) + 0.3 * k * k


def forward(t):
    return SPOT * math.exp(RATE * t)


def discount(t):
    return math.exp(-RATE * t)


def black(f, k, t, vol, df, call=True):
    s = vol * math.sqrt(t)
    d1 = (math.log(f / k) + 0.5 * s * s) / s
    n = lambda x: 0.5 * math.erfc(-x / math.sqrt(2.0))  # noqa: E731
    c = df * (f * n(d1) - k * n(d1 - s))
    return c if call else c - df * (f - k)


def expiry_of(t):
    return SNAP + timedelta(days=round(t * 365))


def rows():
    out = []
    for t in TTMS:
        f, df = forward(t), discount(t)
        for i in range(-16, 17):
            k = 0.025 * i
            strike, vol = f * math.exp(k), smile(k, t)
            call = strike >= f
            price = black(f, strike, t, vol, df, call)
            out.append(
                db.ChainIvRow(
                    expiry=expiry_of(t),
                    root="AAA",
                    option_type="call" if call else "put",
                    strike=strike,
                    ttm=t,
                    bid=price * 0.995,
                    ask=price * 1.005,
                    mid=price,
                    exercise="european",
                    forward=f,
                    discount=df,
                    implied_vol=vol,
                    log_moneyness=k,
                    flags=0,
                )
            )
    return out


EXPIRIES = [
    db.ChainIvExpiry(expiry_of(t), "AAA", t, forward(t), discount(t), SPOT, "parity")
    for t in TTMS
]


@pytest.fixture
def store(monkeypatch):
    ms.clear_caches()
    monkeypatch.setenv(ms.OPTION_DATA_ENV, "chain_iv")
    chain = rows()
    monkeypatch.setattr(
        db,
        "options_chain_iv_load_on_or_before",
        lambda t, d: db.ChainIvLoad(SNAP, len(chain), "synthetic", 1, "parity"),
    )
    monkeypatch.setattr(db, "options_chain_iv", lambda t, d: chain)
    monkeypatch.setattr(db, "options_chain_iv_expiries", lambda t, d: EXPIRIES)
    monkeypatch.setattr(db, "price_on_or_before", lambda t, d: (SNAP, SPOT))
    yield
    ms.clear_caches()


CALL = f"{expiry_of(1.0).isoformat()}\n    pays max(spot() - 100, 0)\n"


def request(model, overrides=None, script=CALL, **kw):
    return ScriptRequest(
        script=script,
        ticker="AAA",
        model=model,
        valuation_date=SNAP,
        n_paths=20_000,
        seed=5,
        greeks_method="none",
        mlmc="off",
        model_overrides=overrides,
        **kw,
    )


def price(model, overrides=None, **kw):
    return pricing_service.price_script(request(model, overrides, **kw))


def heston(**given):
    return ModelOverrides(heston=given)


# ── No override, or an override at its calibrated value: the same price ─────


@pytest.mark.parametrize("model", ["heston", "black_scholes"])
def test_no_override_is_todays_price_to_the_bit(store, model):
    base = price(model)
    assert price(model, ModelOverrides()).npv == base.npv
    assert price(model, ModelOverrides(heston={})).model_choice.scenario is None
    assert base.model_choice.scenario is None


def test_each_heston_override_at_its_calibrated_value_gives_the_same_price(store):
    base = price("heston")
    fitted = base.model_choice.calibration.heston
    at_fit = {k: getattr(fitted, k) for k in ("v0", "kappa", "theta", "xi", "rho")}
    for name, value in at_fit.items():
        r = price("heston", heston(**{name: value}))
        assert r.npv == base.npv, name
        assert r.model_choice.scenario.parameters[0].calibrated == value
    r = price("heston", heston(**at_fit))
    assert r.npv == base.npv
    fit = r.model_choice.scenario.fit
    assert fit.scenario_rmse == pytest.approx(fit.calibrated_rmse, abs=1e-15)


def test_the_flat_vol_at_its_market_value_gives_the_same_price(store):
    base = price("black_scholes")
    vol = base.model_choice.calibration.flat_vol
    assert price("black_scholes", ModelOverrides(flat_vol=vol)).npv == base.npv


# ── Properties: monotone in v0 and theta, a cost against the market ──────────


@pytest.mark.parametrize("name", ["v0", "theta"])
def test_the_heston_vanilla_rises_with_the_variance(store, name):
    fitted = price("heston").model_choice.calibration.heston
    level = getattr(fitted, name)
    npvs = [
        price("heston", heston(**{name: level * m})).npv for m in (0.5, 1.0, 1.5, 2.0)
    ]
    assert npvs == sorted(npvs) and npvs[0] < npvs[-1]


def test_the_scenario_says_what_it_costs_against_the_quotes(store):
    base = price("heston")
    fitted = base.model_choice.calibration.heston
    r = price("heston", heston(v0=fitted.v0 * 2.0, xi=fitted.xi * 1.5))
    s = r.model_choice.scenario
    assert [(p.model, p.name) for p in s.parameters] == [
        ("heston", "v0"),
        ("heston", "xi"),
    ]
    assert s.parameters[0].calibrated == fitted.v0
    assert s.parameters[0].value == fitted.v0 * 2.0
    # Under the calibrated parameters, the calibration's own error.
    assert s.fit.unit == "vol"
    assert s.fit.calibrated_rmse == pytest.approx(fitted.iv_rmse, rel=1e-9)
    assert s.fit.scenario_rmse > 3 * s.fit.calibrated_rmse
    assert s.feller == (2 * fitted.kappa * fitted.theta > (fitted.xi * 1.5) ** 2)
    assert any(w.code == "model_scenario" for w in r.warnings)


def test_the_flat_vol_fit_is_its_distance_to_the_smile(store):
    base = price("black_scholes")
    atm = base.model_choice.calibration.flat_vol
    s = price("black_scholes", ModelOverrides(flat_vol=atm + 0.05)).model_choice
    assert s.scenario.fit.scenario_rmse > s.scenario.fit.calibrated_rmse
    r = price("black_scholes", ModelOverrides(flat_vol=atm + 0.05))
    assert r.npv > base.npv


def test_rough_bergomi_on_its_calibration_paths(store):
    base = price("rough_bergomi", script=f"{expiry_of(0.4).isoformat()}\n    pays 1\n")
    fit = base.model_choice.calibration.rough_bergomi
    r = price(
        "rough_bergomi",
        ModelOverrides(rough_bergomi={"H": fit.H}),
        script=f"{expiry_of(0.4).isoformat()}\n    pays 1\n",
    )
    s = r.model_choice.scenario
    # The same paths, targets and forward variance: the calibrated H gives
    # the calibration's errors.
    assert s.fit.scenario_rmse == pytest.approx(fit.iv_rmse, rel=1e-12)
    assert s.fit.calibrated_rmse == fit.iv_rmse


# ── What is refused ──────────────────────────────────────────────────────────


def test_a_block_for_another_model_is_refused(store):
    with pytest.raises(ValueError, match="applies to model 'heston'"):
        price("local_vol", heston(v0=0.04))
    with pytest.raises(ValueError, match="single ticker"):
        price("heston", ModelOverrides(correlation=[[1.0]]))


def test_hull_white_overrides_need_the_calibrated_curve(store):
    with pytest.raises(ValueError, match="curve='sofr'"):
        price(
            "hull_white",
            ModelOverrides(hull_white={"sigma": 0.02}),
            spot=100.0,
            vol=0.2,
            rate=0.04,
            hull_white={"curve": "flat"},
        )


def test_a_non_psd_correlation_is_refused_with_its_eigenvalue():
    bad = [[1.0, 0.9, -0.9], [0.9, 1.0, 0.9], [-0.9, 0.9, 1.0]]
    with pytest.raises(ValueError, match="not positive semi-definite.*eigenvalue"):
        model_scenario.check_correlation(bad, 3)
    for wrong, why in [
        ([[1.0, 0.5], [0.4, 1.0]], "symmetric"),
        ([[0.9, 0.5], [0.5, 1.0]], "unit diagonal"),
        ([[1.0, 0.5]], "2 x 2"),
    ]:
        with pytest.raises(ValueError, match=why):
            model_scenario.check_correlation(wrong, 2)
    # Singular but positive semi-definite (perfect correlation) is allowed.
    model_scenario.check_correlation([[1.0, 1.0], [1.0, 1.0]], 2)


def test_a_correlation_scenario_lists_each_pair():
    historical = [[1.0, 0.3, 0.2], [0.3, 1.0, 0.5], [0.2, 0.5, 1.0]]
    edited = [[1.0, 0.6, 0.2], [0.6, 1.0, 0.5], [0.2, 0.5, 1.0]]
    corr, s = model_scenario.apply_correlation(
        ModelOverrides(correlation=edited), historical, quanto=False
    )
    assert corr == edited and s.fit is None
    assert [(p.name, p.calibrated, p.value) for p in s.parameters] == [
        ("rho(0,1)", 0.3, 0.6),
        ("rho(0,2)", 0.2, 0.2),
        ("rho(1,2)", 0.5, 0.5),
    ]
    with pytest.raises(ValueError, match="quanto"):
        model_scenario.apply_correlation(
            ModelOverrides(correlation=edited), historical, quanto=True
        )


def test_the_heston_evaluator_is_the_calibrations_objective():
    strikes = [80.0, 90.0, 100.0, 110.0, 120.0] * 2
    ttms = [0.5] * 5 + [1.0] * 5
    vols = [0.27, 0.23, 0.20, 0.185, 0.18, 0.25, 0.225, 0.20, 0.19, 0.185]
    fit = qm.calibrate_heston(strikes, ttms, vols, 100.0, 0.03, 0.0)
    p = {k: fit[k] for k in stochastic_vol.HESTON_KEYS}
    e = qm.heston_iv_errors(strikes, ttms, vols, 100.0, 0.03, 0.0, p)
    assert e["iv_rmse"] == fit["iv_rmse"] and e["iv_worst"] == fit["iv_worst"]
    assert e["feller"] == fit["feller"]


# ── The audit record and its replay ─────────────────────────────────────────


def test_a_scenario_is_recorded_and_replayed(store):
    fitted = price("heston").model_choice.calibration.heston
    body = request("heston", heston(rho=-0.2, kappa=fitted.kappa * 2)).model_dump(
        mode="json"
    )
    req = valuation.PRODUCTS["script"].request.model_validate(body)
    priced = valuation.price("script", req)
    payload = valuation.payload("script", req, priced, ip_hash=None)
    assert payload.request["model_overrides"]["heston"]["rho"] == -0.2
    assert payload.model.params["overridden"] == 1
    assert payload.model.params["scenario.heston.rho"] == -0.2
    assert payload.model.params["rho"] == fitted.rho  # the calibrated one
    event = Event.create("pricing.valuation", payload)
    result = replay.replay(event.model_dump(mode="json"))
    assert result.outcome == replay.ReplayOutcome.REPRODUCED
    assert result.npv_difference == 0.0


def test_a_plain_pricing_is_recorded_as_not_overridden(store):
    req = request("heston")
    payload = valuation.payload(
        "script", req, valuation.price("script", req), ip_hash=None
    )
    assert payload.model.params["overridden"] == 0


# ── Hull-White on the curve calibrated to the swaptions ─────────────────────


@pytest.fixture
def sofr(monkeypatch):
    """A flat 4 % SOFR curve and swaption vols that Hull-White a = 5 %,
    sigma = 1 % reprices exactly: the calibration recovers them."""
    from app import rates_derivatives

    times = tuple(0.25 * i for i in range(1, 121))
    dfs = tuple(math.exp(-0.04 * t) for t in times)
    grid = [(x, t) for x in (1.0, 2.0, 5.0) for t in (1.0, 5.0, 10.0)]
    vols = qm.hull_white_vol_errors(
        list(times),
        list(dfs),
        list(times),
        list(dfs),
        [(x, t, 0.01) for x, t in grid],
        0.05,
        0.01,
        1,
        1,
    )["model_vols"]
    quotes = tuple((x, t, v) for (x, t), v in zip(grid, vols))
    c = qm.calibrate_hull_white(
        list(times), list(dfs), list(times), list(dfs), list(quotes), 1, 1, None
    )
    m = rates_derivatives.SofrHullWhite(
        as_of=SNAP,
        window_start=SNAP - timedelta(days=30),
        swap_quotes=((1.0, 0.04),),
        times=times,
        dfs=dfs,
        vols=tuple((x, t, v, 10) for x, t, v in quotes),
        trades_used=90,
        mean_reversion=c["mean_reversion"],
        sigma=c["sigma"],
        rmse_bp=c["rmse_bp"],
        worst_bp=c["worst_bp"],
        converged=c["converged"],
        seconds=0.0,
    )
    monkeypatch.setattr(pricing_service, "_sofr_market", lambda: m)
    return m


# A one-year call on the zero-coupon bond paying at three years.
ZCB_OPTION = (
    f"{expiry_of(1.0).isoformat()}\n"
    f"    pays max(df({expiry_of(3.0).isoformat()}) - 0.92, 0)\n"
)


def hw_price(overrides=None):
    return pricing_service.price_script(
        ScriptRequest(
            script=ZCB_OPTION,
            model="hull_white",
            spot=1.0,
            vol=1e-12,
            rate=0.04,
            valuation_date=SNAP,
            n_paths=20_000,
            seed=5,
            greeks_method="none",
            mlmc="off",
            hull_white={"curve": "sofr", "currency": "USD"},
            model_overrides=overrides,
        )
    )


def test_the_zero_coupon_bond_option_rises_with_sigma(sofr):
    npvs = [
        hw_price(ModelOverrides(hull_white={"sigma": s})).npv
        for s in (0.005, 0.01, 0.015, 0.02)
    ]
    assert npvs == sorted(npvs) and npvs[0] < npvs[-1]


def test_a_hull_white_scenario_costs_bp_of_swaption_vol(sofr):
    base = hw_price()
    at_fit = ModelOverrides(hull_white={"sigma": sofr.sigma})
    assert hw_price(at_fit).npv == base.npv
    r = hw_price(ModelOverrides(hull_white={"sigma": 0.015}))
    s = r.model_choice.scenario
    assert s.fit.unit == "bp" and s.fit.n_quotes == 9
    assert s.fit.calibrated_rmse < 1e-3  # the quotes are the model's own
    assert s.fit.scenario_rmse > 10.0  # half a percent of short-rate vol
    assert s.parameters[0].calibrated == pytest.approx(0.01, rel=1e-6)
