"""The library's analytic variance and volatility swap engines through the
bindings (issues 506 and 573): the seasoned inputs (realised sum of squares,
last fixing, annualisation) and the Heston, Bates and Merton engines.

These need a wheel built with those bindings (`realised_sum_sq` and the
`price_*_swap_*_analytic` functions)."""

import math

import pytest
import quantmodeling as qm

from app import pricing_service as ps

S, R, Q, VOL = 100.0, 0.04, 0.01, 0.25


def _bs_conditional(dates, realised, last, A, spot=S):
    """E[A (R + (c + X_1)^2 + sum X_i^2)], X_i ~ N(mu dt, sigma^2 dt), c =
    ln(spot / last): the seasoned swap's fair variance in closed form."""
    mu = R - Q - 0.5 * VOL * VOL
    c = math.log(spot / last)
    total, prev = realised + c * c + 2.0 * c * mu * dates[0], 0.0
    for t in dates:
        dt = t - prev
        total += VOL * VOL * dt + mu * mu * dt * dt
        prev = t
    return A * total


def test_a_seasoned_variance_swap_is_its_conditional_expectation():
    dates = [0.05, 0.13, 0.21, 0.3]
    realised, last, A = 0.0123, 96.0, 252.0 / 12
    N, K = 10_000.0, 0.2
    npv = ps._variance_swap_engine_npv(N, K, S, R, Q, VOL, dates, realised, last, A)
    exact = (
        N
        * math.exp(-R * dates[-1])
        * (_bs_conditional(dates, realised, last, A) - K * K)
    )
    assert npv == pytest.approx(exact, rel=1e-12)
    # the realised part moves the price one for one, annualised
    more = ps._variance_swap_engine_npv(
        N, K, S, R, Q, VOL, dates, realised + 0.001, last, A
    )
    assert more - npv == pytest.approx(
        N * math.exp(-R * dates[-1]) * A * 0.001, rel=1e-9
    )


def test_a_seasoned_swap_needs_its_annualisation():
    inp = qm.VarianceSwapBSInput()
    inp.spot, inp.rate, inp.dividend, inp.vol = S, R, Q, VOL
    inp.maturity, inp.strike_var, inp.notional = 0.5, 0.04, 100.0
    inp.observation_dates = [0.25, 0.5]
    inp.realised_sum_sq = 0.01
    with pytest.raises(Exception, match="annualisation"):
        qm.price_variance_swap_bs_analytic(inp)


def test_the_heston_and_merton_engines_price_the_continuous_strikes():
    h = qm.RealisedVarianceHestonInput()
    h.spot, h.rate, h.dividend = S, R, Q
    h.v0, h.kappa, h.theta, h.xi, h.rho = 0.05, 2.0, 0.04, 0.5, -0.7
    h.maturity, h.strike, h.notional = 1.0, 0.0, 1.0
    fair = qm.price_variance_swap_heston_analytic(h)["npv"] / math.exp(-R)
    assert fair == pytest.approx(0.04 + 0.01 * (1 - math.exp(-2.0)) / 2.0, rel=1e-14)
    vol = qm.price_volatility_swap_heston_analytic(h)["npv"] / math.exp(-R)
    assert 0.9 * math.sqrt(fair) < vol < math.sqrt(fair)  # Jensen
    m = qm.RealisedVarianceMertonInput()
    m.spot, m.rate, m.dividend, m.vol = S, R, Q, 0.2
    m.jump_intensity, m.jump_mean, m.jump_vol = 0.5, -0.1, 0.15
    m.maturity, m.strike, m.notional = 1.0, 0.0, 1.0
    fair = qm.price_variance_swap_merton_analytic(m)["npv"] / math.exp(-R)
    assert fair == pytest.approx(0.04 + 0.5 * (0.01 + 0.0225), rel=1e-14)
    # a volatility swap with every variance known is its root
    b = qm.VolatilitySwapBSInput()
    b.spot, b.rate, b.dividend, b.vol = S, R, Q, VOL
    b.maturity, b.strike_vol, b.notional = 0.5, 0.0, 1.0
    b.realised_sum_sq, b.annualisation = 0.02, 1.0
    fair_vol = qm.price_volatility_swap_bs_analytic(b)["npv"] / math.exp(-R * 0.5)
    assert fair_vol == pytest.approx(math.sqrt(0.02 + VOL * VOL * 0.5), rel=1e-13)
