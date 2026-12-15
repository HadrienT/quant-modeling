"""The Heston fit's targets (stochastic_vol.heston_targets): read off the SVI
slices only where each slice was quoted (#97) -- beyond, SVI extrapolates and
a target there is the fit's own invention."""

import dataclasses
import math
from datetime import date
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
    assert fit.leverage_K_grid == (90.0, 110.0)
    assert fit.leverage_flat == (1.0, 1.0, 5.0, 5.0)
    assert fit.leverage_T_grid == (0.0, 1.0)
    assert fit.leverage_method == "fokker_planck_pde"
    assert fit.leverage_clamped_share == 0.5  # the two points on the cap
    req = SimpleNamespace(steps_per_year=None)
    assert pricing_service._steps_per_year(req, "slv") == sv.SLV_STEPS_PER_YEAR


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
    grid's even nodes are the 200-cell grid's, and the time grids agree."""
    m = _market()
    h = dict(v0=0.04, kappa=2.0, theta=0.04, xi=0.5, rho=-0.7)
    args = (m.spot, m.rate, m.dividend, h, m.K_grid, m.T_grid, m.sigma_loc_flat)
    coarse = sv.qm.calibrate_slv_leverage_pde(*args, steps_per_year=50, x_intervals=200)
    fine = sv.qm.calibrate_slv_leverage_pde(*args, steps_per_year=50, x_intervals=400)
    kept = sv.keep_every_nth_spot(fine, 2)
    assert kept["K_grid"] == pytest.approx(coarse["K_grid"], rel=1e-12)
    assert fine["T_grid"] == coarse["T_grid"]
