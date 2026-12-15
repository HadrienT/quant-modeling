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
    assert "H1-HW exact" in names["rho_variance_rate"].source
    # rho_{v,r} at its default 0: H1-HW is exact, no approximation warning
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
    assert mild["severity"] == "info" and "90 %" in mild["message"]
    assert strong["severity"] == "warning" and "75 %" in strong["message"]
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
