"""The desk-model policy (portfolio_models.py) on the fake market of
test_portfolio_valuation, with a synthetic smile where one is wanted.

Properties, not numbers: the SVI surface returns each slice's own vol at its
maturity; a digital marked on the smile is the strike derivative of the
calls priced on that smile; a local-vol Monte-Carlo on a flat surface is
Black-Scholes, and so is SLV on a vanilla-like barrier; a knocked-out barrier is worth nothing and a knocked-in one
is the vanilla; an Asian carries the average already fixed; every mark says
which model priced it."""

from __future__ import annotations

import dataclasses
import math
from datetime import date

import pytest

from api.app import portfolio_models as models
from api.app import portfolio_valuation as pv
from api.app import market_snapshot, stochastic_vol, valuation, vol_smile
from api.app import portfolio_scripts as ps
from api.app.portfolio_schemas import (
    DerivativeSpec,
    Instrument,
    Portfolio,
    ScriptSpec,
    Trade,
)
from api.tests.test_portfolio_valuation import CLOSES, END, market  # noqa: F401

TTMS = (0.25, 0.5, 1.0, 2.0)


def _slice(T: float) -> dict:
    # A skewed smile: ~20 % ATM, higher vol for low strikes.
    return {
        "ttm": T,
        "a": 0.03 * T,
        "b": 0.08 * T,
        "rho": -0.6,
        "m": 0.0,
        "sigma": 0.2,
        "rmse": 0.001,
        "converged": True,
    }


def _smile(flat_lv: float = 0.0) -> vol_smile.Smile:
    spot = CLOSES["AAA"][END]
    K = tuple(spot * x for x in (0.3, 0.6, 0.8, 1.0, 1.2, 1.5, 2.5))
    T = (0.05, 0.5, 1.0, 3.0)
    lv = flat_lv or 0.2
    return vol_smile.Smile(
        ticker="AAA",
        snapshot=END,
        spot=spot,
        rate=0.02,
        dividend=0.0,
        slices=tuple(_slice(t) for t in TTMS),
        K_grid=K,
        T_grid=T,
        sigma_loc_flat=tuple(lv for _ in K for _ in T),
    )


@pytest.fixture
def smile(monkeypatch):
    s = _smile()
    monkeypatch.setattr(
        vol_smile, "smile_for", lambda t, d, rate_at: s if t == "AAA" else None
    )
    return s


def _spec(product: str, expiry=date(2027, 3, 19), **params) -> DerivativeSpec:
    base = {
        "spot": 1.0,
        "strike": 105.0,
        "maturity": 1.0,
        "rate": 0.02,
        "dividend": 0.0,
        "vol": 0.9,
        "is_call": True,
    }
    return DerivativeSpec(
        product=product,
        underlying="AAA",
        currency="EUR",
        expiry=expiry,
        params={**base, **params},
    )


def _mark(spec: DerivativeSpec, d: date = END):
    """The desk model's mark of a script position's view (a European, a
    digital or a forward whose first date fixed its strike)."""
    return pv.mark_view(spec, d, pv.MarketData(date(2026, 1, 5)), today=END)


def _mark_position(spec: ScriptSpec, d: date = END):
    inst = Instrument(id="x", spec=spec)
    return pv.mark(inst, d, pv.MarketData(date(2026, 1, 5)), today=END)


# ── The smile ────────────────────────────────────────────────────────────────


def test_the_svi_surface_returns_each_slice_at_its_own_maturity():
    s = _smile()
    for sl in s.slices:
        K = s.forward(sl["ttm"]) * math.exp(0.1)  # k = 0.1
        w = sl["a"] + sl["b"] * (sl["rho"] * 0.1 + math.sqrt(0.01 + sl["sigma"] ** 2))
        assert s.implied_vol(K, sl["ttm"]) == pytest.approx(math.sqrt(w / sl["ttm"]))


def test_beyond_the_slices_the_implied_vol_is_held_flat_in_maturity():
    s = _smile()
    K = s.spot
    assert s.implied_vol(K, 5.0) == pytest.approx(s.implied_vol(K, TTMS[-1]))
    assert s.implied_vol(K, 0.01) == pytest.approx(s.implied_vol(K, TTMS[0]))


def test_the_smile_reads_only_the_dupire_grids_slices(monkeypatch):
    """#119: a slice select_surface_slices left out of the local-vol grid is
    left out of the vanilla smile too, so both marks read one surface."""
    vol_smile._calibrated.cache_clear()
    kept = [dict(_slice(t), in_surface=True) for t in TTMS]
    rogue = dict(_slice(0.75), in_surface=False, a=0.5)
    lv_market = market_snapshot.LocalVolMarket(
        ticker="AAA",
        valuation_date=END,
        spot=100.0,
        dividend=0.0,
        K_grid=[],
        T_grid=[],
        sigma_loc_flat=[],
        svi_slices=[rogue, *reversed(kept)],
    )
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a: lv_market)
    s = vol_smile._calibrated("AAA", END, 0.02)
    vol_smile._calibrated.cache_clear()
    assert s.ttms == sorted(TTMS)
    assert all(sl["in_surface"] for sl in s.slices)


# ── Vanillas and digitals ────────────────────────────────────────────────────


def test_a_vanilla_is_marked_at_the_smiles_implied_vol_for_its_strike(smile):
    m = _mark(_spec("vanilla", engine="analytic"))
    T = (date(2027, 3, 19) - END).days / 365.25
    assert m.model.model == "Black-Scholes on the SVI smile"
    [vol] = [p for p in m.model.params if p.name == "implied vol at K, T"]
    assert vol.status == "calibrated"
    assert vol.value == pytest.approx(smile.implied_vol(105.0, T))


def test_without_a_smile_a_vanilla_falls_back_to_the_realised_vol_proxy():
    m = _mark(_spec("vanilla", engine="analytic"))
    assert m.model.model == "Black-Scholes, flat volatility"
    assert any(p.status == "proxied" for p in m.model.params)


def test_a_digital_on_the_smile_is_minus_the_strike_derivative_of_the_calls(smile):
    """The call-spread replication, checked against a finite difference of
    calls each priced at its own strike's implied vol."""
    m = _mark(_spec("digital", payoff_type="cash-or-nothing", cash_amount=1.0))
    S = CLOSES["AAA"][END]
    T = (date(2027, 3, 19) - END).days / 365.25
    r = next(p.value for p in m.model.params if p.name == "rate")

    def call(K: float) -> float:
        req = valuation.PRODUCTS["vanilla"].request.model_validate(
            {
                "spot": S,
                "strike": K,
                "maturity": T,
                "rate": r,
                "dividend": 0.0,
                "vol": smile.implied_vol(K, T),
                "is_call": True,
                "engine": "analytic",
            }
        )
        return valuation.price("vanilla", req).response.npv

    h = 0.05
    replication = -(call(105.0 + h) - call(105.0 - h)) / (2 * h)
    assert m.value == pytest.approx(replication, rel=2e-3)
    # and the skew term is not negligible: a flat-vol digital misses it
    [corr] = [p for p in m.model.params if p.name == "skew correction"]
    assert abs(corr.value) > 1e-3


# ── Path-dependent products: library scripts with past fixings ─────────────

START = date(2026, 6, 1)
EXPIRY = date(2027, 3, 19)
S0 = CLOSES["AAA"][START]


def _scripted(slug: str, **levels) -> ScriptSpec:
    """A library product booked on START, observed every close to EXPIRY,
    its levels given in money (struck on the close of START)."""
    terms = {k: v / S0 for k, v in levels.items()}
    daily = None if slug.startswith("european") else "1D"
    return ps.book(
        slug, terms, START, "AAA", "EUR", end=EXPIRY, observation_frequency=daily
    )


@pytest.fixture(autouse=True)
def _fewer_particles(monkeypatch):
    # The SLV leverage of the synthetic smile: a test, not a price.
    monkeypatch.setattr(stochastic_vol, "SLV_PARTICLES", 10_000)


def _no_heston(monkeypatch):
    def refuse(market):
        raise stochastic_vol.CalibrationUnavailable("not enough maturities")

    monkeypatch.setattr(stochastic_vol, "calibrate", refuse)


def _bs_call(m, K: float, vol: float) -> float:
    S = CLOSES["AAA"][END]
    T = (EXPIRY - END).days / 365.25
    r = next(p.value for p in m.model.params if p.name == "rate")
    req = valuation.PRODUCTS["vanilla"].request.model_validate(
        {
            "spot": S,
            "strike": K,
            "maturity": T,
            "rate": r,
            "dividend": 0.0,
            "vol": vol,
            "is_call": True,
            "engine": "analytic",
        }
    )
    return valuation.price("vanilla", req).response.npv


def test_local_vol_on_a_flat_surface_is_black_scholes(market, monkeypatch):
    """Where Heston cannot be fitted, Dupire local vol marks it; with
    σ_loc ≡ 20 % it is Black-Scholes at 20 %: the same script priced both
    ways agrees within Monte-Carlo error."""
    flat = _smile(flat_lv=0.2)
    spec = _scripted("asian-call", strike=105.0)
    monkeypatch.setattr(vol_smile, "smile_for", lambda t, d, rate_at: flat)
    _no_heston(monkeypatch)
    lv = _mark_position(spec)
    assert "could not be here: not enough maturities" in lv.model.why
    monkeypatch.setattr(vol_smile, "smile_for", lambda t, d, rate_at: None)
    monkeypatch.setattr(pv.MarketData, "realised_vol", lambda self, t, d: (d, 0.2))
    monkeypatch.setattr(pv, "_STORE", pv.MarkStore())
    bs = _mark_position(spec)
    assert lv.model.model == "Dupire local volatility"
    assert bs.model.model == "Black-Scholes, flat volatility"
    se = math.hypot(lv.model.std_error, bs.model.std_error)
    assert lv.value == pytest.approx(bs.value, abs=4 * se)


def test_path_dependent_marks_are_stochastic_local_vol(market, smile, monkeypatch):
    """Barriers, Asians and lookbacks are marked under SLV (#83), with the
    Heston parameters and fit error in the model details, and one
    calibration per snapshot however many positions and days use it."""
    fits = []
    real = stochastic_vol._calibrate
    monkeypatch.setattr(
        stochastic_vol, "_calibrate", lambda m: fits.append(m.ticker) or real(m)
    )
    for spec in (
        _scripted("double-barrier-call", strike=105.0, low=50.0, high=1e4),
        _scripted("asian-call", strike=105.0),
    ):
        m = _mark_position(spec)
        assert m.model.model == "Stochastic-local volatility (Heston × leverage)"
        params = {p.name: p for p in m.model.params}
        for name in ("initial vol √v0", "mean reversion κ", "spot-vol correlation ρ"):
            assert params[name].status == "calibrated"
        assert 0.0 < params["Heston fit error, implied vol RMSE"].value < 0.05
        assert "particles" in params["leverage L(K, T)"].source
    assert fits == ["AAA"]


def test_slv_on_a_flat_surface_reprices_the_vanilla(market, monkeypatch):
    """The leverage makes SLV reproduce the surface's marginals: with
    σ_loc ≡ 20 %, a barrier too far to be touched is the Black-Scholes call
    at 20 %, whatever Heston's own smile."""
    monkeypatch.setattr(stochastic_vol, "SLV_PARTICLES", 50_000)
    # the smile's carry the script's: the fake market stores no EUR curve,
    # so the script runs at a rate of 0
    flat = dataclasses.replace(_smile(flat_lv=0.2), rate=0.0)
    monkeypatch.setattr(vol_smile, "smile_for", lambda t, d, rate_at: flat)
    m = _mark_position(
        _scripted("double-barrier-call", strike=105.0, low=1.0, high=1e4)
    )
    assert m.model.model.startswith("Stochastic-local volatility")
    bs = _bs_call(m, 105.0, 0.2)
    assert m.value == pytest.approx(bs, abs=4 * m.model.std_error + 0.01 * bs)


def test_a_mid_life_mark_moves_with_the_realised_path(market, monkeypatch):
    """WP 36 lot 4: the same Asian, its past closes 10 % higher, is worth
    more: its average already fixed is read off the closes."""
    monkeypatch.setattr(vol_smile, "smile_for", lambda t, d, rate_at: None)
    monkeypatch.setattr(pv.MarketData, "realised_vol", lambda self, t, d: (d, 0.2))
    spec = _scripted("asian-call", strike=105.0)
    base = _mark_position(spec)
    lifted = {
        d: c * (1.1 if START < d < END else 1.0) for d, c in CLOSES["AAA"].items()
    }
    from api.app import db

    monkeypatch.setattr(
        db,
        "price_history",
        lambda t, since: [(d, v) for d, v in sorted(lifted.items()) if d >= since],
    )
    monkeypatch.setattr(pv, "_STORE", pv.MarkStore())
    up = _mark_position(spec)
    se = math.hypot(base.model.std_error, up.model.std_error)
    assert up.value > base.value + 4 * se


def test_a_knocked_out_barrier_is_worth_nothing_and_a_knocked_in_one_the_vanilla(
    market,
):
    low = min(c for d, c in CLOSES["AAA"].items() if START < d <= END) * 1.001
    out = _mark_position(
        _scripted("double-barrier-call", strike=105.0, low=low, high=1e4)
    )
    assert out.value == pytest.approx(0.0, abs=1e-12)
    knocked_in = _mark_position(_scripted("down-and-in-put", strike=105.0, barrier=low))
    put = _mark_position(_scripted("european-put", strike=105.0))
    se = knocked_in.model.std_error
    assert knocked_in.value == pytest.approx(put.value, abs=4 * se + 0.02 * put.value)


def test_a_lookback_is_worth_at_least_the_extremum_already_reached(market):
    m = _mark_position(_scripted("fixed-lookback-call", strike=90.0))
    hi = max(c for d, c in CLOSES["AAA"].items() if START < d <= END)
    T = (EXPIRY - END).days / 365.25
    r = next(p.value for p in m.model.params if p.name == "rate")
    assert m.value >= (hi - 90.0) * math.exp(-r * T) - 3 * m.model.std_error


# ── Every derivative mark says which model priced it ─────────────────────────


def test_the_snapshot_carries_each_derivatives_model(market, smile):
    spec = _scripted("european-call", strike=105.0)
    pf = Portfolio(
        id="p",
        version=4,
        base_currency="EUR",
        instruments=[Instrument(id="c", spec=spec)],
        transactions=[
            Trade(
                id="1",
                instrument_id="c",
                trade_date=START,
                quantity=2,
                price=5.0,
            )
        ],
    )
    [pos] = pv.snapshot(pf, END).positions
    assert pos.model is not None and pos.model.engine == "Black-Scholes closed form"
    assert pos.model.why


def test_a_change_of_method_never_serves_marks_stored_by_the_old_one(monkeypatch):
    inst = Instrument(id="x", spec=_spec("vanilla", engine="analytic"))
    before = pv.MarkStore.key(inst)
    monkeypatch.setattr(pv.MarkStore, "METHOD", pv.MarkStore.METHOD + 1)
    assert pv.MarkStore.key(inst) != before


def test_the_policy_covers_every_closed_form_view():
    assert {kind for kind, _ in ps.FIXED_STRIKE.values()} == set(models.POLICY)
