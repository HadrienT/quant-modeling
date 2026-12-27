"""The simulation page's diagnostics (WP 29): the law of a model's paths, the
prices they imply, and the stored surface beside them. The native module
simulates for real; the database is a synthetic surface."""

import math

import pytest
from pydantic import ValidationError

from app import market_snapshot, simulation_market, stochastic_vol
from app.routers import simulation
from app.schemas import DistributionRequest

from test_script_model_choice import _market  # noqa: E402 (tests dir on sys.path)


@pytest.fixture
def store(monkeypatch):
    stochastic_vol._cache.clear()
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a: _market())
    monkeypatch.setattr(stochastic_vol, "SLV_PDE_STEPS_PER_YEAR", 50)
    yield
    stochastic_vol._cache.clear()


def _lognormal_pdf(K, F, sigma, T):
    s = sigma * math.sqrt(T)
    return math.exp(-((math.log(K / F) + 0.5 * s * s) ** 2) / (2 * s * s)) / (
        K * s * math.sqrt(2 * math.pi)
    )


def test_a_flat_svi_density_is_the_lognormal_one():
    sigma = 0.25
    slices = [
        dict(ttm=t, a=sigma * sigma * t, b=0.0, rho=0.0, m=0.0, sigma=0.1)
        for t in (0.5, 1.0)
    ]
    strikes = [60.0, 90.0, 100.0, 130.0]
    for K, q in zip(strikes, simulation_market.density(slices, 0.75, 100.0, strikes)):
        assert q == pytest.approx(_lognormal_pdf(K, 100.0, sigma, 0.75), rel=1e-12)
    assert simulation_market.implied_vols(slices, 0.75, [0.8, 1.2]) == pytest.approx(
        [sigma, sigma], rel=1e-12
    )


def test_the_market_is_only_read_where_it_is_quoted():
    slices = market_snapshot.surface_slices(_market().svi_slices)
    first, last = slices[0]["ttm"], slices[-1]["ttm"]
    assert simulation_market.implied_vols(slices, first / 2, [1.0]) == [None]
    assert simulation_market.implied_vols(slices, last * 1.5, [1.0]) == [None]
    assert simulation_market.implied_vols(slices, 1.0, [1.0])[0] > 0


def test_a_skewed_svi_density_integrates_to_one():
    slices = market_snapshot.surface_slices(_market().svi_slices)
    T, F = 1.0, 100.0 * math.exp(0.03)
    strikes = [F * math.exp(-1.5 + 3.0 * i / 3000) for i in range(3001)]
    q = simulation_market.density(slices, T, F, strikes)
    pairs = [(K, d) for K, d in zip(strikes, q) if d is not None]
    mass = sum(
        0.5 * (d0 + d1) * (K1 - K0) for (K0, d0), (K1, d1) in zip(pairs, pairs[1:])
    )
    # ln(K / F) in [-1.5, 1.5]: nearly all the mass, never more than all of it
    assert 0.99 < mass < 1.0 + 1e-6
    assert all(d >= 0 for _, d in pairs)  # no butterfly arbitrage on this surface


def test_black_scholes_typed_is_flat_and_has_no_market():
    out = simulation._distribution(
        DistributionRequest(
            model="black_scholes",
            spot=100.0,
            vol=0.2,
            rate=0.03,
            ttm=1.0,
            n_steps=12,
            n_paths=10_000,
            n_display=5,
        )
    )
    assert out.market is None and len(out.paths) == 5 and len(out.time_grid) == 13
    assert [s.time for s in out.smiles] == pytest.approx([0.25, 0.5, 1.0])
    for smile in out.smiles + [out.forward_smile]:
        assert smile.market_iv is None
        for iv, se in zip(smile.model_iv, smile.iv_stderr):
            assert iv == pytest.approx(0.2, abs=4 * se + 1e-4)
    assert out.forward_smile.start == pytest.approx(0.5)
    assert all(v == pytest.approx(0.2) for v in out.vols[0][1:])
    assert out.barrier.price < out.barrier.vanilla_price
    # the SABR reference smile is SABR's alone
    assert out.sabr_pde_grid is None
    assert all(s.pde_iv is None and s.hagan_iv is None for s in out.smiles)
    out.model_dump_json()  # no NaN left


def _sabr(**sabr):
    return simulation._distribution(
        DistributionRequest(model="sabr", spot=100.0, rate=0.0, ttm=1.0, sabr=sabr)
    )


def test_sabr_reference_smile_the_pde_meets_the_paths_and_hagan_drifts_away():
    """Issue #632: the 2D PDE has no expansion, so the Monte Carlo meets it
    within its noise at every strike; Hagan's expansion in nu^2 T parts from
    it as the maturity grows."""
    out = _sabr(alpha=2.0, beta=0.5, rho=-0.3, nu=0.6)  # about 20 % of vol
    assert out.sabr_pde_grid == [300, 120, 80]
    assert out.forward_smile.pde_iv is None and out.forward_smile.hagan_iv is None
    zs, gaps = [], []
    for s in out.smiles:
        pairs = [
            (mc, se, pde)
            for mc, se, pde in zip(s.model_iv, s.iv_stderr, s.pde_iv)
            if None not in (mc, se, pde)
        ]
        assert len(pairs) == len(s.moneyness)
        zs += [(mc - pde) / se for mc, se, pde in pairs]
        gaps.append(max(abs(h - p) for h, p in zip(s.hagan_iv, s.pde_iv)))
    # 39 strikes: measured |z| <= 2.1 on seeds 1 and 7; 4 standard errors
    # leave room for the strikes' correlation (the same paths price them all).
    assert max(map(abs, zs)) < 4
    # measured 6.6, then 36.6 bp at 0.25 and 1 year: Hagan's error grows with T
    assert gaps[0] < 1e-3 and gaps[-1] > 3 * gaps[0]


def test_sabr_reference_smile_leaves_out_prices_below_its_floor():
    """The page's default SABR before #711 (about 2 % of vol): at 0.25 year most strikes
    are many standard deviations out, their prices below 1e-6 of the forward,
    and no PDE vol is shown there; Hagan's closed form still is."""
    out = _sabr(alpha=0.2, beta=0.5, rho=-0.4, nu=0.5)
    first = out.smiles[0]
    assert first.pde_iv[0] is None and first.pde_iv[-1] is None
    assert all(h is not None for h in first.hagan_iv)
    atm = first.moneyness.index(1.0)
    assert first.pde_iv[atm] == pytest.approx(first.hagan_iv[atm], abs=1e-4)
    out.model_dump_json()


@pytest.mark.parametrize(
    "model", ["black_scholes", "sabr", "local_vol", "heston", "slv"]
)
def test_every_model_from_a_ticker_is_drawn_against_the_surface(store, model):
    out = simulation._distribution(
        DistributionRequest(
            model=model, ticker="TEST", rate=0.03, ttm=1.0, n_steps=12, n_paths=2_000
        )
    )
    assert out.market.ticker == "TEST" and out.spot > 0
    last = out.smiles[-1]
    assert last.market_iv is not None and any(v is not None for v in last.market_iv)
    density = out.histogram.market_density[-1]
    assert density is not None and any(d is not None for d in density)
    # the martingale check, within 4 standard errors at every date
    mg = out.martingale
    for mean, se, exact in zip(mg.mean, mg.stderr, mg.exact):
        assert mean == pytest.approx(exact, abs=4 * se + 1e-9)
    if model == "sabr":  # a forward to ttm: only its last date is the market's
        assert out.smiles[0].market_iv is None
        assert out.histogram.market_density[1] is None
    out.model_dump_json()


def test_inputs_are_checked():
    with pytest.raises(ValidationError, match="ticker"):
        DistributionRequest(model="local_vol", spot=100.0)
    with pytest.raises(ValidationError, match="parameters"):
        DistributionRequest(model="heston", spot=100.0)
    with pytest.raises(ValidationError, match="barrier"):
        DistributionRequest(
            model="black_scholes", spot=100.0, vol=0.2, barrier=1.1, barrier_strike=1.2
        )
    with pytest.raises(ValidationError):
        DistributionRequest(model="black_scholes", spot=100.0, vol=0.2, n_paths=50_000)


def test_a_smile_with_a_call_spread_arbitrage_is_not_a_density():
    # rho at -1 and a steep left wing: P(S_T > K) above 1 at low strikes
    bad = [
        dict(ttm=t, a=0.0077 * t, b=1.42 * t, rho=-0.999, m=-0.468, sigma=0.1275)
        for t in (1.0, 1.2)
    ]
    F = 100.0
    strikes = [F * math.exp(-0.39 + 0.69 * i / 50) for i in range(51)]
    assert not simulation_market.is_density(bad, 1.0, F, strikes)
    flat = [
        dict(ttm=t, a=0.04 * t, b=0.0, rho=0.0, m=0.0, sigma=0.1) for t in (1.0, 1.2)
    ]
    assert simulation_market.is_density(flat, 1.0, F, strikes)


def test_distribution_horizon_is_20_years_for_sabr_only():
    """Issue #711: SABR's long maturities, where Hagan's expansion fails
    most, are open to 20 years; the other models keep their 5."""
    sabr = dict(alpha=2.0, beta=0.5, rho=-0.4, nu=0.5)
    assert DistributionRequest(model="sabr", spot=100.0, ttm=20.0, sabr=sabr).ttm == 20
    with pytest.raises(ValidationError):
        DistributionRequest(model="sabr", spot=100.0, ttm=20.5, sabr=sabr)
    assert DistributionRequest(model="black_scholes", spot=100.0, ttm=5.0, vol=0.2)
    for model, kw in (
        ("black_scholes", dict(spot=100.0, vol=0.2)),
        ("heston", dict(ticker="TEST")),
        ("local_vol", dict(ticker="TEST")),
    ):
        with pytest.raises(ValidationError, match="at most 5 years"):
            DistributionRequest(model=model, ttm=10.0, **kw)
