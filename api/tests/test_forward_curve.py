"""WP 32 F5: under QM_OPTION_DATA=chain_iv a simulation on one underlying
reads the market's forward curve, every date its own forward and discount,
instead of the flat (rate, yield) WP 31 L6 fitted at the product's last date.

The store is a fake holding a synthetic computed chain whose rate and
dividend yield both rise with the maturity (a flat 20 % smile), so a flat fit
at two years misprices a date at three months by far more than the Monte-Carlo
error. Its carry r(T) - q(T) is term-structured (3 % at three months, 1.5 % at
two years) and a cash dividend goes ex between the 0.5 y and 1 y expiries,
after the 0.75 y the closed forms are priced at (#710): a carry interpolated
between expiries, or a flat carry fitted elsewhere, misses the curve's
forward there, where a constant carry would have hidden it. The calibration
and the pricing are the real native ones."""

import math
from datetime import date, timedelta

import pytest
import quantmodeling as qm

from app import chain_iv, db, market_snapshot as ms, pricing_service, replay
from app.audit.payloads import MarketInput, MarketInputStatus
from app.schemas import ScriptRequest

SNAP = date(2026, 11, 26)
SPOT, VOL = 100.0, 0.20
TTMS = (0.25, 0.5, 1.0, 1.5, 2.0)


def zero(t):  # 3 % at three months to 5 % at two years
    return 0.03 + 0.02 * (t - 0.25) / 1.75


def yld(t):  # no dividend at three months, 3.5 % at two years
    return 0.035 * (t - 0.25) / 1.75


#: A cash dividend going ex between the 0.5 y and 1 y expiries, after
#: 0.75 y (options.chain_iv_dividends' (ttm, amount)): the forwards past it
#: are net of it, carried to their expiry.
T_DIV, DIV = 0.85, 2.0
DIVIDENDS = [(T_DIV, DIV)]


def forward(t):
    c = zero(t) - yld(t)
    f = SPOT * math.exp(c * t)
    return f - DIV * math.exp(c * (t - T_DIV)) if t > T_DIV else f


def discount(t):
    return math.exp(-zero(t) * t)


def black(f, k, t, vol, df, call=True):
    s = vol * math.sqrt(t)
    d1 = (math.log(f / k) + 0.5 * s * s) / s
    n = lambda x: 0.5 * math.erfc(-x / math.sqrt(2.0))  # noqa: E731
    c = df * (f * n(d1) - k * n(d1 - s))
    return c if call else c - df * (f - k)


def expiry_of(t):
    return SNAP + timedelta(days=round(t * 365))


def rows():
    out = []
    for t in TTMS:
        f, df = forward(t), discount(t)
        for i in range(-16, 17):
            k = 0.025 * i
            strike = f * math.exp(k)
            call = strike >= f
            price = black(f, strike, t, VOL, df, call)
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
                    implied_vol=VOL,
                    log_moneyness=k,
                    flags=0,
                )
            )
    return out


EXPIRIES = [
    db.ChainIvExpiry(expiry_of(t), "AAA", t, forward(t), discount(t), SPOT, "parity")
    for t in TTMS
]


@pytest.fixture
def store(monkeypatch):
    ms.clear_caches()
    monkeypatch.setenv(ms.OPTION_DATA_ENV, "chain_iv")
    chain = rows()
    monkeypatch.setattr(
        db,
        "options_chain_iv_load_on_or_before",
        lambda t, d: db.ChainIvLoad(SNAP, len(chain), "synthetic", 1, "parity"),
    )
    monkeypatch.setattr(db, "options_chain_iv", lambda t, d: chain)
    monkeypatch.setattr(db, "options_chain_iv_expiries", lambda t, d: EXPIRIES)
    monkeypatch.setattr(db, "price_on_or_before", lambda t, d: (SNAP, SPOT))
    monkeypatch.setattr(db, "options_chain_iv_dividends", lambda t, d: DIVIDENDS)
    yield
    ms.clear_caches()


# ── The curve as the market hands it over ─────────────────────────────────


def test_the_curve_is_the_expiries_forwards_on_the_close():
    # An expiry's forward is carried onto the close: F S / S_expiry.
    shifted = [
        db.ChainIvExpiry(
            e.expiry, e.root, e.ttm, e.forward * 1.01, e.discount, SPOT * 1.01, "parity"
        )
        for e in EXPIRIES
    ]
    c = chain_iv.MarketCurve.of(shifted + shifted[:1], SPOT, None)  # a second root
    assert c.times == TTMS
    assert c.forwards == pytest.approx([forward(t) for t in TTMS], rel=1e-14)
    assert c.discounts == pytest.approx([discount(t) for t in TTMS], rel=1e-14)
    # A typed rate replaces the discounts, not the forwards.
    typed = chain_iv.MarketCurve.of(EXPIRIES, SPOT, 0.03)
    assert typed.discounts == () and typed.kwargs()["forward_dfs"] == []


def test_the_market_carries_its_curve_under_chain_iv_only(store, monkeypatch):
    m = ms.local_vol_market("AAA", None, SNAP, 2.0)
    assert m.curve is not None and m.curve.n_expiries == len(TTMS)
    # the expiries, and the dividend's two pillars a second apart
    times = m.curve_kwargs()["forward_times"]
    assert sorted(set(times) - set(TTMS)) == pytest.approx(
        [T_DIV, T_DIV + chain_iv.DIVIDEND_GAP], abs=1e-15
    )
    monkeypatch.setenv(ms.OPTION_DATA_ENV, "legacy")
    assert ms.LocalVolMarket("AAA", SNAP, SPOT, 0.0, [], [], []).curve_kwargs() == {}


def test_one_surface_serves_every_horizon(store):
    # The grid sits on the curve's forwards, not on the flat fit at the
    # horizon: the same grid for a three-month and a two-year product.
    short = ms.local_vol_market("AAA", None, SNAP, 0.25)
    long = ms.local_vol_market("AAA", None, SNAP, 2.0)
    assert (short.rate, short.dividend) != (long.rate, long.dividend)
    assert short.K_grid == long.K_grid
    assert short.sigma_loc_flat == long.sigma_loc_flat
    # Its strikes span the log-moneyness band at the curve's forward at the
    # slices' mid maturity (dupire_from_svi.cpp's F_mid).
    # (1.125 y, past the dividend: the expiries' pillars alone read it)
    c = qm.ForwardCurve(
        SPOT, list(TTMS), [forward(t) for t in TTMS], [discount(t) for t in TTMS]
    )
    f_mid = c.forward(0.5 * (TTMS[0] + TTMS[-1]))
    assert long.K_grid[0] == pytest.approx(f_mid * math.exp(long.k_min), rel=1e-12)


# ── The acceptance of F5: an early date reads the market's forward ────────


def price(script, model, rate=None, greeks_method="none", n_paths=40_000):
    req = ScriptRequest(
        script=script,
        ticker="AAA",
        model=model,
        rate=rate,
        valuation_date=SNAP,
        n_paths=n_paths,
        seed=7,
        greeks_method=greeks_method,
        # The plain run: its error is the paths', not a multilevel target's.
        mlmc="off",
    )
    return pricing_service.price_script(req)


EARLY, LAST = expiry_of(0.25).isoformat(), expiry_of(2.0).isoformat()
# An observation at three months, the product's last date at two years.
SCRIPT = f"{EARLY}\n    pays spot()\n\n{LAST}\n    pays 1\n"


@pytest.mark.parametrize("model", ["black_scholes", "local_vol", "heston", "slv"])
def test_an_early_date_reads_the_markets_forward(store, model):
    r = price(SCRIPT, model)
    want = discount(0.25) * forward(0.25) + discount(2.0)
    assert abs(r.npv - want) <= 4.0 * r.mc_std_error + 1e-3, (r.npv, want)
    # The flat fit at two years (WP 31 L6) would have missed it:
    # DF_flat(t) F_flat(t) = S exp((c(2) - r(2)) t).
    c2 = math.log(forward(2.0) / SPOT) / 2.0
    flat = SPOT * math.exp((c2 - zero(2.0)) * 0.25) + discount(2.0)
    assert abs(flat - want) > 20.0 * r.mc_std_error + 1e-3


# ── #709: the flat carry is the curve's forward at its horizon ────────────


@pytest.mark.parametrize("horizon", [0.75, 1.25, 2.0, 3.0])
def test_the_flat_carry_is_the_curves_forward_at_its_horizon(store, horizon):
    """What reads the scalar (rate, dividend) (several underlyings,
    Hull-White, the Heston fit) sees the forward every model on one
    underlying steps on, at the product's horizon: before the dividend at
    0.75 y, past the last expiry at 3 y."""
    m = ms.local_vol_market("AAA", None, SNAP, horizon)
    want = m.curve.forward(SPOT, horizon)
    assert SPOT * math.exp((m.rate - m.dividend) * horizon) == pytest.approx(
        want, rel=1e-12
    )
    cpp = qm.ForwardCurve(SPOT, *m.curve.key())
    assert want == pytest.approx(cpp.forward(horizon), rel=1e-14)
    if horizon == 0.75:
        # a carry interpolated between the expiries spreads the dividend
        # over 0.5 y to 1 y: 1 % of the forward off at 0.75 y
        old = chain_iv.CarryCurve.of(m.expiries, SPOT).forward(horizon)
        assert abs(old / want - 1.0) > 5e-3


@pytest.mark.parametrize("horizon", [0.1, 0.75, 0.85, 1.25, 2.0, 3.0, 5.0])
def test_the_flat_discount_is_the_curves_at_its_horizon(store, horizon):
    """#719: the flat rate discounts as the C++ ForwardCurve does at the
    horizon (ln DF linear between the pillars, the last segment's forward
    rate past the last): before the first expiry, between two, on the
    dividend, past the last. This store's zero rate is linear in T, so a
    zero rate interpolated linearly would match at the expiries only, and
    held flat past two years it is 1e-3 of the discount off at three."""
    m = ms.local_vol_market("AAA", None, SNAP, horizon)
    cpp = qm.ForwardCurve(SPOT, *m.curve.key()).discount(horizon)
    assert math.exp(-m.rate * horizon) == pytest.approx(cpp, rel=1e-12, abs=0.0)
    assert m.curve.discount(horizon) == pytest.approx(cpp, rel=1e-14, abs=0.0)
    times, dfs = list(m.curve.times), list(m.curve.discounts)
    assert qm.discount_factors(times, dfs, [horizon])[0] == pytest.approx(
        cpp, rel=1e-15, abs=0.0
    )
    # A typed rate replaces the discount: the market's stays reported.
    typed = ms.local_vol_market("AAA", 0.03, SNAP, horizon)
    assert typed.rate == 0.03
    assert math.exp(-typed.carry.market_rate * horizon) == pytest.approx(
        cpp, rel=1e-12, abs=0.0
    )
    if horizon == 3.0:
        flat_zero = -math.log(discount(2.0)) / 2.0
        assert abs(math.exp(-flat_zero * horizon) / cpp - 1.0) > 1e-3


def test_a_typed_rate_discounts_the_curves_forwards(store):
    r = price(SCRIPT, "black_scholes", rate=0.03)
    want = math.exp(-0.03 * 0.25) * forward(0.25) + math.exp(-0.03 * 2.0)
    assert abs(r.npv - want) <= 4.0 * r.mc_std_error + 1e-3, (r.npv, want)


def test_the_adjoint_risks_split_rho_by_expiry(store):
    r = price(SCRIPT, "black_scholes", greeks_method="aad", n_paths=8192)
    risks = {x.label: x.value for x in r.risks}
    zeros = {k: v for k, v in risks.items() if k.startswith("zero[")}
    yields = {k: v for k, v in risks.items() if k.startswith("div_yield[")}
    # one per market expiry: the dividend's pillars are booked on the
    # expiries around it (#719)
    assert sorted(zeros) == sorted(f"zero[{t:.10g}]" for t in TTMS)
    assert sorted(yields) == sorted(f"div_yield[{t:.10g}]" for t in TTMS)
    assert sum(zeros.values()) == pytest.approx(risks["rate"], rel=1e-9)
    assert sum(yields.values()) == pytest.approx(risks["div"], rel=1e-9)
    # The payment at two years is a zero coupon: -2 DF(2) on its own pillar.
    assert zeros["zero[2]"] == pytest.approx(-2.0 * discount(2.0), rel=1e-6)


# ── F6: the closed forms read the curve at their expiry ───────────────────


def analytic(product, **kw):
    from app.schemas import ScriptedProductRequest

    req = dict(product=product, ticker="AAA", valuation_date=SNAP, maturity=0.75)
    return pricing_service.price_scripted_product(
        ScriptedProductRequest(**{**req, **kw})
    )


@pytest.mark.parametrize(
    "product", ["european-call", "european-put", "digital-call", "equity-forward"]
)
def test_a_closed_form_between_expiries_is_the_monte_carlos(store, product):
    # 0.75 y falls between two expiries: the closed form reads the forward
    # the Monte Carlo steps on (ln F linear in T), not a carry rate
    # interpolated on its own.
    unit = {"payout": 1.0} if product.startswith("digital") else {}
    exact = analytic(product, engine="analytic", terms=unit)
    assert exact.mc_std_error == 0.0
    if product.startswith("digital"):
        # a digital carries its skew term (issue 555), which the flat
        # Monte Carlo misses: it is the strike derivative of the closed-form
        # call on the same curve instead
        h = 1e-3

        def call(k):
            return analytic("european-call", engine="analytic", terms={"strike": k})

        lo, hi = call(1 - h), call(1 + h)
        S = float(exact.diagnostics.split("x spot ")[1].split(",")[0])
        assert exact.npv == pytest.approx((lo.npv - hi.npv) / (2 * h * S), rel=1e-5)
    else:
        mc = analytic(product, model="black_scholes", n_paths=200_000, seed=3)
        assert abs(exact.npv - mc.npv) <= max(
            4 * mc.mc_std_error, 1e-9 * abs(exact.npv)
        )
    # Rho and the dividend risk by pillar: exact, summing to the formula's
    # rho, on the two pillars around 0.75 y: the 0.5 y expiry and the
    # dividend's ex-date, 0.85 y, which is booked on the expiries around it,
    # 0.5 y and 1 y (#719).
    risks = {x.label: x.value for x in exact.risks}
    zeros = {k: v for k, v in risks.items() if k.startswith("zero[")}
    assert len(zeros) == len(TTMS) and all(x.std_error == 0.0 for x in exact.risks)
    assert sum(zeros.values()) == pytest.approx(exact.greeks.rho, rel=1e-9)
    read = {k for k, v in risks.items() if v != 0.0}
    assert read == {"zero[0.5]", "zero[1]", "div_yield[0.5]", "div_yield[1]"}


def test_a_typed_rate_keeps_the_curves_forward_in_the_closed_form(store):
    exact = analytic("equity-forward", engine="analytic", rate=0.03)
    mc = analytic("equity-forward", model="black_scholes", rate=0.03, n_paths=50_000)
    assert abs(exact.npv - mc.npv) <= max(4 * mc.mc_std_error, 1e-9 * abs(exact.npv))
    # A flat typed rate has no pillar of its own: the dividend yields only.
    assert not any(x.label.startswith("zero[") for x in exact.risks)


# ── The replay of a valuation recorded before the curve ───────────────────


def test_an_input_read_on_one_side_is_not_a_revision():
    recorded = [{"name": "carry:AAA", "value_hash": "a", "as_of": "2026-11-26"}]

    def read(name, value_hash):
        return MarketInput(
            name=name,
            source="db",
            as_of="2026-11-26",
            status=MarketInputStatus.OBSERVED,
            value_hash=value_hash,
        )

    current = [read("carry:AAA", "a"), read("forward_curve:AAA", "b")]
    assert replay._drifted(recorded, current) == []
    current[0] = read("carry:AAA", "c")
    assert [d.name for d in replay._drifted(recorded, current)] == ["carry:AAA"]
