"""#687: the portfolio's vanilla and digital marks (portfolio_models._vanilla,
_digital) read the option market's forward curve, as the Pricing page's
closed forms do (WP 32 F6), and the smile measures its moneyness
k = ln K / F(T) at the curve's forwards, the ones its slices were fitted at.

The market is a synthetic chain_iv store in the manner of
test_forward_curve's, with two changes that make a wrong forward show: its
carry r(T) - q(T) falls from 3 % at three months to 1 % at two years (that
store's carry is a constant 3 %, which a flat carry reproduces exactly), and
its smile is skewed (with a flat smile a moneyness measured at the wrong
forward reads the same vol)."""

import math
from datetime import date

import pytest
import quantmodeling as qm

from app import db, market_snapshot as ms, portfolio_models, pricing_service, vol_smile
from app.portfolio_schemas import DerivativeSpec
from app.schemas import ScriptedProductRequest
from tests.test_forward_curve import SNAP, SPOT, TTMS, black, discount, expiry_of

#: The portfolio's one-year zero rate on the snapshot date, typed: the
#: curve's forwards are kept and discounted at it, page and portfolio.
RATE = 0.04


def yld(t):  # 0 at three months to 4 % at two years
    return 0.04 * (t - 0.25) / 1.75


def forward(t):  # carry 3 % at three months, 1 % at two years
    return SPOT * math.exp((-math.log(discount(t)) / t - yld(t)) * t)


EXPIRIES = [
    db.ChainIvExpiry(expiry_of(t), "AAA", t, forward(t), discount(t), SPOT, "parity")
    for t in TTMS
]


def skewed_vol(k):
    """A put skew and a smile: 25 % at the money, 31 % at k = -0.4."""
    return 0.25 - 0.12 * k + 0.08 * k * k


def skewed_rows():
    out = []
    for t in TTMS:
        f, df = forward(t), discount(t)
        for i in range(-16, 17):
            k = 0.025 * i
            strike = f * math.exp(k)
            call = strike >= f
            vol = skewed_vol(k)
            price = black(f, strike, t, vol, df, call)
            out.append(
                db.ChainIvRow(
                    expiry=expiry_of(t),
                    root="AAA",
                    option_type="call" if call else "put",
                    strike=strike,
                    ttm=t,
                    bid=price * 0.99,
                    ask=price * 1.01,
                    mid=price,
                    exercise="european",
                    forward=f,
                    discount=df,
                    implied_vol=vol,
                    log_moneyness=k,
                    flags=0,
                )
            )
    return out


@pytest.fixture
def store(monkeypatch):
    ms.clear_caches()
    vol_smile._calibrated.cache_clear()
    monkeypatch.setenv(ms.OPTION_DATA_ENV, "chain_iv")
    chain = skewed_rows()
    monkeypatch.setattr(
        db,
        "options_chain_iv_load_on_or_before",
        lambda t, d: db.ChainIvLoad(SNAP, len(chain), "synthetic", 1, "parity"),
    )
    monkeypatch.setattr(db, "options_chain_iv", lambda t, d: chain)
    monkeypatch.setattr(db, "options_chain_iv_expiries", lambda t, d: EXPIRIES)
    monkeypatch.setattr(db, "price_on_or_before", lambda t, d: (SNAP, SPOT))
    monkeypatch.setattr(db, "options_snapshot_date_on_or_before", lambda t, d: SNAP)
    yield
    ms.clear_caches()
    vol_smile._calibrated.cache_clear()


def _smile():
    smile = vol_smile.smile_for("AAA", SNAP, lambda snap: RATE)
    assert smile is not None and smile.curve is not None
    return smile


class _Market:
    """The few MarketData reads a vanilla or digital mark makes."""

    vol_shift = 0.0

    def zero_rate(self, ccy, d, t):
        return (d, RATE)

    def realised_vol(self, ticker, d):
        raise AssertionError("a smile exists: no proxy is read")


def _mark(product, k, T, call, spot=SPOT, cash=1.0):
    # The trade's own carry is flat and wrong on purpose (q = 0): on the
    # curve it is not read.
    params = {
        "spot": spot,
        "rate": RATE,
        "dividend": 0.0,
        "strike": k * SPOT,
        "maturity": T,
        "is_call": call,
        "cash_amount": cash,
    }
    spec = DerivativeSpec(
        product=product,
        underlying="AAA",
        currency="USD",
        expiry=expiry_of(T),
        params=params,
    )
    return portfolio_models.price(spec, SNAP, _Market(), params, [], SNAP)


def test_the_smiles_forward_is_the_curves(store):
    """Smile.forward reads the curve as the C++ ForwardCurve does: before
    the first expiry, between two, and past the last."""
    smile = _smile()
    c = smile.curve
    cpp = qm.ForwardCurve(
        smile.spot,
        list(c.times),
        list(c.forwards),
        [math.exp(-RATE * t) for t in c.times],
    )
    for T in (0.01, 0.1, 0.25, 0.4, 0.75, 1.0, 1.3, 2.0, 2.5, 4.0):
        assert smile.forward(T) == pytest.approx(cpp.forward(T), rel=1e-14), T
    # On an expiry it is the market's forward, not the flat carry's.
    assert smile.forward(2.0) == pytest.approx(forward(2.0), rel=1e-14)


def test_the_curves_forward_reads_each_slices_atm_vol(store):
    """k = 0 at the forward each slice was calibrated at: implied_vol at
    F_curve(T) is the slice's own ATM vol, sqrt(w(0) / T)."""
    smile = _smile()
    flat = vol_smile.Smile(**{**smile.__dict__, "curve": None})
    off = 0.0
    for sl in smile.slices:
        T = sl["ttm"]
        atm = math.sqrt(vol_smile.Smile._w(sl, 0.0) / T)
        assert smile.implied_vol(smile.forward(T), T) == pytest.approx(atm, rel=1e-12)
        off = max(off, abs(flat.implied_vol(smile.forward(T), T) - atm))
    # The flat carry's moneyness (the smile before #687) reads another vol:
    # on this market 1 to 2 vol points off at two years.
    assert off > 1e-3


def _page(product, k, payout=None, **extra):
    """The Pricing page's analytic price and the (S, T) it ran at."""
    seen = {}
    real = pricing_service._black_scholes

    def spy(product_, terms, S, r, q, sigma, T):
        seen.setdefault("S", S)
        seen.setdefault("T", T)
        return real(product_, terms, S, r, q, sigma, T)

    terms = {"strike": k}
    if payout is not None:
        terms["payout"] = payout
    terms.update(extra)
    pricing_service._black_scholes = spy
    try:
        res = pricing_service.price_scripted_product(
            ScriptedProductRequest(
                product=product,
                ticker="AAA",
                valuation_date=SNAP,
                maturity=0.75,
                engine="analytic",
                rate=RATE,
                terms=terms,
            )
        )
    finally:
        pricing_service._black_scholes = real
    return res, seen["S"], seen["T"]


@pytest.mark.parametrize("call", [True, False])
@pytest.mark.parametrize("k", [0.9, 1.0, 1.1])
def test_a_portfolio_vanilla_is_the_pages_closed_form(store, call, k):
    """Same option, same market: the portfolio's mark and the Pricing
    page's analytic price agree to 1e-10 relative (one closed form, one
    forward, one vol); measured: equal to the last bit or 1e-16."""
    page, S, T = _page("european-call" if call else "european-put", k)
    assert S == SPOT
    m = _mark("vanilla", k, T, call)
    assert m.value == pytest.approx(page.npv, rel=1e-10)
    assert m.greeks["delta"] == pytest.approx(page.greeks.delta, rel=1e-10)
    names = {p.name for p in m.model.params}
    assert "forward curve" in names
    # The forward and discount are the market's at T, not the trade's carry.
    sigma = vol_smile.smile_for("AAA", SNAP, lambda s: RATE).implied_vol(k * SPOT, T)
    F = _smile().forward(T)
    want = black(F, k * SPOT, T, sigma, math.exp(-RATE * T), call)
    assert m.value == pytest.approx(want, rel=1e-12)


def test_a_portfolio_digital_reads_the_curves_forward(store):
    """The digital's flat part is Black-76 on F(T); its skew term is the
    vanilla's vega on that forward times the smile's slope there."""
    T, k = 0.75, 1.0
    smile = _smile()
    m = _mark("digital", k, T, True)
    K = k * SPOT
    sigma = smile.implied_vol(K, T)
    F, df = smile.forward(T), math.exp(-RATE * T)
    s = sigma * math.sqrt(T)
    d1 = (math.log(F / K) + 0.5 * s * s) / s
    d2 = d1 - s
    n = lambda x: 0.5 * math.erfc(-x / math.sqrt(2.0))  # noqa: E731
    vega = df * F * math.exp(-0.5 * d1 * d1) / math.sqrt(2 * math.pi) * math.sqrt(T)
    want = df * n(d2) - vega * smile.dvol_dK(K, T)
    assert m.value == pytest.approx(want, rel=1e-12)


@pytest.mark.parametrize("k", [0.9, 1.0, 1.1])
def test_a_portfolio_digital_is_close_to_the_pages(store, k):
    """The page prices the digital as the strike derivative of the smile's
    vanillas (issue 555), the portfolio as the flat digital minus vega x
    skew, its skew a difference of 1e-3 K: the same limit by two finite
    differences. On the same forward they agree to their truncation,
    measured 6e-8 to 9e-8 relative at k = 0.9, 1.0, 1.1 (0.75 y); before
    #687 they were 4 % apart at the money (0.5374 against 0.5152)."""
    page, _S, T = _page("digital-call", k, payout=1.0)
    m = _mark("digital", k, T, True)
    assert m.value == pytest.approx(page.npv, rel=2e-7)


def test_a_later_spot_moves_the_forward_with_it(store):
    """Marked from another close, the forward moves with the spot (F / S
    held), so the mark's delta is not pinned at zero forward delta."""
    T = 0.75
    base = _mark("vanilla", 1.0, T, True)
    up = _mark("vanilla", 1.0, T, True, spot=1.01 * SPOT)
    sigma = _smile().implied_vol(SPOT, T)
    F = _smile().forward(T) * 1.01
    want = black(F, SPOT, T, sigma, math.exp(-RATE * T), True)
    assert up.value == pytest.approx(want, rel=1e-12)
    assert up.value > base.value


@pytest.mark.parametrize("k", [0.9, 1.0, 1.1])
def test_a_portfolio_future_is_the_pages_equity_forward(store, k):
    """#710: a future is the Pricing page's equity forward on the same
    market: F(T) from the curve, discounted at the typed rate, not the
    trade's flat (r, q). Agree to 1e-10 relative (measured: equal to the
    last bit)."""
    page, S, T = _page("equity-forward", k, notional=1.0)
    assert S == SPOT
    m = _mark("future", k, T, True)
    assert m.value == pytest.approx(page.npv, rel=1e-10)
    assert m.greeks["delta"] == pytest.approx(page.greeks.delta, rel=1e-10)
    assert m.greeks["rho"] == pytest.approx(page.greeks.rho, rel=1e-10)
    F, df = _smile().forward(T), math.exp(-RATE * T)
    assert m.value == pytest.approx(df * (F - k * SPOT), rel=1e-12)
    assert "forward curve" in {p.name for p in m.model.params}
    # The trade's own carry (r = 4 %, q = 0) is off by about 2 % of the
    # spot here: the check above would not pass on it.
    flat = SPOT - k * SPOT * df
    assert abs(flat - m.value) > 1e-3 * SPOT
