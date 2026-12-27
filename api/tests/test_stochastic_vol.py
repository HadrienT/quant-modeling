"""The Heston fit's targets (stochastic_vol.heston_targets): read off the SVI
slices only where each slice was quoted (#97) -- beyond, SVI extrapolates and
a target there is the fit's own invention."""

import dataclasses
import math
from concurrent.futures import ThreadPoolExecutor
from datetime import date
from pathlib import Path
from types import SimpleNamespace

import pytest

from app import market_snapshot
from app import stochastic_vol as sv


def _slice(T, k_lo, k_hi):
    return {
        "ttm": T,
        "a": 0.02 * T,
        "b": 0.1,
        "rho": -0.6,
        "m": 0.0,
        "sigma": 0.2,
        "quotes": [(k_lo, 0.5, 1.0), (0.0, 0.5, 1.0), (k_hi, 0.5, 1.0)],
    }


def test_targets_stay_inside_each_slices_quoted_range():
    market = SimpleNamespace(
        spot=100.0,
        rate=0.03,
        dividend=0.01,
        svi_slices=[_slice(0.5, -0.30, 0.10), _slice(2.0, -0.40, 0.05)],
    )
    strikes, ttms, vols = sv.heston_targets(market)
    assert len(strikes) == len(ttms) == len(vols) > 0
    bounds = {0.5: (-0.30, 0.10), 2.0: (-0.40, 0.05)}
    for K, T in zip(strikes, ttms):
        forward = 100.0 * math.exp((0.03 - 0.01) * T)
        k = math.log(K / forward)
        lo, hi = bounds[T]
        assert lo - 1e-12 <= k <= hi + 1e-12
    # the call wing beyond +0.05 at 2 years is dropped, the puts kept
    assert sum(1 for T in ttms if T == 2.0) < len(sv.Z_POINTS)


def test_short_maturities_are_left_out():
    market = SimpleNamespace(
        spot=100.0,
        rate=0.0,
        dividend=0.0,
        svi_slices=[_slice(0.01, -0.5, 0.5), _slice(1.0, -0.5, 0.5)],
    )
    _, ttms, _ = sv.heston_targets(market)
    assert set(ttms) == {1.0}


def test_only_the_dupire_grids_slices_are_targets():
    """#119: Heston (and SLV on top of it) sees the local vol's surface, not
    the slices select_surface_slices left out for calendar arbitrage."""
    dropped = dict(_slice(1.0, -0.5, 0.5), in_surface=False, a=0.2)
    market = SimpleNamespace(
        spot=100.0,
        rate=0.0,
        dividend=0.0,
        svi_slices=[
            dict(_slice(0.5, -0.5, 0.5), in_surface=True),
            dropped,
            dict(_slice(2.0, -0.5, 0.5), in_surface=True),
        ],
    )
    _, ttms, _ = sv.heston_targets(market)
    assert set(ttms) == {0.5, 2.0}


# -- A fit that does not reprice its surface is refused (issue #146) ----------


def _market() -> market_snapshot.LocalVolMarket:
    K = [50.0 + 5.0 * i for i in range(21)]
    T = [0.1, 0.5, 1.0, 2.0]
    return market_snapshot.LocalVolMarket(
        ticker="TEST",
        valuation_date=date(2026, 10, 2),
        spot=100.0,
        dividend=0.0,
        K_grid=K,
        T_grid=T,
        sigma_loc_flat=[0.2 for _ in K for _ in T],
        svi_slices=[
            dict(ttm=t, a=0.03 * t, b=0.1 * t, rho=-0.6, m=0.0, sigma=0.1)
            for t in (0.1, 0.25, 0.5, 1.0, 2.0)
        ],
        rate=0.03,
    )


def _fit(iv_rmse: float) -> dict:
    """What the 2026-10-02 SPY snapshot gave: parameters on their bounds."""
    return dict(
        v0=1e-4,
        kappa=0.244,
        theta=1.81,
        xi=4.0,
        rho=0.99,
        iv_rmse=iv_rmse,
        iv_worst=0.331,
        n_quotes=19,
        n_maturities=3,
        feller=False,
    )


def test_a_fit_that_does_not_reprice_the_surface_is_refused(monkeypatch):
    def no_leverage(*args, **kwargs):
        raise AssertionError("no leverage is built on a refused Heston")

    monkeypatch.setattr(sv.qm, "calibrate_heston", lambda *a, **k: _fit(0.173))
    monkeypatch.setattr(sv.qm, "calibrate_slv_leverage_pde", no_leverage)
    sv._cache.clear()
    with pytest.raises(sv.CalibrationUnavailable) as refused:
        sv.calibrate(_market())
    message = str(refused.value)
    assert "17.3 vol points" in message
    assert "19 points on 3 maturities" in message
    # nothing was stored: the refusal is not a calibration
    assert sv._load(sv.store_key(_market())) is None


def test_the_limit_itself_is_accepted(monkeypatch):
    monkeypatch.setattr(sv.qm, "calibrate_heston", lambda *a, **k: _fit(sv.MAX_IV_RMSE))
    monkeypatch.setattr(sv, "SLV_PDE_STEPS_PER_YEAR", 50)
    sv._cache.clear()
    assert sv.calibrate(_market()).iv_rmse == sv.MAX_IV_RMSE


def test_a_poor_fit_stored_before_the_rule_is_refused_too(monkeypatch):
    monkeypatch.setattr(sv.qm, "calibrate_heston", lambda *a, **k: _fit(sv.MAX_IV_RMSE))
    monkeypatch.setattr(sv, "SLV_PDE_STEPS_PER_YEAR", 50)
    sv._cache.clear()
    accepted = sv.calibrate(_market())
    key = sv.store_key(_market())
    sv._save(key, dataclasses.replace(accepted, iv_rmse=0.15))
    sv._cache.clear()  # a new process: only the store is left

    def no_fit(*args, **kwargs):
        raise AssertionError("the stored fit is read, not redone")

    monkeypatch.setattr(sv.qm, "calibrate_heston", no_fit)
    with pytest.raises(sv.CalibrationUnavailable, match="15.0 vol points"):
        sv.calibrate(_market())


def test_the_leverage_is_calibrated_by_the_fokker_planck_pde(monkeypatch):
    """The leverage comes from the forward Fokker-Planck PDE at
    SLV_PDE_STEPS_PER_YEAR (#454), on its own spot and time grids, which are
    kept with it; every SLV price still runs at SLV_STEPS_PER_YEAR."""
    from app import pricing_service

    seen = {}

    def leverage(*args, **kwargs):
        seen.update(kwargs)
        return dict(
            K_grid=[90.0, 100.0, 110.0],
            T_grid=[0.0, 1.0],
            leverage_flat=[1.0, 1.0, 2.0, 2.0, 5.0, 5.0],
            clamped_mass=0.01,
            leverage_floor=1e-3,
            leverage_cap=5.0,
            method="pde",
        )

    monkeypatch.setattr(sv.qm, "calibrate_heston", lambda *a, **k: _fit(0.01))
    monkeypatch.setattr(sv.qm, "calibrate_slv_leverage_pde", leverage)
    fit = sv._calibrate(_market())
    assert seen["steps_per_year"] == sv.SLV_PDE_STEPS_PER_YEAR == 200
    # 400 spot cells, the leverage kept on every second node (#652)
    assert seen["x_intervals"] == sv.SLV_PDE_X_INTERVALS == 400
    # one corrector pass: the leverage second order in the step (#694)
    assert seen["corrector_iterations"] == sv.SLV_PDE_CORRECTOR_ITERATIONS == 1
    assert fit.leverage_K_grid == (90.0, 110.0)
    assert fit.leverage_flat == (1.0, 1.0, 5.0, 5.0)
    assert fit.leverage_T_grid == (0.0, 1.0)
    assert fit.leverage_method == "fokker_planck_pde"
    assert fit.leverage_clamped_share == 0.5  # the two points on the cap
    req = SimpleNamespace(steps_per_year=None)
    assert pricing_service._steps_per_year(req, "slv") == sv.SLV_STEPS_PER_YEAR


# -- A leverage that does not reprice the surface is refused (issue #881) -----


def _clamped(mass: float) -> sv.StochasticVol:
    return sv.StochasticVol(
        ticker="TEST",
        snapshot=date(2026, 10, 2),
        heston=dict(v0=0.04, kappa=4.0, theta=0.05, xi=2.4, rho=-0.7),
        iv_rmse=0.005,
        iv_worst=0.01,
        n_quotes=40,
        n_maturities=5,
        feller=False,
        leverage_flat=(1.0,) * 4,
        leverage_K_grid=(50.0, 150.0),
        leverage_T_grid=(0.0, 2.0),
        leverage_min=1.0,
        leverage_max=5.0,
        leverage_clamped_share=0.1,
        leverage_clamped_mass=mass,
        leverage_method="fokker_planck_pde",
        leverage_steps_per_year=200,
        seconds=0.0,
    )


def test_a_leverage_held_at_its_cap_is_refused_for_slv_and_not_for_heston(monkeypatch):
    monkeypatch.setattr(sv, "calibrate", lambda market: _clamped(0.0154))
    assert sv.calibrate(_market()).heston["xi"] == 2.4
    with pytest.raises(sv.CalibrationRefused) as refused:
        sv.calibrate_slv(_market())
    message = str(refused.value)
    assert "1.54% of the probability mass" in message and "0.50% accepted" in message
    assert "vol of vol" in message and "local_vol" in message


def test_the_clamped_mass_limit_itself_is_accepted(monkeypatch):
    fit = _clamped(sv.MAX_CLAMPED_MASS)
    monkeypatch.setattr(sv, "calibrate", lambda market: fit)
    assert sv.calibrate_slv(_market()) is fit


def test_the_limit_separates_the_leverages_that_reprice_the_surface():
    """SPY 2026-12-04 with the vol of vol raised, the table of #881: up to 2.2
    the three-year at-the-money put stays 3 bp of vol from the surface, at 2.4
    it is 73 away. The limit is between the two."""
    root = Path(__file__).resolve().parents[2]
    raw = {}
    for line in (
        (root / "benchmarks/data/slv_spy_2026-12-04.txt").read_text().splitlines()
    ):
        key, _, rest = line.partition(" ")
        if key not in ("#", "ticker", "snapshot", "slice"):
            raw[key] = [float(x) for x in rest.split()]
    heston = dict(zip(sv.HESTON_KEYS, raw["heston"]))

    def mass(xi):
        return sv.qm.calibrate_slv_leverage_pde(
            raw["spot"][0],
            raw["rate"][0],
            raw["dividend"][0],
            {**heston, "xi": xi},
            raw["K_grid"],
            raw["T_grid"],
            raw["sigma_loc"],
            forward_times=raw["curve_times"],
            forwards=raw["curve_forwards"],
            forward_dfs=raw["curve_dfs"],
            # Production's grid: the mass at the cap depends on it.
            steps_per_year=sv.SLV_PDE_STEPS_PER_YEAR,
            x_intervals=sv.SLV_PDE_X_INTERVALS,
            x_concentration=sv.SLV_PDE_X_CONCENTRATION,
            corrector_iterations=sv.SLV_PDE_CORRECTOR_ITERATIONS,
        )["clamped_mass"]

    with ThreadPoolExecutor(2) as pool:
        reprices, does_not = pool.map(mass, (2.2, 2.4))
    assert reprices <= sv.MAX_CLAMPED_MASS < does_not


def test_the_kept_spot_nodes_are_the_coarser_grids():
    """The 400-cell PDE grid nests the 200-cell one (#652): keeping every
    second node of the finer solve gives the coarser grid's nodes, with the
    finer solve's leverage on them, and the last node is always kept."""
    lev = dict(
        K_grid=[1.0, 2.0, 3.0, 4.0],
        T_grid=[0.0, 0.5],
        leverage_flat=[10.0, 11.0, 20.0, 21.0, 30.0, 31.0, 40.0, 41.0],
    )
    kept = sv.keep_every_nth_spot(lev, 2)
    assert kept["K_grid"] == [1.0, 3.0, 4.0]
    assert kept["leverage_flat"] == [10.0, 11.0, 30.0, 31.0, 40.0, 41.0]
    assert sv.keep_every_nth_spot(lev, 1) is lev


@pytest.mark.skipif(
    not hasattr(sv.qm, "calibrate_slv_leverage_pde"), reason="needs the PDE calibration"
)
def test_the_finer_pde_grid_nests_the_coarser_one():
    """What keep_every_nth_spot relies on, on the real solver: the 400-cell
    grid's even nodes are the 200-cell grid's. The time grids need not be
    equal: a finer spot grid may split steps that its diffusion number makes
    too long (max_diffusion_number, #678; here 104 steps against 187), but
    they share the horizon, and on this market every coarse step end is a
    fine one."""
    m = _market()
    h = dict(v0=0.04, kappa=2.0, theta=0.04, xi=0.5, rho=-0.7)
    args = (m.spot, m.rate, m.dividend, h, m.K_grid, m.T_grid, m.sigma_loc_flat)
    coarse = sv.qm.calibrate_slv_leverage_pde(*args, steps_per_year=50, x_intervals=200)
    fine = sv.qm.calibrate_slv_leverage_pde(*args, steps_per_year=50, x_intervals=400)
    kept = sv.keep_every_nth_spot(fine, 2)
    assert kept["K_grid"] == pytest.approx(coarse["K_grid"], rel=1e-12)
    assert fine["T_grid"][-1] == coarse["T_grid"][-1]
    assert set(coarse["T_grid"]) <= set(fine["T_grid"])


# -- No target past the last expiry with a market forward (issue #671) --------


def _curve_market(last_expiry):
    """SPY's case: the surface (^SPX's quotes carried onto SPY) runs to four
    years, SPY's own forwards stop at `last_expiry`."""
    from app import chain_iv

    curve = None
    if last_expiry is not None:
        times = (0.5, 1.0, last_expiry)
        curve = chain_iv.MarketCurve(
            times, tuple(100.0 * math.exp(0.02 * t) for t in times), ()
        )
    return SimpleNamespace(
        ticker="SPY",
        valuation_date=date(2026, 12, 14),
        spot=100.0,
        rate=0.03,
        dividend=0.01,
        svi_slices=[_slice(t, -0.5, 0.5) for t in (0.5, 1.0, 2.0047, 3.021, 4.018)],
        curve=curve,
    )


def test_slices_past_the_last_market_forward_are_not_targets():
    market = _curve_market(2.1014)
    _, ttms, _ = sv.heston_targets(market)
    assert set(ttms) == {0.5, 1.0, 2.0047}
    assert sv.forward_horizon(market) == 2.1014
    assert sv.slices_past_horizon(market) == [3.021, 4.018]
    assert sv.fit_horizon(market) == 2.1014


def test_the_horizon_is_said_in_a_warning():
    warning = sv.horizon_warning(_curve_market(2.1014), "slv")
    assert warning["code"] == "heston_fit_beyond_last_expiry"
    assert warning["severity"] == "warning"
    message = warning["message"]
    assert "model='slv'" in message
    assert "2.10y" in message and "2029-01-19" in message
    assert "3.02y, 4.02y" in message


def test_a_slice_on_the_last_expiry_is_kept():
    """An AM-settled ^SPX slice half a day from SPY's PM expiry is on it."""
    market = _curve_market(3.021 - 0.25 / 365.0)
    _, ttms, _ = sv.heston_targets(market)
    assert 3.021 in ttms and 4.018 not in ttms
    assert sv.slices_past_horizon(market) == [4.018]


def test_nothing_is_dropped_or_said_within_the_forwards():
    market = _curve_market(5.0)
    _, ttms, _ = sv.heston_targets(market)
    assert set(ttms) == {0.5, 1.0, 2.0047, 3.021, 4.018}
    assert sv.slices_past_horizon(market) == []
    assert sv.fit_horizon(market) is None
    assert sv.horizon_warning(market, "heston") is None


def test_a_curve_continued_on_the_index_keeps_the_fit_on_the_listed_expiries():
    """#684: SPY's curve runs to ^SPX's last expiry, the Heston fit stays on
    SPY's own listed expiries (the maintainer's choice of 2026-12-16)."""
    from app import chain_iv

    market = _curve_market(4.018)
    market.extension = chain_iv.ProxyExtension(
        proxy="^SPX",
        anchor=2.1014,
        ttms=(3.021, 4.018),
        basis=0.0,
        expense_ratio=0.000945,
    )
    _, ttms, _ = sv.heston_targets(market)
    assert set(ttms) == {0.5, 1.0, 2.0047}
    assert sv.forward_horizon(market) == 2.1014
    assert sv.fit_horizon(market) == 2.1014
    message = sv.horizon_warning(market, "slv")["message"]
    assert "3.02y, 4.02y" in message and "^SPX" in message
    assert "held flat" not in message


def test_legacy_has_no_forward_horizon():
    """Under legacy the market has no forward curve: every slice is fitted."""
    market = _curve_market(None)
    assert sv.forward_horizon(market) is None
    _, ttms, _ = sv.heston_targets(market)
    assert 4.018 in ttms
    assert sv.horizon_warning(market, "heston") is None


def test_too_few_maturities_within_the_horizon_says_why(monkeypatch):
    """Dropping the long slices can leave one maturity: the refusal names
    the horizon, so the reason is not read as a thin surface."""
    market = _market()
    from app import chain_iv

    market.curve = chain_iv.MarketCurve((0.2,), (100.0,), ())
    market.svi_slices = [
        dict(ttm=t, a=0.03 * t, b=0.1 * t, rho=-0.6, m=0.0, sigma=0.1)
        for t in (0.1, 1.0, 2.0)
    ]
    monkeypatch.setattr(sv.qm, "calibrate_heston", lambda *a, **k: _fit(0.01))
    with pytest.raises(sv.CalibrationUnavailable) as refused:
        sv._calibrate(market)
    assert "within the last expiry with a market forward (0.20y)" in str(refused.value)


def test_the_response_carries_the_fits_horizon():
    """The calibration block of a Heston or SLV price says the horizon when
    slices were left out, and nothing when the fit saw the whole surface."""
    from app import pricing_service
    from app.schemas import HestonFit

    fit = SimpleNamespace(
        seconds=1.0,
        heston=dict(v0=0.04, kappa=2.0, theta=0.04, xi=0.5, rho=-0.7),
        iv_rmse=0.005,
        iv_worst=0.01,
        n_quotes=24,
        n_maturities=3,
        feller=True,
    )
    short = pricing_service._calibration_of(_curve_market(2.1014), fit, "heston")
    assert HestonFit(**short["heston"]).horizon == 2.1014
    whole = pricing_service._calibration_of(_curve_market(5.0), fit, "heston")
    assert HestonFit(**whole["heston"]).horizon is None


# -- The fit does not read the horizon's flat (r, q) (#719) -------------------


@pytest.mark.parametrize("rate, dividend", [(0.05, 0.03), (0.045, 0.0), (0.0, 0.0)])
def test_the_heston_fit_does_not_depend_on_the_flat_rate_and_dividend(rate, dividend):
    """store_key leaves the flat (r, q) at the product's horizon out on a
    curve, so that one calibration serves every horizon: the fit reads them
    only through the forward its strikes sit at and the discount, and its
    residuals (model - market) / vega are homogeneous in both, so the
    implied vols are a function of K / F alone. A discount moved with the
    carry held (#719's change of the flat rate), the carry moved, none:
    the same fit to the optimiser's stopping point (measured 2e-7
    relative on kappa and v0; no paper bounds it, the tolerance is five
    times that)."""
    import quantmodeling as qm

    slices = [_slice(t, -0.4, 0.3) for t in (0.25, 0.5, 1.0, 2.0)]
    fits = []
    for r, q in ((0.03, 0.01), (rate, dividend)):
        market = SimpleNamespace(spot=100.0, rate=r, dividend=q, svi_slices=slices)
        strikes, ttms, vols = sv.heston_targets(market)
        fits.append(qm.calibrate_heston(strikes, ttms, vols, 100.0, r, q))
    for key in sv.HESTON_KEYS:
        assert float(fits[1][key]) == pytest.approx(float(fits[0][key]), rel=1e-6)
    assert float(fits[1]["iv_rmse"]) == pytest.approx(
        float(fits[0]["iv_rmse"]), abs=1e-9
    )
