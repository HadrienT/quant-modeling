"""The site's own route to a price under local vol, from the product's name to
the response, on the frozen SPY market: only the reading of the database is
replaced (validation/heston/site.py)."""

from __future__ import annotations

import re
from datetime import date, timedelta
from functools import lru_cache
from typing import Dict, List

import quantmodeling as qm

from api.app import pricing_service as ps
from api.app import product_templates as pt
from api.app.schemas import ScriptedProductRequest

from .. import common as co
from ..heston import site as heston_site

PRODUCTS = {
    "american": "american-put",
    "up_out": "up-and-out-call",
    "down_in": "down-and-in-put",
    "touch": "one-touch",
    "asian": "asian-call",
}
#: The page's default method for each: the grid where there is one.
ENGINE = {name: "mc" if name == "asian" else "pde" for name in PRODUCTS}

stored = heston_site.stored


def unit(m: co.Market, name: str) -> float:
    """From the site's amounts to ours: per 1,000 of the spot, of the payout
    (100) for the one-touch."""
    return 10.0 if name == "touch" else 1000 / m.spot


def price(m: co.Market, name: str, **fields):
    request = dict(
        product=PRODUCTS.get(name, name),
        ticker="SPY",
        model="local_vol",
        engine=ENGINE.get(name, "pde"),
        valuation_date=co.VALUATION,
    )
    with heston_site._store(m):
        return ps.price_scripted_product(
            ScriptedProductRequest(**{**request, **fields})
        )


@lru_cache(None)
def script(name: str) -> str:
    """The product's script, struck today."""
    text = pt.render(PRODUCTS[name], {}, co.VALUATION, start=co.VALUATION)
    return "\n".join(x for x in text.splitlines() if not x.startswith("#"))


def flagged(text: str) -> str:
    """The same knock-out written with a flag, for the models that do not
    condition their steps on a level."""
    if "knockOutAbove" not in text:
        return text
    text = re.sub(
        r"knockOutAbove\((.+)\)", r"if spot() >= \1 then alive = 0 endIf", text
    )
    text = text.replace("    s0 = spot()\n", "    s0 = spot()\n    alive = 1\n")
    return text.replace("pays max(", "pays alive * max(")


@lru_cache(None)
def times(name: str) -> List[float]:
    """The script's dates after today, in years."""
    eve = co.VALUATION - timedelta(days=1)
    out = qm.validate_script(script(name), eve.isoformat(), "ACT/365F")
    dates = [date.fromisoformat(e["date"]) for e in out["events"]]
    return [(d - co.VALUATION).days / 365.0 for d in dates if d > co.VALUATION]


@lru_cache(None)
def chosen() -> Dict[str, List[str]]:
    """The model 'auto' takes for every library product on one underlying, a
    stored surface at hand."""
    out: Dict[str, List[str]] = {}
    for t in pt.templates().values():
        if t.underlyings != 1 or t.market != "equity":
            continue
        text = pt.render(t.slug, {}, co.VALUATION, start=co.VALUATION)
        pick = qm.recommend_script_model(
            text,
            co.VALUATION.isoformat(),
            "ACT/365F",
            market_surface=True,
            stochastic=True,
            historical_fixings={co.VALUATION.isoformat(): [100.0]},
        )
        out.setdefault(pick["model"], []).append(t.slug)
    return out
