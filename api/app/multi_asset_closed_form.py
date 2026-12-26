"""Closed forms of the library's multi-asset products (issue 606), engine
'analytic': correlated Black-Scholes, every asset at its own vol.

- basket-call: a call on the equally weighted average performance of three
  stocks, after Choi 2018 ("Sum of all Black-Scholes-Merton models", J.
  Futures Markets 38(6)): exact in the forward-weighted factor, the
  residual factors by Gauss-Hermite converged to a relative 1e-11.
- outperformance-option: (perf_0 - perf_1 - spread)^+, a spread option by
  the same quadrature; at spread 0 Margrabe 1978's exchange option.
- worst-of-call, best-of-call: a call on the min or the max of three
  performances, Johnson 1987 ("Options on the maximum or the minimum of
  several assets", J. Financial Quant. Anal. 22(3)), its trivariate normal
  CDF by Plackett's reduction (Genz 2004).

The products pay on performances S_i(T) / S_i(0) started today: each
asset's forward is e^{(r - q_i) T}, the levels do not enter the price.

On a market (the maintainer, 2026-12-13, issue 606): each asset takes the
implied vol of its own stored smile at the same moneyness, the strike k x
S_i, at the option's expiry -- the vanilla precedent of issue 555 carried to
every asset (k is the product's strike, 1 for the outperformance option).
An asset with no stored chain keeps the 63-day realised vol, and the
response says so. The spots, dividends and the historical correlation are
the Monte Carlo's (multi_asset_market.py). Typed, the typed flat vols.

Greeks: the delta and the vega of each asset by central differences of
the converged price (deterministic, no noise): the spot bumped by a
relative 1e-4 with the performance's reference held (sticky strike: each
vol held), the vol by 1e-4. Both shrink for an asset that hardly
moves by the expiry (issue 844): see spot_bump and vol_bump.
"""

from __future__ import annotations

import math
from typing import Dict, List

import quantmodeling as qm

from .compute_timing import phase
from .schemas import (
    ModelChoice,
    PricingResponse,
    RiskEntry,
    UnderlyingUsed,
)

#: product -> (assets, what it is)
PRODUCTS = {
    "basket-call": (3, "basket call (Choi 2018)"),
    "outperformance-option": (2, "outperformance option"),
    "worst-of-call": (3, "worst-of call (Johnson 1987)"),
    "best-of-call": (3, "best-of call (Johnson 1987)"),
}

#: The quadrature's relative tolerance: far below the bumps' differences.
CHOI_TOLERANCE = 1e-11
SPOT_BUMP = 1e-4
VOL_BUMP = 1e-4
#: Their floors for an asset that hardly moves: the price's rounding, about
#: 1e-16 / (vol sqrt(T)), over a smaller bump would show in the difference.
MIN_SPOT_BUMP = 1e-7
MIN_VOL_BUMP = 1e-6


def spot_bump(product: str, vols: List[float], i: int, T: float) -> float:
    """The relative bump of asset i's spot: at most a hundredth of the width
    over which the price turns. For a worst-of or a best-of that is the
    asset's own vol sqrt(T), around the strike; for the basket and the spread
    the sum's, whose scale is the largest vol."""
    vol = vols[i] if product in ("worst-of-call", "best-of-call") else max(vols)
    return min(SPOT_BUMP, max(vol * math.sqrt(T) / 100, MIN_SPOT_BUMP))


def vol_bump(vol: float) -> float:
    """The bump of an asset's vol: at most a fiftieth of it, for the vega
    curves on the scale of the vol itself, down to the floor."""
    return min(VOL_BUMP, max(vol / 50, MIN_VOL_BUMP))


def unit_price(
    product: str,
    terms: Dict[str, float],
    forwards: List[float],
    vols: List[float],
    corr: List[List[float]],
    T: float,
    df: float,
) -> float:
    """The price per unit of notional on performances whose forwards are
    `forwards` (1 each at r = q)."""
    flat = [float(x) for row in corr for x in row]
    if product == "basket-call":
        n = len(forwards)
        return float(
            qm.price_multi_asset_linear_analytic(
                forwards,
                vols,
                flat,
                T,
                df,
                [1.0 / n] * n,
                float(terms["strike"]),
                True,
                CHOI_TOLERANCE,
            )["npv"]
        )
    if product == "outperformance-option":
        spread = float(terms["spread"])
        if spread == 0.0:
            return float(
                qm.price_exchange_analytic(
                    forwards[0], forwards[1], vols[0], vols[1], corr[0][1], T, df
                )
            )
        return float(
            qm.price_multi_asset_linear_analytic(
                forwards, vols, flat, T, df, [1.0, -1.0], spread, True, CHOI_TOLERANCE
            )["npv"]
        )
    if product in ("worst-of-call", "best-of-call"):
        return float(
            qm.price_min_max_analytic(
                forwards,
                vols,
                flat,
                T,
                df,
                float(terms["strike"]),
                True,
                product == "best-of-call",
            )
        )
    raise ValueError(f"Analytic: no closed form for {product}")


def method(product: str, terms: Dict[str, float]) -> str:
    if product == "outperformance-option":
        return (
            "outperformance option, Margrabe's exchange option (spread 0)"
            if float(terms["spread"]) == 0.0
            else "outperformance option, a spread option (Choi 2018)"
        )
    return PRODUCTS[product][1]


def vol_moneyness(product: str, terms: Dict[str, float]) -> float:
    """k: each asset's vol is its smile's at the strike k x S_i."""
    if product == "outperformance-option":
        return 1.0
    return float(terms["strike"])


def greeks(product, terms, spots, forwards, vols, corr, T, df, notional):
    """Per asset: delta (per 1.00 of its spot) and vega (per 1.00 of its
    vol), central differences of the converged price."""
    risks = []
    n = len(forwards)

    def at(f, v):
        return notional * unit_price(product, terms, f, v, corr, T, df)

    for i in range(n):
        h = spot_bump(product, vols, i, T)
        up = [x * (1 + h) if j == i else x for j, x in enumerate(forwards)]
        dn = [x * (1 - h) if j == i else x for j, x in enumerate(forwards)]
        delta = (at(up, vols) - at(dn, vols)) / (2 * h * spots[i])
        risks.append(RiskEntry(label=f"spot[{i}]", value=delta, std_error=0.0))
    for i in range(n):
        h = vol_bump(vols[i])
        h_dn = min(h, vols[i])  # a vol below the floor goes down to 0, no further
        up = [x + h if j == i else x for j, x in enumerate(vols)]
        dn = [x - h_dn if j == i else x for j, x in enumerate(vols)]
        vega = (at(forwards, up) - at(forwards, dn)) / (h + h_dn)
        risks.append(RiskEntry(label=f"vol[{i}]", value=vega, std_error=0.0))
    return risks


def _smile_vols(m, k: float, rate: float, valuation_date, T: float) -> None:
    """Each asset's vol: its stored smile's implied vol at k x its spot and
    the expiry T. An asset without a chain keeps its proxied realised vol."""
    from . import vol_smile
    from .audit.payloads import MarketInputStatus
    from .valuation import record_market_input

    for a in m.assets:
        if a.ticker is None or a.vol_status != MarketInputStatus.OBSERVED:
            continue
        smile = vol_smile.smile_for(a.ticker, valuation_date, lambda _snap: rate)
        if smile is None:
            continue
        K = k * a.spot
        a.vol = float(smile.implied_vol(K, max(T, 1e-4)))
        a.vol_source = (
            f"implied vol of the {smile.snapshot.isoformat()} SVI smile at the "
            f"strike {k:.4g} x spot = {K:.2f} and the expiry T = {T:.4f} y"
        )
        record_market_input(
            f"vol:{a.ticker}@{K:.4f}",
            "db:options.chain_snapshot",
            smile.snapshot.isoformat(),
            MarketInputStatus.OBSERVED,
            a.vol,
        )


def price(req, script: str, T: float, terms: Dict[str, float]) -> PricingResponse:
    """The closed form of `req.product` on its underlyings' market (tickers)
    or typed inputs, started today."""
    from . import multi_asset_market
    from .pricing_service import _required_rate

    n = PRODUCTS[req.product][0]
    unders = req.underlyings or []
    if len(unders) != n:
        raise ValueError(
            f"Analytic: {req.product} reads {n} underlyings, {len(unders)} given"
        )
    r = _required_rate(req)
    typed = unders[0].spot is not None
    k = vol_moneyness(req.product, terms)
    warnings: List[Dict] = []
    if typed:
        if any(u.vol is None or u.spot is None for u in unders):
            raise ValueError("typed underlyings take a spot, a vol and a dividend each")
        if req.correlation is None:
            raise ValueError(
                "typed underlyings take their correlation in `correlation`"
            )
        used = [
            UnderlyingUsed(
                spot=u.spot, dividend=u.dividend, vol=u.vol, vol_source="typed"
            )
            for u in unders
        ]
        corr, corr_source = req.correlation, "typed"
    else:
        with phase("market"):
            m = multi_asset_market.multi_asset_market(
                [
                    (
                        u.ticker
                        if u.ticker is not None
                        else multi_asset_market.FxRate(u.fx)
                    )
                    for u in unders
                ],
                r,
                req.valuation_date,
                T,
                req.currency,
            )
        if any(a.fx is not None or a.drift_adjustment for a in m.assets):
            raise ValueError(
                "Analytic: the closed forms take assets listed in the payment "
                "currency; a quanto or an exchange-rate underlying is priced by "
                "Monte Carlo"
            )
        with phase("calibration"):
            _smile_vols(m, k, r, req.valuation_date, T)
        used = [
            UnderlyingUsed(
                ticker=a.ticker,
                currency=a.currency or None,
                spot=a.spot,
                dividend=a.dividend,
                vol=a.vol,
                vol_source=a.vol_source,
            )
            for a in m.assets
        ]
        corr, corr_source, warnings = m.correlation, m.correlation_source, m.warnings
    notional = float(terms["notional"])
    df = math.exp(-r * T)
    forwards = [math.exp((r - u.dividend) * T) for u in used]
    vols = [float(u.vol) for u in used]
    with phase("engine"):
        npv = notional * unit_price(req.product, terms, forwards, vols, corr, T, df)
        risks = greeks(
            req.product,
            terms,
            [u.spot for u in used],
            forwards,
            vols,
            corr,
            T,
            df,
            notional,
        )
    what = method(req.product, terms)
    vol_words = (
        "typed flat vols"
        if typed
        else f"each asset at its smile's implied vol at the strike {k:.4g} x its "
        "spot and the expiry"
    )
    reduced = any(
        spot_bump(req.product, vols, i, T) < SPOT_BUMP or vol_bump(v) < VOL_BUMP
        for i, v in enumerate(vols)
    )
    bump_words = "spot 1e-4 relative, vol 1e-4" + (
        ", less for an asset that hardly moves by the expiry" if reduced else ""
    )
    diagnostics = (
        f"Analytic {what}, correlated Black-Scholes on performances started "
        f"today ({vol_words}: "
        + ", ".join(
            f"{u.ticker or f'spot({i})'} {u.vol:.4f}" for i, u in enumerate(used)
        )
        + f"; expiry T = {T:.4f} y). Deltas and vegas by central bumps of the "
        f"closed form ({bump_words}), each vol held at its strike"
    )
    requested = req.model if req.model in _REQUESTED else "auto"
    choice = ModelChoice(
        requested=requested,
        model="black_scholes",
        code="closed_form",
        reason=(
            f"The closed form prices under correlated Black-Scholes, one vol "
            f"per asset ({vol_words}), whatever model is selected."
        ),
        underlyings=used,
        correlation=corr,
        correlation_source=corr_source,
    )
    return PricingResponse(
        npv=npv,
        greeks={},
        diagnostics=diagnostics,
        mc_std_error=0.0,
        risks=risks,
        warnings=warnings,
        model_choice=choice,
        script=script,
        bumped_greeks=["delta", "vega"],
    )


_REQUESTED = (
    "auto",
    "black_scholes",
    "local_vol",
    "heston",
    "slv",
    "rough_bergomi",
    "hull_white",
)
