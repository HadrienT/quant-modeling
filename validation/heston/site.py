"""The site's own route to a price, from the product's name to the response,
on the frozen SPY market: only the reading of the database is replaced."""

from __future__ import annotations

import os
from contextlib import contextmanager
from datetime import date, timedelta
from functools import lru_cache
from typing import Dict, List, Tuple

import quantmodeling as qm

from api.app import chain_iv, market_snapshot
from api.app import pricing_service as ps
from api.app import product_templates as pt
from api.app.schemas import ScriptedProductRequest

from .. import common as co

PRODUCTS = {
    "put": "down-and-in-put",
    "forward": "forward-start-call",
    "cliquet": "cliquet",
}


def stored(m: co.Market) -> market_snapshot.LocalVolMarket:
    keys = ("ttm", "a", "b", "rho", "m", "sigma")
    return market_snapshot.LocalVolMarket(
        ticker="SPY",
        valuation_date=co.VALUATION,
        spot=m.spot,
        dividend=m.dividend,
        rate=m.rate,
        K_grid=m.K_grid,
        T_grid=m.T_grid,
        sigma_loc_flat=m.sigma_loc,
        svi_slices=[
            dict(zip(keys, x[:6]), quotes=[(x[6],), (x[7],)]) for x in m.slices
        ],
        curve=chain_iv.MarketCurve(
            tuple(m.curve_times), tuple(m.curve_forwards), tuple(m.curve_dfs)
        ),
        carry=chain_iv.MarketCarry(
            horizon=1.0,
            market_rate=m.rate,
            carry=m.rate - m.dividend,
            rate=m.rate,
            dividend=m.dividend,
            typed=False,
            interest=1.0,
        ),
        surface_model="essvi",
        option_data="chain_iv",
    )


@contextmanager
def _store(m: co.Market):
    env = {"QM_OPTION_DATA": "chain_iv", "QM_VOL_SURFACE": "essvi"}
    old = {k: os.environ.get(k) for k in env}
    real = market_snapshot.local_vol_market, market_snapshot.snapshot_date
    os.environ.update(env)
    market_snapshot.local_vol_market = lambda *a, **k: stored(m)
    market_snapshot.snapshot_date = lambda *a, **k: co.VALUATION
    try:
        yield
    finally:
        market_snapshot.local_vol_market, market_snapshot.snapshot_date = real
        for k, v in old.items():
            os.environ.pop(k) if v is None else os.environ.update({k: v})


def price(m: co.Market, name: str, **fields):
    request = ScriptedProductRequest(
        product=PRODUCTS[name],
        ticker="SPY",
        model="heston",
        valuation_date=co.VALUATION,
        **fields,
    )
    with _store(m):
        return ps.price_scripted_product(request)


@lru_cache(None)
def scripts(name: str) -> Tuple[str, List[Tuple[str, str]]]:
    """(the product's script struck today, its signed parts)."""
    args = (PRODUCTS[name], {}, co.VALUATION)
    return (
        pt.render(*args, start=co.VALUATION),
        pt.render_parts(*args, start=co.VALUATION),
    )


@lru_cache(None)
def times(name: str) -> List[float]:
    """The script's dates after today, in years."""
    eve = co.VALUATION - timedelta(days=1)
    out = qm.validate_script(scripts(name)[0], eve.isoformat(), "ACT/365F")
    dates = [date.fromisoformat(e["date"]) for e in out["events"]]
    return [(d - co.VALUATION).days / 365.0 for d in dates if d > co.VALUATION]


def heston(m: co.Market) -> Dict[str, float]:
    """The parameters the site fits to this market."""
    from api.app import stochastic_vol as sv

    fit = qm.calibrate_heston(*sv.heston_targets(stored(m)), m.spot, m.rate, m.dividend)
    return {k: float(fit[k]) for k in sv.HESTON_KEYS}
