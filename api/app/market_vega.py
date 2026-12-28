"""Vega by quoted option: the sensitivity of a product's local-vol price to
each implied vol of the stored option chain -- the Dupire superbucket
(blueprint/wp/17-aad.md §11, lot 17h).

1. The product is priced under the local vol calibrated from the stored chain
   with adjoint differentiation: dV/dsigma_loc on every point of the Dupire
   grid, in one pass (lot 17e).
2. market/superbucket.hpp takes those model risks to the market: through the
   Dupire formula on an AAD tape, then through the surface's calibration by
   the implicit function theorem -- dV/d(each quoted implied vol). An SVI
   surface: each slice's fit. An eSSVI one (blueprint/wp/30-vol-surface.md):
   the slices' fits under their arbitrage bounds, the at-the-money term
   structure and its estimates.

The Monte-Carlo error of a quote's vega is measured, not guessed: the AAD
runs on BATCHES independent seeds, each batch goes through the superbucket
(it is linear in dV/dsigma_loc), and the error is the dispersion of the
batch vegas. The batches run on parallel threads (the GIL is released).

With device 'gpu' or 'auto', step 1 runs on the GPU: the per-path adjoint of
blueprint/wp/19-gpu.md §6 -- the same dV/dsigma_loc as the tape on the same
paths, ~150 times faster. The batches then run one after the other: the card
is already full, and threads would only queue on it.

Every vega is per vol point: the price change for a +1 % move of that one
quote, the rest of the chain unchanged.
"""

from __future__ import annotations

from datetime import date
import math
import re
from concurrent.futures import ThreadPoolExecutor
from typing import Dict, List

import quantmodeling as qm

from . import cancellation, market_snapshot, product_templates
from .schemas import (
    MaturityVega,
    MarketVegaResponse,
    QuoteVegaRow,
    ScriptedProductRequest,
)

BATCHES = 8
WORKERS = 8
_LVOL = re.compile(r"^lvol\[(\d+),(\d+)\]$")


#: How the local vols' risks went back to the quotes, by surface.
_CALIBRATION_METHOD = {
    "svi": "; through Dupire on a tape, then each SVI fit by the implicit "
    "function theorem (Gauss-Newton).",
    "essvi": "; through Dupire on a tape, then the eSSVI calibration by the "
    "implicit function theorem: each slice's fit under its active arbitrage "
    "bounds, the at-the-money term structure, the at-the-money estimates "
    "(exact Hessians).",
    "andreasen_huge": "; through the Andreasen-Huge calibration, last expiry "
    "to first: each fit by the implicit function theorem (exact Hessian), then "
    "the forward equation's adjoint.",
}


def _dV_dsigma(risks: List[Dict], n_maturities: int, size: int) -> List[float]:
    out = [0.0] * size
    for r in risks:
        m = _LVOL.match(r["label"])
        if m:
            out[int(m.group(1)) * n_maturities + int(m.group(2))] = float(r["value"])
    return out


def _mean_se(xs: List[float]):
    n = len(xs)
    mean = sum(xs) / n
    var = sum((x - mean) ** 2 for x in xs) / (n - 1) if n > 1 else 0.0
    return mean, math.sqrt(var / n)


#: What SLV's own vega by quoted option would need (#653, not built).
SLV_NOTE = (
    "Under SLV these are the vegas of the local-vol price, which SLV's "
    "leverage makes it reprice the same vanillas: SLV's own would chain "
    "through both of its calibrations -- the Heston fit, as model='heston' "
    "does here, and the leverage's forward Fokker-Planck PDE "
    "(calibrate_slv_leverage_pde), differentiated in the Dupire grid it "
    "matches (and so, through the superbucket, in each quote) and in "
    "Heston's parameters. Neither derivative of the PDE is available yet."
)


def resolved_model(req: ScriptedProductRequest, placed) -> str:
    """The model the Pricing page prices this request under: the request's,
    or what 'auto' picks for its script on its market."""
    if req.model != "auto":
        return req.model
    from .pricing_service import SCHEDULE_FIELDS, _resolved_model

    fields = req.model_dump(
        exclude={"product", "terms", "engine", "maturity", "expiry", "start"}
        | SCHEDULE_FIELDS
    )
    if placed.fixings is not None:
        fields["historical_fixings"] = placed.fixings
    return _resolved_model(req, placed.script, fields, True)


def market_vega(req: ScriptedProductRequest) -> MarketVegaResponse:
    t = product_templates.get(req.product)
    if t.underlyings != 1:
        raise ValueError(
            "vega by quoted option needs one underlying: its local vol is "
            "calibrated from that underlying's option chain"
        )
    if not req.ticker:
        raise ValueError("vega by quoted option needs a ticker (its stored chain)")
    from .pricing_service import _market_horizon

    m = market_snapshot.local_vol_market(
        req.ticker, req.rate, req.valuation_date, _market_horizon(req, False)
    )
    from .pricing_service import _fix_past, place_term_sheet

    placed = place_term_sheet(req, product_templates.get(req.product))
    if placed.settlement is not None:
        raise ValueError("every date of the product is past: it is settled, no vega")
    model = resolved_model(req, placed)
    if model == "heston":
        from . import heston_quote_vega

        return heston_quote_vega.heston_market_vega(req, m, placed)
    notes: List[str] = []
    if model == "slv":
        # The note holds only where the leverage does reprice the vanillas:
        # refused where the price is (issue #881). Cached after the price.
        from . import stochastic_vol

        try:
            stochastic_vol.calibrate_slv(m)
        except stochastic_vol.CalibrationUnavailable as exc:
            raise ValueError(f"model='slv' cannot be calibrated: {exc}") from exc
        notes.append(SLV_NOTE)
    elif model != "local_vol":
        notes.append(
            f"The Pricing page prices this product under {model}; these are "
            "the vegas of its local-vol price, the model calibrated from the "
            "chain itself."
        )
    if placed.fixings is None:
        # not dated: started on the market date, fixed on its spot, as the
        # price route starts it (#577) -- the same product, so the buckets
        # add up to the parallel vega shown beside the price
        script, fixings = _fix_past(
            req, placed.script, m.valuation_date, [m.spot], start_today=True
        )
    else:
        # the term sheet's dates; its past fixed on the closes, the market
        # date on the market's spot
        val = m.valuation_date
        script = placed.script
        fixings = {
            d: v for d, v in placed.fixings.items() if date.fromisoformat(d) <= val
        }
        fixings.setdefault(val.isoformat(), [m.spot])
    size = len(m.K_grid) * len(m.T_grid)
    per_batch = max(req.n_paths // BATCHES, 1000)
    # AAD greeks: the CPU unless the request names a device.
    device = req.device.value if req.device is not None else "cpu"

    def run(b: int):
        priced = cancellation.stoppable(
            qm.price_script,
            script,
            m.spot,
            m.rate if getattr(m, "carry", None) is not None else req.rate,
            m.dividend,
            0.0,
            m.valuation_date.isoformat(),
            n_paths=per_batch,
            seed=req.seed + b,
            greeks_method="aad",
            model="local_vol",
            K_grid=m.K_grid,
            T_grid=m.T_grid,
            sigma_loc_flat=m.sigma_loc_flat,
            steps_per_year=(
                req.steps_per_year if req.steps_per_year is not None else 252
            ),
            device=device,
            rng=req.rng.value,
            sampler=req.sampler,
            # A library product: its numbers are terms (one GPU kernel for all).
            terms_as_parameters=True,
            historical_fixings=fixings,
            **m.curve_kwargs(),  # the market's forward curve (WP 32 F5)
        )
        bucket = qm.dupire_superbucket(
            m.svi_slices,
            m.spot,
            m.rate if getattr(m, "carry", None) is not None else req.rate,
            m.dividend,
            m.k_min,
            m.k_max,
            m.n_strikes,
            m.n_maturities,
            _dV_dsigma(priced["risks"], len(m.T_grid), size),
            surface_model=m.surface_model,
            essvi_forward_smoothing=m.essvi_forward_smoothing,
            essvi_min_forward_vol=m.essvi_min_forward_vol,
            ah_smoothing=m.ah_smoothing,
            **m.curve_kwargs(),  # the grid's strikes at the curve's forwards
        )
        return priced["npv"], bucket["quotes"], priced.get("device", "cpu")

    workers = 1 if device != "cpu" else WORKERS
    with ThreadPoolExecutor(max_workers=workers) as pool:
        batches = list(pool.map(run, range(BATCHES)))
    device = "gpu" if all(b[2] == "gpu" for b in batches) else "cpu"

    return assemble(
        req.product,
        m.ticker,
        m.valuation_date,
        [b[0] for b in batches],
        batches[0][1],
        [[q["vega"] for q in b[1]] for b in batches],
        f"Local vol calibrated from the stored chain; adjoint Monte-Carlo on "
        f"{BATCHES} batches of {per_batch:,} paths"
        + (" (per-path adjoint on the GPU)" if device == "gpu" else "")
        + _CALIBRATION_METHOD[m.surface_model],
        device,
        model="local_vol",
        notes=notes,
    )


def assemble(
    product: str,
    ticker: str,
    snapshot: date,
    npvs: List[float],
    quotes: List[Dict],
    batch_vegas: List[List[float]],
    method: str,
    device: str,
    model: str,
    notes: List[str],
) -> MarketVegaResponse:
    """The response from independent batches: `quotes` describe the quotes
    (ttm, strike, log_moneyness, implied_vol), `batch_vegas[b][i]` is batch
    b's dV / d(quote i) per 1.00 of vol. Every error is the dispersion of
    the batches, so the quotes' correlations are in it."""
    npv, npv_se = _mean_se(npvs)
    rows: List[QuoteVegaRow] = []
    for i, q in enumerate(quotes):
        v, se = _mean_se([b[i] * 0.01 for b in batch_vegas])
        rows.append(
            QuoteVegaRow(
                ttm=q["ttm"],
                strike=q["strike"],
                log_moneyness=q["log_moneyness"],
                implied_vol=q["implied_vol"],
                vega=v,
                std_error=se,
            )
        )
    by_ttm: Dict[float, List[int]] = {}
    for i, r in enumerate(rows):
        by_ttm.setdefault(r.ttm, []).append(i)
    maturities = []
    for ttm, idx in sorted(by_ttm.items()):
        v, se = _mean_se([sum(b[i] * 0.01 for i in idx) for b in batch_vegas])
        maturities.append(
            MaturityVega(ttm=ttm, vega=v, std_error=se, n_quotes=len(idx))
        )
    total, total_se = _mean_se([sum(x * 0.01 for x in b) for b in batch_vegas])
    return MarketVegaResponse(
        product=product,
        ticker=ticker,
        snapshot=snapshot,
        npv=npv,
        mc_std_error=npv_se,
        total_vega=total,
        total_std_error=total_se,
        maturities=maturities,
        quotes=rows,
        method=method,
        device=device,
        model=model,
        notes=notes,
    )


__all__ = ["BATCHES", "SLV_NOTE", "assemble", "market_vega", "resolved_model"]
