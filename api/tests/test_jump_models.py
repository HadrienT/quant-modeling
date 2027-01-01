"""Bates, Merton and Kou on the stored surface (jump_models.py): calibrated by
the real native module, priced, edited and recorded. Only the database is
replaced, by a synthetic surface."""

import math
from datetime import date

import pytest
import quantmodeling as qm

from app import jump_models, market_snapshot, pricing_service
from app.schemas import ScriptedProductRequest, ScriptRequest

SNAP = date(2026, 9, 11)


def _svi(T: float) -> dict:
    """A 20 % ATM vol with an equity put skew that decays in T."""
    b = 0.1 * 0.25 * (T / 0.25) ** 0.6
    return dict(ttm=T, a=0.04 * T - 0.1 * b, b=b, rho=-0.6, m=0.0, sigma=0.1)


def _market(rate: float = 0.03) -> market_snapshot.LocalVolMarket:
    return market_snapshot.LocalVolMarket(
        ticker="TEST",
        valuation_date=SNAP,
        spot=100.0,
        dividend=0.0,
        K_grid=[50.0 + 5.0 * i for i in range(21)],
        T_grid=[0.1, 0.5, 1.0],
        sigma_loc_flat=[0.2] * 63,
        svi_slices=[_svi(T) for T in (0.03, 0.08, 0.25, 0.5, 1.0)],
        rate=rate,
    )


@pytest.fixture(autouse=True)
def stored(monkeypatch):
    """The synthetic market, and a store of this test's own."""
    kept: dict = {}
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a: _market())
    monkeypatch.setattr(jump_models, "_load", kept.get)
    monkeypatch.setattr(jump_models, "_save", kept.__setitem__)
    yield kept
    jump_models._cache.clear()


def _script(model: str, **over) -> ScriptRequest:
    fields = dict(
        script="2027-03-11\n    pays max(spot() - 100, 0)\n",
        model=model,
        ticker="TEST",
        rate=0.03,
        valuation_date=SNAP,
        n_paths=20_000,
    )
    return ScriptRequest(**{**fields, **over})


@pytest.mark.parametrize("model", jump_models.MODELS)
def test_a_call_prices_as_its_smile_says(model):
    """The Monte Carlo and the calibration read one law: the six-month call
    sits at the smile's Black-Scholes price, the fit's error apart."""
    r = pricing_service.price_script(_script(model))
    fit = r.model_choice.calibration.jumps
    assert [p.name for p in fit.parameters] == list(jump_models.PARAMETERS[model])
    assert fit.iv_rmse < 0.01
    sl = _svi(181 / 365)
    k = -0.03 * sl["ttm"]
    w = sl["a"] + sl["b"] * (sl["rho"] * k + math.hypot(k, sl["sigma"]))
    call = pricing_service._black_scholes(
        "european-call",
        {"strike": 1.0},
        100.0,
        0.03,
        0.0,
        math.sqrt(w / sl["ttm"]),
        sl["ttm"],
    )[0]
    vega = 100.0 * math.sqrt(sl["ttm"] / (2 * math.pi))
    assert abs(r.npv - call) < 4 * r.mc_std_error + 2 * fit.iv_worst * vega


def test_bates_says_what_the_jumps_bring_and_how_firm_they_are():
    fit = jump_models.calibrate(_market(), "bates")
    assert fit.iv_rmse <= fit.heston_iv_rmse
    held = [p["params"]["jump_intensity"] for p in fit.profile]
    assert held == list(jump_models.PROFILE_INTENSITIES)
    assert jump_models.calibrate(_market(), "merton").heston_iv_rmse is None


def test_the_fit_does_not_depend_on_the_rate_and_is_stored_once(stored):
    key = jump_models.store_key(_market(), "merton")
    assert jump_models.store_key(_market(rate=0.05), "merton") == key
    assert jump_models.store_key(_market(), "kou") != key
    jump_models.calibrate(_market(), "merton")
    jump_models.calibrate(_market(rate=0.05), "merton")
    assert list(stored) == [key]


def test_a_poor_fit_is_refused_new_or_stored(monkeypatch, stored):
    monkeypatch.setattr(jump_models, "MAX_IV_RMSE", 1e-6)
    with pytest.raises(ValueError, match="does not reprice it"):
        pricing_service.price_script(_script("merton"))
    assert not stored
    monkeypatch.setattr(jump_models, "MAX_IV_RMSE", 0.04)
    jump_models._cache.clear()
    jump_models.calibrate(_market(), "merton")
    jump_models._cache.clear()
    monkeypatch.setattr(jump_models, "MAX_IV_RMSE", 1e-6)
    with pytest.raises(jump_models.JumpCalibrationRefused):
        jump_models.calibrate(_market(), "merton")


@pytest.mark.parametrize(
    "model, edit",
    [
        ("bates", {"jump_intensity": 3.0, "xi": 0.3}),
        ("merton", {"jump_mean": -0.3}),
        ("kou", {"jump_prob_up": 0.9}),
    ],
)
def test_a_scenario_replaces_the_edited_parameters(model, edit):
    base = pricing_service.price_script(_script(model))
    r = pricing_service.price_script(_script(model, model_overrides={model: edit}))
    scenario = r.model_choice.scenario
    assert {p.name: p.value for p in scenario.parameters} == edit
    assert scenario.fit.scenario_rmse > scenario.fit.calibrated_rmse
    assert (scenario.feller is None) == (model != "bates")
    assert r.npv != base.npv
    with pytest.raises(ValueError, match="applies to model"):
        other = "kou" if model != "kou" else "merton"
        pricing_service.price_script(_script(other, model_overrides={model: edit}))


def test_bates_without_jumps_is_heston():
    """A scenario at no jumps runs Heston's own simulation, draw for draw."""
    fit = jump_models.calibrate(_market(), "bates").params
    r = pricing_service.price_script(
        _script("bates", model_overrides={"bates": {"jump_intensity": 0.0}})
    )
    args = ("2027-03-11\n    pays max(spot() - 100, 0)\n", 100.0, 0.03, 0.0, 0.0)
    raw = qm.price_script(
        *args,
        SNAP.isoformat(),
        n_paths=20_000,
        model="heston",
        steps_per_year=65,
        heston={k: fit[k] for k in ("v0", "kappa", "theta", "xi", "rho")},
        variance_scheme="qe",
    )
    assert r.npv == pytest.approx(raw["npv"], abs=3 * r.mc_std_error)


def test_scaling_every_vol_scales_the_smile():
    """scaled(): the model of c times the log-returns' randomness has c times
    the implied vols, at c times the log-moneyness, to first order."""
    k, T, c = -0.05, 0.25, 1.01
    for model in jump_models.MODELS:
        p = jump_models.calibrate(_market(), model).params
        price = lambda q, x: qm.jump_iv_errors(  # noqa: E731
            model, [100 * math.exp(x)], [T], [0.2], 100.0, 0.0, 0.0, q
        )["iv_errors"][0]
        v0 = price(p, k) + 0.2
        v1 = price(jump_models.scaled(p, c), c * k) + 0.2
        assert v1 / v0 == pytest.approx(c, abs=5e-4)


@pytest.mark.parametrize("model", jump_models.MODELS)
@pytest.mark.parametrize("product", ["digital-call", "up-and-out-call"])
def test_products_that_jump_take_their_greeks_from_a_smoothed_run(model, product):
    """No last step or knock-out is conditioned on with jumps: the price is the
    hard threshold's, the delta a smoothed run's, not the zero of a step."""
    r = pricing_service.price_scripted_product(
        ScriptedProductRequest(
            product=product,
            terms={},
            maturity=0.5,
            model=model,
            ticker="TEST",
            rate=0.03,
            valuation_date=SNAP,
            n_paths=8_000,
            greeks_method="aad",
        )
    )
    assert r.model_choice.model == model
    assert r.greeks.delta and r.greeks.delta_std_error
    assert "greeks_hard_threshold" not in {w.code for w in r.warnings}


@pytest.mark.parametrize("model", ["merton", "kou"])
def test_several_underlyings_are_bates_alone(model):
    with pytest.raises(ValueError, match="single-underlying"):
        _script(
            model,
            ticker=None,
            script="2027-03-11\n    pays max(spot(0) - spot(1), 0)\n",
            underlyings=[{"ticker": "A"}, {"ticker": "B"}],
        )
