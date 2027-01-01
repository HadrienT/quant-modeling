"""Scripts on several underlyings (spot(0), spot(1)...): correlated
Black-Scholes, inputs typed or read from the database. The native module
prices for real; the database is a fake with two correlated price histories."""

from datetime import date, timedelta

import numpy as np
import pandas as pd
import pytest
from pydantic import ValidationError

from app import db, multi_asset_market, pricing_service, valuation, vol_smile
from app.schemas import ScriptRequest

D = date(2026, 9, 11)
WORST_OF = (
    "2026-12-10\n    s0 = spot(0)\n    s1 = spot(1)\n\n"
    "2027-09-10\n    pays 1000 * max(min(spot(0) / s0, spot(1) / s1) - 1, 0)\n"
)
TYPED = [dict(spot=100.0, vol=0.25), dict(spot=50.0, vol=0.3, dividend=0.01)]


def _req(**kw):
    base = dict(script=WORST_OF, rate=0.03, valuation_date=D, n_paths=4000)
    return ScriptRequest(**{**base, **kw})


@pytest.fixture
def store(monkeypatch):
    """Two stocks whose daily log returns have correlation ~0.6, no option
    chain for either (so their vols are realised-vol proxies)."""
    rng = np.random.default_rng(0)
    days = pd.bdate_range(D - timedelta(days=400), D)
    z = rng.standard_normal((len(days), 2))
    z[:, 1] = 0.6 * z[:, 0] + 0.8 * z[:, 1]
    closes = {
        "AAA": 100 * np.exp(np.cumsum(0.015 * z[:, 0])),
        "BBB": 50 * np.exp(np.cumsum(0.02 * z[:, 1])),
    }
    wide = pd.DataFrame(closes, index=days.tz_localize("UTC"))

    def history(t, since):
        return [(d.date(), float(v)) for d, v in wide[t].items() if d.date() >= since]

    monkeypatch.setattr(
        db,
        "price_on_or_before",
        lambda t, d: (days[-1].date(), float(wide[t].iloc[-1])),
    )
    monkeypatch.setattr(db, "dividend_yield_on_or_before", lambda t, d: (D, 0.01))
    monkeypatch.setattr(db, "ticker_currency", lambda t: "USD")
    monkeypatch.setattr(db, "price_history", history)
    monkeypatch.setattr(db, "prices_wide", lambda ts, since: wide[list(ts)])
    monkeypatch.setattr(vol_smile, "smile_for", lambda *a, **k: None)
    return wide


def test_typed_underlyings_price_under_correlated_black_scholes():
    resp = pricing_service.price_script(
        _req(underlyings=TYPED, correlation=[[1, 0.5], [0.5, 1]])
    )
    c = resp.model_choice
    assert (c.model, c.code) == ("black_scholes", "multi_asset")
    assert [u.vol for u in c.underlyings] == [0.25, 0.3]
    assert c.correlation_source == "typed"
    assert {"correlation", "flat_vol_smile"} <= {w.code for w in resp.warnings}
    assert "2 correlated assets" in resp.diagnostics
    assert resp.npv > 0


def test_a_worst_of_is_worth_more_when_its_assets_move_together():
    def price(rho):
        return pricing_service.price_script(
            _req(underlyings=TYPED, correlation=[[1, rho], [rho, 1]], seed=7)
        ).npv

    assert price(0.9) > price(0.0)


def test_tickers_read_spots_vols_and_historical_correlation(store):
    resp = pricing_service.price_script(
        _req(underlyings=[dict(ticker="AAA"), dict(ticker="bbb")])
    )
    c = resp.model_choice
    assert [u.ticker for u in c.underlyings] == ["AAA", "BBB"]
    assert all("realised" in u.vol_source for u in c.underlyings)
    # Daily moves of 1.5 % and 2 %: about 24 % and 32 % a year.
    assert c.underlyings[0].vol == pytest.approx(0.015 * np.sqrt(252), rel=0.15)
    assert c.correlation[0][1] == pytest.approx(0.6, abs=0.1)
    assert c.correlation_source.startswith("historical")
    assert [w.code for w in resp.warnings].count("vol_proxied") == 2
    assert "correlation_sparse_history" not in {w.code for w in resp.warnings}


def test_holes_in_the_stored_history_are_reported(store, monkeypatch):
    holed = store.drop(store.index[100:130])  # six weeks missing
    monkeypatch.setattr(db, "prices_wide", lambda ts, since: holed[list(ts)])
    resp = pricing_service.price_script(
        _req(underlyings=[dict(ticker="AAA"), dict(ticker="BBB")])
    )
    sparse = [w for w in resp.warnings if w.code == "correlation_sparse_history"]
    assert sparse and "1 gap(s)" in sparse[0].message


def test_the_valuation_record_lists_the_underlyings(store):
    req = _req(underlyings=[dict(ticker="AAA"), dict(ticker="BBB")])
    priced = valuation.price("script", req)
    names = {i.name for i in priced.market_inputs}
    assert {"spot:AAA", "vol:BBB", "correlation:AAA/BBB"} <= names
    spec = valuation.payload("script", req, priced, ip_hash=None).model
    assert spec.params["ticker[1]"] == "BBB"


def test_too_little_common_history_is_an_error_not_a_guess(store, monkeypatch):
    monkeypatch.setattr(db, "prices_wide", lambda ts, since: store[list(ts)].tail(10))
    with pytest.raises(multi_asset_market.MarketDataUnavailable, match="common daily"):
        pricing_service.price_script(
            _req(underlyings=[dict(ticker="AAA"), dict(ticker="BBB")])
        )


def test_the_number_of_underlyings_must_match_the_script():
    three = TYPED + [dict(spot=10.0, vol=0.2)]
    with pytest.raises(ValueError, match="reads 2 underlying"):
        pricing_service.price_script(
            _req(underlyings=three, correlation=np.eye(3).tolist())
        )


def test_malformed_multi_asset_requests_are_refused():
    with pytest.raises(ValidationError, match="correlation"):
        _req(underlyings=TYPED)
    with pytest.raises(ValidationError, match="every entry"):
        _req(underlyings=[dict(ticker="AAA"), dict(spot=1.0, vol=0.2)])
    with pytest.raises(ValidationError, match="single-underlying"):
        _req(underlyings=TYPED, correlation=[[1, 0], [0, 1]], model="slv")


# ── Multi-asset local vol (issue #86) ────────────────────────────────────────


def _surface(ticker, snap, level):
    from app import market_snapshot

    K = [40.0 + 10.0 * i for i in range(15)]
    T = [0.1, 0.5, 1.0, 2.0]
    return market_snapshot.LocalVolMarket(
        ticker=ticker,
        valuation_date=snap,
        spot=100.0 if ticker == "AAA" else 50.0,
        dividend=0.01,
        K_grid=K,
        T_grid=T,
        sigma_loc_flat=[level for _ in K for _ in T],
        rate=0.03,
    )


@pytest.fixture
def surfaces(store, monkeypatch):
    from app import market_snapshot

    snaps = {"AAA": D, "BBB": D}
    monkeypatch.setattr(
        market_snapshot,
        "local_vol_market",
        lambda t, r, d: _surface(t, snaps[t], 0.25 if t == "AAA" else 0.3),
    )
    return snaps


def test_every_stored_chain_gives_each_asset_its_own_local_vol(surfaces):
    resp = pricing_service.price_script(
        _req(underlyings=[{"ticker": "AAA"}, {"ticker": "BBB"}])
    )
    c = resp.model_choice
    assert (c.model, c.code) == ("local_vol", "multi_asset_local_vol")
    assert all("Dupire surface" in u.vol_source for u in c.underlyings)
    assert [u.spot for u in c.underlyings] == [100.0, 50.0]  # the surfaces' closes
    assert "one Dupire surface each" in resp.diagnostics
    assert "flat_vol_smile" not in {w.code for w in resp.warnings}


def test_chains_of_different_dates_fall_back_to_black_scholes_and_say_why(surfaces):
    surfaces["BBB"] = D - timedelta(days=1)
    resp = pricing_service.price_script(
        _req(underlyings=[{"ticker": "AAA"}, {"ticker": "BBB"}])
    )
    c = resp.model_choice
    assert (c.model, c.code) == ("black_scholes", "multi_asset")
    assert "different dates" in c.reason


def test_local_vol_asked_without_surfaces_is_refused(store):
    with pytest.raises(ValueError, match="several underlyings"):
        pricing_service.price_script(
            _req(underlyings=[{"ticker": "AAA"}, {"ticker": "BBB"}], model="local_vol")
        )


# ── Bates on several underlyings (WP 43 lot 2) ───────────────────────────────

CRASH = "2027-09-10\n    if spot(0) < 70 and spot(1) < 35 then pays 1000 endIf\n"


@pytest.fixture
def bates(surfaces, monkeypatch):
    """Each asset's Bates fit given, not calibrated (test_jump_models.py does)."""
    from app import jump_models

    def fit(market, model):
        first = market.ticker == "AAA"
        params = dict(v0=0.04, kappa=2.0, theta=0.04, xi=0.3, rho=-0.6)
        params |= dict(
            jump_intensity=1.0 if first else 0.5, jump_mean=-0.15, jump_vol=0.1
        )
        return jump_models.JumpFit(
            ticker=market.ticker,
            snapshot=market.valuation_date,
            model=model,
            params=params,
            iv_rmse=0.004,
            iv_worst=0.01,
            n_quotes=80,
            n_maturities=6,
            heston_iv_rmse=0.005,
            profile=(),
            seconds=0.1,
        )

    monkeypatch.setattr(jump_models, "calibrate", fit)


def _bates(**kw):
    tickers = [dict(ticker="AAA"), dict(ticker="BBB")]
    return _req(**{**dict(model="bates", underlyings=tickers, script=CRASH), **kw})


def test_bates_prices_several_underlyings_and_both_ends_of_the_common_jumps(bates):
    req = _bates(n_paths=20_000)
    priced = valuation.price("script", req)
    r, c = priced.response, priced.response.model_choice
    assert c.model == "bates" and "one Bates each" in r.diagnostics
    assert [u.jumps.iv_rmse for u in c.underlyings] == [0.004, 0.004]
    # half of the rarest jumps, BBB's 0.5 a year
    assert (c.common_jumps.share, c.common_jumps.intensity) == (0.5, 0.25)
    ends = c.common_jumps
    noise = 4 * (ends.npv_none_std_error + ends.npv_all_std_error)
    assert ends.npv_none + noise < ends.npv_all  # crashing together
    assert ends.npv_none < r.npv < ends.npv_all
    params = valuation.payload("script", req, priced, ip_hash=None).model.params
    assert params["jump_intensity[1]"] == 0.5
    assert params["common_jump_share"] == 0.5


def test_the_common_share_is_an_edit_and_an_end_is_not_priced_twice(bates):
    r = pricing_service.price_script(
        _bates(model_overrides=dict(common_jumps=dict(share=1.0)))
    )
    used = r.model_choice.common_jumps
    assert used.share == 1.0 and used.npv_all == r.npv
    # an assumption edited, not a calibrated value: still the market's fits
    assert r.model_choice.scenario is None


@pytest.mark.parametrize("share, runs", [(0.5, 3), (1.0, 2)])
def test_the_ends_of_the_common_jumps_run_on_capped_paths(
    bates, monkeypatch, share, runs
):
    """On many paths the two ends may not cost the answer its time (408)."""
    monkeypatch.setattr(pricing_service, "HHW_ADJOINT_PATH_STEPS", 400_000)
    import quantmodeling as qm

    paths, price = [], qm.price_script

    def spy(*args, **kw):
        paths.append(args[9])
        return price(*args, **kw)

    monkeypatch.setattr(qm, "price_script", spy)
    r = pricing_service.price_script(
        _bates(n_paths=16_384, model_overrides=dict(common_jumps=dict(share=share)))
    )
    assert paths[0] == 16_384 and len(paths) == runs
    assert all(0 < n < 16_384 for n in paths[1:])
    ends = r.model_choice.common_jumps
    assert ends.npv_none < ends.npv_all


@pytest.mark.parametrize("steps, remedy", [(None, "takes 252"), (504, None)])
def test_the_greeks_time_step_warning_gives_its_remedy(
    bates, monkeypatch, steps, remedy
):
    monkeypatch.setattr(pricing_service, "_SCHEMES_PART_ERRORS", -1.0)
    monkeypatch.setattr(pricing_service, "_SCHEMES_PART_SHARE", -1.0)
    r = pricing_service.price_script(
        _bates(greeks_method="aad", n_paths=1024, steps_per_year=steps)
    )
    (message,) = [w.message for w in r.warnings if w.code == "heston_greeks_time_step"]
    assert (remedy in message) if remedy else ("More steps" not in message)


@pytest.mark.parametrize("model", ["bates", "local_vol"])
def test_one_underlying_in_the_list_is_told_where_it_goes(bates, model):
    with pytest.raises(ValueError, match=f"'{model}' on one underlying takes `ticker`"):
        pricing_service.price_script(
            _bates(
                model=model,
                script="2027-09-11\n    pays spot()\n",
                underlyings=[dict(ticker="AAA")],
            )
        )


def test_bates_greeks_come_from_an_adjoint_run_on_each_asset(bates):
    r = pricing_service.price_script(
        _bates(script=WORST_OF, greeks_method="aad", n_paths=4000)
    )
    names = {x.label for x in r.risks}
    assert {"spot[0]", "spot[1]", "jump_intensity[1]", "v0[0]"} <= names
    assert "greeks from a second, adjoint run" in r.diagnostics


def test_bates_on_several_underlyings_refuses_what_it_cannot_price(bates, surfaces):
    with pytest.raises(ValidationError, match="give tickers"):
        _req(underlyings=TYPED, correlation=[[1, 0], [0, 1]], model="bates")
    with pytest.raises(ValueError, match="applies to model='bates'"):
        pricing_service.price_script(
            _bates(
                model="local_vol", model_overrides=dict(common_jumps=dict(share=1.0))
            )
        )
    surfaces["BBB"] = D - timedelta(days=1)
    with pytest.raises(ValueError, match="different dates"):
        pricing_service.price_script(_bates())
