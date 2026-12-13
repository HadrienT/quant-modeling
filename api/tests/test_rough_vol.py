"""Rough Bergomi on the stored surface (rough_vol.py): the forward variance
curve is the variance swap's, replicated from the SVI smile, and the model
prices scripts once calibrated. The real native module calibrates; only the
database is replaced, by a synthetic market surface."""

import math
from datetime import date

import pytest

from app import market_snapshot, pricing_service, rough_vol
from app.schemas import ScriptRequest

SNAP = date(2026, 9, 11)


def _svi(T: float, skew: bool = True) -> dict:
    """A 20 % ATM vol; with `skew`, an equity put skew whose ATM slope
    b rho / (2 sigma_ATM T) falls as T^(-0.4), the power law of a rough
    market (H ~ 0.1, Gatheral, Jaisson & Rosenbaum 2018). A skew flat in T
    (b proportional to T) is H = 1/2, the cap of the fit's box (#146)."""
    if not skew:
        return dict(ttm=T, a=0.04 * T, b=0.0, rho=0.0, m=0.0, sigma=0.1)
    b = 0.1 * 0.25 * (T / 0.25) ** 0.6  # 0.1 T at T = 0.25
    return dict(ttm=T, a=0.04 * T - 0.1 * b, b=b, rho=-0.6, m=0.0, sigma=0.1)


def test_a_flat_smile_has_its_own_variance_as_variance_swap():
    sl = _svi(0.25, skew=False)
    assert rough_vol.variance_swap_total_variance(sl) == pytest.approx(0.01, rel=1e-6)


def test_a_put_skew_puts_the_variance_swap_above_the_money():
    """The reason xi0 is not the ATM curve: under a negative skew the
    log-contract variance exceeds the ATM implied variance."""
    sl = _svi(0.5)
    w_atm = rough_vol._w(sl, 0.0)
    assert rough_vol.variance_swap_total_variance(sl) > 1.02 * w_atm


def _market() -> market_snapshot.LocalVolMarket:
    ttms = (0.03, 0.08, 0.16, 0.25, 0.5, 1.0)
    return market_snapshot.LocalVolMarket(
        ticker="TEST",
        valuation_date=SNAP,
        spot=100.0,
        dividend=0.0,
        K_grid=[50.0 + 5.0 * i for i in range(21)],
        T_grid=[0.1, 0.5, 1.0],
        sigma_loc_flat=[0.2] * 63,
        svi_slices=[_svi(T) for T in ttms],
        rate=0.03,
    )


def test_targets_cover_the_short_end_only():
    tgt, ttm, w = rough_vol.targets(_market())
    assert {round(t, 2) for t, _, _ in tgt} == {0.03, 0.08, 0.16, 0.25, 0.5}
    assert ttm == sorted(ttm) and max(ttm) <= rough_vol.MAX_TTM
    assert all(b > a for a, b in zip(w, w[1:]))  # total variance increases


def test_a_script_prices_under_the_calibrated_rough_bergomi(monkeypatch):
    m = _market()
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a: m)
    monkeypatch.setattr(rough_vol, "_load", lambda key: None)
    monkeypatch.setattr(rough_vol, "_save", lambda key, rv: None)
    req = ScriptRequest(
        script="2027-03-11\n    pays max(spot() - 100, 0)\n",
        model="rough_bergomi",
        ticker="TEST",
        rate=0.03,
        valuation_date=SNAP,
        n_paths=20_000,
    )
    r = pricing_service.price_script(req)
    cal = r.model_choice.calibration
    assert r.model_choice.model == "rough_bergomi"
    assert cal.rough_bergomi is not None and 0.0 < cal.rough_bergomi.H < 0.5
    assert cal.rough_bergomi.iv_rmse < 0.03  # within three vol points of SVI
    # A 6-month ATM call on a ~20 % vol: Black-Scholes would give ~6.3.
    assert 4.0 < r.npv < 9.0
    assert math.isfinite(r.mc_std_error)


# ── A fit that does not reprice its surface is refused (#146) ────────────────


def _fit(iv_rmse: float, H: float = 0.08, eta: float = 2.9, rho: float = -0.78):
    """What calibrate_rough_bergomi returns, its fit set by hand."""
    return dict(
        H=H,
        eta=eta,
        rho=rho,
        xi_times=[0.03, 0.25, 0.5],
        xi_values=[0.04, 0.04, 0.04],
        xi_floored=0,
        iv_rmse=iv_rmse,
        iv_worst=2.5 * iv_rmse,
        n_quotes=19,
        model_vol_errors=[0.002] * 19,
    )


def _calibrate_with(monkeypatch, fit: dict) -> rough_vol.RoughVol:
    monkeypatch.setattr(rough_vol.qm, "calibrate_rough_bergomi", lambda *a, **k: fit)
    rough_vol._cache.clear()
    return rough_vol.calibrate(_market())


def test_the_limit_is_hestons():
    from app import stochastic_vol

    assert rough_vol.MAX_IV_RMSE == stochastic_vol.MAX_IV_RMSE


def test_a_fit_above_the_limit_is_refused_and_not_stored(monkeypatch):
    with pytest.raises(rough_vol.RoughCalibrationUnavailable) as refused:
        _calibrate_with(monkeypatch, _fit(0.061))
    message = str(refused.value)
    assert "6.1 vol points" in message and "worst point 15.2" in message
    assert "19 points on 5 maturities" in message
    assert rough_vol._load(rough_vol.store_key(_market())) is None


def test_the_limit_itself_is_accepted(monkeypatch):
    rv = _calibrate_with(monkeypatch, _fit(rough_vol.MAX_IV_RMSE))
    assert rv.iv_rmse == rough_vol.MAX_IV_RMSE
    assert rough_vol._load(rough_vol.store_key(_market())) == rv


@pytest.mark.parametrize(
    "params, reads",
    [
        (dict(H=0.02, rho=0.2), "H = 0.02 at its floor 0.02; rho = 0.2 at its cap 0.2"),
        (dict(eta=5.0), "eta = 5 at its cap 5"),
        (dict(rho=-0.99), "rho = -0.99 at its floor -0.99"),
        (dict(H=0.45), "H = 0.45 at its cap 0.45"),
    ],
)
def test_a_parameter_the_box_stopped_is_refused(monkeypatch, params, reads):
    """The 2026-10-02 SPY fit of #146 ended at H = 0.02, rho = +0.2: the
    clamp of the box, not a minimum, whatever its RMSE."""
    with pytest.raises(rough_vol.RoughCalibrationUnavailable) as refused:
        _calibrate_with(monkeypatch, _fit(0.01, **params))
    assert reads in str(refused.value)
    assert rough_vol._load(rough_vol.store_key(_market())) is None


def test_a_poor_fit_stored_before_the_rule_is_refused_too(monkeypatch):
    import dataclasses

    accepted = _calibrate_with(monkeypatch, _fit(0.005))
    key = rough_vol.store_key(_market())
    rough_vol._save(key, dataclasses.replace(accepted, iv_rmse=0.15))
    rough_vol._cache.clear()  # a new process: only the store is left

    def no_fit(*args, **kwargs):
        raise AssertionError("the stored fit is read, not redone")

    monkeypatch.setattr(rough_vol.qm, "calibrate_rough_bergomi", no_fit)
    with pytest.raises(rough_vol.RoughCalibrationUnavailable, match="15.0 vol points"):
        rough_vol.calibrate(_market())


def test_a_refused_fit_is_an_explicit_error_on_the_script_page(monkeypatch):
    """'auto' never picks rough Bergomi (model_advice.hpp's recommend), so
    there is no fallback to make: asked for by name, it is an error."""
    m = _market()
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a: m)
    monkeypatch.setattr(
        rough_vol.qm, "calibrate_rough_bergomi", lambda *a, **k: _fit(0.08)
    )
    rough_vol._cache.clear()
    req = ScriptRequest(
        script="2027-03-11\n    pays max(spot() - 100, 0)\n",
        model="rough_bergomi",
        ticker="TEST",
        rate=0.03,
        valuation_date=SNAP,
        n_paths=2_000,
    )
    with pytest.raises(ValueError, match="model='rough_bergomi' cannot be calibrated"):
        pricing_service.price_script(req)
