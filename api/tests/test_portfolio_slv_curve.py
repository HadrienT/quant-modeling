"""#679: a portfolio's path-dependent mark (portfolio_models._scripted)
calibrates its SLV leverage on, and prices on, the market's forward curve,
as the Pricing page does (WP 32 F5): one option on one market gets one SLV
value, page or portfolio.

The market is test_forward_curve's synthetic chain_iv store: a flat 20 %
smile whose rate and dividend yield both rise with the maturity, so the
two-year forward is far from what a flat carry would give. The portfolio
discounts at its currency's one-year rate, a typed rate (vol_smile.smile_for):
the curve's forwards are kept and the discount is that rate's."""

import math
from datetime import date

import pytest

from app import market_snapshot as ms
from app import portfolio_models, stochastic_vol, vol_smile, db
from app.portfolio_schemas import DerivativeSpec
from tests.test_forward_curve import (  # noqa: F401
    LAST,
    SNAP,
    SPOT,
    forward,
    price,
    store,
)

#: The portfolio's one-year zero rate on the snapshot date (typed): neither
#: the market's two-year zero (5 %) nor the flat carry's r - q at two years.
RATE = 0.04
T_LAST = 2.0
#: A two-year forward: its value reads the curve's F(2y) and nothing else.
SCRIPT = f"{LAST}\n    pays spot()\n"


class _Market:
    """The few MarketData reads _scripted makes."""

    vol_shift = 0.0

    def zero_rate(self, ccy, d, t):
        return (d, RATE)

    def closes_from(self, ticker, since):
        return None  # no event is past: no close is read

    def realised_vol(self, ticker, d):
        raise AssertionError("a smile exists: no proxy is read")


@pytest.fixture
def portfolio(store, monkeypatch):  # noqa: F811
    """The portfolio's smile on the synthetic store; counts calibrations."""
    vol_smile._calibrated.cache_clear()
    monkeypatch.setattr(db, "options_snapshot_date_on_or_before", lambda t, d: SNAP)
    monkeypatch.setattr(stochastic_vol, "SLV_PDE_STEPS_PER_YEAR", 50)
    fits = []
    real = stochastic_vol._calibrate

    def calibrate(market):
        fits.append(market)
        return real(market)

    monkeypatch.setattr(stochastic_vol, "_calibrate", calibrate)
    yield fits
    vol_smile._calibrated.cache_clear()


def _mark(today=SNAP):
    # The trade's own carry is flat and wrong on purpose (q = 0): on the
    # curve it is not read.
    params = {
        "spot": SPOT,
        "rate": RATE,
        "dividend": 0.0,
        "strike": SPOT,
        "start_date": SNAP.isoformat(),
        "script": SCRIPT,
    }
    spec = DerivativeSpec(
        product="script",
        underlying="AAA",
        currency="USD",
        expiry=date.fromisoformat(LAST),
        params=params,
    )
    return portfolio_models.price(spec, SNAP, _Market(), params, [], today)


def test_the_portfolios_smile_carries_the_pages_curve(portfolio):
    smile = vol_smile.smile_for("AAA", SNAP, lambda snap: RATE)
    page = ms.local_vol_market("AAA", RATE, SNAP, T_LAST)
    assert smile.curve is not None and smile.curve == page.curve
    assert smile.market().curve_kwargs() == page.curve_kwargs()
    assert smile.expiries == page.expiries
    # Priced from the snapshot's close, the curve is the market's; from
    # another spot, every forward moves with it (F / S held).
    assert smile.curve_kwargs(SPOT) == page.curve_kwargs()
    up = smile.curve_kwargs(1.1 * SPOT)["forwards"]
    assert up == pytest.approx([1.1 * f for f in page.curve.forwards], rel=1e-15)


def test_the_portfolio_and_the_page_give_one_slv_value(portfolio):
    m = _mark()
    assert m.model.model.startswith("Stochastic-local volatility")
    curve = next(p for p in m.model.params if p.name == "forward curve")
    assert curve.text == "5 expiries to 2.00y" and curve.status == "observed"
    se = m.model.std_error
    # The curve's forward, discounted at the typed rate.
    want = math.exp(-RATE * T_LAST) * forward(T_LAST)
    assert abs(m.value - want) <= 4.0 * se, (m.value, want, se)
    # Flat carry (the trade's r and q, the mark before #679) is S0: far off.
    assert abs(SPOT - want) > 10.0 * se
    page = price(SCRIPT, "slv", rate=RATE)
    assert page.model_choice.model == "slv"
    assert abs(m.value - page.npv) <= 4.0 * math.hypot(se, page.mc_std_error), (
        m.value,
        page.npv,
    )
    # One leverage serves both: the page's market and the portfolio's smile
    # share the curve the calibration is keyed on, and its fit sees it.
    assert len(portfolio) == 1 and portfolio[0].curve is not None


def test_the_portfolios_delta_moves_the_forward_with_the_spot(portfolio):
    """The finite-difference delta reprices from a bumped spot: the
    forwards move with it, so the forward's delta is its discount times
    F / S. Pinned forwards would give 0."""
    m = _mark()
    delta = m.greeks["delta"]
    want = math.exp(-RATE * T_LAST) * forward(T_LAST) / SPOT
    # Common draws: the bumped prices differ only through the leverage,
    # read at absolute strikes, and the paths' noise; measured 1.5e-4 off
    # the exact delta (0.98035 against 0.98020). Flat carry gave 1.00015.
    assert delta == pytest.approx(want, rel=1e-3)
