"""Heston's greeks at the price's time step (issue #888). The adjoint run steps
the variance by full-truncation Euler, far more biased than the price's QE where
Feller fails: at 64 steps a year the risk of a capped cliquet to the long-run
variance had the wrong sign and its delta was 5.7 % low.

The reference values are bumps of a one-dimensional integral that shares no code
with the library (the Heston validation file, section `greeks`), on the same
frozen market: SPY, 2026-12-04, 2 kappa theta / xi^2 = 0.18."""

from datetime import date
from pathlib import Path
from types import SimpleNamespace

import pytest

from app import chain_iv, market_snapshot
from app import pricing_service as ps
from app.schemas import ScriptedProductRequest

FROZEN = Path(__file__).resolve().parents[2] / "benchmarks/data/slv_spy_2026-12-04.txt"
TODAY = date(2026, 12, 4)
#: Per unit of each parameter, notional 1,000; delta per 100 % of the spot.
EXACT = {"delta": 161.26, "theta": -25.88, "kappa": -0.547, "xi": 4.080, "rho": -31.44}


def frozen_spy():
    raw, slices = {}, []
    for line in FROZEN.read_text().splitlines():
        key, _, rest = line.partition(" ")
        if key in ("#", "ticker", "snapshot"):
            continue
        values = [float(x) for x in rest.split()]
        slices.append(values) if key == "slice" else raw.update({key: values})
    rate, dividend = raw["rate"][0], raw["dividend"][0]
    market = market_snapshot.LocalVolMarket(
        ticker="SPY",
        valuation_date=TODAY,
        spot=raw["spot"][0],
        dividend=dividend,
        rate=rate,
        K_grid=raw["K_grid"],
        T_grid=raw["T_grid"],
        sigma_loc_flat=raw["sigma_loc"],
        svi_slices=[
            dict(
                zip(("ttm", "a", "b", "rho", "m", "sigma"), x[:6]),
                quotes=[(x[6],), (x[7],)],
            )
            for x in slices
        ],
        curve=chain_iv.MarketCurve(
            *(tuple(raw[f"curve_{k}"]) for k in ("times", "forwards", "dfs"))
        ),
        carry=chain_iv.MarketCarry(
            horizon=1.0,
            market_rate=rate,
            carry=rate - dividend,
            rate=rate,
            dividend=dividend,
            typed=False,
            interest=1.0,
        ),
        surface_model="essvi",
        option_data="chain_iv",
    )
    return market


@pytest.fixture
def spy(monkeypatch):
    market = frozen_spy()
    monkeypatch.setenv("QM_OPTION_DATA", "chain_iv")
    monkeypatch.setenv("QM_VOL_SURFACE", "essvi")
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a, **k: market)
    monkeypatch.setattr(market_snapshot, "snapshot_date", lambda *a, **k: TODAY)
    return market


def _cliquet(**kw):
    return ps.price_scripted_product(
        ScriptedProductRequest(
            product="cliquet",
            ticker="SPY",
            model="heston",
            valuation_date=TODAY,
            greeks_method="aad",
            seed=1,
            device="cpu",
            **kw,
        )
    )


def _codes(r):
    return [w.code for w in r.warnings]


def test_the_capped_cliquets_greeks_are_the_exact_ones(spy):
    r = _cliquet()
    risk = {x.label: x.value for x in r.risks}
    # One seed's noise is about 1 on the delta, 2.4 on theta, 0.04 on kappa,
    # 0.06 on xi and 0.14 on rho. At 64 Euler steps: 152, +20, +0.02, 1.2, -29.6.
    assert risk["spot"] * spy.spot == pytest.approx(EXACT["delta"], abs=4.0)
    assert risk["theta"] == pytest.approx(EXACT["theta"], abs=10.0)
    assert risk["kappa"] == pytest.approx(EXACT["kappa"], abs=0.15)
    assert risk["xi"] == pytest.approx(EXACT["xi"], rel=0.10)
    assert risk["rho"] == pytest.approx(EXACT["rho"], abs=1.0)
    assert "heston_greeks_time_step" not in _codes(r)


def test_a_step_too_long_for_euler_is_said(spy):
    # Asked for 64 steps a year, every run takes them: the delta is biased,
    # and the two runs' prices, 2.4 % apart, show it.
    r = _cliquet(steps_per_year=64)
    assert "heston_greeks_time_step" in _codes(r)


def test_a_step_asked_for_is_said_where_no_price_can_show_it():
    # A smoothed greeks run (one-touch, knock-outs) has no price beside it.
    [note] = ps._coarse_step_note(64)
    assert note["code"] == "heston_greeks_time_step" and "64" in note["message"]
    assert ps._coarse_step_note(None) == ps._coarse_step_note(504) == []


def test_a_one_touchs_response_carries_that_note(spy):
    def codes(steps):
        r = ps.price_scripted_product(
            ScriptedProductRequest(
                product="one-touch",
                ticker="SPY",
                model="heston",
                valuation_date=TODAY,
                greeks_method="aad",
                maturity=0.25,
                n_paths=2_000,
                seed=1,
                device="cpu",
                steps_per_year=steps,
            )
        )
        return _codes(r)

    assert "heston_greeks_time_step" in codes(64)
    assert "heston_greeks_time_step" not in codes(None)


def _run(npv_risks, calls=None, se=0.01):
    def run(greeks_method, second_order, scheme, **over):
        if calls is not None:
            calls.append((greeks_method, over))
        npv = npv_risks if greeks_method == "aad" else 10.0
        return {"npv": npv, "mc_std_error": se, "greeks": {}, "warnings": []}

    return run


STEPS = {"variance_bump_scheme": "qe"}


@pytest.mark.parametrize(
    "npv, se, said",
    [
        (10.3, 0.01, True),
        (9.7, 0.01, True),
        (10.05, 0.001, False),  # beyond the noise, within 1 % of the price
        (10.3, 0.2, False),  # within the noise
        (float("nan"), 0.01, False),
    ],
)
def test_the_warning_needs_a_gap_beyond_noise_and_worth_saying(npv, se, said):
    r = ps._qe_price_euler_risks(_run(npv, se=se), "aad", False, risk_steps=STEPS)
    assert [w["code"] for w in r["warnings"]] == ["heston_greeks_time_step"] * said


def test_the_steps_of_a_risk_run():
    default = SimpleNamespace(steps_per_year=None)
    steps = ps._risk_run_steps(default, "heston", 64)
    assert steps == {
        "steps_per_year": 504,
        "variance_bump_scheme": "qe",
        "variance_bump_steps_per_year": 128,
        "exercise_steps_per_year": 64,
    }
    # a short life's finer price step: never past the adjoint's
    short = ps._risk_run_steps(default, "heston", 325)
    assert short["variance_bump_steps_per_year"] == 504
    # a request's own step holds for every run
    asked = SimpleNamespace(steps_per_year=100)
    assert ps._risk_run_steps(asked, "heston", 100) == STEPS
    # SLV's two runs share the step its leverage was calibrated on
    assert ps._risk_run_steps(default, "slv", 504) == STEPS

    calls = []
    ps._qe_price_euler_risks(_run(10.0, calls), "aad", False, risk_steps=steps)
    (_, price), (_, risks) = calls
    assert price == {"return_exercise_rule": True}
    assert steps.items() <= risks.items()


def test_slvs_bumped_prices_step_by_qe_and_its_steps_are_the_prices(spy, monkeypatch):
    # Issue #908: the risks run takes QE for its bumps, and nothing else of it
    # moves; the leverage does not matter here, so none is calibrated.
    from app import stochastic_vol

    fit = SimpleNamespace(
        heston=dict(v0=0.04, kappa=4.5, theta=0.054, xi=1.6, rho=-0.75),
        leverage_flat=(1.0,) * 4,
        leverage_K_grid=(100.0, 2000.0),
        leverage_T_grid=(0.0, 4.0),
        horizon=None,
        seconds=0.0,
        iv_rmse=0.0,
        iv_worst=0.0,
        n_quotes=1,
        n_maturities=2,
        feller=False,
        leverage_min=1.0,
        leverage_max=1.0,
        leverage_clamped_share=0.0,
        leverage_clamped_mass=0.0,
        leverage_method="fokker_planck_pde",
        leverage_steps_per_year=200,
    )
    monkeypatch.setattr(stochastic_vol, "calibrate_slv", lambda m: fit)
    calls = []
    price_script = ps.qm.price_script

    def spied(*a, **k):
        calls.append(k)
        return price_script(*a, **k)

    monkeypatch.setattr(ps.qm, "price_script", spied)
    r = ps.price_scripted_product(
        ScriptedProductRequest(
            product="cliquet",
            ticker="SPY",
            model="slv",
            valuation_date=TODAY,
            greeks_method="aad",
            n_paths=1_000,
            steps_per_year=64,
            device="cpu",
        )
    )
    price, risks = calls
    assert risks["variance_scheme"] == "euler"
    assert risks["variance_bump_scheme"] == "qe"
    assert "variance_bump_steps_per_year" not in risks
    assert "heston_greeks_time_step" not in _codes(r)
