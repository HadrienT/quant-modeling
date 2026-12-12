"""Library products priced by the 1D PDE (blueprint/wp/33-pde.md, lot P1,
decision D6).

Under local vol the Pricing page prices its vanillas, digitals, Americans
and barriers with the finite-difference engine by default: no noise, smooth
greeks (gamma included) and a discretisation error estimate, in a few
milliseconds. Monte Carlo stays selectable as a check (engine='mc').

The PDE prices the product the script describes, on the script's own dates:
the schedule's closes are the barrier's monitoring dates, the weekly
schedule of an American is a Bermudan's exercise dates, as the Monte-Carlo
route reads them.
"""

from __future__ import annotations

from dataclasses import dataclass
from datetime import timedelta
from typing import Dict, Optional

import quantmodeling as qm

from .compute_timing import phase
from .schemas import ModelChoice, PricingResponse


@dataclass(frozen=True)
class PdeProduct:
    """How a library script maps onto the PDE's product: its payoff, its
    exercise and its barriers, the levels being the terms' names (in
    fractions of the initial level)."""

    payoff: str  # "vanilla", "digital" (cash `payout` beyond the strike) or "payout"
    is_call: bool = True
    exercise: str = "european"  # or "bermudan" (the schedule's dates)
    lower: Optional[str] = None
    upper: Optional[str] = None
    knock_in: bool = False


#: The library products the PDE prices (by slug).
PDE_PRODUCTS: Dict[str, PdeProduct] = {
    "european-call": PdeProduct("vanilla", True),
    "european-put": PdeProduct("vanilla", False),
    "digital-call": PdeProduct("digital", True),
    "digital-put": PdeProduct("digital", False),
    "american-call": PdeProduct("vanilla", True, exercise="bermudan"),
    "american-put": PdeProduct("vanilla", False, exercise="bermudan"),
    "up-and-out-call": PdeProduct("vanilla", True, upper="barrier"),
    "double-barrier-call": PdeProduct("vanilla", True, lower="low", upper="high"),
    "down-and-in-put": PdeProduct("vanilla", False, lower="barrier", knock_in=True),
    "one-touch": PdeProduct("payout", lower="level", knock_in=True),
    "double-no-touch": PdeProduct("payout", lower="low", upper="high"),
}

#: The models the PDE prices under: local vol (the default, 'auto' resolves
#: to it) and Black-Scholes at the at-the-money implied vol.
PDE_MODELS = ("auto", "local_vol", "black_scholes")

#: The grid. A European takes 400 cells by 400 steps, about 1e-4 relative
#: (WP 33 P0). A product with dates (barrier closes, exercise dates) restarts
#: Crank-Nicolson after each: measured on 2026-12-07 on the daily up-and-out
#: call, down-and-in put and double no-touch, 400 x 400 leaves up to 0.9 %
#: (and its error estimate misses it); 800 cells and 16 steps a date bring
#: all three within 1e-4 of a 1600 x 8000 solve (8 a date leave 1e-3 on the
#: double no-touch), its estimate then tracking the error, in 40 to 100 ms.
#: Since #489 the C++ solver holds every interval between dates to 32 steps
#: at least and concentrates the grid harder around a discrete barrier: on
#: Fusai-Abrahams-Sgarra's down-and-out call (5 to 1000 dates, barriers 0.1 %
#: to 10 % from the spot) 800 cells then leave at most 1.3e-4, against 1.3e-3
#: at 16 steps a date on the old grid. 32 here says what the solver does.
SPACE_STEPS = 400
TIME_STEPS = 400
DATED_SPACE_STEPS = 800
STEPS_PER_DATE = 32


def is_pde_product(slug: str) -> bool:
    return slug in PDE_PRODUCTS


def price(req) -> PricingResponse:
    """A library product (req: ScriptedProductRequest, engine='pde') by the
    1D PDE on the ticker's stored market, or a typed spot and vol."""
    from . import market_snapshot, pricing_service as ps, product_templates

    spec = PDE_PRODUCTS.get(req.product)
    if spec is None:
        raise ValueError(
            f"'{req.product}' has no PDE: engine='pde' prices "
            f"{', '.join(PDE_PRODUCTS)}"
        )
    if req.model not in PDE_MODELS:
        raise ValueError(
            f"engine='pde' prices under local vol or Black-Scholes, not "
            f"'{req.model}': choose engine='mc' for it"
        )
    typed = not req.ticker
    if typed and (req.spot is None or req.vol is None):
        raise ValueError(
            "engine='pde' reads its market from a `ticker`, or takes `spot` and "
            "`vol` (and `dividend`) typed"
        )
    with phase("market"):
        market = (
            None
            if typed
            else market_snapshot.local_vol_market(
                req.ticker,
                req.rate,
                req.valuation_date,
                ps._market_horizon(req, True),
            )
        )
    val = req.valuation_date if typed else market.valuation_date
    script = product_templates.render(
        req.product, req.terms, val, maturity=req.maturity, start=val
    )
    # The script's dates as times from the valuation date: the first date is
    # the start (today), moved a day on so that it is not a past fixing.
    probe = product_templates.start_on(script, val + timedelta(days=1))
    events = qm.validate_script(probe, val.isoformat(), req.day_count)["events"]
    T = float(events[-1]["t"])
    middle = [float(e["t"]) for e in events[1:-1]]

    defaults = {p.name: p.default for p in product_templates.get(req.product).params}
    terms = {**defaults, **req.terms}

    model = "black_scholes" if req.model == "black_scholes" else "local_vol"
    inp = qm.PdeLocalVolInput()
    if typed:
        inp.spot = float(req.spot)
        inp.rate = ps._required_rate(req)
        inp.dividend = float(req.dividend or 0.0)
        source = "typed"
        if model == "local_vol":
            model = "black_scholes"  # a typed vol is flat
        inp.vol = float(req.vol)
    else:
        inp.spot = market.spot
        inp.rate = (
            market.rate
            if getattr(market, "carry", None) is not None
            else ps._required_rate(req)
        )
        inp.dividend = market.dividend
        for k, v in market.curve_kwargs().items():
            setattr(inp, k, v)
        if model == "local_vol":
            inp.K_grid = list(market.K_grid)
            inp.T_grid = list(market.T_grid)
            inp.sigma_loc_flat = list(market.sigma_loc_flat)
            source = f"the {market.ticker} local vol of {val.isoformat()}"
        else:
            from types import SimpleNamespace

            with phase("calibration"):
                inp.vol = ps._atm_implied_vol(
                    SimpleNamespace(script=script, day_count=req.day_count),
                    market,
                    val,
                    True,
                )
            source = (
                f"Black-Scholes at the {market.ticker} at-the-money implied vol "
                f"{inp.vol:.4f} of {val.isoformat()}"
            )

    S = inp.spot
    inp.maturity = T
    inp.is_call = spec.is_call
    inp.notional = 1.0
    if spec.payoff == "vanilla":
        inp.strike = float(terms["strike"]) * S
    elif spec.payoff == "digital":
        inp.strike = float(terms["strike"]) * S
        inp.digital = True
        inp.cash = float(terms["payout"])
    else:
        inp.strike = S  # unused: the payout is paid whatever the spot
        inp.fixed_payout = True
        inp.cash = float(terms["payout"])
    if spec.exercise == "bermudan":
        inp.exercise = "bermudan"
        inp.exercise_dates = middle
    if spec.lower:
        inp.lower_barrier = float(terms[spec.lower]) * S
    if spec.upper:
        inp.upper_barrier = float(terms[spec.upper]) * S
    if spec.lower or spec.upper:
        inp.knock_in = spec.knock_in
        inp.monitoring_dates = middle + [T]
    dated = spec.exercise == "bermudan" or bool(spec.lower or spec.upper)
    inp.space_steps = DATED_SPACE_STEPS if dated else SPACE_STEPS
    inp.time_steps = (
        max(TIME_STEPS, STEPS_PER_DATE * (len(middle) + 1)) if dated else TIME_STEPS
    )
    inp.compute_greeks = req.greeks_method != "none"

    with phase("engine"):
        result = qm.price_pde_local_vol(inp)
    response = ps._pricing_response_from_dict(result)
    bias = result.get("discretisation_bias")
    reason = (
        "Priced by the finite-difference PDE, the default for this product "
        f"under local vol: deterministic, its greeks off the grid ({source}). "
        + (
            f"Its discretisation error is about {abs(bias):.2g}, estimated "
            "from coarser grids. "
            if bias is not None
            else ""
        )
        + "Monte Carlo stays available as a check."
    )
    choice = ModelChoice(
        requested=req.model,
        model=model,
        code="pde_default",
        reason=reason,
        calibration=(
            None
            if typed
            else {
                "ticker": market.ticker,
                "snapshot": market.valuation_date,
                "seconds": 0.0,
            }
        ),
    )
    return response.model_copy(
        update={
            "script": script,
            "model_choice": choice,
            "warnings": [] if typed else list(market.warnings),
        }
    )
