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
from datetime import date
from typing import Dict, Optional

import quantmodeling as qm

from . import method_coverage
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
#: to it) and Black-Scholes at one implied vol of the smile (_flat_vol_point).
PDE_MODELS = method_coverage.MODELS["pde"]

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
#: at 16 steps a date on the old grid. Since #603 that floor also grows with
#: the cells (0.08 a cell), so that a finer grid refines the steps after each
#: date too: 64 a date at DATED_SPACE_STEPS, whatever STEPS_PER_DATE asks.
#: After an exercise date that is nothing else (an American's, a Bermudan's)
#: the floor is half that since #686, 0.04 a cell, 32 a date here: the
#: projection leaves a kink, not a barrier's jump, and on the daily American
#: put and call on SPY 32 a date add at most a quarter of the space error.
SPACE_STEPS = 400
TIME_STEPS = 400
DATED_SPACE_STEPS = 800
STEPS_PER_DATE = 32


def is_pde_product(slug: str) -> bool:
    return slug in PDE_PRODUCTS


def price(req, placed=None) -> PricingResponse:
    """A library product (req: ScriptedProductRequest, engine='pde') by the
    1D PDE on the ticker's stored market, or a typed spot and vol.

    Already started (`placed`, pricing_service.place_term_sheet, WP 36), its
    strike and barriers are on the start's close and its past monitoring
    closes say where it stands: a knock-out crossed is worth nothing, a
    knock-in touched is the option without its barrier; the PDE then prices
    its dates still to come."""
    from . import market_snapshot, portfolio_scripts, pricing_service as ps
    from . import product_templates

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
    started = placed is not None and bool(placed.fixings)
    script = (
        placed.script
        if placed is not None and placed.fixings is not None
        else ps.render_term_sheet(req, val, start=val)
    )
    spot = float(req.spot) if typed else market.spot
    # The script's dates still to come, as times from the valuation date:
    # its past (the start on today's spot, or the stored closes) fixed.
    fixings = {
        d: v
        for d, v in ((placed.fixings if placed else None) or {}).items()
        if date.fromisoformat(d) <= val
    }
    fixings.setdefault(val.isoformat(), [spot])
    events = qm.validate_script(
        script,
        val.isoformat(),
        req.day_count,
        historical_fixings=fixings,
        # an American's past dates: rights not used (pricing_service warns)
        past_rights_unexercised=started,
    )["events"]
    T = float(events[-1]["t"])
    middle = [float(e["t"]) for e in events[:-1]]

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
        # Black-Scholes: its flat vol is read off the smile once the strike
        # is known (below, _flat_vol)

    S = inp.spot
    # the levels' reference: today's spot, or the start's close
    s0 = fixings[req.start.isoformat()][0] if started else S
    lower = float(terms[spec.lower]) * s0 if spec.lower else None
    upper = float(terms[spec.upper]) * s0 if spec.upper else None
    state = ""
    if started and (lower or upper):
        dates = portfolio_scripts.event_dates(script, req.start)
        seen = [
            fixings[d.isoformat()][0]
            for d in dates[1:]
            if d <= val and d.isoformat() in fixings
        ]
        hit = next(
            (
                c
                for c in seen
                if (lower is not None and c <= lower)
                or (upper is not None and c >= upper)
            ),
            None,
        )
        if hit is not None and not spec.knock_in:
            return _knocked_out(req, script, hit, market, typed)
        if hit is not None:
            lower = upper = None  # touched: the option without its barrier
            state = f"; its barrier touched at {hit:.4f}"
    inp.maturity = T
    inp.is_call = spec.is_call
    inp.notional = 1.0
    if spec.payoff == "vanilla":
        inp.strike = float(terms["strike"]) * s0
    elif spec.payoff == "digital":
        inp.strike = float(terms["strike"]) * s0
        inp.digital = True
        inp.cash = float(terms["payout"])
    else:
        inp.strike = S  # unused: the payout is paid whatever the spot
        inp.fixed_payout = True
        inp.cash = float(terms["payout"])
    if spec.exercise == "bermudan":
        inp.exercise = "bermudan"
        inp.exercise_dates = middle
    if lower is not None:
        inp.lower_barrier = lower
    if upper is not None:
        inp.upper_barrier = upper
    if lower is not None or upper is not None:
        inp.knock_in = spec.knock_in
        inp.monitoring_dates = middle + [T]
    dated = spec.exercise == "bermudan" or lower is not None or upper is not None
    inp.space_steps = DATED_SPACE_STEPS if dated else SPACE_STEPS
    inp.time_steps = (
        max(TIME_STEPS, STEPS_PER_DATE * (len(middle) + 1)) if dated else TIME_STEPS
    )
    inp.compute_greeks = req.greeks_method != "none"
    if not typed and model == "black_scholes":
        where, at = _flat_vol_point(req.product, req.terms, s0)
        from types import SimpleNamespace

        with phase("calibration"):
            inp.vol = ps._atm_implied_vol(
                SimpleNamespace(script=script, day_count=req.day_count),
                market,
                val,
                True,
                strike=at,
                horizon=T,
            )
        source = (
            f"Black-Scholes at the {market.ticker} implied vol {inp.vol:.4f} of "
            f"{val.isoformat()} {where}"
        )

    with phase("engine"):
        result = qm.price_pde_local_vol(inp)
        if inp.compute_greeks:
            result["greeks"].update(_vol_second_order(inp, result["npv"]))
    response = ps._pricing_response_from_dict(result)
    bias = result.get("discretisation_bias")
    reason = (
        "Priced by the finite-difference PDE, the default for this product "
        f"under local vol: deterministic, its greeks off the grid ({source}"
        + (
            f"; started on {req.start.isoformat()}, its levels on the close {s0:.4f}"
            if started
            else ""
        )
        + f"{state}). "
        + (
            f"Its discretisation error is about {abs(bias):.2g}, estimated "
            "from coarser grids. "
            if bias is not None
            else ""
        )
        + (
            "Vanna and volga by central bumps of the vol by 1 point (a "
            "parallel shift of the whole surface under local vol, the shift "
            "the vega differentiates), off the grid's delta and price; vega "
            "and rho by the adjoint of the scheme, exact on its grid. "
            if inp.compute_greeks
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


#: The vol bump of vanna and volga, one vol point along the shift the C++
#: PDE's vega differentiates (pde::shifted_vol; the vega itself comes from
#: the scheme's adjoint, issue 568).
VOL_BUMP = 0.01


def _vol_second_order(inp, npv: float) -> Dict[str, float]:
    """Vanna and volga of the PDE (issue 549): the grid's delta and price
    re-solved with the vol shifted by +-VOL_BUMP, per unit of spot and of
    vol as the Monte Carlo's second order gives them,

        vanna = (delta(sigma + h) - delta(sigma - h)) / 2h,
        volga = (V(sigma + h) - 2 V(sigma) + V(sigma - h)) / h^2,

    the volga the second difference of the price on the three solves. The
    shift is the one the PDE's vega differentiates (shifted_vol in
    pde_pricing.cpp): a flat vol moved by h, or every node of the local-vol
    grid moved by h (its interpolation weights sum to one, so the surface
    moves in parallel, floored at 1e-6 as the C++ floors it); the forward
    curve and the grid's shape held.

    Cost: two more calls, without their own greeks; each is one solve at the
    grid's size plus the two coarser ones of the discretisation estimate (a
    quarter and a sixteenth of its work), so about 2.6 fine solves against
    the 3 to 4 of the priced call (the fine, its coarser two, and the
    adjoint sweep that gives vega and rho, issue 568)."""
    flat = len(inp.sigma_loc_flat) == 0
    vol, grid = inp.vol, list(inp.sigma_loc_flat)
    inp.compute_greeks = False
    bumped = []
    try:
        for h in (VOL_BUMP, -VOL_BUMP):
            if flat:
                inp.vol = max(vol + h, 1e-6)  # as shifted_vol floors it
            else:
                inp.sigma_loc_flat = [v + h for v in grid]
            bumped.append(qm.price_pde_local_vol(inp))
    finally:
        inp.compute_greeks = True
        inp.vol = vol
        if not flat:
            inp.sigma_loc_flat = grid
    up, down = bumped
    h = VOL_BUMP
    return {
        "vanna": (up["greeks"]["delta"] - down["greeks"]["delta"]) / (2 * h),
        "volga": (up["npv"] - 2 * npv + down["npv"]) / (h * h),
    }


def smile_point(slug: str, terms: dict):
    """Where a flat Black-Scholes reads the smile for a library product
    (#558, #595), and why: sticky strike, as the analytic tab. A product
    with a strike -- a vanilla, a digital, an American, a barrier call or
    put -- takes the vol at its strike, the level its payoff turns on; a
    one-touch, at its level (it is about two digitals struck there); a
    double no-touch, which has neither, at the money. A barrier's own level
    is not otherwise priced in: flat Black-Scholes has one vol, the local
    vol prices the smile between.

    Returns (where, fraction): the fraction of the initial level to read
    the smile at (None: at the money), or None for a product outside
    PDE_PRODUCTS, whose point is not defined here (the caller says it
    stays at the money). `terms`: the request's, over the defaults."""
    from . import product_templates

    spec = PDE_PRODUCTS.get(slug)
    if spec is None:
        return None
    defaults = {p.name: p.default for p in product_templates.get(slug).params}
    t = {**defaults, **(terms or {})}
    if spec.payoff in ("vanilla", "digital"):
        return "at the option's strike {:.4f} and expiry", float(t["strike"])
    if spec.lower is not None and spec.upper is None:
        return "at the touch level {:.4f} and the expiry", float(t[spec.lower])
    if spec.upper is not None and spec.lower is None:
        return "at the touch level {:.4f} and the expiry", float(t[spec.upper])
    return "at the money (no strike, two levels) and the expiry", None


def _flat_vol_point(slug: str, terms: dict, s0: float):
    """smile_point in money: (where, strike), the strike None at the money."""
    where, fraction = smile_point(slug, terms)
    if fraction is None:
        return where, None
    return where.format(fraction * s0), fraction * s0


def _knocked_out(req, script, hit, market, typed) -> PricingResponse:
    """A knock-out crossed on a past close: nothing left to pay."""
    from .schemas import Greeks

    return PricingResponse(
        npv=0.0,
        greeks=Greeks(
            delta=0.0, gamma=0.0, vega=0.0, rho=0.0, theta=0.0, vanna=0.0, volga=0.0
        ),
        diagnostics=(
            f"knocked out: a past close {hit:.4f} since the start on "
            f"{req.start.isoformat()} crossed its barrier, so it pays nothing"
        ),
        mc_std_error=0.0,
        script=script,
        warnings=[] if typed else list(market.warnings),
    )
