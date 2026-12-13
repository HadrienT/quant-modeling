"""The closed form of a library product (engine='analytic', issues 313 and
555): the European and digital calls and puts and the forward under
Black-Scholes at the stored smile's implied vol at the option's own strike
and expiry, a digital as the strike derivative of that market price (its
skew term included). The products start today: the strike is k times
today's spot.

Properties: at the money, the closed form is the script's own Monte-Carlo
price under the same flat vol, within its error; away from it, the vanilla is
Black-Scholes at the smile's vol at its strike, and the digital is the flat
formula minus its skew term, -vega x dsigma/dK; its greeks are the formula's
derivatives at a fixed strike, each vol held at its strike (sticky strike,
checked against central differences of the closed form itself); call-put
parity, and a digital call plus its put pays the payout; a product without a
closed form is refused.
"""

import math
from types import SimpleNamespace

import pytest

from app import market_snapshot, method_coverage, pricing_service as ps
from app import product_templates
from app.schemas import ScriptedProductRequest
from test_market_vega import RATE, SNAP, _market


@pytest.fixture
def chain(monkeypatch):
    m = _market()
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a: m)
    return m


#: The equity closed forms priced on a ticker's market, started today.
ON_A_MARKET = [
    slug
    for slug, cov in method_coverage.ANALYTIC.items()
    if method_coverage.refusal(slug, "analytic", method_coverage.NOW, False) is None
    and product_templates.get(slug).market != "rates"
    and product_templates.get(slug).underlyings == 1
]


def _req(product: str, **kw) -> ScriptedProductRequest:
    base = dict(product=product, ticker="TEST", rate=RATE, valuation_date=SNAP)
    return ScriptedProductRequest(**{**base, **kw})


@pytest.mark.parametrize("product", ON_A_MARKET)
def test_the_closed_form_is_the_scripts_flat_vol_price(chain, product):
    # At the money a vanilla's vol is the smile's at-the-money one, the flat
    # Black-Scholes Monte Carlo's. A digital also carries the skew there:
    # the flat Monte Carlo misses it (test below), so only its script is
    # compared.
    exact = ps.price_scripted_product(_req(product, engine="analytic"))
    mc = ps.price_scripted_product(
        _req(product, model="black_scholes", n_paths=200_000, seed=3)
    )
    assert exact.mc_std_error == 0.0
    assert exact.diagnostics.startswith("Analytic ")
    assert exact.script == mc.script
    if product.startswith("digital"):
        return
    assert abs(exact.npv - mc.npv) <= max(4 * mc.mc_std_error, 1e-10 * abs(exact.npv))


def _smile_vol(chain, script):
    """The smile's implied vol at an absolute strike, at the product's expiry."""
    timing = SimpleNamespace(script=script, day_count="ACT/365F")
    original = ps._atm_implied_vol
    return lambda K: original(timing, chain, SNAP, True, strike=K)


def _expiry(response) -> float:
    return float(response.diagnostics.split("T = ")[1].split(" ")[0])


@pytest.mark.parametrize("k", [0.8, 0.9, 1.1, 1.2])
@pytest.mark.parametrize("w", [1.0, -1.0])
def test_away_from_the_money_each_strike_has_the_smiles_vol(chain, k, w):
    # Issue 555: the at-the-money vol for every strike left the analytic
    # tab up to +117 % off the market at 120 % of spot on SPY.
    call = w > 0
    vanilla = ps.price_scripted_product(
        _req(
            "european-call" if call else "european-put",
            engine="analytic",
            terms={"strike": k},
        )
    )
    digital = ps.price_scripted_product(
        _req(
            "digital-call" if call else "digital-put",
            engine="analytic",
            terms={"strike": k, "payout": 100.0},
        )
    )
    vol = _smile_vol(chain, vanilla.script)
    S, K, T = chain.spot, k * chain.spot, _expiry(vanilla)
    sigma = vol(K)
    assert sigma != pytest.approx(vol(S), rel=1e-3)  # the fixture has a smile
    assert f"vol {sigma:.4f}" in vanilla.diagnostics
    r, q = vanilla_rate_dividend(vanilla, chain, k, sigma, T)
    flat, greeks, _ = ps._black_scholes(
        "european-call" if call else "european-put", {"strike": k}, S, r, q, sigma, T
    )
    assert vanilla.npv == pytest.approx(flat, rel=1e-12)
    # The digital: the flat formula at the smile's vol at K, minus its skew
    # term, -w x payout x vega x dsigma/dK (Gatheral, The Volatility
    # Surface, ch. 1; Hull, ch. 26).
    h = 1e-5 * K  # the smile is smooth: a small step, no visible cancellation
    skew = (vol(K + h) - vol(K - h)) / (2 * h)
    plain, _, _ = ps._black_scholes(
        "digital-call" if call else "digital-put",
        {"strike": k, "payout": 100.0},
        S,
        r,
        q,
        sigma,
        T,
    )
    expected = plain - w * 100.0 * greeks["vega"] * skew
    assert digital.npv == pytest.approx(expected, rel=1e-6)
    assert abs(expected - plain) > 1e-3 * abs(plain)  # the skew is not negligible


def vanilla_rate_dividend(response, chain, k, sigma, T):
    """The flat (r, q) the closed form used: the fixture has no curve, so the
    request's rate and the snapshot's dividend."""
    assert getattr(chain, "curve", None) is None
    return RATE, chain.dividend


@pytest.mark.parametrize("product", ON_A_MARKET)
def test_the_greeks_are_the_formulas_derivatives(chain, product, monkeypatch):
    base = ps.price_scripted_product(_req(product, engine="analytic"))
    smile = _smile_vol(chain, base.script)
    S0 = chain.spot

    def npv(spot=S0, shift=0.0, rate=RATE):
        # the strike held in money, k' S' = k S0, and each strike's vol held
        # (sticky strike); `shift` moves the whole smile in parallel
        m = SimpleNamespace(**{**chain.__dict__, "spot": spot})
        monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a: m)
        monkeypatch.setattr(
            ps,
            "_atm_implied_vol",
            lambda *a, strike=None, **_: smile(spot if strike is None else strike)
            + shift,
        )
        return ps.price_scripted_product(
            _req(product, engine="analytic", rate=rate, terms={"strike": S0 / spot})
        ).npv

    g = base.greeks
    h = 1e-4
    assert g.delta == pytest.approx(
        (npv(spot=chain.spot * (1 + h)) - npv(spot=chain.spot * (1 - h)))
        / (2 * h * chain.spot),
        abs=1e-6,
    )
    assert g.vega == pytest.approx(
        (npv(shift=h) - npv(shift=-h)) / (2 * h), rel=1e-5, abs=1e-9
    )
    assert g.rho == pytest.approx(
        (npv(rate=RATE + h) - npv(rate=RATE - h)) / (2 * h), rel=1e-5
    )


def test_a_product_without_a_closed_form_is_refused(chain):
    with pytest.raises(ValueError, match="no closed form"):
        ps.price_scripted_product(_req("asian-call", engine="analytic"))


def test_call_put_parity_and_the_digitals_add_up(chain):
    def price(product, **terms):
        return ps.price_scripted_product(_req(product, engine="analytic", terms=terms))

    k = 1.05
    call, put = price("european-call", strike=k), price("european-put", strike=k)
    fwd = price("equity-forward", strike=k, notional=1)
    # C - P = S e^(-qT) - K e^(-rT), the forward struck at K
    assert call.npv - put.npv == pytest.approx(fwd.npv, rel=1e-10)
    assert call.greeks.delta - put.greeks.delta == pytest.approx(
        fwd.greeks.delta, rel=1e-10
    )
    assert (
        call.greeks.gamma == pytest.approx(put.greeks.gamma, rel=1e-12)
        and call.greeks.gamma > 0
    )
    dc, dp = price("digital-call", strike=k, payout=100), price(
        "digital-put", strike=k, payout=100
    )
    T = _expiry(dc)
    assert dc.npv + dp.npv == pytest.approx(100 * math.exp(-RATE * T), rel=1e-3)
    assert math.isfinite(dc.greeks.theta) and math.isfinite(call.greeks.theta)
