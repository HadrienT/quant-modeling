"""model='auto' on the scripting endpoint: the model the script needs is
chosen, announced and recorded, and the stochastic-vol calibration it may
need is run once per snapshot. The real native module prices and calibrates;
only the database is replaced, by a synthetic market surface."""

import dataclasses
import math
from datetime import date

import pytest
from pydantic import ValidationError

from app import market_snapshot, pricing_service, stochastic_vol, valuation
from app.schemas import ScriptRequest

SNAP = date(2026, 9, 11)

VANILLA = "2027-09-13\n    pays max(spot() - 100, 0)\n"
BARRIER = (
    "2027-03-11\n    alive = 1\n    if spot() < 80 then alive = 0 endIf\n"
    "2027-09-13\n    if spot() < 80 then alive = 0 endIf\n"
    "    if alive = 1 then pays max(spot() - 100, 0) endIf\n"
)


def _svi(T: float) -> dict:
    """Raw SVI with a 20 % ATM vol and an equity put skew."""
    return dict(ttm=T, a=0.03 * T, b=0.1 * T, rho=-0.6, m=0.0, sigma=0.1)


def _market() -> market_snapshot.LocalVolMarket:
    K = [50.0 + 5.0 * i for i in range(21)]
    T = [0.1, 0.5, 1.0, 2.0]
    sigma = [0.2 + 0.3 * max(0.0, (100.0 - k) / 100.0) for k in K for _ in T]
    return market_snapshot.LocalVolMarket(
        ticker="TEST",
        valuation_date=SNAP,
        spot=100.0,
        dividend=0.0,
        K_grid=K,
        T_grid=T,
        sigma_loc_flat=sigma,
        svi_slices=[_svi(t) for t in (0.02, 0.1, 0.25, 0.5, 1.0, 2.0)],
        rate=0.03,
    )


@pytest.fixture
def store(monkeypatch):
    """The database replaced by one synthetic surface; counts calibrations."""
    stochastic_vol._cache.clear()
    calls = {"market": 0, "stochastic": 0}

    def local_vol_market(ticker, rate, valuation_date, horizon=None):
        calls["market"] += 1
        return _market()

    real = stochastic_vol._calibrate

    def calibrate(market):
        calls["stochastic"] += 1
        return real(market)

    monkeypatch.setattr(market_snapshot, "local_vol_market", local_vol_market)
    monkeypatch.setattr(stochastic_vol, "_calibrate", calibrate)
    monkeypatch.setattr(stochastic_vol, "SLV_PDE_STEPS_PER_YEAR", 50)
    yield calls
    stochastic_vol._cache.clear()


def _req(script, **kw):
    base = dict(script=script, rate=0.03, valuation_date=SNAP, n_paths=4000, seed=3)
    return ScriptRequest(**{**base, **kw})


def test_auto_is_the_default():
    assert _req(VANILLA, spot=100.0, vol=0.2).model == "auto"


def test_auto_needs_a_ticker_or_flat_vol_inputs():
    with pytest.raises(ValidationError, match="ticker"):
        _req(VANILLA)


def test_auto_without_a_ticker_is_flat_black_scholes_and_says_why():
    resp = pricing_service.price_script(_req(VANILLA, spot=100.0, vol=0.2))
    c = resp.model_choice
    assert (c.requested, c.model, c.code) == ("auto", "black_scholes", "no_market_data")
    assert c.calibration is None
    assert "flat_vol_smile" in {w.code for w in resp.warnings}


def test_a_vanilla_gets_local_vol_and_no_stochastic_calibration(store):
    resp = pricing_service.price_script(_req(VANILLA, ticker="TEST"))
    c = resp.model_choice
    assert (c.model, c.code) == ("local_vol", "terminal_smile")
    assert c.calibration.ticker == "TEST" and c.calibration.heston is None
    assert store["stochastic"] == 0


def test_a_barrier_gets_slv_with_its_calibration_announced(store):
    resp = pricing_service.price_script(_req(BARRIER, ticker="TEST"))
    c = resp.model_choice
    assert (c.model, c.code) == ("slv", "path_dependent")
    h, lev = c.calibration.heston, c.calibration.leverage
    assert h is not None and lev is not None
    assert -1.0 < h.rho < 0.0  # an equity put skew means negative spot/vol correlation
    assert h.iv_rmse < 0.02 and h.n_maturities == 5  # the 0.02y slice is below MIN_TTM
    assert 0.0 < lev.min <= lev.max and 0.0 <= lev.clamped_share < 1.0
    assert "model slv" in resp.diagnostics
    assert math.isfinite(resp.npv) and resp.npv > 0.0


def test_the_calibration_runs_once_per_snapshot(store):
    pricing_service.price_script(_req(BARRIER, ticker="TEST"))
    pricing_service.price_script(_req(BARRIER, ticker="TEST", seed=4))
    assert store["market"] == 2 and store["stochastic"] == 1


def test_a_hand_picked_model_is_honoured_and_labelled(store):
    resp = pricing_service.price_script(_req(VANILLA, ticker="TEST", model="heston"))
    c = resp.model_choice
    assert (c.requested, c.model, c.code) == ("heston", "heston", "user")
    assert c.calibration.heston is not None and c.calibration.leverage is None
    assert "heston_fit" in {w.code for w in resp.warnings}


def test_auto_falls_back_to_local_vol_when_the_calibration_fails(store, monkeypatch):
    def broken(market):
        raise stochastic_vol.CalibrationUnavailable("not enough maturities")

    monkeypatch.setattr(stochastic_vol, "_calibrate", broken)
    resp = pricing_service.price_script(_req(BARRIER, ticker="TEST"))
    assert (resp.model_choice.model, resp.model_choice.code) == (
        "local_vol",
        "stochastic_unavailable",
    )
    assert "stochastic_calibration_failed" in {w.code for w in resp.warnings}


def _clamp_the_leverage(monkeypatch, mass: float) -> None:
    real = stochastic_vol._calibrate  # the store fixture's
    monkeypatch.setattr(
        stochastic_vol,
        "_calibrate",
        lambda m: dataclasses.replace(real(m), leverage_clamped_mass=mass),
    )


def test_slv_is_refused_when_its_leverage_misses_the_surface(store, monkeypatch):
    # issue #881: 'slv' is an error, 'auto' takes local vol and says why,
    # 'heston' does not read the leverage and prices.
    _clamp_the_leverage(monkeypatch, 0.02)
    with pytest.raises(ValueError, match="2.00% of the probability mass"):
        pricing_service.price_script(_req(BARRIER, ticker="TEST", model="slv"))
    resp = pricing_service.price_script(_req(BARRIER, ticker="TEST"))
    assert resp.model_choice.model == "local_vol"
    (w,) = [w for w in resp.warnings if w.code == "stochastic_calibration_failed"]
    assert "probability mass" in w.message and "local_vol" in w.message
    heston = pricing_service.price_script(_req(BARRIER, ticker="TEST", model="heston"))
    assert heston.model_choice.model == "heston"


@pytest.mark.parametrize("product", ["shark-fin", "double-barrier-call"])
def test_auto_falls_back_for_a_library_product_too(store, monkeypatch, product):
    # issue #881: the shark-fin is priced part by part under the model 'auto'
    # resolved to, which must be the one left once SLV is refused; and no run
    # is set up for SLV (greeks on smoothed thresholds) and priced under
    # another model.
    from test_knock_out_api import _library

    _clamp_the_leverage(monkeypatch, 0.02)
    resp = _library(product, "auto")
    assert resp.model_choice.model == "local_vol"
    assert resp.model_choice.requested == "auto"
    codes = [w.code for w in resp.warnings]
    assert codes.count("stochastic_calibration_failed") == 1
    by_hand = _library(product, "local_vol")
    assert resp.npv == by_hand.npv and resp.greeks == by_hand.greeks
    with pytest.raises(ValueError, match="'slv' cannot be calibrated"):
        _library(product, "slv")


def test_a_hand_picked_slv_that_cannot_calibrate_is_an_input_error(store, monkeypatch):
    def broken(market):
        raise stochastic_vol.CalibrationUnavailable("not enough maturities")

    monkeypatch.setattr(stochastic_vol, "_calibrate", broken)
    with pytest.raises(ValueError, match="cannot be calibrated"):
        pricing_service.price_script(_req(BARRIER, ticker="TEST", model="slv"))


def test_the_valuation_record_names_the_model_actually_used(store):
    req = _req(BARRIER, ticker="TEST")
    priced = valuation.price("script", req)
    spec = valuation.payload("script", req, priced, ip_hash=None).model
    assert spec.name == "slv"
    assert spec.params["requested"] == "auto"
    assert spec.calibration_id == f"TEST:{SNAP.isoformat()}"
    assert set(stochastic_vol.HESTON_KEYS) <= set(spec.params)


def test_heston_targets_read_the_svi_surface():
    # A flat SVI (b = 0) has one implied vol everywhere: every target is it.
    m = _market()
    m.svi_slices = [
        dict(ttm=t, a=0.04 * t, b=0.0, rho=0.0, m=0.0, sigma=0.1)
        for t in (0.02, 0.5, 1.0)
    ]
    strikes, ttms, vols = stochastic_vol.heston_targets(m)
    assert set(ttms) == {0.5, 1.0}  # 0.02 y is under MIN_TTM
    assert len(strikes) == 2 * len(stochastic_vol.Z_POINTS)
    assert all(abs(v - 0.2) < 1e-12 for v in vols)


def test_validate_announces_the_recommendation():
    from app.schemas import ScriptValidateRequest

    out = pricing_service.validate_script(
        ScriptValidateRequest(script=BARRIER, valuation_date=SNAP)
    )
    assert out.recommendation.model == "slv"
    assert out.recommendation.code == "path_dependent"


# The Pricing page starts a library product on the valuation date, struck on
# today's spot (pricing_service._start_today). 'auto' reads that script, not
# the template, whose strike date is in the future: read as written, every
# European is a forward start and goes to SLV.
EUROPEANS = [
    "european-call",
    "european-put",
    "digital-call",
    "digital-put",
    "call-spread",
]


def _library(slug: str) -> str:
    from app import product_templates

    return product_templates.get(slug).script


@pytest.mark.parametrize("slug", EUROPEANS)
def test_a_library_european_started_today_gets_local_vol(store, slug):
    resp = pricing_service.price_script(
        _req(_library(slug), ticker="TEST"), library=True, start_today=True
    )
    assert (resp.model_choice.model, resp.model_choice.code) == (
        "local_vol",
        "terminal_smile",
    )
    assert store["stochastic"] == 0


def test_a_library_asian_stays_on_slv(store):
    # Its average still accumulates over dates to come once started today.
    resp = pricing_service.price_script(
        _req(_library("asian-call"), ticker="TEST"),
        library=True,
        start_today=True,
    )
    assert (resp.model_choice.model, resp.model_choice.code) == (
        "slv",
        "path_dependent",
    )


def test_a_library_forward_start_started_today_stays_a_forward_start(store):
    # #346: its first date reads no spot, so started today the strike fixing
    # stays three months ahead -- a forward start, on SLV -- not an ATM
    # European struck on today's close.
    resp = pricing_service.price_script(
        _req(_library("forward-start-call"), ticker="TEST"),
        library=True,
        start_today=True,
    )
    assert (resp.model_choice.model, resp.model_choice.code) == (
        "slv",
        "path_dependent",
    )
    from app import product_templates

    started = product_templates.start_on(_library("forward-start-call"), SNAP)
    fixing = started.split("k = strike * spot()")[0].strip().splitlines()[-1]
    assert (date.fromisoformat(fixing.strip()) - SNAP).days == 91


@pytest.mark.parametrize(
    "slug, model",
    [
        ("european-call", "local_vol"),
        ("one-touch", "slv"),
        ("asian-call", "slv"),
        ("forward-start-call", "slv"),
    ],
)
def test_validate_started_today_announces_what_the_pricing_page_picks(slug, model):
    from app.schemas import ScriptValidateRequest

    script = _library(slug)
    started = pricing_service.validate_script(
        ScriptValidateRequest(script=script, valuation_date=SNAP, start_today=True)
    )
    assert started.recommendation.model == model
    # As written, every strike date is in the future: a forward start.
    raw = pricing_service.validate_script(
        ScriptValidateRequest(script=script, valuation_date=SNAP)
    )
    assert raw.recommendation.model == "slv"


@pytest.mark.parametrize("slug", ["european-call", "worst-of-call"])
def test_validate_a_script_already_started_today(slug):
    # #514: the scripting page loads a library product on the valuation date
    # and validates it as it is; counting its underlyings must not read the
    # event there as a past date without a fixing.
    from app import product_templates
    from app.schemas import ScriptValidateRequest

    started = product_templates.start_on(_library(slug), SNAP)
    out = pricing_service.validate_script(
        ScriptValidateRequest(script=started, valuation_date=SNAP, start_today=True)
    )
    assert out.analysis.n_underlyings == product_templates.get(slug).underlyings
    assert all(date.fromisoformat(str(e.date)) > SNAP for e in out.events)


def test_the_scripting_page_prices_a_european_started_today_as_the_pricing_page(
    store,
):
    # #514: its script on the valuation date, the event there fixed on the
    # day's spot (historical_fixings left empty): a European on local vol,
    # not a forward start on SLV.
    from app import product_templates

    started = product_templates.start_on(_library("european-call"), SNAP)
    resp = pricing_service.price_script(
        _req(started, ticker="TEST", historical_fixings={})
    )
    assert (resp.model_choice.model, resp.model_choice.code) == (
        "local_vol",
        "terminal_smile",
    )
    assert store["stochastic"] == 0
