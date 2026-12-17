"""model='heston_hull_white' on the scripting endpoint (issue 616): Heston
fitted to the ticker's surface under Hull-White rates (H1-HW), then the
script priced by the C++ Monte-Carlo model. The real native module
calibrates and prices; the database is a synthetic surface and a flat
government curve."""

import math
from datetime import date

import pytest

from app import heston_hull_white, market_snapshot, pricing_service, rates, xva_equity
from app.schemas import ScriptRequest

from test_script_model_choice import SNAP, _market  # noqa: E402 (tests dir on sys.path)

ZERO = 0.03
CALL = "2028-09-11\n    pays max(spot() - 100, 0)\n"


@pytest.fixture
def store(monkeypatch):
    heston_hull_white._cache.clear()
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a, **k: _market())
    times = [0.25, 0.5, 1, 2, 3, 5, 7, 10, 20, 30]
    snap = rates.DiscountCurveSnapshot(
        "USD", SNAP, times, [math.exp(-ZERO * t) for t in times]
    )
    monkeypatch.setattr(rates, "currency_discount_curve", lambda c: snap)
    # No price or yield history unless a test gives one.
    monkeypatch.setattr(xva_equity, "_correlation", _no_history)
    yield
    heston_hull_white._cache.clear()


def _no_history(ticker, as_of, years=None):
    raise xva_equity.EquityUnavailable(
        f"No history of DGS5 or of {ticker} in the store"
    )


def _history(value, low, high, seen=None):
    from app import xva_fx

    def correlation(ticker, as_of, years=None):
        if seen is not None:
            seen.append(years)
        return (
            xva_fx.Estimate(value, low, high, 100),
            date(2024, 9, 13),
            date(2026, 9, 4),
        )

    return correlation


def _codes(r):
    return {w.code: w for w in r.warnings}


def _req(script=CALL, **kw) -> ScriptRequest:
    base = dict(
        script=script,
        model="heston_hull_white",
        ticker="TEST",
        rate=ZERO,
        valuation_date=SNAP,
        n_paths=20_000,
        seed=3,
        greeks_method="none",
    )
    return ScriptRequest(**{**base, **kw})


def test_prices_with_the_fit_and_every_parameter_source(store):
    r = pricing_service.price_script(
        _req(hull_white={"sigma": 0.01, "rho": 0.2, "rho_variance": -0.1})
    )
    choice = r.model_choice
    assert choice.model == "heston_hull_white"
    fit = choice.calibration.heston_hull_white
    assert fit.iv_rmse < 0.01 and fit.n_quotes > 10
    names = {p.name: p for p in fit.parameters}
    assert set(names) == {
        "v0",
        "kappa",
        "theta",
        "xi",
        "rho",
        "mean_reversion",
        "sigma_r",
        "rho_spot_rate",
        "rho_variance_rate",
    }
    assert (
        names["rho_spot_rate"].value == 0.2 and names["rho_spot_rate"].source == "typed"
    )
    assert names["rho_variance_rate"].value == -0.1
    assert _codes(r)["rho_variance_approximation"].code == "rho_variance_approximation"
    assert "H1-HW" in names["v0"].source
    lo, hi = fit.rho_bounds
    assert lo <= names["rho"].value <= hi
    assert "heston_hull_white" in r.diagnostics
    assert "implied-vol RMSE" in choice.reason
    # a 2y at-the-money call on a 20 % surface
    assert 5.0 < r.npv < 25.0


def test_without_history_the_default_is_zero_and_says_so(store):
    r = pricing_service.price_script(_req())
    names = {p.name: p for p in r.model_choice.calibration.heston_hull_white.parameters}
    assert names["rho_spot_rate"].value == 0.0
    assert "no historical estimate" in names["rho_spot_rate"].source
    assert _codes(r)["rho_spot_rate_default"].severity == "warning"
    assert "within about 2 bp" in names["rho_variance_rate"].source
    # both correlations at 0: the approximation is exact, no warning
    assert "rho_variance_approximation" not in _codes(r)


def test_the_historical_correlation_is_the_default(store, monkeypatch):
    seen = []
    monkeypatch.setattr(xva_equity, "_correlation", _history(-0.27, -0.4, -0.13, seen))
    r = pricing_service.price_script(_req())
    names = {p.name: p for p in r.model_choice.calibration.heston_hull_white.parameters}
    assert names["rho_spot_rate"].value == pytest.approx(-0.27)
    assert "historical" in names["rho_spot_rate"].source
    assert seen == [heston_hull_white.CORRELATION_YEARS] == [2]
    assert "rho_spot_rate_default" not in _codes(r)


def test_a_typed_correlation_overrides_the_history(store, monkeypatch):
    monkeypatch.setattr(xva_equity, "_correlation", _history(-0.27, -0.4, -0.13))
    r = pricing_service.price_script(_req(hull_white={"rho": 0.1}))
    names = {p.name: p for p in r.model_choice.calibration.heston_hull_white.parameters}
    assert names["rho_spot_rate"].value == pytest.approx(0.1)
    assert names["rho_spot_rate"].source == "typed"


def test_asking_for_the_history_without_one_is_an_error(store):
    with pytest.raises(ValueError, match="no historical correlation"):
        pricing_service.price_script(_req(hull_white={"rho_historical": True}))


def test_a_nonzero_variance_rate_correlation_is_flagged():
    assert heston_hull_white.rho_variance_warning(0.0, 1.0) is None
    mild = heston_hull_white.rho_variance_warning(0.3, 0.4)
    strong = heston_hull_white.rho_variance_warning(0.3, 0.9)
    assert mild["severity"] == "info" and "95 %" in mild["message"]
    assert strong["severity"] == "warning" and "7 bp" in strong["message"]
    assert "H1-HW" in strong["message"]


def test_zero_rate_vol_is_the_deterministic_rate_heston_fit(store):
    # sigma_r -> 0: H1-HW is Heston's function, so the fit is calibrate_heston's.
    import quantmodeling as qm

    from app import stochastic_vol

    r = pricing_service.price_script(_req(hull_white={"sigma": 1e-8}))
    fit = r.model_choice.calibration.heston_hull_white
    hhw = {p.name: p.value for p in fit.parameters}
    m = _market()
    strikes, ttms, vols = stochastic_vol.heston_targets(m)
    ref = qm.calibrate_heston(strikes, ttms, vols, m.spot, m.rate, m.dividend)
    for k in ("v0", "kappa", "theta", "xi", "rho"):
        assert hhw[k] == pytest.approx(ref[k], rel=1e-4, abs=1e-6), k
    assert fit.iv_rmse == pytest.approx(ref["iv_rmse"], rel=1e-3, abs=1e-7)


def test_the_historical_correlation_is_the_xva_estimate(store, monkeypatch):
    from app import xva_fx

    est = xva_fx.Estimate(-0.31, -0.42, -0.19, 150)
    monkeypatch.setattr(
        xva_equity,
        "_correlation",
        lambda ticker, as_of, years=None: (est, date(2023, 9, 15), date(2026, 9, 4)),
    )
    r = pricing_service.price_script(_req(hull_white={"rho_historical": True}))
    names = {p.name: p for p in r.model_choice.calibration.heston_hull_white.parameters}
    assert names["rho_spot_rate"].value == pytest.approx(-0.31)
    assert "historical" in names["rho_spot_rate"].source
    assert "[-0.42, -0.19]" in names["rho_spot_rate"].source


def test_adjoint_greeks_are_refused_by_name(store):
    with pytest.raises(ValueError, match="greeks_method must be 'none'"):
        pricing_service.price_script(_req(greeks_method="aad"))


def test_a_model_scenario_is_refused(store):
    with pytest.raises(ValueError, match="takes no model scenario"):
        pricing_service.price_script(_req(model_overrides={"heston": {"v0": 0.05}}))


LONG_CALL = "2031-09-12\n    pays max(spot() - 100, 0)\n"


def _frozen_heston(monkeypatch):
    """Heston fitted once and kept at every rho_{S,r}: the model's own
    response to the correlation, without the re-fit absorbing it."""
    real, kept = heston_hull_white.calibrate, {}

    def calibrate(market, a, sigma, rho_sr, rho_vr):
        if "fit" not in kept:
            kept["fit"] = real(market, a, sigma, rho_sr, rho_vr)
        return kept["fit"]

    monkeypatch.setattr(heston_hull_white, "calibrate", calibrate)


def _risk(r):
    return r.model_choice.calibration.heston_hull_white.rho_spot_rate_risk


def test_the_rho_sensitivity_uses_common_random_numbers(store, monkeypatch):
    # Pseudo-random draws: the difference of two independent runs carries
    # both runs' noise; on the same draws it keeps only the change's own
    # (measured 2026-12-15: 0.08 and 0.04 against 0.43). Under Sobol the
    # price itself is already QMC-reduced and the saving is smaller (1.7x).
    _frozen_heston(monkeypatch)
    hw = {"sigma": 0.01, "rho": 0.1, "rho_spot_rate_risk": True}
    r = pricing_service.price_script(
        _req(LONG_CALL, n_paths=40_000, sampler="pseudo", hull_white=hw)
    )
    risk = _risk(r)
    assert risk.base_rho == pytest.approx(0.1)
    assert "common random numbers" in risk.method and "H1-HW" in risk.method
    assert [s.label for s in risk.scenarios] == ["-0.2", "+0.2"]
    down, up = risk.scenarios
    assert down.rho == pytest.approx(-0.1) and up.rho == pytest.approx(0.3)
    for s in risk.scenarios:
        assert s.npv == pytest.approx(r.npv + s.change)
        assert s.change_std_error < risk.independent_std_error / 3


def test_a_long_call_rises_with_the_equity_rates_correlation(store, monkeypatch):
    # Under the T-forward measure the forward S / P(t, T) has the variance
    # of S plus the bond's plus 2 rho_{S,r} times their covolatility
    # (Grzelak and Oosterlee 2011, section 2), so with Heston held a 5-year
    # call rises with rho_{S,r}. Measured 2026-12-15 (Sobol, 40,000 paths):
    # -0.42 +- 0.10 and +0.36 +- 0.07, each beyond 3 errors.
    _frozen_heston(monkeypatch)
    hw = {"sigma": 0.01, "rho": 0.1, "rho_spot_rate_risk": True}
    down, up = _risk(
        pricing_service.price_script(_req(LONG_CALL, n_paths=40_000, hull_white=hw))
    ).scenarios
    assert down.change < -3 * down.change_std_error
    assert up.change > 3 * up.change_std_error


def test_the_rho_sensitivity_adds_the_historical_interval(store, monkeypatch):
    monkeypatch.setattr(xva_equity, "_correlation", _history(0.28, 0.09, 0.45))
    r = pricing_service.price_script(
        _req(n_paths=8_000, hull_white={"rho_spot_rate_risk": True})
    )
    risk = r.model_choice.calibration.heston_hull_white.rho_spot_rate_risk
    got = {s.label: s.rho for s in risk.scenarios}
    # Heston re-fitted at each correlation: one cached fit per rho_{S,r}
    assert len(heston_hull_white._cache._values) == 5  # noqa: SLF001
    assert got == pytest.approx(
        {"-0.2": 0.08, "+0.2": 0.48, "95 % low": 0.09, "95 % high": 0.45}
    )


def test_the_rho_sensitivity_is_off_by_default(store):
    # About a minute on a five-year product: beyond the route's 20 s budget.
    r = pricing_service.price_script(_req())
    assert r.model_choice.calibration.heston_hull_white.rho_spot_rate_risk is None


def test_a_bump_past_the_bound_is_clamped_and_said():
    rows = heston_hull_white.rho_scenarios(0.9, None)
    assert rows[1] == ("+0.2", 0.99, True) and rows[0][2] is False


def test_a_failed_fit_is_reported_not_dropped():
    def refit(rho):
        if rho > 0:
            raise heston_hull_white.CalibrationUnavailable("no fit")
        return {"v0": 0.04}

    rows = heston_hull_white.paired_changes(
        lambda h, rho, n, seed: 1.0 + rho + 1e-3 * seed % 7,
        refit,
        {"v0": 0.04},
        0.0,
        heston_hull_white.rho_scenarios(0.0, None),
        8_000,
        1,
    )
    assert rows[0]["change"] == pytest.approx(-0.2)
    assert "error" in rows[1] and "no fit" in rows[1]["error"]
    assert "change" not in rows[1]


def test_the_approximation_warning_needs_both_a_feller_violation_and_a_rate_vol():
    # Thresholds from WP 34 "§ #714": the linear stand-in is within 2.2 bp of
    # the Monte Carlo at Feller ratio 0.25 (sigma_r 1 %) and 0.58 (5 %).
    benchop = {"kappa": 0.5, "theta": 0.04, "xi": 1.0}  # ratio 0.04
    table41 = {"kappa": 1.2, "theta": 0.06, "xi": 0.5}  # ratio 0.58
    w = heston_hull_white.approximation_warning(benchop, 0.09)
    assert w["code"] == "feller_rates_approximation" and w["severity"] == "warning"
    assert "0.04" in w["message"] and "9.0 %" in w["message"]
    assert "31 bp" in w["message"]
    assert heston_hull_white.approximation_warning(benchop, 0.01) is None
    assert heston_hull_white.approximation_warning(table41, 0.05) is None


def test_the_approximation_warning_reaches_the_response(store, monkeypatch):
    monkeypatch.setattr(heston_hull_white, "FELLER_RATIO_WARNING", math.inf)
    monkeypatch.setattr(heston_hull_white, "SIGMA_R_WARNING", 0.0)
    r = pricing_service.price_script(_req())
    assert _codes(r)["feller_rates_approximation"].severity == "warning"


def test_no_approximation_warning_at_the_default_rate_vol(store):
    r = pricing_service.price_script(_req())
    assert "feller_rates_approximation" not in _codes(r)
