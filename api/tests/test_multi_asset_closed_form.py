"""The multi-asset closed forms (issue 606, multi_asset_closed_form.py):
Choi's basket and spread, Margrabe's exchange, Johnson's worst-of and
best-of, on performances started today.

Properties: each closed form is the Monte Carlo of the product's own script
under the same correlated Black-Scholes, within its error, price and
per-asset deltas and vegas (the Monte Carlo's adjoint risks); the
outperformance option at spread 0 (Margrabe) is the spread quadrature's
limit; on a market each asset is at its smile's implied vol at the strike k
x its spot and the expiry, and the response says which vol it used; a
forward start, a quanto and the rainbow call are refused.
"""

import math
from datetime import date, timedelta
from types import SimpleNamespace

import pytest

import quantmodeling as qm
from app import multi_asset_closed_form as mcf
from app import multi_asset_market, pricing_service as ps, vol_smile
from app.audit.payloads import MarketInputStatus
from app.schemas import ScriptedProductRequest

V = date(2026, 6, 1)
RATE = 0.03
CORR3 = [[1.0, 0.55, 0.3], [0.55, 1.0, 0.45], [0.3, 0.45, 1.0]]
TYPED3 = [
    {"spot": 50.0, "vol": 0.22, "dividend": 0.01},
    {"spot": 120.0, "vol": 0.35},
    {"spot": 10.0, "vol": 0.28, "dividend": 0.02},
]


def _typed(product, **kw):
    n = mcf.PRODUCTS[product][0]
    base = dict(
        product=product,
        valuation_date=V,
        underlyings=TYPED3[:n],
        correlation=[row[:n] for row in CORR3[:n]],
        rate=RATE,
    )
    return ScriptedProductRequest(**{**base, **kw})


CASES = [
    ("basket-call", {"strike": 0.95}),
    ("basket-call", {"strike": 1.1}),
    ("outperformance-option", {"spread": 0.0}),
    ("outperformance-option", {"spread": 0.05}),
    ("outperformance-option", {"spread": -0.05}),
    ("worst-of-call", {"strike": 0.9}),
    ("worst-of-call", {"strike": 1.0}),
    ("best-of-call", {"strike": 1.0}),
    ("best-of-call", {"strike": 1.2}),
]


@pytest.mark.parametrize("product,terms", CASES)
def test_the_closed_form_is_the_scripts_monte_carlo(product, terms):
    exact = ps.price_scripted_product(_typed(product, terms=terms, engine="analytic"))
    mc = ps.price_scripted_product(
        _typed(
            product,
            terms=terms,
            model="black_scholes",
            n_paths=400_000,
            seed=7,
            greeks_method="aad",
        )
    )
    assert exact.mc_std_error == 0.0
    assert exact.diagnostics.startswith("Analytic ")
    assert exact.script == mc.script
    assert abs(exact.npv - mc.npv) < 4 * mc.mc_std_error + 1e-9, (
        exact.npv,
        mc.npv,
        mc.mc_std_error,
    )
    # per asset, the bumped deltas and vegas against the adjoint risks
    mine = {r.label: r.value for r in exact.risks}
    n = mcf.PRODUCTS[product][0]
    assert set(mine) == {f"spot[{i}]" for i in range(n)} | {
        f"vol[{i}]" for i in range(n)
    }
    theirs = {r.label: r for r in mc.risks}
    for label, value in mine.items():
        r = theirs[label]
        assert abs(value - r.value) < 4 * r.std_error + 1e-6 * abs(value), (
            label,
            value,
            r.value,
            r.std_error,
        )
    assert set(exact.bumped_greeks) == {"delta", "vega"}
    assert [u.vol_source for u in exact.model_choice.underlyings] == ["typed"] * n


def test_margrabe_is_the_spread_quadrature_at_zero():
    f, v = [1.02, 0.99], [0.3, 0.2]
    corr = [[1.0, 0.4], [0.4, 1.0]]
    margrabe = mcf.unit_price(
        "outperformance-option", {"spread": 0.0}, f, v, corr, 1.5, 0.95
    )
    choi = qm.price_multi_asset_linear_analytic(
        f, v, [1.0, 0.4, 0.4, 1.0], 1.5, 0.95, [1.0, -1.0], 0.0, True, 1e-12
    )["npv"]
    assert margrabe == pytest.approx(choi, abs=1e-12)
    # and the tiniest spread is continuous with it
    near = mcf.unit_price(
        "outperformance-option", {"spread": 1e-9}, f, v, corr, 1.5, 0.95
    )
    assert abs(near - margrabe) < 1e-9


def test_johnson_inclusion_exclusion_through_the_binding():
    # max of three = the three vanillas - the pairs' minima + the minimum
    f, v, T, df, K = [1.01, 0.98, 1.03], [0.25, 0.4, 0.3], 1.2, 0.96, 1.0
    flat = [x for row in CORR3 for x in row]
    cmax = qm.price_min_max_analytic(f, v, flat, T, df, K, True, True)
    cmin = qm.price_min_max_analytic(f, v, flat, T, df, K, True, False)
    one = [
        qm.price_min_max_analytic([f[i]], [v[i]], [1.0], T, df, K, True, True)
        for i in range(3)
    ]
    pairs = [
        qm.price_min_max_analytic(
            [f[i], f[j]],
            [v[i], v[j]],
            [1.0, CORR3[i][j], CORR3[i][j], 1.0],
            T,
            df,
            K,
            True,
            False,
        )
        for i, j in ((0, 1), (0, 2), (1, 2))
    ]
    assert cmax == pytest.approx(sum(one) - sum(pairs) + cmin, abs=1e-13)


@pytest.mark.parametrize("product", ["worst-of-call", "best-of-call"])
def test_a_slow_asset_with_the_strike_at_its_forward_prices(product):
    # issue 819: the quadrature practically never returned here, and the vega
    # bump of a vol of 1e-4 reaches a vol of 0, which was refused
    vol, K = 1e-4, 1.0
    request = _typed(
        product,
        terms={"strike": K},
        engine="analytic",
        rate=0.0,
        underlyings=[
            {"spot": 50.0, "vol": vol},
            {"spot": 120.0, "vol": 0.35},
            {"spot": 10.0, "vol": 0.28},
        ],
    )
    exact = ps.price_scripted_product(request)
    assert len(exact.risks) == 6
    assert all(math.isfinite(r.value) for r in exact.risks)
    # the payoff is 1-Lipschitz in each performance: within E|S - 1| <= vol
    # sqrt(T) of the price with that asset still
    f, T = [1.0, 1.0, 1.0], 1.0
    slow = mcf.unit_price(product, {"strike": K}, f, [vol, 0.35, 0.28], CORR3, T, 1.0)
    still = mcf.unit_price(product, {"strike": K}, f, [0.0, 0.35, 0.28], CORR3, T, 1.0)
    assert abs(slow - still) <= vol
    assert slow > 0.0


def _low_vol(product, vol, **kw):
    """The issue's request: the first asset of very low vol, no rate, the
    strike at its forward."""
    return _typed(
        product,
        engine="analytic",
        rate=0.0,
        underlyings=[
            {"spot": 50.0, "vol": vol},
            {"spot": 120.0, "vol": 0.35},
            {"spot": 10.0, "vol": 0.28},
        ][: mcf.PRODUCTS[product][0]],
        **kw,
    )


# the strike at the forward, then one and two standard deviations around it,
# where the vega turns with the vol
@pytest.mark.parametrize("sds", [0.0, -1.0, 1.0, 2.0])
@pytest.mark.parametrize("vol", [1e-3, 2e-4, 1e-4, 5e-5])
@pytest.mark.parametrize("product", ["worst-of-call", "best-of-call"])
def test_the_greeks_of_an_asset_of_very_low_vol(product, vol, sds):
    # issue 844: a fixed spot bump of 1e-4 covers the whole width over which
    # the price turns (2.6318 for 2.3972 on the best-of at 1e-4), and a fixed
    # vol bump of 1e-4 asks for a negative vol under 1e-4
    terms = {"strike": 1.0 + sds * vol}
    exact = ps.price_scripted_product(_low_vol(product, vol, terms=terms))
    risks = {r.label: r.value for r in exact.risks}

    T = 1.0

    def at(f, v):
        return mcf.unit_price(
            product, terms, [f, 1.0, 1.0], [v, 0.35, 0.28], CORR3, T, 1.0
        )

    notional = exact.npv / at(1.0, vol)
    h = vol / 1000
    delta = notional * (at(1 + h, vol) - at(1 - h, vol)) / (2 * h * 50.0)
    assert risks["spot[0]"] == pytest.approx(delta, rel=2e-3)
    h = vol / 200
    vega = notional * (at(1.0, vol + h) - at(1.0, vol - h)) / (2 * h)
    assert risks["vol[0]"] == pytest.approx(vega, rel=1e-2, abs=0.05)
    assert "less for an asset that hardly moves by the expiry" in exact.diagnostics


@pytest.mark.parametrize("vol", [1e-5, 1e-6, 1e-7, 1e-9])
@pytest.mark.parametrize("product,terms", CASES)
def test_any_positive_vol_has_a_price_and_greeks(product, terms, vol):
    # under a vol of about 1e-6 the price's own rounding keeps the bump from
    # shrinking with it, and at the strike the delta is only within its bounds
    low = ps.price_scripted_product(_low_vol(product, vol, terms=terms))
    ref = ps.price_scripted_product(_low_vol(product, 1e-4, terms=terms))
    spots = [50.0, 120.0, 10.0]
    for i, (a, b) in enumerate(zip(low.risks, ref.risks)):
        assert math.isfinite(a.value)
        if not a.label.startswith("spot"):
            continue
        if vol >= 1e-6:
            assert a.value == pytest.approx(b.value, abs=0.03), a.label
        else:
            assert abs(a.value) <= 1.001 * 1000.0 / spots[i], a.label


@pytest.mark.parametrize("vol", [1e-4, 1e-5])
def test_the_deltas_of_a_spread_whose_assets_both_hardly_move(vol):
    # Margrabe: the delta of the first asset is N(d1)
    corr = [[1.0, 0.55], [0.55, 1.0]]
    f = 1.0 + 0.5 * vol
    sd = vol * math.sqrt(2 * (1 - 0.55))
    risks = mcf.greeks(
        "outperformance-option",
        {"spread": 0.0},
        [1.0, 1.0],
        [f, 1.0],
        [vol, vol],
        corr,
        1.0,
        1.0,
        1.0,
    )
    d1 = math.log(f) / sd + 0.5 * sd
    assert risks[0].value == pytest.approx(
        f * 0.5 * math.erfc(-d1 / math.sqrt(2)), rel=1e-3
    )


@pytest.mark.parametrize("product", mcf.PRODUCTS)
def test_an_ordinary_asset_keeps_its_bumps(product):
    n = mcf.PRODUCTS[product][0]
    for vol, T in ((0.01, 1.0), (0.2, 1 / 252), (0.8, 5.0)):
        assert mcf.spot_bump(product, [vol] * n, 0, T) == 1e-4
        assert mcf.vol_bump(vol) == 1e-4
    # a still asset beside one that moves: the sum's width is the other's
    if product in ("basket-call", "outperformance-option"):
        assert mcf.spot_bump(product, [1e-5] + [0.2] * (n - 1), 0, 1.0) == 1e-4


class _Smile:
    """A smile whose vol depends on the strike: 0.3 - 0.1 ln(K / S)."""

    def __init__(self, ticker, spot):
        self.ticker, self.spot = ticker, spot
        self.snapshot = V

    def implied_vol(self, K, T):
        import math

        return 0.3 - 0.1 * math.log(K / self.spot)


def _fake_market(monkeypatch, n):
    spots = [50.0, 120.0, 10.0][:n]
    tickers = ["AAA", "BBB", "CCC"][:n]

    def market(underlyings, rate, valuation_date, horizon, currency=None):
        assets = [
            multi_asset_market.AssetInput(
                ticker=t,
                spot=s,
                spot_date=valuation_date,
                dividend=0.01,
                vol=0.3,
                vol_source="at-the-money implied vol",
                vol_status=MarketInputStatus.OBSERVED,
                currency="USD",
            )
            for t, s in zip(tickers, spots)
        ]
        return multi_asset_market.MultiAssetMarket(
            assets, [row[:n] for row in CORR3[:n]], "historical (test)", []
        )

    monkeypatch.setattr(multi_asset_market, "multi_asset_market", market)
    smiles = {t: _Smile(t, s) for t, s in zip(tickers, spots)}
    monkeypatch.setattr(vol_smile, "smile_for", lambda t, d, r: smiles[t])
    return tickers, spots


@pytest.mark.parametrize(
    "product,terms,k",
    [
        ("worst-of-call", {"strike": 0.9}, 0.9),
        ("basket-call", {"strike": 1.1}, 1.1),
        ("outperformance-option", {"spread": 0.05}, 1.0),
    ],
)
def test_on_a_market_each_asset_is_at_its_smiles_vol_at_k_times_its_spot(
    monkeypatch, product, terms, k
):
    import math

    n = mcf.PRODUCTS[product][0]
    tickers, spots = _fake_market(monkeypatch, n)
    req = ScriptedProductRequest(
        product=product,
        valuation_date=V,
        underlyings=[{"ticker": t} for t in tickers],
        rate=RATE,
        terms=terms,
        engine="analytic",
    )
    r = ps.price_scripted_product(req)
    used = r.model_choice.underlyings
    want = 0.3 - 0.1 * math.log(k)
    for u, t, s in zip(used, tickers, spots):
        assert u.ticker == t
        assert u.vol == pytest.approx(want, abs=1e-15)
        assert f"strike {k:.4g} x spot = {k * s:.2f}" in u.vol_source
    assert r.model_choice.correlation_source == "historical (test)"
    # the same price as typed inputs at those vols
    typed = ps.price_scripted_product(
        ScriptedProductRequest(
            product=product,
            valuation_date=V,
            underlyings=[{"spot": s, "vol": want, "dividend": 0.01} for s in spots],
            correlation=[row[:n] for row in CORR3[:n]],
            rate=RATE,
            terms=terms,
            engine="analytic",
        )
    )
    assert r.npv == pytest.approx(typed.npv, rel=1e-14)
    assert "smile's implied vol at the strike" in r.diagnostics


def test_what_the_closed_forms_do_not_cover_is_refused(monkeypatch):
    later = V + timedelta(days=91)
    with pytest.raises(ValueError, match="starting later"):
        ps.price_scripted_product(
            _typed("worst-of-call", engine="analytic", start=later)
        )
    with pytest.raises(ValueError, match="no closed form for"):
        ps.price_scripted_product(
            ScriptedProductRequest(
                product="rainbow-call",
                valuation_date=V,
                underlyings=TYPED3,
                correlation=CORR3,
                rate=RATE,
                engine="analytic",
            )
        )

    def quanto(underlyings, rate, valuation_date, horizon, currency=None):
        a = multi_asset_market.AssetInput(
            ticker="AAA",
            spot=1.0,
            spot_date=valuation_date,
            dividend=0.0,
            vol=0.2,
            vol_source="x",
            vol_status=MarketInputStatus.OBSERVED,
            currency="EUR",
            drift_adjustment=0.01,
        )
        b = SimpleNamespace(**{**a.__dict__, "ticker": "BBB", "drift_adjustment": 0.0})
        return multi_asset_market.MultiAssetMarket([a, b], [[1, 0], [0, 1]], "x", [])

    monkeypatch.setattr(multi_asset_market, "multi_asset_market", quanto)
    with pytest.raises(ValueError, match="quanto"):
        ps.price_scripted_product(
            ScriptedProductRequest(
                product="outperformance-option",
                valuation_date=V,
                underlyings=[{"ticker": "AAA"}, {"ticker": "BBB"}],
                rate=RATE,
                engine="analytic",
            )
        )
