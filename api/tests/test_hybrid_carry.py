"""The hybrids' equity carry (issue 635, item 2; app/hybrid_carry.py): the
rates on the Hull-White curve, the equity forward on the option market's at
every expiry through an implied carry q(T). The real native module prices
today's forwards, so the identity is checked on the C++ curves, not on a
Python copy of them."""

import dataclasses
import math
from datetime import date, timedelta

import pytest
import quantmodeling as qm

from app import chain_iv, hybrid_carry, market_snapshot, pricing_service, rates
from app.schemas import ScriptRequest

from test_script_model_choice import SNAP, _market  # noqa: E402 (tests dir on sys.path)

#: A sloped government curve whose last pillar (3y) is before the last
#: expiry, so the C++ FlatForward extrapolation is exercised too.
GOV_T = [0.25, 0.5, 1.0, 2.0, 3.0]
GOV_DF = [math.exp(-(0.045 - 0.004 * t) * t) for t in GOV_T]

#: Chain expiries (days from SNAP) and their forwards: a carry that is not
#: the government curve's (an implied repo), non-monotone in T.
EXPIRY_DAYS = [7, 35, 98, 189, 371, 735, 1099, 1463]
FWDS = [100.08, 100.31, 100.85, 101.9, 103.2, 106.9, 110.4, 113.1]
SPOT = 100.0


def _curve() -> chain_iv.MarketCurve:
    times = tuple(d / 365.0 for d in EXPIRY_DAYS)
    return chain_iv.MarketCurve(times, tuple(FWDS), tuple(0.0 for _ in times))


def _chain_market():
    return dataclasses.replace(_market(), curve=_curve(), option_data="chain_iv")


def _price(script: str, carry: hybrid_carry.HybridCarry) -> float:
    """model='hull_white' with no equity vol and sigma_r -> 0, by the real
    module: every path is the same, so the price is exact to rounding."""
    r = qm.price_script(
        script,
        SPOT,
        0.03,
        carry.dividend,
        0.0,
        SNAP.isoformat(),
        n_paths=256,
        model="hull_white",
        hull_white={"mean_reversion": 0.05, "sigma": 1e-14, "rho": 0.0},
        curve_times=GOV_T,
        curve_dfs=GOV_DF,
        **carry.kwargs(),
    )
    return r["npv"]


def _forward_today(T_days: int, carry: hybrid_carry.HybridCarry) -> float:
    """The hybrid's forward S e^{-q(T) T} / P(0, T) as the C++ model has it:
    E[S(T) / B(T)] (paid at T) over P(0, T) (1 paid at T)."""
    T = (SNAP + timedelta(days=T_days)).isoformat()
    return _price(f"{T}\n    pays spot()\n", carry) / _price(
        f"{T}\n    pays 1\n", carry
    )


def test_the_carry_reprices_every_chain_forward_on_the_cpp_curves():
    carry = hybrid_carry.of_market(
        _chain_market(), "hull_white", GOV_T, GOV_DF, 0.03, horizon=2.0
    )
    assert carry.dividend == 0.0 and not carry.warnings
    for days, F in zip(EXPIRY_DAYS, FWDS):
        assert _forward_today(days, carry) == pytest.approx(F, rel=1e-12)


def test_between_expiries_the_forward_carry_is_flat():
    # Linear in q(T) T between two expiries: ln(F P / S) at the midpoint is
    # the mean of the two ends' (the gov curve's own log-linear P included).
    carry = hybrid_carry.of_market(
        _chain_market(), "hull_white", GOV_T, GOV_DF, 0.03, horizon=2.0
    )
    a, b = 189, 371
    mid = (a + b) // 2
    t = [d / 365.0 for d in (a, mid, b)]
    lc = [hybrid_carry.carry_log_factor(carry.times, carry.factors, x) for x in t]
    w = (t[1] - t[0]) / (t[2] - t[0])
    assert lc[1] == pytest.approx((1 - w) * lc[0] + w * lc[2], rel=1e-14)
    p_mid = math.exp(hybrid_carry.curve_log_discount(GOV_T, GOV_DF, 0.0, t[1]))
    assert _forward_today(mid, carry) == pytest.approx(
        SPOT * math.exp(lc[1]) / p_mid, rel=1e-12
    )


def test_beyond_the_last_expiry_the_carry_is_flat_and_said():
    carry = hybrid_carry.of_market(
        _chain_market(), "heston_hull_white", GOV_T, GOV_DF, 0.03, horizon=6.0
    )
    (w,) = carry.warnings
    last = (SNAP + timedelta(days=EXPIRY_DAYS[-1])).isoformat()
    assert w["code"] == "hybrid_carry_beyond_last_expiry"
    assert w["severity"] == "warning" and last in w["message"]
    t_last = EXPIRY_DAYS[-1] / 365.0
    q_last = (
        -math.log(
            FWDS[-1]
            * math.exp(hybrid_carry.curve_log_discount(GOV_T, GOV_DF, 0.0, t_last))
            / SPOT
        )
        / t_last
    )
    assert carry.q(t_last) == pytest.approx(q_last, rel=1e-12)
    # the C++ model holds q flat past it: F(T) = S e^{-q_last T} / P(0, T)
    for days in (1600, 2190):
        T = days / 365.0
        P = math.exp(hybrid_carry.curve_log_discount(GOV_T, GOV_DF, 0.0, T))
        assert _forward_today(days, carry) == pytest.approx(
            SPOT * math.exp(-q_last * T) / P, rel=1e-12
        )
    # and the first q before the first expiry
    t0 = EXPIRY_DAYS[0] / 365.0
    assert carry.q(1.0 / 365.0) == pytest.approx(carry.q(t0), rel=1e-12)


def test_no_warning_up_to_the_last_expiry():
    carry = hybrid_carry.of_market(
        _chain_market(),
        "hull_white",
        GOV_T,
        GOV_DF,
        0.03,
        horizon=EXPIRY_DAYS[-1] / 365.0,
    )
    assert carry.warnings == []


def test_a_flat_typed_curve_takes_the_flat_rate():
    carry = hybrid_carry.of_market(_chain_market(), "hull_white", [], [], 0.041, None)
    for t, F, c in zip(carry.times, FWDS, carry.factors):
        assert SPOT * c * math.exp(0.041 * t) == pytest.approx(F, rel=1e-13)


def test_legacy_keeps_the_stored_yield_and_says_so():
    m = dataclasses.replace(_market(), dividend=0.013)
    carry = hybrid_carry.of_market(m, "hull_white", GOV_T, GOV_DF, 0.03, None)
    assert carry.kwargs() == {} and carry.dividend == 0.013
    (w,) = carry.warnings
    assert w["code"] == "hybrid_carry_flat_dividend"
    assert "QM_OPTION_DATA=legacy" in w["message"] and "1.3000%" in w["message"]


@pytest.fixture
def chain_store(monkeypatch):
    monkeypatch.setattr(
        market_snapshot, "local_vol_market", lambda *a, **k: _chain_market()
    )
    snap = rates.DiscountCurveSnapshot("USD", SNAP, GOV_T, GOV_DF)
    monkeypatch.setattr(rates, "currency_discount_curve", lambda c: snap)


def test_the_scripting_route_prices_hull_white_on_the_market_forward(chain_store):
    # model='hull_white' on a ticker: the forward the script reads is the
    # market's at a chain expiry, not S e^{-qT} / P_gov(0, T). fwd(T) / spot()
    # at t1 is C(T) / C(t1) P(0, t1) / P(0, T), deterministic at sigma_r -> 0,
    # and paid at t1 it is discounted by P(0, t1) once more.
    t1 = SNAP + timedelta(days=1)
    i = 5
    T = SNAP + timedelta(days=EXPIRY_DAYS[i])
    r = pricing_service.price_script(
        ScriptRequest(
            script=f"{t1.isoformat()}\n    pays fwd({T.isoformat()}) / spot()\n",
            model="hull_white",
            ticker="TEST",
            rate=0.03,
            valuation_date=SNAP,
            hull_white={"sigma": 1e-14},
            n_paths=1_000,
            seed=3,
        )
    )
    carry = hybrid_carry.of_market(
        _chain_market(), "hull_white", GOV_T, GOV_DF, 0.03, None
    )
    s = 1.0 / 365.0
    p1 = math.exp(hybrid_carry.curve_log_discount(GOV_T, GOV_DF, 0.0, s))
    c1 = math.exp(hybrid_carry.carry_log_factor(carry.times, carry.factors, s))
    # S C(T) / P(0, T) = F_mkt(T): the expected price is P1^2 / C(t1) F_mkt / S
    assert r.npv == pytest.approx(p1 * p1 / c1 * FWDS[i] / SPOT, rel=1e-12)
    codes = {w.code for w in r.warnings}
    assert "hybrid_carry_flat_dividend" not in codes
