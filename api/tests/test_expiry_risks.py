"""#719: the per-pillar rho and dividend risk of a product on the market's
forward curve are booked on the market's expiries. A dividend's two pillars
(chain_iv.MarketCurve.with_dividends) are interpolated, not quoted: their
risk goes onto the expiries around them by the interpolation's weights, the
Jacobian from the curve's pillars to the market's (Crepey, Li, Nguyen and
Saadeddine 2024, arxiv-2407.18583, §2.3), every total unchanged.

The prices and their pillar risks are the native closed forms'
(qm.closed_form_on_curve), exact, so the checks hold to rounding."""

import math

import pytest
import quantmodeling as qm

from app import chain_iv, db

SPOT = 100.0
TTMS = (0.25, 0.5, 1.0, 1.5, 2.0)
#: Before the first expiry, two in one segment, one in the last.
DIVIDENDS = [(0.1, 0.4), (0.62, 0.5), (0.9, 0.6), (1.7, 0.8)]


def zero(t):
    return 0.03 + 0.02 * (t - 0.25) / 1.75


def carry(t):
    return 0.03 - 0.015 * (t - 0.25) / 1.75


def expiries(forward=lambda t: 1.0, discount=lambda t: 1.0):
    return [
        db.ChainIvExpiry(
            None,
            "AAA",
            t,
            SPOT * math.exp(carry(t) * t) * forward(t),
            math.exp(-zero(t) * t) * discount(t),
            SPOT,
            "parity",
        )
        for t in TTMS
    ]


def curve(**bump):
    return chain_iv.MarketCurve.of(expiries(**bump), SPOT, None, DIVIDENDS)


def label(kind, t):
    return f"{kind}[{t:.10g}]"


def pillar_risks(c, maturity, strike=100.0):
    v = qm.closed_form_on_curve(
        "vanilla", SPOT, 0.0, 0.25, strike, maturity, is_call=True, **c.kwargs()
    )
    return [{"label": p["label"], "value": p["value"]} for p in v["pillars"]]


@pytest.mark.parametrize("maturity", [0.08, 0.15, 0.7, 0.95, 1.8, 2.5])
def test_the_risk_lands_on_the_expiries_and_every_total_is_kept(maturity):
    c = curve()
    assert len(c.times) == len(TTMS) + 2 * len(DIVIDENDS)
    assert c.expiry_times() == TTMS
    raw = pillar_risks(c, maturity)
    moved = c.risks_on_expiries(raw)
    want = [label(k, t) for k in ("zero", "div_yield") for t in TTMS]
    assert [r["label"] for r in moved] == want
    for kind in ("zero[", "div_yield["):
        before = sum(r["value"] for r in raw if r["label"].startswith(kind))
        after = sum(r["value"] for r in moved if r["label"].startswith(kind))
        assert abs(after - before) <= 1e-12 * max(1.0, abs(before)), kind


def jacobian(kind, b, h=1e-6):
    """d(pillar shift) / d(shift of expiry b) on the curve rebuilt from the
    bumped market: the pillar's zero rate (kind "zero", the expiry's
    discount bumped) or dividend yield ("div_yield", its forward), read off
    the rebuilt pillars as CurveCarry defines them (d ln DF(t_j) = -t_j
    delta_j, d ln F(t_i) = -t_i eps_i)."""
    t_b = TTMS[b]
    move = {
        "discount" if kind == "zero" else "forward": lambda t: (
            math.exp(-h * t_b) if t == t_b else 1.0
        )
    }
    base, bumped = curve(), curve(**move)
    a = base.discounts if kind == "zero" else base.forwards
    z = bumped.discounts if kind == "zero" else bumped.forwards
    return {
        label(kind, t): -(math.log(y) - math.log(x)) / (t * h)
        for t, x, y in zip(base.times, a, z)
    }


@pytest.mark.parametrize("maturity", [0.15, 0.7, 0.95, 1.8])
def test_an_expirys_rho_is_the_chain_rule_through_the_rebuilt_curve(maturity):
    """The discounts of a dividend's pillars are log-linear between the
    expiries whatever the forwards: an expiry's discount bumped and the curve
    rebuilt moves them by exactly the weights the risk is booked with."""
    c = curve()
    raw = {r["label"]: r["value"] for r in pillar_risks(c, maturity)}
    moved = {
        r["label"]: r["value"] for r in c.risks_on_expiries(pillar_risks(c, maturity))
    }
    for b, t in enumerate(TTMS):
        d = jacobian("zero", b)
        want = sum(raw[k] * d[k] for k in d)
        assert moved[label("zero", t)] == pytest.approx(want, rel=1e-8, abs=1e-10)


@pytest.mark.parametrize("maturity", [0.15, 0.7, 0.95, 1.8])
def test_an_expirys_dividend_risk_is_the_chain_rule_held_proportional(maturity):
    """The forwards of a dividend's pillars are ln F linear in T between
    the expiries plus the drops, the drops held proportional (the curve's
    own model of them, WP 33 §4.6): the weights are those. Rebuilt from a
    bumped market, the cash amounts make the drops D / F(t-) move with the
    forward as well, a first-order term of size D / F (0.4 to 0.8 % here):
    the chain rule through the rebuilt curve agrees to that share of the
    dividend pillars' own risk (measured: 0.13 to 0.25 % of it, against a
    bound of the largest D / S, 0.8 %; no paper sets this one, it is the
    cash-versus-proportional term itself)."""
    c = curve()
    raw = {r["label"]: r["value"] for r in pillar_risks(c, maturity)}
    moved = {
        r["label"]: r["value"] for r in c.risks_on_expiries(pillar_risks(c, maturity))
    }
    on_dividends = sum(
        abs(v) for k, v in raw.items() if k.startswith("div_yield[") and k not in moved
    )
    share = max(d / SPOT for _t, d in DIVIDENDS)
    for b, t in enumerate(TTMS):
        d = jacobian("div_yield", b)
        want = sum(raw[k] * d[k] for k in d)
        assert abs(moved[label("div_yield", t)] - want) <= share * on_dividends + 1e-9


def test_a_monte_carlo_error_is_bounded_by_its_parts():
    """The pillar estimates share their paths and the result carries no
    covariance: a moved entry's std_error is the triangle bound, its own
    plus each part's times its weight."""
    c = curve()
    raw = [
        {"label": label(k, t), "value": 1.0, "std_error": 0.1}
        for k in ("zero", "div_yield")
        for t in c.times
    ]
    moved = {r["label"]: r for r in c.risks_on_expiries(raw)}
    # 0.25 y takes all of the 0.1 y dividend's two pillars (before the first
    # expiry, DF = F / S = 1 at 0): its own 1 and theirs, three errors.
    first = moved[label("zero", 0.25)]
    assert first["value"] == pytest.approx(3.0, rel=1e-12)
    assert first["std_error"] == pytest.approx(0.3, rel=1e-12)
    # Every pillar's 1.0 is kept.
    assert sum(r["value"] for r in moved.values()) == pytest.approx(len(raw), rel=1e-12)


def test_a_curve_without_dividends_or_risks_is_left_alone():
    plain = chain_iv.MarketCurve.of(expiries(), SPOT, None)
    raw = pillar_risks(plain, 0.7)
    assert plain.risks_on_expiries(raw) is raw
    assert curve().risks_on_expiries(None) is None
    assert curve().risks_on_expiries([]) == []
