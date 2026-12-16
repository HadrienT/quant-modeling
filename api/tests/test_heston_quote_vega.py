"""Vega by quoted option under Heston (issue #653): the parameter risks
chained through calibrate_heston by the implicit function theorem
(heston_calibration_sensitivity.py, heston_quote_vega.py), on a synthetic
surface generated from known Heston parameters plus noise. No database: the
native module prices for real.

Every tolerance below is our own measurement (2026-12-15), stated where it
is used; no paper covers this map.
"""

import math
from datetime import date
from types import SimpleNamespace

import numpy as np
import pytest
import quantmodeling as qm

from app import heston_quote_vega, stochastic_vol
from app.heston_calibration_sensitivity import (
    HESTON_KEYS,
    _black,
    calibration_sensitivity,
)
from app.schemas import RiskEntry, ScriptedProductRequest

SPOT, RATE, DIV = 100.0, 0.03, 0.01
#: Above Feller (2 kappa theta / xi^2 = 1.67): the parameter risks are the
#: adjoint's.
TRUE = dict(v0=0.04, kappa=1.5, theta=0.05, xi=0.3, rho=-0.7)
EXPIRIES = (0.25, 0.5, 1.0, 1.5, 2.0, 3.0)
Z_POINTS = (-2.0, -1.5, -1.0, -0.5, 0.0, 0.5, 1.0, 1.5)  # stochastic_vol's
NOISE = 0.003  # vol points of noise on each quote


def _forward(T):
    return SPOT * np.exp((RATE - DIV) * T)


def _surface(params=TRUE, noise=NOISE, seed=7):
    """(strikes, ttms, vols): Heston's implied vols at stochastic_vol's
    moneynesses, plus Gaussian noise."""
    strikes, ttms = [], []
    for T in EXPIRIES:
        for z in Z_POINTS:
            strikes.append(_forward(T) * math.exp(z * 0.2 * math.sqrt(T)))
            ttms.append(T)
    errors = qm.heston_iv_errors(
        strikes, ttms, [0.2] * len(strikes), SPOT, RATE, DIV, params
    )["iv_errors"]
    vols = np.array(errors) + 0.2
    vols += np.random.default_rng(seed).normal(0.0, noise, len(vols))
    return strikes, ttms, vols


def _fit(strikes, ttms, vols):
    f = qm.calibrate_heston(strikes, ttms, list(vols), SPOT, RATE, DIV)
    return {k: float(f[k]) for k in HESTON_KEYS}


@pytest.fixture(scope="module")
def surface():
    strikes, ttms, vols = _surface()
    heston = _fit(strikes, ttms, vols)
    sens = calibration_sensitivity(strikes, ttms, vols, SPOT, RATE, DIV, heston)
    return SimpleNamespace(
        strikes=strikes, ttms=ttms, vols=vols, heston=heston, sens=sens
    )


def test_dp_dq_is_the_recalibration(surface):
    # The map against calibrate_heston rerun with one quote (or all) moved
    # 0.2 vol point each way. Measured: within 5.6e-4 of the largest entry
    # of each column (4e-5 to 9e-5 but on quote 5, a quarter-year wing: the
    # central difference's own truncation at 0.2 vol point); 2e-3 accepted.
    s = surface
    h = 0.002
    for j in (5, 20, 37, "all"):
        up, down = s.vols.copy(), s.vols.copy()
        if j == "all":
            up += h
            down -= h
        else:
            up[j] += h
            down[j] -= h
        pu, pd = _fit(s.strikes, s.ttms, up), _fit(s.strikes, s.ttms, down)
        bumped = np.array([(pu[k] - pd[k]) / (2 * h) for k in HESTON_KEYS])
        ift = s.sens.dp_dq.sum(axis=1) if j == "all" else s.sens.dp_dq[:, j]
        scale = np.abs(bumped).max()
        assert np.abs(ift - bumped).max() < 2e-3 * scale, (j, ift, bumped)


def test_the_residuals_curvature_is_kept(surface):
    # Gauss-Newton's J^T J drops sum_j r_j d2r_j/dp2. Heston's kappa / xi
    # valley is flat, so even 0.3 vol point residuals move dp/dq: measured
    # 5 % of the largest entry here (and 10-15 % on SPY's quote vegas).
    s = surface
    gn = calibration_sensitivity(
        s.strikes, s.ttms, s.vols, SPOT, RATE, DIV, s.heston, gauss_newton=True
    )
    assert np.abs(gn.dp_dq - s.sens.dp_dq).max() > 0.02 * np.abs(s.sens.dp_dq).max()


def test_a_parameter_on_its_bound_is_frozen(surface):
    s = surface
    at_bound = dict(s.heston, kappa=0.05)  # calibrate_heston's lower bound
    out = calibration_sensitivity(s.strikes, s.ttms, s.vols, SPOT, RATE, DIV, at_bound)
    assert out.frozen == ("kappa",)
    assert not out.dp_dq[1].any()


def _model_vol(price, K, T):
    lo, hi = 1e-3, 3.0
    for _ in range(100):
        mid = 0.5 * (lo + hi)
        if _black(_forward(T), K, T, mid, math.exp(-RATE * T))[0] < price:
            lo = mid
        else:
            hi = mid
    return 0.5 * (lo + hi)


CALLS = [(90.0, 0.5), (100.0, 1.0), (110.0, 2.0), (100.0, 0.25), (95.0, 3.0)]


@pytest.mark.parametrize("strike,maturity", CALLS)
def test_a_calls_quote_vegas_sum_to_its_black_scholes_vega(surface, strike, maturity):
    # A European call under the calibrated Heston, its parameter risks from
    # the closed form (deterministic). Moving every quote by one vol point
    # moves the call's own implied vol by about one point -- not exactly:
    # Heston cannot follow a parallel shift of its own surface. Measured:
    # the sum is 0.987 to 1.000 of the call's Black-Scholes vega here (worst
    # the one-year at-the-money call), 0.967 to 1.003 on a surface of vol of
    # vol 0.5; 4 % accepted.
    s = surface
    cf = qm.heston_closed_form_on_curve(
        "call", SPOT, RATE, DIV, s.heston, strike, maturity
    )
    vegas = np.array(heston_quote_vega.quote_vegas(cf["heston"], s.sens.dp_dq))
    sigma = _model_vol(cf["price"], strike, maturity)
    bs = _black(_forward(maturity), strike, maturity, sigma, math.exp(-RATE * maturity))
    assert vegas.sum() == pytest.approx(bs[1], rel=0.04)

    # Concentration: five parameters shared by the whole surface spread a
    # call's vega over every maturity (the one-year at-the-money call's
    # splits evenly), but where it sits follows the call. Measured: the
    # |vega|-weighted log-moneyness lies within 0.035 of the call's own; the
    # short calls (<= 6 months) carry 74 to 102 % of their vega on the
    # maturities up to 6 months, the long ones (>= 2 years) 87 to 107 % on
    # those from 18 months (the rest offsets).
    ttms = np.array(s.ttms)
    k = np.log(np.array(s.strikes) / _forward(ttms))
    w = np.abs(vegas) / np.abs(vegas).sum()
    assert abs((w * k).sum() - math.log(strike / _forward(maturity))) < 0.07
    if maturity <= 0.5:
        assert vegas[ttms <= 0.5].sum() > 0.6 * vegas.sum()
    if maturity >= 2.0:
        assert vegas[ttms >= 1.5].sum() > 0.7 * vegas.sum()


ASIAN = (
    "2026-09-14\n    acc = spot()\n    n = 1\n\n"
    "schedule(2026-10-12, 2027-09-13, 1M, TARGET, MF)\n"
    "    acc = acc + spot()\n    n = n + 1\n\n"
    "2027-09-13\n    pays max(acc / n - 100, 0)\n"
)
BATCHES, PATHS = 8, 8192


def _asian(heston, b, aad=False):
    return qm.price_script(
        ASIAN,
        SPOT,
        RATE,
        DIV,
        0.2,
        "2026-09-11",
        n_paths=PATHS,
        seed=11 + b,
        model="heston",
        heston=heston,
        steps_per_year=52,
        device="cpu",
        threads=4,
        greeks_method="aad" if aad else "none",
    )


def _mean_se(x):
    x = np.asarray(x)
    return x.mean(), x.std(ddof=1) / math.sqrt(len(x))


def test_the_quote_vegas_are_recalibrate_and_reprice(surface):
    # An arithmetic Asian call by Monte Carlo, its quote vegas from the
    # adjoint parameter risks of 8 seeds, against bumping one quote (or all)
    # by one vol point each way, recalibrating and repricing on the same
    # seeds. Paired per seed, the difference's own standard error holds
    # both Monte-Carlo errors. On top of it, the central difference's
    # truncation at one vol point: measured as up to 1.5 % on the
    # parameters' moves (kappa, against 0.2 vol point); 2.5 % of the value
    # accepted. Measured here: -0.00021 +- 0.00014 on 0.0179 for the
    # largest quote, -0.00010 +- 0.00013 on 0.0099, +0.00002 +- 0.00002 on
    # 0.2091 for all of them.
    s = surface
    runs = [_asian(s.heston, b, aad=True) for b in range(BATCHES)]
    vegas = (
        np.array(
            [
                heston_quote_vega.quote_vegas(
                    {e["label"]: e["value"] for e in r["risks"]}, s.sens.dp_dq
                )
                for r in runs
            ]
        )
        * 0.01
    )
    largest = int(np.argmax(np.abs(vegas.mean(axis=0))))
    for j in (largest, 20, "all"):
        up, down = s.vols.copy(), s.vols.copy()
        if j == "all":
            up += 0.01
            down -= 0.01
        else:
            up[j] += 0.01
            down[j] -= 0.01
        pu, pd = _fit(s.strikes, s.ttms, up), _fit(s.strikes, s.ttms, down)
        bumped = np.array(
            [(_asian(pu, b)["npv"] - _asian(pd, b)["npv"]) / 2 for b in range(BATCHES)]
        )
        ift = vegas.sum(axis=1) if j == "all" else vegas[:, j]
        diff, diff_se = _mean_se(ift - bumped)
        value = bumped.mean()
        assert abs(value) > 5 * _mean_se(bumped)[1]  # a vega, not noise
        assert abs(diff) <= 3 * diff_se + 0.025 * abs(value), (j, diff, diff_se, value)


def test_the_route_answers_per_quote_per_vol_point(surface, monkeypatch):
    # heston_market_vega's assembly: one row per target, vega per vol point,
    # the error the batches' dispersion, the model and what it is not.
    s = surface
    market = SimpleNamespace(
        ticker="TEST",
        valuation_date=date(2026, 9, 11),
        spot=SPOT,
        rate=RATE,
        dividend=DIV,
    )
    monkeypatch.setattr(
        stochastic_vol, "calibrate", lambda m: SimpleNamespace(heston=s.heston)
    )
    monkeypatch.setattr(
        stochastic_vol,
        "heston_targets",
        lambda m: (s.strikes, s.ttms, list(s.vols)),
    )
    seen = []

    def price(req):
        seen.append(req)
        risks = {k: 10.0 + req.seed for k in HESTON_KEYS}
        return SimpleNamespace(
            npv=5.0 + 0.01 * req.seed,
            risks=[
                RiskEntry(label=k, value=v, std_error=0.1) for k, v in risks.items()
            ],
            device="cpu",
            warnings=[],
        )

    from app import pricing_service

    monkeypatch.setattr(pricing_service, "price_scripted_product", price)
    req = ScriptedProductRequest(
        product="european-call", ticker="TEST", n_paths=80_000, seed=3, model="heston"
    )
    out = heston_quote_vega.heston_market_vega(req, market, None)
    assert out.model == "heston" and len(out.quotes) == len(s.vols)
    assert [r.seed for r in seen] == [3 + b for b in range(heston_quote_vega.BATCHES)]
    assert all(r.n_paths == 10_000 and r.greeks_method == "aad" for r in seen)
    per_batch = (
        np.array(
            [
                heston_quote_vega.quote_vegas(
                    {k: 10.0 + r.seed for k in HESTON_KEYS}, s.sens.dp_dq
                )
                for r in seen
            ]
        )
        * 0.01
    )
    for j, row in enumerate(out.quotes):
        mean, se = _mean_se(per_batch[:, j])
        assert row.vega == pytest.approx(mean, rel=1e-6)
        assert row.std_error == pytest.approx(se, rel=1e-6)
        assert row.log_moneyness == pytest.approx(
            math.log(s.strikes[j] / _forward(s.ttms[j]))
        )
    assert out.total_vega == pytest.approx(per_batch.sum(axis=1).mean(), rel=1e-6)
    assert any("fitted to" in n for n in out.notes)


def test_edited_heston_parameters_are_refused():
    req = ScriptedProductRequest(
        product="european-call",
        ticker="TEST",
        model="heston",
        model_overrides={"heston": {"xi": 0.5}},
    )
    with pytest.raises(ValueError, match="model_overrides"):
        heston_quote_vega.heston_market_vega(req, None, None)
