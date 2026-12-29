"""The day a netting set is valued on (issues #1014, #1028): the latest one with every
swap curve and enough swaptions, and nothing later than the date asked. The curves
come from a fake store by product and by day, the rest from test_xva.
"""

from __future__ import annotations

from dataclasses import replace
from datetime import date, timedelta

import pytest

from api.app import db, rates_derivatives, xva, xva_fx
from api.app.xva.demos import _Spec
from api.app.xva_schemas import XvaRequest, XvaSensitivitiesRequest
from api.tests.test_swaption_market import CURVE, DAY, trade
from api.tests.test_xva import client, store  # noqa: F401 -- store is a fixture

MARKET_REQUEST = rates_derivatives.market_request
COMMON_DAY = xva_fx.common_day
BEFORE = DAY - timedelta(days=1)
SOFR, EURIBOR, ESTR = (
    rates_derivatives.SOFR_SWAP,
    xva_fx.EURIBOR_SWAP,
    xva_fx.ESTR_SWAP,
)
POINTS = ((0.5, 10), (1.0, 2), (1.0, 5), (1.0, 10), (2.0, 10))


@pytest.fixture
def curves(monkeypatch, store):  # noqa: F811 -- after the store it completes
    """The days of each curve: DAY, a public holiday in the euro area, has the
    dollar one only."""
    days = {
        SOFR: {DAY: CURVE, BEFORE: CURVE},
        EURIBOR: {BEFORE: CURVE},
        ESTR: {BEFORE: CURVE},
    }
    monkeypatch.setattr(
        db,
        "dtcc_swap_curves",
        lambda product, since: {d: c for d, c in days[product].items() if d >= since},
    )
    monkeypatch.setattr(
        db,
        "dtcc_swaption_trades",
        lambda product, since: [
            trade(e, t, vol=0.0125 - 0.0002 * t, day=d)
            for d in days[product]
            if d >= since
            for e, t in POINTS
            for _ in range(3)
        ],
    )
    monkeypatch.setattr(rates_derivatives, "market_request", MARKET_REQUEST)
    monkeypatch.setattr(xva_fx, "common_day", COMMON_DAY)
    return days


def compute(portfolio="fx_forward", today=DAY, book=None, **request):
    return xva.compute(
        XvaRequest(portfolio=portfolio, paths=1000, **request), today, book
    )


def dated(response):
    return [w for w in response.warnings if w.startswith("Valued on")]


@pytest.mark.parametrize("two", [False, True])
def test_euros_are_valued_on_the_last_day_with_every_curve(curves, two):
    r = compute(euro_two_curves=two)
    assert r.market.curve_as_of == BEFORE
    (said,) = dated(r)
    assert BEFORE.isoformat() in said and DAY.isoformat() in said
    assert "a euro swap curve is missing" in said
    assert "Its trades" not in said  # for a portfolio only
    # Nothing of the later day is left: it is the run asked the day before.
    asked_before = compute(today=BEFORE, euro_two_curves=two)
    assert r.adjustments == asked_before.adjustments and not dated(asked_before)


def test_dollars_alone_keep_their_day(curves):
    r = compute("single_swap")
    assert r.market.curve_as_of == DAY and not dated(r)


def test_nothing_changes_on_a_day_with_every_curve(curves):
    curves[EURIBOR][DAY] = CURVE
    r = compute()
    assert r.market.curve_as_of == DAY and not dated(r)
    # €STR counts under two curves only.
    r = compute(euro_two_curves=True)
    assert r.market.curve_as_of == BEFORE and len(dated(r)) == 1


def test_an_incomplete_euro_curve_is_no_curve(curves):
    curves[EURIBOR][DAY] = CURVE[:4]
    assert compute().market.curve_as_of == BEFORE


def test_the_sensitivities_are_on_the_same_day(curves):
    r = xva.compute_sensitivities(
        XvaSensitivitiesRequest(portfolio="fx_forward", paths=1000), DAY
    )
    assert r.market_as_of == BEFORE and len(dated(r)) == 1


def test_a_book_is_made_again_on_the_day_of_the_curves(curves):
    asked = []

    def book(as_of):
        asked.append(as_of)
        forward = _Spec("forward", "fx_forward", True, 5.0, 1e7)
        return "", "", [forward], [f"held on {as_of}"], None

    r = compute("ledger", book=book)
    assert asked == [DAY, BEFORE]
    # What was said of the first day is dropped.
    assert f"held on {BEFORE}" in r.warnings and f"held on {DAY}" not in r.warnings
    assert "Its trades are those held on that day" in dated(r)[0]


def test_the_euro_curve_is_no_older_than_a_dollar_curve_may_be(curves):
    limit = rates_derivatives.MARKET_STALE_AFTER_DAYS
    oldest = DAY - timedelta(days=limit)
    curves[SOFR][oldest] = CURVE
    curves[EURIBOR] = {oldest: CURVE}
    assert compute().market.curve_as_of == oldest
    # The age counts from the date asked, not from the dollar curve.
    with pytest.raises(xva.XvaUnavailable, match="Euribor .none."):
        compute(today=DAY + timedelta(days=1))


def test_curves_with_no_day_in_common_are_an_error(curves):
    del curves[SOFR][BEFORE]
    with pytest.raises(xva.XvaUnavailable) as error:
        compute()
    assert f"SOFR ({DAY}) and Euribor ({BEFORE})" in str(error.value)


def test_a_past_date_reads_nothing_later(curves):
    curves[EURIBOR][DAY] = CURVE
    m = MARKET_REQUEST(BEFORE)
    assert m["as_of"] == BEFORE and m["trades_used"] == 3 * len(POINTS)
    assert MARKET_REQUEST(DAY)["trades_used"] == 6 * len(POINTS)
    assert compute(today=BEFORE).market.curve_as_of == BEFORE
    with pytest.raises(rates_derivatives.RatesMarketUnavailable, match="No SOFR"):
        MARKET_REQUEST(BEFORE - timedelta(days=1))


def test_the_route_values_it_too(curves, monkeypatch):
    class FixedDate(date):
        @classmethod
        def today(cls):
            return DAY

    monkeypatch.setattr(rates_derivatives, "date", FixedDate)
    monkeypatch.setattr(xva_fx, "date", FixedDate)
    r = client.post(
        "/api/xva/netting-set", json={"portfolio": "fx_forward", "paths": 1000}
    )
    assert r.status_code == 200, r.text
    assert r.json()["market"]["curve_as_of"] == BEFORE.isoformat()


# ── Too few euro swaptions (issue #1028) ─────────────────────────────────────


@pytest.fixture
def quiet(curves, monkeypatch):
    """Every curve on every day, and EUR swaptions on one day only: the first of
    the window of BEFORE, which that of DAY no longer reaches."""
    traded = BEFORE - timedelta(days=rates_derivatives.MARKET_WINDOW_DAYS)
    for product in (SOFR, EURIBOR, ESTR):
        curves[product] = {d: CURVE for d in (DAY, BEFORE, traded)}
    state = {"points": len(POINTS), "days": [traded] * 3}
    dollars = db.dtcc_swaption_trades

    def trades(product, since):
        if product == SOFR:
            return dollars(product, since)
        return [
            trade(e, t, vol=0.0125 - 0.0002 * t, day=day)
            for e, t in POINTS[: state["points"]]
            for day in state["days"]
            if day >= since
        ]

    monkeypatch.setattr(db, "dtcc_swaption_trades", trades)
    return state


@pytest.mark.parametrize("two", [False, True])
def test_a_day_with_too_few_euro_swaptions_is_passed_over(quiet, two):
    r = compute(euro_two_curves=two)
    assert r.market.curve_as_of == BEFORE
    (said,) = dated(r)
    assert f"on {DAY} too few euro swaptions can be used" in said
    asked_before = compute(today=BEFORE, euro_two_curves=two)
    assert r.adjustments == asked_before.adjustments and not dated(asked_before)
    assert compute("single_swap").market.curve_as_of == DAY


def test_three_points_are_enough_and_two_are_not(quiet):
    quiet["points"] = 3
    assert compute().market.curve_as_of == BEFORE
    quiet["points"] = 2
    with pytest.raises(xva.XvaUnavailable) as error:
        compute()
    assert "give 2" in str(error.value) and str(DAY) in str(error.value)


def test_the_overnight_curve_counts_in_the_vols_too(quiet, curves):
    """Without the €STR curve of their day, the swaptions give no point."""
    curves[ESTR] = {d: CURVE for d in (DAY, BEFORE)}
    assert compute().market.curve_as_of == BEFORE
    with pytest.raises(xva.XvaUnavailable, match="enough usable EUR swaptions"):
        compute(euro_two_curves=True)


def test_the_day_chosen_is_one_the_euro_market_is_built_on(quiet):
    """The same swaptions in common_day and in the calibration."""
    for two in (False, True):
        day, _ = COMMON_DAY(DAY, DAY, two)
        assert day == BEFORE
        euro = xva_fx._foreign_rates(day, two)
        assert euro.vol_points == len(POINTS) and euro.long_window_start is None


def test_swaptions_traded_after_a_day_do_not_count_for_it(quiet):
    """A point takes three trades: BEFORE has two and DAY one, which BEFORE must
    not borrow. The set stays on DAY, on a longer window."""
    quiet["days"] = [quiet["days"][0]] * 2 + [DAY]
    assert COMMON_DAY(DAY, DAY) == (DAY, None)


@pytest.mark.parametrize("two", [False, True])
def test_a_longer_window_when_no_day_has_enough_swaptions(quiet, curves, two):
    """The latest day, on the shortest window that gives enough points."""
    longest = xva_fx.LONGEST_WINDOW_DAYS
    traded = DAY - timedelta(days=longest)
    quiet["days"] = [traded] * 3
    for product in (EURIBOR, ESTR):
        curves[product][traded] = CURVE
    assert COMMON_DAY(DAY, DAY, two) == (DAY, None)
    euro = xva_fx._foreign_rates(DAY, two)
    assert euro.vol_points == len(POINTS) and euro.long_window_start == traded
    assert traded.isoformat() in euro.label
    # The euro curve of DAY missing: the day before, whose window reaches further.
    del curves[EURIBOR][DAY]
    assert COMMON_DAY(DAY, DAY, two) == (BEFORE, "a euro swap curve is missing")
    # One day more is too old.
    curves[EURIBOR][DAY] = CURVE
    older = traded - timedelta(days=1)
    quiet["days"] = [older] * 3
    curves[EURIBOR] = {DAY: CURVE, older: CURVE}
    curves[ESTR] = {DAY: CURVE, older: CURVE}
    with pytest.raises(xva_fx.TwoCurrencyUnavailable, match="usable EUR swaptions"):
        COMMON_DAY(DAY, DAY, two)


def test_a_longer_window_is_said(monkeypatch):
    market = xva_fx.market
    since = DAY - timedelta(days=15)

    def longer(*args, **kwargs):
        m = market(*args, **kwargs)
        return replace(m, rates=replace(m.rates, long_window_start=since))

    assert not [w for w in compute().warnings if "longer window" in w]
    monkeypatch.setattr(xva_fx, "market", longer)
    (said,) = [w for w in compute().warnings if "longer window" in w]
    assert f"since {since}" in said


def test_the_longer_window_is_the_shortest_that_is_enough(quiet, curves):
    """And the usual one is kept when it gives three points exactly."""
    traded = DAY - timedelta(days=15)
    curves[EURIBOR][traded] = CURVE
    quiet["points"], quiet["days"] = xva_fx.MIN_VOL_POINTS, [traded] * 3
    assert xva_fx._foreign_rates(DAY).long_window_start == traded
    quiet["days"] = [DAY] * 3
    assert xva_fx._foreign_rates(DAY).long_window_start is None
