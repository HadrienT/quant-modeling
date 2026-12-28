"""Which model marks each script position of a portfolio -- the choice an
equity derivatives desk makes -- and the record of that choice shown on the
position.

A script position (portfolio_scripts) reaches this module as a view whose
market inputs (spot, time to expiry, rate curves, dividend) are set by
portfolio_valuation; this module adds the volatility and runs the model.
Everything rests on the day's smile when one exists (vol_smile.py: the SVI
surface fitted to the stored option chain) and says so when it does not:

| Product | With a smile | Without one |
|---|---|---|
| European (its strike fixed on its first date) | Black-Scholes at the smile's implied vol for that strike and maturity -- a vanilla is marked, not modelled -- on the option market's forward F(T) and discount when the chain gives them (Black-76, as the Pricing page's closed forms, #687) | same, at the realised-vol proxy, on the trade's rate and dividend |
| Digital | Black-Scholes at the strike's implied vol, minus vega × skew: the limit of a tight call spread on the smile, which a flat-vol digital misprices by the whole skew term | flat Black-Scholes |
| Any other script (Americans, Asians, barriers, autocalls...) | Stochastic-local volatility -- Heston fitted to the surface, times a leverage that makes it reprice every vanilla of it (stochastic_vol.py): the desk standard for barriers, whose price rests on the forward smile that local vol flattens -- by Monte-Carlo on the product's script (Savine), past fixings replayed; Dupire local volatility where Heston cannot be fitted | same script, Black-Scholes at the realised-vol proxy |
| Forward | cost of carry, no volatility | -- |

Not used, and why: rough Bergomi exists in the C++ core but is not
calibrated to stored data. Heston alone does not reprice the day's vanillas,
which would mark a book off its own hedges. The stochastic-local-vol
calibration is one Heston fit and one leverage per (ticker, snapshot): a
history of marks runs one per snapshot once, then reads it from the store
(stochastic_vol.py), and the warm-up has each new snapshot's ready.
"""

from __future__ import annotations

import math
from dataclasses import replace
from datetime import date
from types import SimpleNamespace
from typing import TYPE_CHECKING, Callable, Dict, List, Optional, Tuple

import quantmodeling as qm

from . import cancellation, stochastic_vol, vol_smile
from . import fixings as fixings_of
from .portfolio_marks import Input, Mark, ModelInfo, ModelParam
from .portfolio_schemas import DerivativeSpec

if TYPE_CHECKING:  # pragma: no cover
    from .portfolio_valuation import MarketData

#: Monte-Carlo of scripted products: paths, and one seed for every day, so
#: that consecutive marks share their draws (common random numbers) and the
#: daily P&L is not simulation noise.
SCRIPT_PATHS = 20_000
SCRIPT_SEED = 7
#: Relative spot bump of the finite-difference delta and gamma.
BUMP = 0.01


def _rate(params: dict) -> float:
    return float(params.get("rate", params.get("rate_domestic", 0.0)))


def _smile(
    spec: DerivativeSpec, params: dict, d: date, md: "MarketData"
) -> Optional[vol_smile.Smile]:
    """The underlying's smile valid on `d`, its forwards discounted at the
    currency's one-year zero rate on the snapshot date (the trade's rate
    when the curve has none), or None: no option chain stored."""
    fallback = _rate(params)

    def one_year(snap: date) -> float:
        got = md.zero_rate(spec.currency, snap, 1.0)
        return got[1] if got else fallback

    return vol_smile.smile_for(spec.underlying, d, one_year)


def _asset_vol(
    spec: DerivativeSpec, params: dict, d: date, md: "MarketData", K: float, T: float
) -> Tuple[float, ModelParam, Input, Optional[vol_smile.Smile]]:
    """The volatility the model runs at, from the best source available.
    A stress scenario (portfolio_risk.py) shifts it in parallel through the
    market it hands in (`vol_shift`, absolute, 0 for a mark)."""
    u = spec.underlying
    shift = float(getattr(md, "vol_shift", 0.0))

    def moved(v: float) -> float:
        return max(v + shift, 0.01) if shift else v

    smile = _smile(spec, params, d, md)
    if smile is not None:
        s = moved(smile.implied_vol(K, T))
        src = f"SVI surface of the {u} option chain of {smile.snapshot}"
        return (
            s,
            ModelParam("implied vol at K, T", s, status="calibrated", source=src),
            Input(f"vol {u} (implied, smile)", "observed", s, smile.snapshot),
            smile,
        )
    got = md.realised_vol(u, d) if u else None
    if got is not None:
        src = f"{u} realised vol, 63 business days to {got[0]}: no option chain stored"
        v = moved(got[1])
        return (
            v,
            ModelParam("volatility", v, status="proxied", source=src),
            Input(f"vol {u} (63-day realised, proxy)", "proxied", v, got[0]),
            None,
        )
    v = moved(float(params.get("vol", 0.2)))
    return (
        v,
        ModelParam("volatility", v, status="default", source="typed with the trade"),
        Input("vol", "default", v),
        None,
    )


def _market_params(params: dict, inputs: List[Input]) -> List[ModelParam]:
    """The inputs portfolio_valuation already set, as model parameters."""
    status = {i.name.split(" ")[0]: i for i in inputs}
    out = []
    for key, label in (
        ("spot", "spot"),
        ("maturity", "time to expiry (y)"),
        ("rate", "rate"),
        ("rate_domestic", "domestic rate"),
        ("rate_foreign", "foreign rate"),
        ("dividend", "dividend yield"),
    ):
        if key not in params:
            continue
        i = status.get("time" if key == "maturity" else key)
        out.append(
            ModelParam(
                label,
                float(params[key]),
                status=i.status if i else "default",
                source=(
                    f"{i.name}, {i.as_of}" if i and i.as_of else "typed with the trade"
                ),
            )
        )
    if "strike" in params:
        out.insert(1, ModelParam("strike", float(params["strike"]), status="contract"))
    return out


def _greeks(g) -> Dict[str, Optional[float]]:
    return {
        "delta": g.delta,
        "gamma": g.gamma,
        "vega": g.vega,
        "theta": g.theta,
        "rho": g.rho,
    }


def _on_curve(smile: Optional[vol_smile.Smile], spot: float):
    """The smile's forward curve priced from `spot` (F / S held, as
    Smile.curve_kwargs moves it), or None: legacy, or no smile."""
    if smile is None or smile.curve is None:
        return None
    scale = spot / smile.spot
    return replace(smile.curve, forwards=tuple(f * scale for f in smile.curve.forwards))


def _catalog(product: str, params: dict, curve=None) -> SimpleNamespace:
    """The closed form of a fixed-strike view (vanilla, cash-or-nothing
    digital, forward): the term sheet's own analytic pricer
    (`pricing_service._black_scholes`), the strike K in money. With the
    market's forward curve (`_on_curve`), Black-76 on its F(T), discounted
    at its DF(T) or at the trade's rate when the rate is typed, as the
    Pricing page's closed forms read it (WP 32 F6, #687): the flat (r, q)
    that reprice F(T) and DF(T) replace the trade's rate and dividend."""
    from .pricing_service import _black_scholes, _on_the_curve

    S, K = float(params["spot"]), float(params["strike"])
    T, r, q = (
        float(params["maturity"]),
        float(params["rate"]),
        float(params["dividend"]),
    )
    side = "call" if params.get("is_call", True) else "put"
    if product == "future":
        n = float(params.get("notional", 1.0))
        if curve is not None and T > 0.0:
            # the forward's (r, q) on the curve, as the page's equity
            # forward reads them (#710); the vol does not enter
            terms = {"strike": K / S, "notional": n}
            r, q, _ = _on_the_curve("equity-forward", terms, S, r, 0.2, T, curve)
        dq, dr = math.exp(-q * T), math.exp(-r * T)
        greeks = dict(
            delta=n * dq,
            gamma=0.0,
            vega=0.0,
            rho=n * K * T * dr,
            theta=n * (q * S * dq - r * K * dr),
        )
        return SimpleNamespace(
            npv=n * (S * dq - K * dr), greeks=SimpleNamespace(**greeks)
        )
    slug = f"european-{side}" if product == "vanilla" else f"digital-{side}"
    terms = {"strike": K / S, "payout": float(params.get("cash_amount", 1.0))}
    sigma = float(params["vol"])
    if curve is not None:
        r, q, _ = _on_the_curve(slug, terms, S, r, sigma, T, curve)
    npv, greeks, _ = _black_scholes(slug, terms, S, r, q, sigma, T)
    return SimpleNamespace(npv=npv, greeks=SimpleNamespace(**greeks))


# ── Vanillas ─────────────────────────────────────────────────────────────────


def _vanilla(spec, d, md, params, inputs) -> Mark:
    K, T = float(params["strike"]), float(params["maturity"])
    sigma, vparam, vinput, smile = _asset_vol(spec, params, d, md, K, T)
    params["vol"] = sigma
    curve = _on_curve(smile, float(params["spot"]))
    resp = _catalog(spec.product, params, curve)
    engine = "Black-Scholes closed form"
    why = (
        "A vanilla is marked at its implied volatility: Black-Scholes is only the "
        "quoting convention, the vol is read at this strike and maturity on the "
        "day's smile."
        if smile
        else "No option chain is stored for this underlying on this date, so the "
        "smile is unknown: Black-Scholes at the realised-volatility proxy."
    )
    return Mark(
        float(resp.npv),
        spec.currency,
        inputs + [vinput],
        _greeks(resp.greeks),
        model=ModelInfo(
            (
                "Black-Scholes on the SVI smile"
                if smile
                else "Black-Scholes, flat volatility"
            ),
            engine,
            why,
            _market_params(params, inputs) + [vparam] + _curve_params(smile, spec),
        ),
    )


def _curve_params(smile: Optional[vol_smile.Smile], spec) -> List[ModelParam]:
    """What a mark on the market's forward curve read in place of the
    trade's rate and dividend (#679, #687)."""
    if smile is None or smile.curve is None:
        return []
    c = smile.curve
    return [
        ModelParam(
            "forward curve",
            text=f"{c.n_expiries} expiries to {c.times[-1]:.2f}y",
            status="observed",
            source=(
                f"forwards of the {spec.underlying} option chain of {smile.snapshot}, "
                "moved with the spot: the dividend yield is not read"
            ),
        )
    ]


def _digital(spec, d, md, params, inputs) -> Mark:
    K, T = float(params["strike"]), float(params["maturity"])
    sigma, vparam, vinput, smile = _asset_vol(spec, params, d, md, K, T)
    params["vol"] = sigma
    curve = _on_curve(smile, float(params["spot"]))
    resp = _catalog("digital", params, curve)
    value = float(resp.npv)
    extra: List[ModelParam] = []
    if smile is not None:
        # d/dK of the vanilla on the smile: the flat-vol digital plus the
        # skew term, −vega·∂σ/∂K for a call (+ for a put), scaled by the cash
        # amount (cash-or-nothing) or the strike (asset-or-nothing).
        skew = smile.dvol_dK(K, T)
        vanilla = {
            k: params[k]
            for k in (
                "spot",
                "strike",
                "maturity",
                "rate",
                "dividend",
                "vol",
                "is_call",
            )
        }
        vega = float(_catalog("vanilla", vanilla, curve).greeks.vega or 0.0)
        cash = params.get("payoff_type", "cash-or-nothing") == "cash-or-nothing"
        scale = float(params.get("cash_amount", 1.0)) if cash else K
        sign = -1.0 if params.get("is_call", True) else 1.0
        value += sign * scale * vega * skew
        extra = [
            ModelParam("skew ∂σ/∂K", skew, status="calibrated", source=vparam.source),
            ModelParam(
                "skew correction", sign * scale * vega * skew, status="calibrated"
            ),
        ]
    why = (
        "A digital is the limit of a tight call spread, so its price is the strike "
        "derivative of the vanilla on the smile: the flat-vol digital at the "
        "strike's implied vol, corrected by vega × skew."
        if smile
        else "No option chain stored on this date: flat Black-Scholes digital at the "
        "realised-volatility proxy, without the skew correction a smile would add."
    )
    return Mark(
        value,
        spec.currency,
        inputs + [vinput],
        _greeks(resp.greeks),
        model=ModelInfo(
            (
                "Smile-consistent digital (call-spread replication)"
                if smile
                else "Black-Scholes digital, flat volatility"
            ),
            "closed form",
            why,
            _market_params(params, inputs)
            + [vparam]
            + extra
            + _curve_params(smile, spec),
        ),
    )


def _future(spec, d, md, params, inputs) -> Mark:
    # On the option market's forward curve when the underlying has a chain,
    # as the Pricing page's equity forward (WP 32 F6, #710): F(T) is the
    # curve's, discounted at the trade's rate.
    smile = _smile(spec, params, d, md) if spec.underlying else None
    curve = _on_curve(smile, float(params["spot"]))
    resp = _catalog("future", params, curve)
    why = (
        "A future has no optionality: its value is the discounted forward "
        "minus the strike, F(T) read on the day's option-implied forward "
        "curve; no volatility enters."
        if curve is not None
        else "A future has no optionality: F = S·e^{(r−q)T}, no volatility "
        "enters. No option chain is stored for this underlying on this date, "
        "so the forward is carried at the stored dividend yield."
    )
    return Mark(
        float(resp.npv),
        spec.currency,
        inputs,
        _greeks(resp.greeks),
        model=ModelInfo(
            "Cost of carry",
            "closed form",
            why,
            _market_params(params, inputs) + _curve_params(smile, spec),
        ),
    )


# ── Path-dependent products: scripts ─────────────────────────────────────────


def _slv_params(sv: "stochastic_vol.StochasticVol", smile) -> List[ModelParam]:
    """Heston and its leverage, as the position's model details show them."""
    fit = f"Heston fitted to the {smile.ticker} SVI surface of {sv.snapshot}"
    h = sv.heston
    return [
        ModelParam(
            "initial vol √v0", math.sqrt(h["v0"]), status="calibrated", source=fit
        ),
        ModelParam(
            "long-run vol √θ", math.sqrt(h["theta"]), status="calibrated", source=fit
        ),
        ModelParam("mean reversion κ", h["kappa"], status="calibrated", source=fit),
        ModelParam("vol of vol ξ", h["xi"], status="calibrated", source=fit),
        ModelParam("spot-vol correlation ρ", h["rho"], status="calibrated", source=fit),
        ModelParam(
            "Heston fit error, implied vol RMSE",
            sv.iv_rmse,
            status="calibrated",
            source=f"worst point {sv.iv_worst * 100:.2f} vol points, "
            f"{sv.n_quotes} points on {sv.n_maturities} maturities",
        ),
        ModelParam(
            "leverage L(K, T)",
            text=f"{sv.leverage_min:.2f} to {sv.leverage_max:.2f}",
            status="calibrated",
            source=(
                f"forward Fokker-Planck PDE, {sv.leverage_steps_per_year} steps "
                f"a year; {sv.leverage_clamped_share:.1%} of the grid and "
                f"{sv.leverage_clamped_mass:.2%} of the probability mass at its "
                "floor or cap, where the surface is not matched"
            ),
        ),
    ]


def _scripted(spec, d, md, params, inputs, today: date) -> Mark:
    u = spec.underlying
    start_raw = params.get("start_date")
    if not u or not start_raw:
        return Mark(
            None,
            spec.currency,
            inputs,
            note="a path-dependent product needs its underlying and its start date",
        )
    start = date.fromisoformat(str(start_raw))
    from . import portfolio_scripts

    script = str(params["script"])
    dates = portfolio_scripts.event_dates(script, start)
    # The past events on the stored closes: the rule the Pricing page
    # follows too (fixings.py, WP 36).
    try:
        past = fixings_of.from_closes(dates, d, md.closes_from(u, start), u)
    except fixings_of.MissingFixing as exc:
        return Mark(None, spec.currency, inputs, note=str(exc))
    fixings, done, stale = past.fixings, past.done, past.stale
    S, r, q = float(params["spot"]), float(params["rate"]), float(params["dividend"])
    K = float(params.get("strike", S))
    T = max((spec.expiry - d).days / 365.25, 1e-6)
    sigma, vparam, vinput, smile = _asset_vol(spec, params, d, md, K, T)
    sv, sv_failure = None, ""
    if smile is not None:
        try:
            sv = stochastic_vol.calibrate_slv(smile.market())
        except stochastic_vol.CalibrationUnavailable as exc:
            sv_failure = str(exc)

    def run(spot: float) -> dict:
        # a past exercise date: a right not used (it would be a closing trade)
        common = dict(
            n_paths=SCRIPT_PATHS,
            seed=SCRIPT_SEED,
            historical_fixings=fixings,
            past_rights_unexercised=True,
        )
        if smile is not None:
            # The market's forward curve the leverage and the Dupire grid
            # were built on, as on the Pricing page (WP 32 F5, #679): q is
            # then not read, nor r when the curve has its own discounts.
            # Empty under legacy.
            common.update(smile.curve_kwargs(spot))
        if sv is not None:
            return cancellation.stoppable(
                qm.price_script,
                script,
                spot,
                r,
                q,
                0.0,
                d.isoformat(),
                model="slv",
                # the leverage's own grids (issues #227, #454)
                K_grid=list(sv.leverage_K_grid),
                T_grid=list(sv.leverage_T_grid),
                # The step the leverage was calibrated on (#432).
                steps_per_year=stochastic_vol.SLV_STEPS_PER_YEAR,
                heston=sv.heston,
                leverage_flat=list(sv.leverage_flat),
                **common,
            )
        if smile is not None:
            return cancellation.stoppable(
                qm.price_script,
                script,
                spot,
                r,
                q,
                0.0,
                d.isoformat(),
                model="local_vol",
                K_grid=list(smile.K_grid),
                T_grid=list(smile.T_grid),
                sigma_loc_flat=list(smile.sigma_loc_flat),
                steps_per_year=252,
                **common,
            )
        return cancellation.stoppable(
            qm.price_script, script, spot, r, q, sigma, d.isoformat(), **common
        )

    try:
        res = run(S)
        greeks: Dict[str, Optional[float]] = {}
        if d >= today:  # finite differences on the common draws, today only
            up, dn = run(S * (1 + BUMP))["npv"], run(S * (1 - BUMP))["npv"]
            h = S * BUMP
            greeks = {
                "delta": (up - dn) / (2 * h),
                "gamma": (up - 2 * res["npv"] + dn) / (h * h),
            }
    except RuntimeError as exc:
        return Mark(
            None, spec.currency, inputs + [vinput], note=f"script pricing failed: {exc}"
        )
    # Flows a seasoned product already paid stay in the mark, not compounded:
    # the ledger has no cash account (portfolio_scripts.py).
    paid = float(res.get("historical_payments", 0.0))
    state = {"flows already paid": paid}
    past = [
        ModelParam(
            k,
            v,
            status="observed",
            source=f"{u} closes {start} → {min(d, spec.expiry)}",
        )
        for k, v in state.items()
        if v
    ]
    if stale:
        past.append(
            ModelParam(
                "fixings on a stale close",
                float(stale),
                status="stale",
                source="no close stored that day: the previous one used",
            )
        )
    contract = [
        ModelParam("start", text=start.isoformat(), status="contract"),
        ModelParam(
            "observations",
            float(len(dates)),
            status="contract",
            source=f"the dates of the {params.get('title', 'product')}'s script",
        ),
    ]
    mc = [
        ModelParam(
            "paths",
            float(SCRIPT_PATHS),
            status="contract",
            source=f"seed {SCRIPT_SEED}, same draws every day",
        ),
    ]
    extra: List[ModelParam] = []
    if sv is not None:
        model = "Stochastic-local volatility (Heston × leverage)"
        why = (
            "Path-dependent payoffs depend on the forward smile, not one vol. Local volatility "
            "reprices the day's vanillas but flattens the forward smile, which barriers are "
            "sensitive to; Heston gives the smile its dynamics, and a leverage function on top "
            "makes it reprice the same vanillas. Past fixings are replayed, so a seasoned "
            "product is priced from where it is."
        )
        vparam = replace(
            vparam,
            name="local vol surface",
            value=None,
            text=f"{len(smile.K_grid)}×{len(smile.T_grid)} grid from the SVI fit",
        )
        extra = _slv_params(sv, smile)
    elif smile is not None:
        model = "Dupire local volatility"
        why = (
            "Path-dependent payoffs depend on the forward smile, not one vol: local volatility "
            "reprices every vanilla of the day's surface and is the standard base for equity "
            "exotics. Past fixings are replayed, so a seasoned product is priced from where it is."
            f" Stochastic-local volatility, the model used when it can be calibrated, could not "
            f"be here: {sv_failure}"
        )
        vparam = replace(
            vparam,
            name="local vol surface",
            value=None,
            text=f"{len(smile.K_grid)}×{len(smile.T_grid)} grid from the SVI fit",
        )
    # What the run read in place of the trade's rate and dividend (#679).
    extra += _curve_params(smile, spec)
    if smile is None:
        model = "Black-Scholes, flat volatility"
        why = (
            "No option chain is stored for this underlying on this date, so no smile to calibrate: "
            "flat Black-Scholes at the realised-volatility proxy. Past fixings are replayed, so a "
            "seasoned product is priced from where it is."
        )
    # A fixing on a stale close makes the mark rest on stale data: the row's
    # input badge says so, not only the model's details.
    fix_inputs = (
        [Input(f"fixings {u} on a stale close", "stale", float(stale), d)]
        if stale
        else []
    )
    return Mark(
        float(res["npv"]) + paid,
        spec.currency,
        inputs + [vinput] + fix_inputs,
        greeks,
        model=ModelInfo(
            model,
            "Monte-Carlo on the product's script (Savine scripting engine)",
            why,
            _market_params(params, inputs) + [vparam] + extra + contract + past + mc,
            std_error=float(res["mc_std_error"]),
        ),
    )


Pricer = Callable[..., Mark]
#: The views of a script position (portfolio_scripts) the desk prices by a
#: closed form once its first date fixed its strike.
POLICY: Dict[str, Pricer] = {
    "vanilla": _vanilla,
    "digital": _digital,
    "future": _future,
}


def price(
    spec: DerivativeSpec,
    d: date,
    md: "MarketData",
    params: dict,
    inputs: List[Input],
    today: date,
) -> Optional[Mark]:
    """The desk model's mark of a script position's view, or None for a
    product this policy does not cover."""
    if spec.product == "script":
        return _scripted(spec, d, md, params, inputs, today)
    pricer = POLICY.get(spec.product)
    return pricer(spec, d, md, params, inputs) if pricer else None


__all__ = ["POLICY", "SCRIPT_PATHS", "SCRIPT_SEED", "price"]
