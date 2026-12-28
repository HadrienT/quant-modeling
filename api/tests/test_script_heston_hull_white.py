"""model='heston_hull_white' on the scripting endpoint (issue 616): Heston
fitted to the ticker's surface under Hull-White rates, then the
script priced by the C++ Monte-Carlo model. The real native module
calibrates and prices; the database is a synthetic surface and a flat
government curve."""

import dataclasses
import math
from datetime import date

import pytest
import quantmodeling as qm

from app import heston_hull_white, market_snapshot, pricing_service, rates, xva_equity
from app.schemas import ScriptRequest

from test_script_model_choice import SNAP, _market  # noqa: E402 (tests dir on sys.path)

ZERO = 0.03
HAS_GPU = bool(qm.gpu_devices())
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
    # the fit prices the full coupling (#769): nothing to warn about
    assert "rho_variance_approximation" not in _codes(r)
    assert "under these rates" in names["v0"].source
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
    assert names["rho_variance_rate"].source.startswith("default 0")


def test_a_fit_that_did_not_converge_says_so(store, monkeypatch):
    assert "heston_hull_white_fit" not in _codes(pricing_service.price_script(_req()))
    real = heston_hull_white.calibrate
    monkeypatch.setattr(
        heston_hull_white,
        "calibrate",
        lambda *a: dataclasses.replace(real(*a), converged=False),
    )
    warning = _codes(pricing_service.price_script(_req()))["heston_hull_white_fit"]
    assert warning.severity == "warning"
    assert "before converging" in warning.message
    # True of a fit held next to a region without a price, which more
    # iterations would not move, as of one stopped by its cap.
    assert "iteration limit, or next to parameters" in warning.message
    assert "more iterations" not in warning.message


def test_a_maturity_without_a_model_price_is_named(store, monkeypatch):
    # An exact price outside its bounds leaves its maturity out of the error.
    qm = heston_hull_white.qm
    real = qm.calibrate_heston
    missing, maturities = [], set()

    def calibrate(strikes, ttms, vols, *args, **kw):
        fit = dict(real(strikes, ttms, vols, *args, **kw))
        maturities.update(ttms)
        last = max(ttms)
        missing[:] = [
            math.nan if t == last else e for t, e in zip(ttms, fit["iv_errors"])
        ]
        n = sum(math.isnan(e) for e in missing)
        return {**fit, "iv_errors": missing, "n_unpriced": n}

    assert "heston_hull_white_unpriced" not in _codes(
        pricing_service.price_script(_req())
    )
    heston_hull_white._cache.clear()
    monkeypatch.setattr(qm, "calibrate_heston", calibrate)
    r = pricing_service.price_script(_req())
    warning = _codes(r)["heston_hull_white_unpriced"]
    n = sum(math.isnan(e) for e in missing)
    assert 0 < n < len(missing)
    assert warning.severity == "warning"
    assert f"no model price for {n} of the {len(missing)} quotes" in warning.message
    assert "maturities in years: " in warning.message
    # The page says "RMSE ..., over n points on m maturities": those priced.
    fit = r.model_choice.calibration.heston_hull_white
    assert fit.n_quotes == len(missing) - n
    assert fit.n_maturities == len(maturities) - 1


def test_a_fit_without_any_model_price_is_refused(store, monkeypatch):
    qm = heston_hull_white.qm
    real = qm.calibrate_heston

    def calibrate(*args, **kw):
        fit = dict(real(*args, **kw))
        return {
            **fit,
            "iv_rmse": math.nan,
            "iv_errors": [math.nan] * fit["n_quotes"],
            "n_unpriced": fit["n_quotes"],
        }

    monkeypatch.setattr(qm, "calibrate_heston", calibrate)
    with pytest.raises(ValueError, match="no price at, for any quote"):
        pricing_service.price_script(_req())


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


def test_zero_rate_vol_is_the_deterministic_rate_heston_fit(store):
    # sigma_r -> 0: the characteristic function is Heston's, so the fit is calibrate_heston's.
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


def test_adjoint_greeks_keep_the_price_and_name_every_parameter(store):
    kw = dict(hull_white={"sigma": 0.01, "rho": 0.2, "rho_variance": -0.1})
    plain = pricing_service.price_script(_req(**kw))
    r = pricing_service.price_script(_req(greeks_method="aad", **kw))
    assert r.npv == plain.npv and r.mc_std_error == plain.mc_std_error
    risks = {x.label: x for x in r.risks}
    heston = {"v0", "kappa", "theta", "xi", "rho"}
    rates = {"rate_vol", "rho_spot_rate", "rho_variance_rate", "curve_parallel"}
    assert {"spot", "div"} | heston | rates <= set(risks)
    zeros = [x for label, x in risks.items() if label.startswith("zero[")]
    assert zeros  # one per pillar of the government curve, summing to its shift
    assert sum(x.value for x in zeros) == pytest.approx(risks["curve_parallel"].value)
    assert r.greeks.delta == risks["spot"].value
    assert 0.0 < risks["spot"].value < 1.0
    # below Feller too the variance's risks are the adjoint's, not bumps
    assert "variance_parameter_risks_by_finite_differences" not in _codes(r)
    assert "variance_parameter_risks_withheld" not in _codes(r)
    assert all(math.isfinite(x.value) for x in risks.values())
    # a pillar past the option's life moves nothing, exactly
    assert all(x.std_error > 0 or x.value == 0.0 for x in risks.values())


def test_adjoint_delta_and_rate_vol_are_the_bumped_prices(store, monkeypatch):
    """The Heston fit held, the model bumped through the request."""
    _frozen_heston(monkeypatch)
    hw = {"sigma": 0.01, "rho": 0.2, "rho_variance": -0.1}

    def price(**bump):
        return pricing_service.price_script(_req(hull_white={**hw, **bump})).npv

    r = pricing_service.price_script(_req(greeks_method="aad", hull_white=hw))
    risks = {x.label: x for x in r.risks}
    for label, field, h in (
        ("rate_vol", "sigma", 1e-4),
        ("rho_spot_rate", "rho", 1e-2),
        ("rho_variance_rate", "rho_variance", 1e-2),
    ):
        bump = (price(**{field: hw[field] + h}) - price(**{field: hw[field] - h})) / (
            2 * h
        )
        # the same draws on both sides: far closer than the standard error
        gap = abs(risks[label].value - bump)
        assert gap < 0.2 * risks[label].std_error, (label, risks[label], bump)


def test_the_adjoint_run_takes_a_bounded_number_of_paths():
    def paths(n, steps, sampler="sobol"):
        req = _req(n_paths=n, sampler=sampler)
        return pricing_service._hhw_adjoint_paths(req, steps)

    assert paths(20_000, 64) == 16_384  # what the engine makes of 20,000
    assert paths(50_000, 64) == 65_536
    assert paths(200_000, 64) == 65_536
    assert paths(200_000, 320) == 32_768
    assert paths(200_000, 640) == 16_384
    assert paths(200_000, 640, "pseudo") == 17_968
    assert paths(10_000, 640, "pseudo") == 10_000


def test_the_grid_holds_the_events_and_the_steps_between_them():
    grid = pricing_service._grid_steps
    assert grid([5.0], 64) == 320
    assert grid([i / 250 for i in range(1, 1_251)], 64) == 1_250  # daily, 5 years
    assert grid([0.0, 0.5, 1.0], 64) == 64
    assert grid([0.0], 64) == 1


@pytest.mark.parametrize("greeks", ["none", "aad"])
def test_a_script_with_a_past_fixing_has_its_greeks(store, greeks):
    script = "2026-06-12\n    s = spot()\n2028-09-11\n    pays max(spot() - s, 0)\n"
    fixings = {"2026-06-12": [100.0]}
    r = pricing_service.price_script(
        _req(script, greeks_method=greeks, historical_fixings=fixings)
    )
    assert r.npv > 0.0 and bool(r.risks) == (greeks == "aad")


def test_the_adjoint_run_counts_a_schedules_dates_and_says_its_paths(
    store, monkeypatch
):
    monkeypatch.setattr(pricing_service, "HHW_ADJOINT_PATH_STEPS", 290_000)
    script = "schedule(2027-09-10, 2028-09-11, 1Y, US, F)\n    pays spot()\n"
    r = pricing_service.price_script(_req(script, greeks_method="aad"))
    assert "greeks from an adjoint run of the same scheme on 2,048 paths" in (
        r.diagnostics
    )
    assert next(x for x in r.risks if x.label == "spot").value > 0.0


def test_the_time_limit_learns_nothing_from_a_capped_adjoint(store):
    from app import path_budget

    path_budget.forget()
    req = _req(n_paths=50_000, greeks_method="aad")
    r = pricing_service.price_script(req)
    priced = type("Priced", (), {"phases": {"engine": 5.0}, "response": r})()
    path_budget.record("script", req, priced)
    more = _req(n_paths=1_000_000, greeks_method="aad")
    assert path_budget.paths_that_fit("script", more, 20.0) is None


def test_a_flat_rate_has_its_parallel_risk(store):
    hw = {"sigma": 0.01, "rho": 0.1, "curve": "flat"}
    r = pricing_service.price_script(_req(greeks_method="aad", hull_white=hw))
    assert "curve_parallel" in {x.label for x in r.risks}


def test_an_american_put_is_differentiated_under_the_price_runs_rule(store):
    put = (
        "2027-03-12 2027-09-13 2028-03-13\n"
        "    if spot() < 100 and exercise(spot() / 100, vol()) then\n"
        "        pays 100 - spot()\n    endIf\n"
    )
    r = pricing_service.price_script(_req(put, greeks_method="aad"))
    risks = {x.label: x.value for x in r.risks}
    assert -1.0 < risks["spot"] < 0.0
    assert "shared with the price run" not in r.diagnostics  # the price run's own


def test_second_order_greeks_are_refused_by_name(store):
    with pytest.raises(ValueError, match="first-order greeks only"):
        pricing_service.price_script(_req(greeks_method="aad", second_order=True))


def test_last_step_digital_greeks_are_warned_about(store):
    script = "2026-09-12\n    pays 100 * lastStepDigital(100)\n"
    for fuzzy in (False, True):
        r = pricing_service.price_script(_req(script, greeks_method="aad", fuzzy=fuzzy))
        assert "simulated spot" in _codes(r)["greeks_hard_threshold"].message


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
    assert "common random numbers" in risk.method and "re-fitted" in risk.method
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


def test_a_doubtful_refit_of_the_rho_sensitivity_is_said(store, monkeypatch):
    _frozen_heston(monkeypatch)
    frozen = heston_hull_white.calibrate
    hw = {"sigma": 0.01, "rho": 0.1, "rho_spot_rate_risk": True}
    code = "heston_hull_white_rho_refit"
    assert code not in _codes(pricing_service.price_script(_req(hull_white=hw)))

    def calibrate(market, a, sigma, rho_sr, rho_vr):
        return dataclasses.replace(
            frozen(market, a, sigma, rho_sr, rho_vr), converged=rho_sr > 0
        )

    monkeypatch.setattr(heston_hull_white, "calibrate", calibrate)
    codes = _codes(pricing_service.price_script(_req(hull_white=hw)))
    assert "at rho_S,r = -0.10 uses" in codes[code].message
    assert "heston_hull_white_fit" not in codes  # the price itself is sound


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


def _p3_forward():
    """BENCHOP-SLV problem 3's discount and forward at T = 10 (Vasicek curve)."""
    a, b, sigma, r0, T = 0.08, 0.10, 0.09, 0.10, 10.0
    B = (1.0 - math.exp(-a * T)) / a
    ln_a = (b - sigma**2 / (2 * a**2)) * (B - T) - sigma**2 * B * B / (4 * a)
    df = math.exp(ln_a - B * r0)
    return -math.log(df) / T, 100.0 / df


def test_the_fit_prices_the_model_where_the_affine_approximations_do_not():
    """BENCHOP-SLV problem 3 with rates correlations (Feller ratio 0.04,
    sigma_r 9 %), the regime feller_rates_approximation warned about: the
    binding's default, the API calibration's, reprices the Monte Carlo
    recorded in benchmarks/results/2026-12-17-664-h2-hw.txt to one standard
    error + 5 bp of implied vol (#714's acceptance), and the linear
    approximation does not."""
    import quantmodeling as qm

    rate, forward = _p3_forward()
    heston = {"v0": 0.04, "kappa": 0.5, "theta": 0.04, "xi": 1.0, "rho": -0.9}
    moneyness = (0.6, 1.0, 1.6)
    # implied vols and standard errors (bp) of the recorded prices
    for rho_sr, rho_vr, vols, ses in (
        (-0.5, 0.5, (0.394473, 0.393340, 0.392233), (1.16, 0.87, 0.72)),
        (0.5, -0.5, (0.446580, 0.438348, 0.432280), (2.20, 0.89, 0.72)),
    ):
        hw = dict(mean_reversion=0.08, sigma=0.09, rho=rho_sr, rho_variance=rho_vr)
        args = ([forward * m for m in moneyness], [10.0] * 3, list(vols), 100.0, rate)
        exact = qm.heston_iv_errors(*args, 0.0, heston, hw)
        linear = qm.heston_iv_errors(
            *args, 0.0, heston, hw, hull_white_approximation="linear"
        )
        for e, approx, se in zip(exact["iv_errors"], linear["iv_errors"], ses):
            assert abs(e) < (se + 5.0) * 1e-4
            assert abs(approx) > abs(e)
        assert max(map(abs, linear["iv_errors"])) > 20e-4


def test_the_approximation_is_named():
    import quantmodeling as qm

    hw = dict(mean_reversion=0.03, sigma=0.01, rho=0.2, rho_variance=0.0)
    with pytest.raises(ValueError, match="hull_white_approximation"):
        qm.calibrate_heston(
            [100.0], [1.0], [0.2], 100.0, 0.03, 0.0, hw, hull_white_approximation="h3"
        )


def test_an_approximation_without_a_price_says_so():
    """Issue 829's point: H1-HW used to price it at 1e149 or 0. The error names
    the approximation and the regime; the default prices the same quotes."""
    import quantmodeling as qm

    heston = {"v0": 0.01, "kappa": 0.4, "theta": 0.15, "xi": 1.0, "rho": -0.8}
    hw = dict(mean_reversion=1.0, sigma=0.025, rho=-0.4, rho_variance=0.0)
    args = ([53.68, 119.72, 239.44], [10.0] * 3, [0.3] * 3, 100.0, 0.03, 0.012)
    with pytest.raises(RuntimeError, match=r"H1-HW: no price.* xi = 1,.*'exact'"):
        qm.heston_iv_errors(*args, heston, hw, hull_white_approximation="h1")
    assert qm.heston_iv_errors(*args, heston, hw)["n_unpriced"] == 0


def test_no_approximation_warning_in_the_regime_it_was_for(store):
    # rate vol 3 %, rho_{v,r} != 0: both former warnings' conditions on the rates
    r = pricing_service.price_script(
        _req(hull_white={"sigma": 0.03, "rho": 0.2, "rho_variance": -0.1})
    )
    assert not {"feller_rates_approximation", "rho_variance_approximation"} & set(
        _codes(r)
    )


@pytest.mark.skipif(HAS_GPU, reason="a server without a GPU")
def test_a_request_that_names_no_device_falls_back_to_the_cpu(store):
    r = pricing_service.price_script(_req())
    assert r.device == "cpu"
    assert pricing_service._device(_req(), "heston_hull_white") == "auto"


@pytest.mark.skipif(not HAS_GPU, reason="needs a GPU")
def test_a_request_that_names_no_device_runs_on_the_gpu_at_the_cpus_price(store):
    r = pricing_service.price_script(_req())
    cpu = pricing_service.price_script(_req(device="cpu"))
    assert (r.device, cpu.device) == ("gpu", "cpu")
    assert r.npv == pytest.approx(cpu.npv, rel=1e-9)
    assert r.mc_std_error == pytest.approx(cpu.mc_std_error, rel=1e-6)


@pytest.mark.skipif(not HAS_GPU, reason="needs a GPU")
def test_the_greeks_come_from_the_cpu_beside_a_gpu_price(store):
    r = pricing_service.price_script(_req(greeks_method="aad", device="gpu"))
    cpu = pricing_service.price_script(_req(greeks_method="aad", device="cpu"))
    assert r.device == "gpu"
    assert [x.value for x in r.risks] == [x.value for x in cpu.risks]


@pytest.mark.parametrize(
    "product", ["digital-call", "up-and-out-call", "double-no-touch"]
)
def test_the_library_jumps_are_priced_with_smoothed_greeks(store, monkeypatch, product):
    """#975: the digital's own greeks read zero under this model, and the
    knock-outs were refused by its simulation."""
    from app.schemas import ScriptedProductRequest

    def price(greeks):
        return pricing_service.price_scripted_product(
            ScriptedProductRequest(
                product=product,
                model="heston_hull_white",
                ticker="TEST",
                rate=ZERO,
                valuation_date=SNAP,
                n_paths=20_000,
                seed=3,
                greeks_method=greeks,
                hull_white={"sigma": 0.01, "rho": 0.2, "rho_variance": -0.1},
            )
        )

    _frozen_heston(monkeypatch)
    r, plain = price("aad"), price("none")
    assert r.npv > 0 and r.npv == plain.npv
    assert "greeks from a second run on the threshold" in r.diagnostics
    assert "greeks_hard_threshold" not in _codes(r)
    # the sign and the size of a bump of v0 alone, the fit held
    fit = heston_hull_white.calibrate
    bumped = []
    for h in (0.004, -0.004):

        def moved(*a, h=h):
            f = fit(*a)
            return dataclasses.replace(f, heston={**f.heston, "v0": f.heston["v0"] + h})

        monkeypatch.setattr(heston_hull_white, "calibrate", moved)
        bumped.append(price("none").npv)
    v0 = next(x for x in r.risks if x.label == "v0")
    assert v0.std_error > 0
    assert v0.value == pytest.approx((bumped[0] - bumped[1]) / 0.008, rel=0.5)
