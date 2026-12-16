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
    if product.startswith("american"):
        # continuous exercise (issue 629) above the script's daily one, which
        # Longstaff-Schwartz bounds from below
        assert mc.npv - 4 * mc.mc_std_error < exact.npv < mc.npv + 0.02 * exact.npv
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


# --- the American call and put (issue 629) ----------------------------------

TYPED_BS = dict(spot=100.0, vol=0.2, rate=0.04, valuation_date=SNAP)


def _typed(product, k, **kw) -> ScriptedProductRequest:
    base = dict(product=product, engine="analytic", dividend=0.015, **TYPED_BS)
    return ScriptedProductRequest(**{**base, "terms": {"strike": k}, **kw})


@pytest.mark.parametrize("side", ["call", "put"])
@pytest.mark.parametrize("k", [0.8, 1.0, 1.2])
def test_the_american_is_alo_at_the_european_s_vol_and_above_it(chain, side, k):
    # On the market, the vol the European's closed form takes at the same
    # strike and expiry; the early exercise right is worth something or nothing.
    american = ps.price_scripted_product(
        _req(f"american-{side}", engine="analytic", terms={"strike": k})
    )
    european = ps.price_scripted_product(
        _req(f"european-{side}", engine="analytic", terms={"strike": k})
    )
    vol = european.diagnostics.split("at vol ")[1].split(" ")[0]
    assert f"at vol {vol} " in american.diagnostics
    assert _expiry(american) == _expiry(european)
    assert american.npv >= european.npv - 1e-10
    if side == "put":  # r > 0: the put's early exercise is worth something
        assert american.npv > european.npv * (1 + 1e-4)
    assert "Andersen-Lake-Offengenden" in american.diagnostics
    assert "continuous exercise" in american.diagnostics
    codes = [w.code for w in american.warnings]
    assert codes.count("american_continuous_exercise") == 1
    (w,) = [w for w in american.warnings if w.code == "american_continuous_exercise"]
    n = len(
        ps.qm.validate_script(
            american.script,
            SNAP.isoformat(),
            "ACT/365F",
            historical_fixings={SNAP.isoformat(): [chain.spot]},
        )["events"]
    )
    assert n == 247  # US business days to four days before the expiry, and the expiry
    assert f"{n} exercise dates only (a Bermudan)" in w.message
    assert "smile's implied vol" in w.message
    assert f"not the script's {n} exercise dates" in american.diagnostics
    assert american.mc_std_error == 0.0


def test_a_call_without_dividend_is_the_european_call():
    # Merton (1973): never exercised early
    for k in (0.9, 1.0, 1.1):
        american = ps.price_scripted_product(_typed("american-call", k, dividend=0.0))
        european = ps.price_scripted_product(_typed("european-call", k, dividend=0.0))
        assert american.npv == pytest.approx(european.npv, rel=1e-10)
        assert american.greeks.delta == pytest.approx(european.greeks.delta, rel=1e-8)
        assert american.greeks.gamma == pytest.approx(european.greeks.gamma, rel=1e-6)
        (w,) = american.warnings
        assert w.code == "american_continuous_exercise" and "(typed)" in w.message


@pytest.mark.parametrize("k", [0.9, 1.0, 1.15])
def test_the_american_call_is_the_put_with_spot_and_strike_rate_and_dividend_swapped(
    k,
):
    # McDonald-Schroder (1998): C(S, K, r, q) = P(K, S, q, r)
    S, r, q = 100.0, 0.03, 0.05
    call = ps.price_scripted_product(
        _typed("american-call", k, rate=r, dividend=q, spot=S)
    )
    put = ps.price_scripted_product(
        _typed("american-put", 1.0 / k, rate=q, dividend=r, spot=k * S)
    )
    assert call.npv == pytest.approx(put.npv, rel=1e-9)
    # a dividend above the rate: the call's early exercise is worth something
    european = ps.price_scripted_product(
        _typed("european-call", k, rate=r, dividend=q, spot=S)
    )
    assert call.npv > european.npv * (1 + 1e-4)


def test_the_american_sits_above_the_daily_bermudan_of_the_pde():
    # The PDE prices the script's daily exercise dates: continuous exercise
    # is worth more, by about 0.03 % of the price at the money (issue 629,
    # measured 0.20 bp of the spot on the put at q = 1.5 %; 0.10 % weekly)
    for product in ("american-put", "american-call"):
        alo = ps.price_scripted_product(_typed(product, 1.0, dividend=0.04))
        pde = ps.price_scripted_product(
            _typed(product, 1.0, dividend=0.04, engine="pde", model="black_scholes")
        )
        assert pde.npv < alo.npv < pde.npv * 1.0005


def test_the_american_s_greeks_are_the_engine_s_and_its_vol_differences():
    base = ps.price_scripted_product(_typed("american-put", 1.0))
    h = ps.ALO_VOL_STEP
    up = ps.price_scripted_product(_typed("american-put", 1.0, vol=0.2 + h)).greeks
    down = ps.price_scripted_product(_typed("american-put", 1.0, vol=0.2 - h)).greeks
    g = base.greeks
    assert g.delta < 0 and g.gamma > 0 and g.vega > 0 and g.rho < 0
    assert g.vanna == pytest.approx((up.delta - down.delta) / (2 * h), rel=1e-12)
    assert g.volga == pytest.approx((up.vega - down.vega) / (2 * h), rel=1e-12)
