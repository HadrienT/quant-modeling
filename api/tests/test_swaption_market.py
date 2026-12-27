"""Swaption vols from traded premiums — `swaption_market.py`, `market_request`
and `/api/rates/quotes/usd-sofr`, on the real C++ library and a fake store.

Trades are generated from a known normal vol with Bachelier's formula on a
known swap curve: the grid must give that vol back, platform straddles must
count for half their premium, and whatever cannot be read as an at-the-money
price must be left out and counted.
"""

from __future__ import annotations

import math
from dataclasses import replace
import os
from datetime import date, timedelta
from typing import List

os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

import pytest
from fastapi.testclient import TestClient

import quantmodeling as qm
from api.app import db, rates_derivatives, swaption_market
from api.app.db import SwapRate, SwaptionTrade
from api.app.main import app

client = TestClient(app)

DAY = date(2026, 9, 30)
#: An upward-sloping SOFR par curve, 1Y to 30Y.
PAR = {
    1: 0.0455,
    2: 0.0473,
    3: 0.0477,
    5: 0.0478,
    7: 0.0481,
    10: 0.0486,
    15: 0.0500,
    20: 0.0503,
    30: 0.0494,
}
CURVE = [SwapRate(t, r, 50) for t, r in PAR.items()]
VOL = 0.0105  # 105 bp


def _forward(expiry: float, tenor: int):
    c = qm.bootstrap_ois_curve([], [(float(t), r) for t, r in PAR.items()])
    s = qm.price_swap(
        c["times"],
        c["discount_factors"],
        c["times"],
        c["discount_factors"],
        expiry,
        float(tenor),
        0.0,
        1,
        1,
        1.0,
        True,
        0.0,
    )
    return s["par_rate"], s["annuity"]


def _bachelier(
    payer: bool,
    forward: float,
    strike: float,
    expiry: float,
    vol: float,
    annuity: float,
) -> float:
    w = 1.0 if payer else -1.0
    sd = vol * math.sqrt(expiry)
    d = (forward - strike) / sd
    cdf = 0.5 * math.erfc(-w * d / math.sqrt(2.0))
    pdf = math.exp(-0.5 * d * d) / math.sqrt(2.0 * math.pi)
    return annuity * (w * (forward - strike) * cdf + sd * pdf)


def trade(
    expiry_years: float,
    tenor: int,
    *,
    vol: float = VOL,
    offset: float = 0.0,
    payer: bool = True,
    notional: float = 50e6,
    platform: str = "BILT",
    leg: bool = False,
    premium_factor: float = 1.0,
    strike_in_percent: bool = False,
    day: date = DAY,
) -> SwaptionTrade:
    """A swaption traded on `day` at `vol`, struck `offset` above the forward:
    a straddle reported as one product, or with `leg` a payer or a receiver
    on its own."""
    expiry = day + timedelta(days=round(expiry_years * 365.25))
    maturity = expiry + timedelta(days=round(tenor * 365.25))
    exact = (expiry - day).days / 365.25
    forward, annuity = _forward(exact, tenor)
    strike = forward + offset
    # Paid at expiry (a forward premium): today's value over the discount.
    premium = (
        notional
        * sum(
            _bachelier(side, forward, strike, exact, vol, annuity)
            for side in ((payer,) if leg else (True, False))
        )
        / swaption_market._Curve(CURVE).discount(exact)
        * premium_factor
    )
    return SwaptionTrade(
        day,
        day,
        ("call" if payer else "put") if leg else "other",
        expiry,
        maturity,
        strike * 100.0 if strike_in_percent else strike,
        notional,
        premium,
        platform,
    )


def grid(trades: List[SwaptionTrade], curves=None):
    return swaption_market.atm_normal_vols(
        trades, {DAY: CURVE} if curves is None else curves
    )


# ── the grid ─────────────────────────────────────────────────────────────────


def test_the_vol_that_priced_the_trades_comes_back():
    trades = [trade(1.0, 10, notional=n) for n in (25e6, 50e6, 100e6, 250e6)]
    trades += [trade(0.5, 5, vol=0.0120, payer=False) for _ in range(3)]
    g = grid(trades)
    assert [(p.expiry, p.tenor, p.trades) for p in g.points] == [
        (0.5, 5, 3),
        (1.0, 10, 4),
    ]
    assert g.points[0].normal_vol == pytest.approx(0.0120, rel=1e-6)
    assert g.points[1].normal_vol == pytest.approx(VOL, rel=1e-6)
    assert g.points[1].low == pytest.approx(VOL, rel=1e-6) and g.points[
        1
    ].high == pytest.approx(VOL, rel=1e-6)
    assert g.trades_used == 7 and g.rejected == {}


def test_the_point_is_the_median_and_resists_a_bad_print():
    trades = [trade(1.0, 10, vol=v) for v in (0.0100, 0.0104, 0.0105, 0.0106, 0.0210)]
    (point,) = grid(trades).points
    assert point.normal_vol == pytest.approx(
        0.0105, rel=1e-6
    )  # not pulled up by 210 bp
    assert point.low == pytest.approx(0.0104, rel=1e-6) and point.high == pytest.approx(
        0.0106, rel=1e-6
    )
    assert point.trades == 5


def test_a_platform_straddle_counts_for_half_its_premium():
    # On a platform each leg of the straddle is reported with the premium of
    # both legs: at the money, twice its own.
    def straddle(platform: str, factor: float):
        legs = []
        for notional in (50e6, 75e6, 100e6):
            legs.append(
                trade(
                    1.0,
                    10,
                    payer=True,
                    notional=notional,
                    platform=platform,
                    leg=True,
                    premium_factor=factor,
                )
            )
            legs.append(
                trade(
                    1.0,
                    10,
                    payer=False,
                    notional=notional,
                    platform=platform,
                    leg=True,
                    premium_factor=factor,
                )
            )
        return legs

    (on_platform,) = grid(straddle("ISWV", 2.0)).points
    assert (
        on_platform.normal_vol == pytest.approx(VOL, rel=1e-6)
        and on_platform.trades == 6
    )
    # Bilateral, a leg carries its own premium or both legs', and so does a
    # leg without the other on a platform: nothing is read off them.
    for legs in (
        straddle("BILT", 1.0),
        straddle("BILT", 2.0),
        straddle("ISWV", 1.0)[::2],
    ):
        g = grid(legs)
        assert g.points == [] and g.rejected == {
            swaption_market.UNKNOWN_PREMIUM: len(legs)
        }


def test_a_straddle_reported_as_one_product_counts_for_half_its_premium():
    # One row whose type is neither a call nor a put: the holder chooses at
    # expiry, and the premium is that of a payer and a receiver.
    rows = [trade(1.0, 10, notional=n) for n in (50e6, 75e6, 100e6)]
    assert {t.option_type for t in rows} == {"other"}
    (point,) = grid(rows).points
    assert point.normal_vol == pytest.approx(VOL, rel=1e-6) and point.trades == 3
    # The same premium on a call says nothing: it is the type that does.
    assert grid([replace(t, option_type="call") for t in rows]).points == []


def test_trades_that_are_not_an_at_the_money_price_are_counted_not_used():
    atm = [trade(1.0, 10, notional=n) for n in (25e6, 50e6, 100e6)]
    g = grid(
        atm
        + [trade(1.0, 10, offset=0.0100)]  # 100 bp out of the money
        + [trade(1.0, 10, offset=-0.0100)]  # in the money: payer or receiver matters
        + [trade(15.0, 10)]  # no bucket beyond ten years
        + [trade(1.0, 4)]  # no four-year bucket
        + [trade(1.0, 10, premium_factor=40.0)]  # a premium in the wrong unit
    )
    assert [p.trades for p in g.points] == [3]
    assert g.rejected == {
        "away from the money": 2,
        "off the grid (expiry beyond ten years, odd tenor)": 2,
        "implausible premium": 1,
    }


def test_the_premium_is_read_as_paid_at_expiry_at_every_expiry():
    """Issue #142: the same vol comes back from one year to ten, where a
    premium read as paid up front gave a vol rising like 1 / P(0, expiry)."""
    expiries = (1.0, 2.0, 3.0, 5.0, 7.0, 10.0)
    g = grid([trade(e, 10, notional=n) for e in expiries for n in (25e6, 50e6, 100e6)])
    assert [p.expiry for p in g.points] == list(expiries)
    for p in g.points:
        assert p.normal_vol == pytest.approx(VOL, rel=1e-6)

    # A premium paid up front is smaller by the discount factor, and comes
    # out lower by about as much: the minority the median leaves aside.
    curve = swaption_market._Curve(CURVE)
    discount = curve.discount(10.0)
    assert 0.5 < discount < 0.8
    upfront = [trade(10.0, 10, premium_factor=discount) for _ in range(3)]
    (point,) = grid(upfront).points
    assert point.normal_vol == pytest.approx(VOL * discount, rel=2e-3)
    mostly_forward = [trade(10.0, 10) for _ in range(7)] + upfront
    (point,) = grid(mostly_forward).points
    assert point.normal_vol == pytest.approx(VOL, rel=1e-6)


def test_the_discount_factor_follows_the_curve():
    curve = swaption_market._Curve(CURVE)
    assert curve.discount(0.0) == 1.0
    for t, df in zip(curve.times, curve.dfs):
        assert curve.discount(t) == pytest.approx(df, rel=1e-12)
    # Between two dates: decreasing, and between its neighbours.
    a, b = curve.times[2], curve.times[3]
    assert curve.dfs[3] < curve.discount(0.5 * (a + b)) < curve.dfs[2]
    assert curve.discount(0.5 * curve.times[0]) == pytest.approx(
        math.sqrt(curve.dfs[0]), rel=1e-12
    )


def test_small_moneyness_is_tolerated_and_a_percent_strike_understood():
    # 1 bp from the forward the two readings of "call" agree within tolerance.
    near = [trade(1.0, 10, offset=o) for o in (-0.0001, 0.0, 0.0001)]
    (point,) = grid(near).points
    assert point.normal_vol == pytest.approx(VOL, rel=0.03)
    percent = [
        trade(1.0, 10, strike_in_percent=True, notional=n) for n in (25e6, 50e6, 100e6)
    ]
    assert grid(percent).points[0].normal_vol == pytest.approx(VOL, rel=1e-6)


def test_too_few_trades_or_no_curve_give_no_point():
    g = grid([trade(1.0, 10), trade(1.0, 10)])
    assert g.points == [] and g.rejected == {"bucket with too few trades": 2}
    g = grid([trade(1.0, 10)] * 3, curves={})
    assert g.points == [] and g.rejected == {"no swap curve that day": 3}
    # A curve that stops before the swap's maturity cannot price it.
    short = {DAY: [r for r in CURVE if r.tenor_years <= 7]}
    assert grid([trade(1.0, 10)] * 3, curves=short).rejected == {
        "no swap curve that day": 3
    }


# ── market_request and the endpoint ──────────────────────────────────────────


@pytest.fixture
def store(monkeypatch):
    """A store holding five days of SOFR curves and swaption trades."""
    days = [DAY - timedelta(days=k) for k in (0, 1, 2, 5, 6)]
    state = {"curves": {d: CURVE for d in days}, "trades": []}
    for d in days:
        for expiry, tenor in ((0.5, 10), (1.0, 2), (1.0, 5), (1.0, 10), (2.0, 10)):
            # Vol falling with the tenor, as a mean-reverting model wants.
            state["trades"].append(
                trade(expiry, tenor, vol=0.0125 - 0.0002 * tenor, day=d)
            )
    monkeypatch.setattr(
        db,
        "dtcc_swap_curves",
        lambda product, since: {d: c for d, c in state["curves"].items() if d >= since},
    )
    monkeypatch.setattr(
        db,
        "dtcc_swaption_trades",
        lambda underlier, since: [t for t in state["trades"] if t.report_date >= since],
    )
    monkeypatch.setattr(
        rates_derivatives,
        "date",
        type(
            "FixedDate",
            (date,),
            {"today": classmethod(lambda cls: DAY + timedelta(days=1))},
        ),
    )
    return state


def test_market_request_carries_the_quotes_and_what_they_rest_on(store):
    m = rates_derivatives.market_request()
    assert m["currency"] == "USD" and m["as_of"] == DAY
    assert m["window_start"] == DAY - timedelta(
        days=rates_derivatives.MARKET_WINDOW_DAYS
    )
    assert [q["tenor"] for q in m["ois"]] == [float(t) for t in PAR]
    assert m["swaps"] == m["ois"] and m["deposits"] == [] and m["fras"] == []
    assert len(m["swaption_vols"]) == 5 and all(
        v["trades"] == 5 for v in m["market_vols"]
    )
    assert m["trades_used"] == 25 and m["rejected"] == []
    assert "not dealer quotes" in m["label"] and DAY.isoformat() in m["label"]


def test_the_quote_set_prices_and_hull_white_fits_the_traded_vols(store):
    r = client.get("/api/rates/quotes/usd-sofr")
    assert r.status_code == 200, r.text
    body = r.json()
    assert body["source"] == "market" and body["as_of"] == DAY.isoformat()
    trades = body["trades"]
    assert trades["trades_used"] == 25
    assert {(v["expiry"], v["tenor"]) for v in trades["swaption_vols"]} == {
        (0.5, 10.0),
        (1.0, 2.0),
        (1.0, 5.0),
        (1.0, 10.0),
        (2.0, 10.0),
    }

    # One curve discounts and projects: the swaps reprice and there is no basis.
    curves = client.post("/api/rates/curves", json=body["curves"])
    assert curves.status_code == 200, curves.text
    built = curves.json()["curves"]
    assert built["max_repricing_error_bp"] < 1e-6 and built["single_curve"]

    priced = client.post(
        "/price/rates/swaption",
        json={
            "curves": body["curves"],
            "swaption_vols": body["swaption_vols"],
            "swaption": body["swaption"],
        },
    )
    assert priced.status_code == 200, priced.text
    hw = priced.json()["swaption"]["hull_white"]
    assert hw["converged"] and hw["rmse_bp"] < 3.0
    assert 0.008 < hw["sigma"] < 0.016 and hw["mean_reversion"] > 0.0


def test_no_fallback_when_the_store_has_nothing_usable(store):
    # Stale: the latest curve is older than the limit.
    stale = DAY - timedelta(days=rates_derivatives.MARKET_STALE_AFTER_DAYS + 3)
    store["curves"] = {stale: CURVE}
    with pytest.raises(rates_derivatives.RatesMarketUnavailable, match="days ago"):
        rates_derivatives.market_request()
    r = client.get("/api/rates/quotes/usd-sofr")
    assert r.status_code == 503 and stale.isoformat() in r.json()["message"]

    # A curve but no swaption trade.
    store["curves"] = {DAY: CURVE}
    store["trades"] = []
    with pytest.raises(
        rates_derivatives.RatesMarketUnavailable, match="swaption vol points"
    ):
        rates_derivatives.market_request()

    # No curve at all.
    store["curves"] = {}
    with pytest.raises(
        rates_derivatives.RatesMarketUnavailable, match="No SOFR swap curve"
    ):
        rates_derivatives.market_request()


def test_an_unreachable_store_is_a_503(monkeypatch):
    def down(*_):
        raise db.StoreUnavailable("connection refused")

    monkeypatch.setattr(db, "dtcc_swap_curves", down)
    r = client.get("/api/rates/quotes/usd-sofr")
    assert (
        r.status_code == 503 and r.json()["message"] == "Market data store unavailable"
    )


def test_a_bucket_where_doubled_premiums_are_the_majority():
    """Issue #887: 3Y into 1Y on 2026-12-24. Four bilateral legs carrying the
    premium of both legs, a straddle reported as one product and a platform
    straddle: the median of the seven was 215.9 bp, twice the level around."""
    doubled = [
        trade(3.0, 1, vol=0.0111, payer=p, leg=True, notional=250e6, premium_factor=2.0)
        for p in (True, False, True, False)
    ]
    known = [trade(3.0, 1, vol=0.0109, notional=430e6)] + [
        trade(
            3.0,
            1,
            vol=0.0111,
            payer=p,
            leg=True,
            platform="ISWV",
            notional=200e6,
            premium_factor=2.0,
        )
        for p in (True, False)
    ]
    g = grid(doubled + known)
    (point,) = g.points
    assert point.normal_vol == pytest.approx(0.0111, rel=1e-6)
    assert point.trades == 3 and point.high == pytest.approx(0.0111, rel=1e-6)
    assert g.rejected == {swaption_market.UNKNOWN_PREMIUM: 4}


def test_one_bad_point_no_longer_moves_the_model():
    """The same bucket among the others: Hull-White is fitted to the level of
    the trades that say what their premium is."""

    def surface(e: float, n: int) -> float:
        return 0.0125 - 0.0002 * n - 0.0002 * e

    buckets = [(e, n) for e in (0.5, 1.0, 2.0, 5.0) for n in (2, 5, 10)] + [(3.0, 1)]
    good = [trade(e, n, vol=surface(e, n)) for e, n in buckets for _ in range(3)]
    doubled = [
        trade(3.0, 1, vol=surface(3.0, 1), leg=True, premium_factor=2.0)
        for _ in range(4)
    ]
    curve = qm.bootstrap_ois_curve([], [(float(t), r) for t, r in PAR.items()])
    times, dfs = curve["times"], curve["discount_factors"]

    def sigma(trades: List[SwaptionTrade]) -> float:
        vols = [(p.expiry, float(p.tenor), p.normal_vol) for p in grid(trades).points]
        assert len(vols) == len(buckets)
        fit = qm.calibrate_hull_white(times, dfs, times, dfs, vols, 1, 1, None)
        assert fit["rmse_bp"] < 10.0
        return fit["sigma"]

    assert sigma(good + doubled) == pytest.approx(sigma(good), rel=1e-12)


def test_the_page_says_how_many_trades_were_left_out(store):
    store["trades"] += [trade(1.0, 10, leg=True, premium_factor=2.0)] * 9
    body = client.get("/api/rates/quotes/usd-sofr").json()
    assert body["trades"]["rejected"] == [
        {"reason": swaption_market.UNKNOWN_PREMIUM, "trades": 9}
    ]
    said = " ".join(text for part in body["methodology"] for text in part["paragraphs"])
    assert "those trades are left out" in said


def test_a_one_product_straddle_on_a_platform_is_not_read():
    """EUR, December 2026: on an interdealer platform the row carries one
    leg's premium 38 times out of 41, and halving it gave 35 bp."""
    rows = [trade(0.5, 10, platform="IOIR", premium_factor=0.5) for _ in range(4)]
    g = grid(rows)
    assert g.points == [] and g.rejected == {swaption_market.UNKNOWN_PREMIUM: 4}


@pytest.mark.parametrize("factor", [0.5, 2.0])
def test_a_point_off_by_a_factor_of_two_is_left_out(factor):
    good = [
        trade(e, n, vol=v)
        for (e, n), v in {
            (1.0, 1): 0.0125,  # the span of the USD points of 2026-12-24
            (1.0, 10): 0.0094,
            (2.0, 10): 0.0093,
            (10.0, 10): 0.0088,
        }.items()
        for _ in range(3)
    ]
    off = [trade(3.0, 10, vol=0.0092, premium_factor=factor) for _ in range(3)]
    g = grid(good + off)
    assert len(g.points) == 4 and g.trades_used == 12
    assert all((p.expiry, p.tenor) != (3.0, 10) for p in g.points)
    assert g.rejected == {swaption_market.OFF_LEVEL: 3}
