"""Vega by quoted option under Heston (issue #653): the product's risks to
Heston's parameters, chained through Heston's calibration to every implied
vol it was fitted to,

    dV/dq_j = sum_i dV/dp_i * dp_i/dq_j.

- dV/dp: the Pricing page's own Heston parameter risks -- the adjoint above
  Feller, central differences on common random numbers below it (#648) --
  from the same request, priced on BATCHES independent seeds of
  n_paths / BATCHES paths each (market_vega.py's convention).
- dp/dq: heston_calibration_sensitivity.py, the implicit function theorem on
  calibrate_heston's objective, deterministic.

The map is linear in dV/dp, so each batch gives a whole set of quote vegas
and the errors are the batches' dispersion: the parameter risks' errors
propagated with their correlations, measured rather than assumed
independent.

The "quotes" are the implied vols calibrate_heston fits: the stored
surface's SVI (or eSSVI) slices read at fixed moneynesses
(stochastic_vol.heston_targets), not the listed options themselves. Taking
them on to the listed quotes is the smile fits' step, the superbucket's
(market/superbucket.hpp), not done here.
"""

from __future__ import annotations

import math
import time
from typing import Dict, List

import numpy as np

from . import stochastic_vol
from .heston_calibration_sensitivity import (
    HESTON_KEYS,
    calibration_sensitivity,
)
from .market_vega import assemble
from .schemas import MarketVegaResponse, ScriptedProductRequest

BATCHES = 8
#: The warning the Pricing page's Heston risks carry below Feller (#648).
BUMPED = "variance_parameter_risks_by_finite_differences"


def quote_vegas(dV_dp: Dict[str, float], dp_dq: np.ndarray) -> List[float]:
    """dV/dq_j per 1.00 of vol, from the risks to HESTON_KEYS."""
    return list(np.array([float(dV_dp[k]) for k in HESTON_KEYS]) @ dp_dq)


def _parameter_risks(priced) -> Dict[str, float]:
    risks = {r.label: r.value for r in priced.risks or []}
    missing = [k for k in HESTON_KEYS if k not in risks]
    if missing:
        raise ValueError(
            "the Heston price came without its risks to "
            + ", ".join(missing)
            + ": no vega by quoted option without them"
        )
    return risks


def heston_market_vega(
    req: ScriptedProductRequest, market, placed
) -> MarketVegaResponse:
    from .pricing_service import price_scripted_product

    if req.model_overrides is not None and not req.model_overrides.is_empty():
        raise ValueError(
            "vega by quoted option differentiates through the calibration: "
            "edited Heston parameters (model_overrides) are not at its optimum"
        )
    try:
        sv = stochastic_vol.calibrate(market)
    except stochastic_vol.CalibrationUnavailable as exc:
        raise ValueError(f"model='heston' cannot be calibrated: {exc}") from exc
    strikes, ttms, vols = stochastic_vol.heston_targets(market)
    start = time.perf_counter()
    sens = calibration_sensitivity(
        strikes, ttms, vols, market.spot, market.rate, market.dividend, sv.heston
    )
    map_seconds = time.perf_counter() - start

    per_batch = max(req.n_paths // BATCHES, 1000)

    def run(b: int):
        priced = price_scripted_product(
            req.model_copy(
                update={
                    "model": "heston",
                    "greeks_method": "aad",
                    "n_paths": per_batch,
                    "seed": req.seed + b,
                    "precision": None,
                    "second_order": False,
                    "bias_estimate": False,
                }
            )
        )
        codes = {w.code for w in priced.warnings}
        return priced.npv, _parameter_risks(priced), priced.device, codes

    # One after the other: each pricing already takes the threads (or the
    # card) the API gives it.
    batches = [run(b) for b in range(BATCHES)]
    device = "gpu" if all(b[2] == "gpu" for b in batches) else "cpu"
    by_bumps = BUMPED in batches[0][3]

    quotes = []
    for K, T, v in zip(strikes, ttms, vols):
        forward = market.spot * math.exp((market.rate - market.dividend) * T)
        quotes.append(
            dict(ttm=T, strike=K, log_moneyness=math.log(K / forward), implied_vol=v)
        )
    notes = [
        "The quotes are the implied vols Heston is fitted to: the stored "
        "surface's smiles read at fixed moneynesses per maturity, not the "
        "listed options themselves."
    ]
    if sens.frozen:
        notes.append(
            "Held on a calibration bound, so unmoved by any quote: "
            + ", ".join(sens.frozen)
            + "."
        )
    return assemble(
        req.product,
        market.ticker,
        market.valuation_date,
        [b[0] for b in batches],
        quotes,
        [quote_vegas(b[1], sens.dp_dq) for b in batches],
        f"Heston calibrated to {len(vols)} implied vols of the stored surface; "
        f"its parameter risks from {BATCHES} batches of {per_batch:,} paths ("
        + (
            "central differences on common random numbers, below Feller"
            if by_bumps
            else "adjoint"
        )
        + (", on the GPU" if device == "gpu" else "")
        + "), chained through the calibration by the implicit function "
        f"theorem (full Hessian of its least squares, {sens.evaluations} "
        f"surface pricings, {map_seconds:.2f} s).",
        device,
        model="heston",
        notes=notes,
    )


__all__ = ["BATCHES", "heston_market_vega", "quote_vegas"]
