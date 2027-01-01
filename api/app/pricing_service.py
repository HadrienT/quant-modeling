import contextvars
import logging
import math
import re
import time
from datetime import date, timedelta
from functools import lru_cache, partial
from typing import Dict, List, Optional, Tuple

import quantmodeling as qm

from .compute_timing import phase
from .schemas import (
    CommonJumpsUsed,
    Greeks,
    RiskEntry,
    HullWhiteInputs,
    HullWhiteRatesFit,
    JumpFit,
    ModelChoice,
    ModelWarning,
    PricingResponse,
    ScriptRequest,
    ScriptValidateRequest,
    ScriptValidateResponse,
    ScriptedProductRequest,
    SettledFlow,
    Settlement,
    SwaptionVolFit,
    UnderlyingUsed,
)
from . import cancellation, path_budget, precision
from .logging_utils import LOGGER_NAME
from .telemetry import tracer

_log = logging.getLogger(LOGGER_NAME)

#: The path count at which the relative multilevel target is mlmc_rel_eps
#: (#553): the Pricing page's default. A multilevel run has no path count of
#: its own -- its levels are sized to a root-mean-square target -- so
#: n_paths scales the target as it would a plain run's error, 1/sqrt(n): a
#: million paths ask a target sqrt(20) = 4.5 times tighter, at about 20
#: times the cost, as a plain run's would.
MLMC_REFERENCE_PATHS = 50_000


def _multilevel(req, model: str) -> Dict:
    """price_script's multilevel and bias arguments for a script request
    (WP 26 §9.4, §9.5): MLMC by default under local vol, where it was
    measured fast, and under any model that refines its grid with
    mlmc="on"; to a share of the price unless an absolute target is given,
    that share scaled by the paths asked (MLMC_REFERENCE_PATHS); the plain
    run's bias estimated either way. Within a route, a multilevel run stops
    when the route gives up (time_limit, issue #383): no check can stop a
    run already in the C++."""
    on = req.mlmc == "on" or (req.mlmc == "auto" and model == "local_vol")
    paths = getattr(req, "n_paths", None) or MLMC_REFERENCE_PATHS
    rel = req.mlmc_rel_eps * math.sqrt(MLMC_REFERENCE_PATHS / paths)
    return dict(
        mlmc_eps=req.mlmc_eps if on else 0.0,
        mlmc_rel_eps=rel if on and req.mlmc_eps == 0.0 else 0.0,
        bias_estimate=req.bias_estimate,
        time_limit=cancellation.engine_time_limit(),
    )


def _step_scheme(req, model: str) -> Dict:
    """price_script's step under local vol on one underlying (#725, WP 26
    §26.5): on the multilevel route, Milstein on the steps that reach no
    date, log-Euler on the steps into a date (the closed forms over that
    step and the coarse path's conditioning need it lognormal), and a step
    ending at each maturity jump of the Dupire grid. On SPY's eSSVI grid it
    lifts beta from 0.4-1.0 to 1.2-2.0 and cuts the multilevel cost (the
    measurements in the work package). The plain engine keeps log-Euler: a
    request with mlmc='off', or Milstein on every step (req.milstein)."""
    multilevel = _multilevel(req, model)
    on = (
        model == "local_vol"
        and not req.milstein
        and (multilevel["mlmc_eps"] > 0.0 or multilevel["mlmc_rel_eps"] > 0.0)
    )
    return {"milstein_before_dates": True} if on else {}


#: Steps a year by default (ScriptPricingInputs.steps_per_year = None).
#: Heston prices by QE, nearly exact in law over a long step: 64 a year
#: (WP 26 §20). SLV keeps 252 although its variance is QE too: its leverage
#: is held over each step, and on SPY's 2026-11-19 fit (129 time columns,
#: dense at the short end) 64 a year put a 1y put 2 % above 504 a year, 128
#: a year 0.65 %, 252 within its noise. Since #432 SLV takes the step its
#: leverage was calibrated on, stochastic_vol.SLV_STEPS_PER_YEAR (504).
#: Local vol keeps 252 (WP 26 §9.3).
DEFAULT_STEPS_PER_YEAR = 252
HESTON_STEPS_PER_YEAR = 64
#: ...and at least this many over the product's life: at 64 a year a 0.1y
#: digital put has 6 steps and sits 0.75 % above 504 a year (WP 26 §20).
HESTON_MIN_STEPS = 32
#: ...but its adjoint run steps the variance by Euler, far more biased than QE
#: at that step: at 64 a year the delta of a capped cliquet on SPY's fit was
#: 5.7 % low (issue #888). It takes the step SLV's adjoint takes.
HESTON_ADJOINT_STEPS_PER_YEAR = 504
#: Below Feller the risks to the variance parameters are bumped prices, by QE,
#: at this many times the price's steps: a difference shows more of the
#: scheme's bias than the price (on that cliquet the risk to xi is 9 % off at
#: 64 a year, 4 % at 128, 2 % at 252).
HESTON_BUMP_REFINEMENT = 2


#: (Bates's, on the CPU alone, steps 504 times a year and shares this budget: a
#: one-year product on 16,384 paths, 4 s on two cores.)
#: Heston-Hull-White's adjoint run costs the CPU's tape about six times the
#: price run, so it takes fewer paths: at most this many, and at most this many
#: path-steps in all (a 5-year product at 64 steps a year: 32,768 paths, about
#: 5 s on two CPU cores, issue #749), with a margin for a last date a few days
#: past the year.
HHW_ADJOINT_PATHS = 65_536
#: Bates on several underlyings: its risk run's Euler steps, fewer than one
#: underlying's (HESTON_ADJOINT_STEPS_PER_YEAR), whose path count would leave
#: the greeks of five assets on a thousand paths.
MULTI_BATES_ADJOINT_STEPS_PER_YEAR = 252
HHW_ADJOINT_PATH_STEPS = 11_500_000
SOBOL_REPLICATES = 16  # SimulationSettings::rqmc_replicates


def _grid_steps(times, steps_per_year: int) -> int:
    """The steps of a simulation through these event times (in years), each
    interval cut to at most 1 / steps_per_year."""
    steps, last = 0, 0.0
    for t in times:
        if t > last:
            steps += math.ceil((t - last) * steps_per_year - 1e-9)
            last = t
    return max(steps, 1)


def _script_steps(
    req, script: str, valuation_date, fixings: Dict, steps_per_year: int
) -> int:
    """_grid_steps of a script: every date it expands to, a schedule()'s
    included."""
    ahead = qm.validate_script(
        script,
        valuation_date.isoformat(),
        req.day_count,
        historical_fixings=fixings,
        past_rights_unexercised=True,  # only the dates matter here
    )["events"]
    return _grid_steps([e["t"] for e in ahead], steps_per_year)


def _hhw_adjoint_paths(req, steps: int) -> int:
    """The paths of a Heston-Hull-White or Bates risk run of this many steps: under
    Sobol, a count the engine runs as it is (it rounds each replicate to a
    power of two, up as well as down)."""
    cap = min(HHW_ADJOINT_PATHS, max(HHW_ADJOINT_PATH_STEPS // steps, 1_000))
    if req.sampler == "sobol":
        cap = SOBOL_REPLICATES * 2 ** int(math.log2(cap / SOBOL_REPLICATES))
        return min(path_budget.rounded(req.n_paths, SOBOL_REPLICATES), cap)
    return min(req.n_paths, cap)


def _risk_run_steps(req, model: str, price_steps: int) -> Dict:
    """How a Heston, Bates or SLV risk run steps, against its price run (#888).
    Under both, the bumped prices behind the variance risks below Feller step
    the variance by QE. Under Heston, Euler's bias on those risks is larger than
    their noise; under SLV it is smaller than one run's error, and QE is taken
    for its lower noise (issue #908). SLV's runs all share the step its leverage was
    calibrated on. A Heston request that sets steps_per_year keeps it on every
    run: the response then warns when the two runs part
    (_schemes_part_warning), or, when the greeks come from a run with no price
    beside it, of the step (_coarse_step_note)."""
    if model == "slv" or req.steps_per_year is not None:
        return {"variance_bump_scheme": "qe"}
    return {
        "steps_per_year": HESTON_ADJOINT_STEPS_PER_YEAR,
        "variance_bump_scheme": "qe",
        "variance_bump_steps_per_year": min(
            HESTON_BUMP_REFINEMENT * price_steps, HESTON_ADJOINT_STEPS_PER_YEAR
        ),
        # an early exercise's rule is the price's, wherever it is fitted
        "exercise_steps_per_year": price_steps,
    }


_SCRIPT_DATE = re.compile(r"^[^\S\n]*(\d{4}-\d{2}-\d{2})\b", re.M)


def _steps_per_year(req, model: str, script: str = "", valuation_date=None) -> int:
    if req.steps_per_year is not None:
        return req.steps_per_year
    if model == "slv":  # the step its leverage was calibrated on (#432)
        from .stochastic_vol import SLV_STEPS_PER_YEAR

        return SLV_STEPS_PER_YEAR
    if model not in ("heston", "bates", "heston_hull_white"):  # step v by QE
        return DEFAULT_STEPS_PER_YEAR
    steps = HESTON_STEPS_PER_YEAR
    life = _script_life(script, valuation_date)
    if life > 0:
        steps = max(steps, math.ceil(HESTON_MIN_STEPS / life))
    return min(steps, 504)


def _script_life(script: str, valuation_date) -> float:
    """Years from the valuation date to the script's last date, 0 without one."""
    dates = [date.fromisoformat(d) for d in _SCRIPT_DATE.findall(script or "")]
    if not dates or valuation_date is None:
        return 0.0
    return max((max(dates) - valuation_date).days / 365.0, 0.0)


def _device(req, model: str) -> str:
    """Where a script request runs when it does not say: the GPU when the
    server has one ("auto") for a multilevel price, which the GPU returns
    several times faster within the same error (WP 26 §10), and for its
    AAD greeks under local vol, where they are multilevel too (§10.2), and
    for Heston, SLV, rough Bergomi (#949) and Heston-Hull-White, which the CPUs
    cannot price in time; the CPU for every other run. A request for second-order greeks goes to the
    GPU too: the bump on the adjoint runs only there, and on the CPU the
    box the user ticked would come back empty."""
    if req.device is not None:
        return req.device.value
    if getattr(req, "second_order", False) and req.greeks_method == "aad":
        return "auto"
    # Heston and SLV step a variance alongside the spot at 252 steps a year:
    # the page's default 200k paths took 17 s without greeks on the
    # production CPUs (two), over the 20 s timeout with them, against 0.4-2 s
    # on the GPU. "auto" stays on the CPU for what the GPU cannot run (a
    # model or a script without a compiled kernel, a server without a GPU)
    # and says so in the diagnostics; early exercise runs there since WP 26
    # §16.
    # Heston-Hull-White (#751): 50k paths of a 5-year call took 1.7 s on two of
    # the server's cores and 13 ms on its GPU, on the same draws.
    # Rough Bergomi steps seven states 365 times a year.
    if model in ("heston", "slv", "heston_hull_white", "rough_bergomi"):
        return "auto"
    multilevel = _multilevel(req, model)["mlmc_eps"] > 0.0 or (
        _multilevel(req, model)["mlmc_rel_eps"] > 0.0
    )
    aad = req.greeks_method == "aad"
    return "auto" if multilevel and (not aad or model == "local_vol") else "cpu"


def _pricing_response_from_dict(result: Dict) -> PricingResponse:
    return PricingResponse(
        npv=result["npv"],
        greeks=result["greeks"],
        bond_analytics=result.get("bond_analytics"),
        diagnostics=result.get("diagnostics", ""),
        mc_std_error=result.get("mc_std_error", 0.0),
        device=result.get("device", "cpu"),
        gpus=result.get("gpus", 0),
        discretisation_bias=result.get("discretisation_bias"),
        discretisation_bias_std_error=result.get("discretisation_bias_std_error"),
        second_order_method=result.get("second_order_method"),
        second_order=result.get("second_order"),
        # Only price_script(greeks_method="aad") populates this today
        # (blueprint/wp/17-aad.md §13.1); every other pricer's dict carries
        # risks=None, same as before this field existed.
        risks=result.get("risks"),
        # Only price_script populates this (scripting/model_advice.hpp).
        warnings=result.get("warnings", []),
    )


def validate_script(req: ScriptValidateRequest) -> ScriptValidateResponse:
    script, fixings = req.script, {}
    if req.start_today:
        # The fixing's level does not enter the analysis: one per asset,
        # counted on the script started a day later, so that no date is past
        # yet (its first date may already be the valuation date, #514).
        from . import product_templates

        ahead = product_templates.start_on(
            script, req.valuation_date + timedelta(days=1)
        )
        n = qm.validate_script(ahead, req.valuation_date.isoformat(), req.day_count)[
            "analysis"
        ]["n_underlyings"]
        script, fixings = _fix_past(req, script, req.valuation_date, [100.0] * n, True)
    result = qm.validate_script(
        script,
        req.valuation_date.isoformat(),
        req.day_count,
        historical_fixings=fixings,
    )
    return ScriptValidateResponse(**result)


def _hard_threshold_greeks(
    req: ScriptRequest, valuation_date, model: str, script: str, fixings: Dict
) -> List[Dict]:
    """A warning when adjoint greeks are asked of a payoff that jumps at a
    level of the spot (a digital, a barrier) without smoothing: path by path
    the derivative of a step is zero, so the adjoint misses what the jump
    contributes to delta and vega -- it can read exactly zero. Only smoothing
    (`fuzzy`) gives the adjoint something to differentiate.

    A crisp comparison always jumps. The bridge survivals and lastStepDigital
    do not: the model computes them as smooth probabilities, except the
    Hull-White models (HARD_LAST_STEP_MODELS), which write the threshold
    itself, `fuzzy` or not. A knock-out is smooth too (#369), unless
    priced as its threshold.

    `script` and `fixings`: the script as priced (a library product started
    today, its first date fixed), whose knock-out levels are then known."""
    from . import product_templates

    hard_last_step = model in product_templates.HARD_LAST_STEP_MODELS
    if req.greeks_method != "aad" or (req.fuzzy and not hard_last_step):
        return []
    analysis = qm.validate_script(
        script, valuation_date.isoformat(), req.day_count, historical_fixings=fixings
    )["analysis"]
    if hard_last_step and analysis["last_step_digital"]:
        # No closed form over its last step: the simulated payoff, which
        # `fuzzy` does not smooth.
        return [
            {
                "code": "greeks_hard_threshold",
                "severity": "warning",
                "message": (
                    "Under this model lastStepDigital is the simulated spot's own "
                    "jump, so the greeks, computed path by path, miss what it "
                    "contributes and can read exactly zero. For greeks, write the "
                    "threshold (if spot() > K then ...) and turn on Fuzzy; the "
                    "price itself is not affected."
                ),
            }
        ]
    if req.fuzzy:
        return []
    jumps = analysis["spot_comparison"] or (
        req.knock_outs_as_thresholds and analysis["knock_out"]
    )
    if not jumps:
        return []
    return [
        {
            "code": "greeks_hard_threshold",
            "severity": "warning",
            "message": (
                "This payoff jumps when the spot crosses a level (a digital, a "
                "barrier), and the greeks are computed path by path: without "
                "smoothing they miss what the jump contributes, and can read "
                "exactly zero. Turn on Fuzzy to smooth the test and get "
                "meaningful greeks; the price itself is not affected."
            ),
        }
    ]


def _fuzzy_self_referencing_flags(
    req: ScriptRequest, valuation_date, script: str, fixings: Dict
) -> List[Dict]:
    """A warning when a fuzzy run tests a variable, by a discrete
    comparison, in the condition of an `if` that assigns it (#752, #755,
    WP 26 § #743 and § #755): a flag, `if alive = 1 and spot() >= b then ...
    alive = 0`, or a counter, `if n < 3 and spot() >= b then n = n + 1`.
    Smoothed, the discrete test interpolates to the variable's value and
    `and` is a min, so the `if` blends its assignment with the variable's
    own degree: a redeemed path stays partly alive and keeps paying, a
    counter steps short of its cap -- a bias of the order of the smoothing
    width rather than of its square. The fact is the C++ analyzer's
    (ScriptAnalysis::fuzzy_self_referencing_flags); a variable decided by
    call() or exercise() alone stays crisp and is not reported."""
    if not req.fuzzy:
        return []
    flags = qm.validate_script(
        script, valuation_date.isoformat(), req.day_count, historical_fixings=fixings
    )["analysis"]["fuzzy_self_referencing_flags"]
    if not flags:
        return []
    names = ", ".join(f"'{f}'" for f in flags)
    one = len(flags) == 1
    which = f"the variable {names} is" if one else f"the variables {names} are"
    return [
        {
            "code": "fuzzy_self_referencing_flag",
            "severity": "warning",
            "message": (
                f"Fuzzy smoothing is biased here: {which} tested in the "
                f"condition of an if that also assigns {'it' if one else 'them'}, "
                "so the smoothed price is off by an amount of the order of the "
                "smoothing width (not of its square). For a flag, pay the flows "
                "times the flag (pays alive * amount) and reset it under the "
                "spot's test alone; for a counter, step it under the spot's test "
                "alone and read it in an if that does not assign it. The "
                "unsmoothed price is not affected."
            ),
        }
    ]


def _user_choice(model: str) -> Dict:
    return {
        "requested": model,
        "model": model,
        "code": "user",
        "reason": "Chosen by hand.",
    }


def _calibration_of(market, sv, model: str) -> Dict:
    """What was calibrated for `model`, for the response."""
    from . import stochastic_vol

    out: Dict = {"ticker": market.ticker, "snapshot": market.valuation_date}
    if sv is None:
        out["seconds"] = 0.0
        return out
    out["seconds"] = sv.seconds
    out["heston"] = {
        **sv.heston,
        "iv_rmse": sv.iv_rmse,
        "iv_worst": sv.iv_worst,
        "n_quotes": sv.n_quotes,
        "n_maturities": sv.n_maturities,
        "feller": sv.feller,
        "horizon": stochastic_vol.fit_horizon(market),
    }
    if model == "slv":
        out["leverage"] = {
            "min": sv.leverage_min,
            "max": sv.leverage_max,
            "clamped_share": sv.leverage_clamped_share,
            "clamped_mass": sv.leverage_clamped_mass,
            "method": sv.leverage_method,
            "steps_per_year": sv.leverage_steps_per_year,
        }
    return out


def _jumps_of(market, fit) -> Dict:
    """A calibration with jumps (jump_models.JumpFit), for the response."""
    from . import jump_models, stochastic_vol

    def listed(params: Dict[str, float]) -> List[Dict]:
        names = jump_models.PARAMETERS[fit.model]
        return [{"name": n, "value": params[n]} for n in names]

    return {
        "parameters": listed(fit.params),
        "iv_rmse": fit.iv_rmse,
        "iv_worst": fit.iv_worst,
        "n_quotes": fit.n_quotes,
        "n_maturities": fit.n_maturities,
        "heston_iv_rmse": fit.heston_iv_rmse,
        "feller": jump_models.feller(fit.params),
        "horizon": stochastic_vol.fit_horizon(market),
        "profile": [
            {"parameters": listed(p["params"]), "iv_rmse": p["iv_rmse"]}
            for p in fit.profile
        ],
    }


def _local_vol_markets(req: ScriptRequest, m) -> Tuple[Optional[list], str]:
    """One Dupire surface per underlying, or (None, why not): every
    underlying a ticker with a stored chain, in the payment currency (the
    quanto drift of a local vol would depend on the path), all on one
    snapshot."""
    from . import market_snapshot

    if any(a.fx is not None or a.drift_adjustment for a in m.assets):
        return None, (
            "an underlying is an exchange rate or is listed in another currency: "
            "its drift is the quanto one, which a local vol would make path-dependent"
        )
    markets = []
    for a in m.assets:
        try:
            markets.append(
                market_snapshot.local_vol_market(
                    a.ticker, _required_rate(req), req.valuation_date
                )
            )
        except market_snapshot.MarketDataUnavailable as exc:
            return None, f"{a.ticker} has no usable stored option chain ({exc})"
    snaps = {lv.valuation_date for lv in markets}
    if len(snaps) > 1:
        return None, (
            "the stored option chains are from different dates "
            f"({', '.join(sorted(d.isoformat() for d in snaps))})"
        )
    return markets, ""


#: The term sheet's schedule fields (WP 36): read by render_term_sheet, not
#: passed to the script engine.
SCHEDULE_FIELDS = {"end", "observation_frequency", "observation_dates", "event_dates"}


def _fix_past(
    req, script: str, valuation_date, spots: List[float], start_today: bool
) -> Tuple[str, Dict]:
    """The script as priced, with the fixings of its events on or before the
    valuation date.

    A request carrying `historical_fixings` (a term sheet's past events on
    the stored closes, WP 36, or a seasoned script's fixings typed by hand)
    keeps its dates where they are: the fixings given are used, and the
    valuation date, when not among them, is fixed on the day's spot(s).
    Otherwise, a library product started today (`start_today`) has its dates
    moved with its first onto the valuation date
    (product_templates.start_on), fixed there on the day's spot(s) -- the
    levels in % of the initial level are then % of today's spot, a true
    European rather than a forward start."""
    from . import product_templates

    today = valuation_date.isoformat()
    given = getattr(req, "historical_fixings", None)
    if given is None:
        if not start_today:
            return script, {}
        script = product_templates.start_on(script, valuation_date)
        return script, {today: [float(s) for s in spots]}
    fixings = {
        d.isoformat(): [float(x) for x in v]
        for d, v in given.items()
        if d <= valuation_date
    }
    fixings.setdefault(today, [float(s) for s in spots])
    return script, fixings


def _price_multi_asset(
    req: ScriptRequest,
    library: bool = False,
    start_today: bool = False,
    jumps_measured: bool = False,
) -> PricingResponse:
    """A script reading spot(0), spot(1)...: each asset on the Dupire surface
    of its stored chain when every one has one (local vol, drivers
    correlated), else correlated Black-Scholes; inputs from the database
    (tickers) or typed."""
    from . import multi_asset_market

    parsed = qm.validate_script(
        req.script, req.valuation_date.isoformat(), req.day_count
    )
    n, given = parsed["analysis"]["n_underlyings"], len(req.underlyings)
    if n != given:
        raise ValueError(
            f"the script reads {n} underlying(s) (spot(0) to spot({n - 1})) "
            f"but {given} are given"
        )
    if n == 1 and req.model in ("local_vol", "bates"):
        raise ValueError(
            f"model='{req.model}' on one underlying takes `ticker`; `underlyings` "
            "with one entry is a quanto, priced under Black-Scholes"
        )
    horizon = parsed["events"][-1]["t"] if parsed["events"] else 0.0
    warnings: List[Dict] = []
    surfaces, no_surface = None, "the underlyings are typed"
    valuation_date = req.valuation_date
    if req.underlyings[0].spot is None:
        with phase("market"):
            m = multi_asset_market.multi_asset_market(
                [
                    (
                        u.ticker
                        if u.ticker is not None
                        else multi_asset_market.FxRate(u.fx)
                    )
                    for u in req.underlyings
                ],
                _required_rate(req),
                req.valuation_date,
                horizon,
                req.currency,
            )
            if req.model in ("auto", "local_vol", "bates") and n > 1:
                surfaces, no_surface = _local_vol_markets(req, m)
        used = [
            UnderlyingUsed(
                ticker=a.ticker,
                fx=a.fx,
                currency=a.currency or None,
                spot=a.spot,
                dividend=a.dividend,
                vol=a.vol,
                vol_source=a.vol_source,
                drift_adjustment=a.drift_adjustment,
                drift_source=a.drift_source or None,
            )
            for a in m.assets
        ]
        corr, corr_source, warnings = m.correlation, m.correlation_source, m.warnings
    else:
        used = [
            UnderlyingUsed(
                spot=u.spot, dividend=u.dividend, vol=u.vol, vol_source="typed"
            )
            for u in req.underlyings
        ]
        corr, corr_source = req.correlation, "typed"
    scenario, share = None, None
    if req.model_overrides is not None and not req.model_overrides.is_empty():
        from . import model_scenario

        share = req.model_overrides.common_jump_share()
        if share is not None and req.model != "bates":
            raise ValueError(
                "model_overrides.common_jumps applies to model='bates'; this "
                f"pricing asks for '{req.model}'"
            )
    if req.model_overrides is not None and (
        req.model_overrides.correlation is not None or req.model_overrides.given()
    ):
        if req.underlyings[0].spot is not None:
            raise ValueError(
                "model_overrides edits what was calibrated or read from the "
                "database; typed underlyings take their correlation in `correlation`"
            )
        corr, scenario = model_scenario.apply_correlation(
            req.model_overrides,
            corr,
            any(u.fx is not None or u.drift_adjustment for u in used),
        )
        corr_source = f"model scenario (historical: {corr_source})"
        warnings = list(warnings) + [model_scenario.WARNING]
    if req.model in ("local_vol", "bates") and surfaces is None:
        raise ValueError(f"model='{req.model}' on several underlyings: {no_surface}")

    rec = qm.recommend_script_model(
        req.script,
        req.valuation_date.isoformat(),
        req.day_count,
        market_surface=surfaces is not None,
        stochastic=False,
    )
    choice = (
        {"requested": "auto", **rec} if req.model == "auto" else _user_choice(req.model)
    )
    model = choice["model"]
    if choice["code"] == "multi_asset" and n > 1 and no_surface:
        choice["reason"] += f" Here: {no_surface}."
    grids: Dict[str, list] = {}
    fits: list = []
    if model in ("local_vol", "bates"):
        # Each asset on its own surface, priced on the chains' market date
        # with the closes the surfaces were calibrated on.
        valuation_date = surfaces[0].valuation_date
        if valuation_date != req.valuation_date:
            warnings.append(
                {
                    "code": "market_date_shifted",
                    "severity": "info",
                    "message": f"Priced on the stored market date "
                    f"{valuation_date.isoformat()} (requested "
                    f"{req.valuation_date.isoformat()}): the latest option-chain "
                    "snapshot on or before it.",
                }
            )
        for u, lv in zip(used, surfaces):
            u.spot, u.dividend = lv.spot, lv.dividend
            warnings.extend(lv.warnings)
    if model == "bates":
        from . import jump_models

        share = jump_models.COMMON_SHARE if share is None else share
        for u, lv in zip(used, surfaces):
            try:
                with phase("calibration"):
                    fit = jump_models.calibrate(lv, model)
            except jump_models.JumpCalibrationUnavailable as exc:
                raise ValueError(
                    f"model='bates' cannot be calibrated on {u.ticker}: {exc}"
                ) from exc
            fits.append(fit)
            u.jumps = JumpFit(**_jumps_of(lv, fit))
            u.vol_source = (
                f"Bates fitted to the {lv.valuation_date.isoformat()} chain; the vol "
                "shown is the at-the-money implied vol"
            )
        grids = dict(asset_params=[f.params for f in fits])
    if model == "local_vol":
        for u, lv in zip(used, surfaces):
            u.vol_source = (
                f"local vol: Dupire surface of the {lv.valuation_date.isoformat()} "
                f"chain ({len(lv.K_grid)}x{len(lv.T_grid)}); the vol shown is the "
                "at-the-money implied vol"
            )
        grids = dict(
            K_grids=[lv.K_grid for lv in surfaces],
            T_grids=[lv.T_grid for lv in surfaces],
            sigma_loc_flats=[lv.sigma_loc_flat for lv in surfaces],
        )
    script, fixings = _fix_past(
        req, req.script, valuation_date, [u.spot for u in used], start_today
    )
    with (
        phase("engine"),
        tracer.start_as_current_span(
            "engine.price",
            attributes={
                "qm.product": "script",
                "qm.model": model,
                "qm.engine": "mc",
            },
        ),
    ):
        cancellation.check()  # after the market reads and calibrations
        price_steps = _steps_per_year(req, model, script, valuation_date)

        def run(greeks_method: str, second_order: bool, scheme: str, **over):
            cancellation.check()
            return cancellation.stoppable(
                qm.price_script,
                script,
                used[0].spot,
                _required_rate(req),
                used[0].dividend + used[0].drift_adjustment,
                used[0].vol,
                valuation_date.isoformat(),
                req.day_count,
                req.fuzzy,
                req.default_eps,
                over.pop("n_paths", req.n_paths),
                req.seed,
                req.sampler,
                greeks_method,
                model if n > 1 else "black_scholes",
                [],
                [],
                [],
                over.pop("steps_per_year", price_steps),
                spots=[u.spot for u in used],
                dividends=[u.dividend + u.drift_adjustment for u in used],
                vols=[u.vol for u in used],
                correlation=[x for row in corr for x in row],
                device=_device(req, model if n > 1 else "black_scholes"),
                rng=req.rng.value,
                control_variate=req.control_variate,
                antithetic=req.antithetic,
                importance_sampling=req.importance_sampling,
                milstein=req.milstein,
                second_order=second_order,
                variance_scheme=scheme,
                second_order_jumps_measured=jumps_measured,
                terms_as_parameters=library,
                historical_fixings=fixings,
                # a seasoned product: a past exercise date is a right not used
                # (an exercise would have closed the position, WP 36)
                past_rights_unexercised=getattr(req, "historical_fixings", None)
                is not None,
                knock_outs_as_thresholds=req.knock_outs_as_thresholds,
                **grids,
                **{**_multilevel(req, model if n > 1 else "black_scholes"), **over},
            )

        second = req.second_order and req.greeks_method == "aad"
        common = None
        if model == "bates":
            result, common = _multi_asset_bates(
                req, run, script, valuation_date, fixings, second, share, fits
            )
        else:
            result = run(req.greeks_method, second, "euler")
    result["warnings"] = (
        _hard_threshold_greeks(req, valuation_date, model, script, fixings)
        + _fuzzy_self_referencing_flags(req, valuation_date, script, fixings)
        + warnings
        + list(result.get("warnings", []))
    )
    response = _pricing_response_from_dict(result)
    return response.model_copy(
        update={
            "model_choice": ModelChoice(
                **choice,
                underlyings=used,
                correlation=corr,
                correlation_source=corr_source,
                common_jumps=common,
                scenario=scenario,
            ),
            **({"script": script} if start_today else {}),
        }
    )


def _multi_asset_bates(
    req, run, script: str, valuation_date, fixings, second: bool, share: float, fits
) -> Tuple[Dict, CommonJumpsUsed]:
    """Bates on several underlyings: the price at the common share asked with its
    greeks (_qe_price_euler_risks), then the price at both ends of the share:
    what an assumption no quote settles is worth. The ends are two runs more,
    so their paths are capped as the risk run's are: on many paths they may not
    cost the answer its time. Under the cap they are the price's own paths."""
    from . import jump_models

    risk_steps: Dict = {
        "steps_per_year": req.steps_per_year or MULTI_BATES_ADJOINT_STEPS_PER_YEAR,
        "exercise_steps_per_year": _steps_per_year(
            req, "bates", script, valuation_date
        ),
    }
    if req.greeks_method == "aad":
        steps = _script_steps(
            req, script, valuation_date, fixings, risk_steps["steps_per_year"]
        )
        risk_steps["n_paths"] = _hhw_adjoint_paths(req, steps * len(fits))
    at = lambda s: partial(run, common_jump_share=s)
    result = _qe_price_euler_risks(
        at(share),
        req.greeks_method,
        second,
        risk_steps=risk_steps,
        default_risk_steps=MULTI_BATES_ADJOINT_STEPS_PER_YEAR,
    )
    price_steps = _script_steps(
        req, script, valuation_date, fixings, risk_steps["exercise_steps_per_year"]
    )
    paths = {}
    if (cap := _hhw_adjoint_paths(req, price_steps * len(fits))) < req.n_paths:
        paths["n_paths"] = cap
    ends = [
        result if share == s else at(s)("none", False, "qe", **paths)
        for s in (0.0, 1.0)
    ]
    return result, CommonJumpsUsed(
        share=share,
        intensity=jump_models.common_intensity(fits, share),
        npv_none=ends[0]["npv"],
        npv_none_std_error=ends[0]["mc_std_error"],
        npv_all=ends[1]["npv"],
        npv_all_std_error=ends[1]["mc_std_error"],
    )


def _norm_cdf(x: float) -> float:
    return 0.5 * math.erfc(-x / math.sqrt(2.0))


def _norm_pdf(x: float) -> float:
    return math.exp(-0.5 * x * x) / math.sqrt(2.0 * math.pi)


def _black_scholes(
    product: str, terms: dict, S: float, r: float, q: float, sigma: float, T: float
):
    """Price and greeks of the library's vanilla products, the strike k of
    today's spot (they start today): Black-Scholes (Hull, ch. 15 and 26).
    Greeks per unit of spot, of volatility and of rate; theta per year.
    Vanna (d delta / d sigma) and volga (d vega / d sigma) per unit of spot
    and of volatility, as the Monte Carlo's second order gives them (Haug,
    The Complete Guide to Option Pricing Formulas, ch. 2)."""
    k = float(terms["strike"])
    K = k * S
    sd = sigma * math.sqrt(T)
    d1 = (math.log(S / K) + (r - q + 0.5 * sigma * sigma) * T) / sd
    d2 = d1 - sd
    dq, dr = math.exp(-q * T), math.exp(-r * T)
    if product == "equity-forward":
        n = float(terms["notional"])
        npv = n * (S * dq - K * dr)
        return (
            npv,
            dict(
                delta=n * dq,  # the strike K fixed in money
                gamma=0.0,
                vega=0.0,
                vanna=0.0,
                volga=0.0,
                rho=n * K * T * dr,
                theta=n * (q * S * dq - r * K * dr),
            ),
            "forward",
        )
    if product.startswith("european"):
        call = product == "european-call"
        w = 1.0 if call else -1.0
        npv = w * (S * dq * _norm_cdf(w * d1) - K * dr * _norm_cdf(w * d2))
        theta = (
            -S * dq * _norm_pdf(d1) * sigma / (2 * math.sqrt(T))
            + w * q * S * dq * _norm_cdf(w * d1)
            - w * r * K * dr * _norm_cdf(w * d2)
        )
        return (
            npv,
            dict(
                delta=w * dq * _norm_cdf(w * d1),
                gamma=dq * _norm_pdf(d1) / (S * sd),
                vega=S * dq * _norm_pdf(d1) * math.sqrt(T),
                vanna=-dq * _norm_pdf(d1) * d2 / sigma,
                volga=S * dq * _norm_pdf(d1) * math.sqrt(T) * d1 * d2 / sigma,
                rho=w * K * T * dr * _norm_cdf(w * d2),
                theta=theta,
            ),
            ("European call" if call else "European put"),
        )
    call = product == "digital-call"
    w = 1.0 if call else -1.0
    P = float(terms["payout"])
    npv = P * dr * _norm_cdf(w * d2)
    dd2_dS = 1.0 / (S * sd)
    dd2_dsig = -d1 / sigma
    return (
        npv,
        dict(
            delta=w * P * dr * _norm_pdf(d2) * dd2_dS,
            gamma=-w * P * dr * _norm_pdf(d2) * (d2 + sd) / (S * S * sd * sd),
            vega=w * P * dr * _norm_pdf(d2) * dd2_dsig,
            # d/dS and d/dsigma of -w P e^{-rT} phi(d2) d1 / sigma, with
            # dd1/dS = dd2/dS = 1/(S sd), dd1/dsigma = -d2/sigma and
            # dd2/dsigma = -d1/sigma
            vanna=-w * P * dr * _norm_pdf(d2) * (1.0 - d1 * d2) / (sigma * S * sd),
            volga=-w * P * dr * _norm_pdf(d2) * (d1 * d1 * d2 - d1 - d2) / sigma**2,
            rho=P
            * dr
            * (-T * _norm_cdf(w * d2) + w * _norm_pdf(d2) * math.sqrt(T) / sigma),
            theta=_digital_theta(w, P, S, K, r, q, sigma, T),
        ),
        ("cash-or-nothing digital call" if call else "cash-or-nothing digital put"),
    )


def _digital_theta(
    w: float, P: float, S: float, K: float, r, q, sigma, T: float
) -> float:
    """-dV/dT of the cash-or-nothing digital, by a central difference of its
    closed form in the maturity (an exact function: no Monte-Carlo noise)."""

    def v(t: float) -> float:
        sd = sigma * math.sqrt(t)
        d2 = (math.log(S / K) + (r - q - 0.5 * sigma * sigma) * t) / sd
        return P * math.exp(-r * t) * _norm_cdf(w * d2)

    h = min(1e-4, 0.5 * T)
    return -(v(T + h) - v(T - h)) / (2 * h)


def _price_scripted_analytic(
    req: ScriptedProductRequest, placed: "Placed" = None
) -> PricingResponse:
    """The closed form of a library product (method_coverage.ANALYTIC)
    under Black-Scholes on the ticker's stored market: spot and dividend of
    the snapshot, and the implied vol of its smile at the option's own
    strike and expiry, as a desk quotes a listed option (issue 555): the
    price is then the market's, and the delta the sticky-strike one. A
    digital is the strike derivative of that market price (the call or put
    spread's limit), so it carries the skew term, -vega x dsigma/dK, which a
    single vol misses. Typed, one flat vol: the plain Black-Scholes
    formulas, the oracle of its Monte-Carlo. Vanna and volga are closed
    forms too (issue 549), per unit of spot and of vol as the Monte Carlo's;
    on the smile they move every strike's vol by one amount, as its vega.

    Started today, the strike is k of today's spot; already started, k of
    the start's close (WP 36, the state the past fixed); started later, a
    European is Rubinstein's forward start (typed only: a forward start
    depends on the forward smile)."""
    from types import SimpleNamespace

    from . import (
        market_snapshot,
        method_coverage,
        multi_asset_closed_form,
        product_templates,
    )

    if req.product in multi_asset_closed_form.PRODUCTS:
        return _price_multi_asset_closed_form(req, placed)
    typed = not req.ticker
    if typed and (req.spot is None or req.vol is None):
        raise ValueError(
            "engine='analytic' reads its market from a `ticker`, or takes `spot` "
            "and `vol` (and `dividend`) typed"
        )
    with phase("market"):
        market = (
            None
            if typed
            else market_snapshot.local_vol_market(
                req.ticker, req.rate, req.valuation_date
            )
        )
    val = req.valuation_date if typed else market.valuation_date
    case = method_coverage.start_case(
        req.start if dated(req) else None, req.valuation_date
    )
    # dated, the term sheet's dates; else started today
    script = (
        placed.script
        if placed is not None and placed.fixings is not None
        else render_term_sheet(req, val, start=val)
    )
    S = req.spot if typed else market.spot
    # the script's dates still to come, seen from the valuation date: its
    # past fixed (the start on the day's spot, or the stored closes)
    fixings = {
        d: v
        for d, v in ((placed.fixings if placed else None) or {}).items()
        if date.fromisoformat(d) <= val
    }
    fixings.setdefault(val.isoformat(), [float(S)])
    events = qm.validate_script(
        script,
        val.isoformat(),
        req.day_count,
        historical_fixings=fixings,
        # an American's past dates: rights not used (place_term_sheet warns)
        past_rights_unexercised=placed is not None and bool(placed.fixings),
    )["events"]
    T = max(events[-1]["t"], 1e-6)
    if typed:
        q, sigma = req.dividend, req.vol
        r = _required_rate(req)
        source = "typed"
    defaults = {p.name: p.default for p in product_templates.get(req.product).params}
    terms = {**defaults, **req.terms}
    if req.product == "variance-swap":
        return _variance_swap_closed_form(
            req, script, terms, S, r, q, sigma, val, fixings, events
        )
    k = float(terms.get("strike", 1.0))
    if case == method_coverage.ALREADY:
        # struck on the start's close: k of it, in % of today's spot
        s0 = fixings[req.start.isoformat()][0]
        terms["strike"] = k * s0 / S
    if typed:
        smile_vol = None
    else:
        q, r = market.dividend, req.rate
        timing = SimpleNamespace(script=script, day_count=req.day_count)

        def smile_vol(kk: float) -> float:
            """The smile's implied vol at the strike kk of today's spot."""
            return _atm_implied_vol(timing, market, val, True, strike=kk * S, horizon=T)

        with phase("calibration"):
            # a forward has no vol (its price is the forward's)
            sigma = smile_vol(float(terms.get("strike", 1.0)))
        source = (
            f"the implied vol of the {market.ticker} smile of {val.isoformat()} "
            "at the option's strike and expiry"
        )
    curve = None if typed else getattr(market, "curve", None)
    with phase("engine"):
        if case == method_coverage.LATER:
            t1 = events[0]["t"]
            npv, greeks, what = _rubinstein(req.product, k, S, r, q, sigma, t1, T)
            pillars = None
        elif req.product.startswith("american"):
            npv, greeks, r, q, what = _american_alo(
                req.product, terms, S, r, q, req.rate, sigma, T, curve
            )
            pillars = None
        elif smile_vol is not None and req.product.startswith("digital"):
            npv, greeks, pillars, r, q, what, sigma = _digital_on_the_smile(
                req.product, terms, S, r, q, req.rate, T, curve, smile_vol
            )
        else:
            npv, greeks, pillars, r, q, what = _closed_form(
                req.product, terms, S, r, q, req.rate, sigma, T, curve
            )
    struck = {
        method_coverage.NOW: f"strike {k:.4g} x spot {S:.4f}",
        method_coverage.LATER: f"strike {k:.4g} x the spot on the start date",
        method_coverage.ALREADY: f"strike {k:.4g} x the start's close "
        f"{k and float(terms['strike']) * S / k:.4f}",
    }[case]
    diagnostics = (
        f"Analytic {what}, Black-Scholes at vol {sigma:.4f} ({source}; {struck}, "
        f"expiry T = {T:.4f} y)"
    )
    warnings = [] if typed else list(market.warnings)
    if req.product.startswith("american"):
        diagnostics += (
            "; continuous exercise at that one Black-Scholes vol, not the "
            f"script's {len(events)} exercise dates"
        )
        warnings.append(
            {
                "code": "american_continuous_exercise",
                "severity": "warning",
                "message": american_continuous_warning(
                    (
                        "typed"
                        if typed
                        else "the smile's implied vol at the option's strike and expiry"
                    ),
                    len(events),
                ),
            }
        )
    response = _pricing_response_from_dict(
        {
            "npv": npv,
            "greeks": greeks,
            "diagnostics": diagnostics,
            "risks": pillars,
            "warnings": warnings,
        }
    )
    return response.model_copy(update={"script": script})


def american_continuous_warning(vol_source: str, n_dates: int) -> str:
    """What the Analytic method of the library's American call and put prices
    (issue 629), against the script the PDE and the Monte Carlo price: its
    exercise dates (every business day by default, the term sheet's interval
    otherwise),
    `n_dates` still to come, the expiry included."""
    return (
        "Analytic prices the American with continuous exercise (exercise at "
        "any time up to the expiry), by Andersen-Lake-Offengenden under "
        f"Black-Scholes at one vol ({vol_source}). The PDE and Monte Carlo "
        "methods price the script itself, which can be exercised on its "
        f"{n_dates} exercise dates only (a Bermudan), under the chosen model: "
        "exercise on dates is worth a little less than continuous, and a model "
        "other than this "
        "Black-Scholes moves their price either way. The gap is not an error "
        "of either method."
    )


#: The vol step of the American's vanna and volga, central differences of
#: the engine's delta and vega.
ALO_VOL_STEP = 1e-4


def _american_alo(product, terms, S, r, q, rate, sigma, T, curve):
    """The American call or put with continuous exercise under Black-Scholes
    at one vol, by Andersen, Lake and Offengenden ("High-performance American
    option pricing", Journal of Computational Finance 20(1), 2016;
    src/engines/analytic/american_alo.cpp). On the market's forward curve,
    the flat (rate, dividend) that reprice it at the expiry, as the
    European's closed form takes them: an American's boundary depends on the
    whole curve, which no closed form here reads, so it has no risk per
    pillar. Delta, gamma and theta come from the engine's formula, vega and
    rho from its central differences (the boundary re-solved at each bump);
    vanna and volga are central differences of those in the vol."""
    call = product == "american-call"
    if curve is not None:
        vanilla = "european-call" if call else "european-put"
        r, q, _ = _on_the_curve(vanilla, terms, S, rate, sigma, T, curve)
    inp = qm.AmericanVanillaBSInput()
    inp.spot, inp.strike, inp.maturity = float(S), float(terms["strike"]) * S, T
    inp.rate, inp.dividend, inp.is_call = float(r), float(q), call

    def run(vol: float) -> dict:
        inp.vol = float(vol)
        return qm.price_american_vanilla_bs_analytic(inp)

    base = run(sigma)
    h = min(ALO_VOL_STEP, 0.5 * sigma)
    up, down = run(sigma + h)["greeks"], run(sigma - h)["greeks"]
    g = base["greeks"]
    greeks = {
        n: g[n]
        for n in ("delta", "gamma", "vega", "theta", "rho")
        if g.get(n) is not None
    }
    greeks["vanna"] = (up["delta"] - down["delta"]) / (2 * h)
    greeks["volga"] = (up["vega"] - down["vega"]) / (2 * h)
    what = f"American {'call' if call else 'put'} (Andersen-Lake-Offengenden)"
    return base["npv"], greeks, r, q, what


def _price_multi_asset_closed_form(
    req: ScriptedProductRequest, placed: "Placed" = None
) -> PricingResponse:
    """A multi-asset library product by its closed form
    (multi_asset_closed_form.py: Choi's basket and spread, Margrabe,
    Johnson's worst-of and best-of), started today: each asset at the
    implied vol of its smile at the product's moneyness and expiry (issue
    606), or typed."""
    from . import multi_asset_closed_form, product_templates

    val = req.valuation_date
    n = multi_asset_closed_form.PRODUCTS[req.product][0]
    script = (
        placed.script
        if placed is not None and placed.fixings is not None
        else render_term_sheet(req, val, start=val)
    )
    # the start fixed today (its level does not enter a performance)
    events = qm.validate_script(
        script,
        val.isoformat(),
        req.day_count,
        historical_fixings={val.isoformat(): [1.0] * n},
    )["events"]
    T = max(events[-1]["t"], 1e-6)
    defaults = {p.name: p.default for p in product_templates.get(req.product).params}
    terms = {**defaults, **req.terms}
    return multi_asset_closed_form.price(req, script, T, terms)


def _rubinstein(product, k, S, r, q, sigma, t1, T):
    """A European struck at k of the spot on a later date t1 (Rubinstein,
    "Pricing Options with Path-Dependent Payoffs", 1991; Hull, ch. 26): under
    Black-Scholes it is e^{-q t1} S times the option at strike k on a spot of
    1 over T - t1, so linear in S (gamma zero): its vanna is the unit
    option's vega and its volga S times the unit option's, the vol flat
    over both periods."""
    tau = max(T - t1, 1e-6)
    unit, g, what = _black_scholes(product, {"strike": k}, 1.0, r, q, sigma, tau)
    w = math.exp(-q * t1)
    greeks = {
        "delta": w * unit,
        "gamma": 0.0,
        "vega": S * w * g["vega"],
        "vanna": w * g["vega"],
        "volga": S * w * g["volga"],
        "rho": S * w * g["rho"],
    }
    return S * w * unit, greeks, f"forward-start {what} (Rubinstein)"


def _variance_swap_closed_form(
    req, script, terms, S, r, q, sigma, val, fixings, events
) -> PricingResponse:
    """The library's variance swap under a flat Black-Scholes vol (typed): it
    pays N (252 sum ln^2 / n - K^2) at its last date, n its returns. Each
    return still to come has E[ln^2] = sigma^2 dt + m^2, m its mean, and the
    first one starts from the last fixing, so it carries the known move to
    today's spot; the returns already fixed add their realised squares
    (WP 36, the state the past fixed). Exact for the discrete monitoring the
    script observes. The price is the C++ engine's, given the realised part
    (issue 573: `realised_sum_sq`, `last_fixing`, `annualisation` 252 / n);
    the greeks are the derivatives of the same expectation, here."""
    from . import term_schedule

    N, K = float(terms["variance_notional"]), float(terms["vol_strike"])
    # every return, from the start: the script's dates after its first
    first = term_schedule.layout(script).start
    all_dates = qm.validate_script(
        script, (first - timedelta(days=1)).isoformat(), req.day_count
    )["events"]
    n = len(all_dates) - 1
    past = sorted((d, v[0]) for d, v in fixings.items() if date.fromisoformat(d) < val)
    closes = [c for _, c in past]
    realised = sum(math.log(b / a) ** 2 for a, b in zip(closes, closes[1:]))
    prev = closes[-1] if closes else S
    # a fixing on the valuation date (the start, for a swap started today)
    # is today's spot: its return is realised, the next starts from it
    on_fixing = any(e["date"] == val.isoformat() for e in all_dates)
    dreal_dS = 0.0
    if on_fixing:
        realised += math.log(S / prev) ** 2
        dreal_dS = 2.0 * math.log(S / prev) / S
        prev = S
    drift = r - q - 0.5 * sigma * sigma
    ts = [0.0] + [e["t"] for e in events]
    expected = dexp_dsigma = dexp_dS = dexp_dr = 0.0
    d2exp_dsigma2 = d2exp_dS_dsigma = 0.0
    for i, (a, b) in enumerate(zip(ts, ts[1:])):
        dt = b - a
        m = drift * dt + (math.log(S / prev) if i == 0 else 0.0)
        expected += sigma * sigma * dt + m * m
        # dm/dsigma = -sigma dt
        dexp_dsigma += 2 * sigma * dt - 2 * m * sigma * dt
        d2exp_dsigma2 += 2 * dt - 2 * m * dt + 2 * sigma * sigma * dt * dt
        dexp_dr += 2 * m * dt
        if i == 0:
            dexp_dS += 2 * m / S
            d2exp_dS_dsigma += -2 * sigma * dt / S
    T = ts[-1]
    df = math.exp(-r * T)
    npv = _variance_swap_engine_npv(
        N, K, S, r, q, sigma, ts[1:], realised, prev, 252.0 / n
    )
    scale = N * df * 252.0 / n
    greeks = {
        "delta": scale * (dexp_dS + dreal_dS),
        "vega": scale * dexp_dsigma,
        "vanna": scale * d2exp_dS_dsigma,
        "volga": scale * d2exp_dsigma2,
        "rho": -T * npv + scale * dexp_dr,
    }
    diagnostics = (
        f"Analytic variance swap, Black-Scholes at vol {sigma:.4f} (typed): "
        f"{max(len(closes) - 1, 0) + (1 if on_fixing and closes else 0)} of {n} "
        "returns realised "
        f"({252.0 * realised / n:.6f} of the annualised variance), the rest "
        f"expected; T = {T:.4f} y"
    )
    response = _pricing_response_from_dict(
        {"npv": npv, "greeks": greeks, "diagnostics": diagnostics}
    )
    return response.model_copy(update={"script": script})


def _variance_swap_engine_npv(
    N, K, S, r, q, sigma, dates, realised, last_fixing, annualisation
) -> float:
    """The C++ analytic engine's price of a variance swap, seasoned (issue
    573): `dates` the returns still to come, in years from today, the first
    from `last_fixing`; `realised` the sum of ln^2 of the returns already
    fixed; the whole sum annualised by `annualisation`."""
    inp = qm.VarianceSwapBSInput()
    inp.spot, inp.rate, inp.dividend, inp.vol = (
        float(S),
        float(r),
        float(q),
        float(sigma),
    )
    inp.maturity = float(dates[-1])
    inp.strike_var = float(K) ** 2
    inp.notional = float(N)
    inp.observation_dates = [float(t) for t in dates]
    inp.realised_sum_sq = float(realised)
    inp.last_fixing = float(last_fixing)
    inp.annualisation = float(annualisation)
    return float(qm.price_variance_swap_bs_analytic(inp)["npv"])


def _closed_form(product, terms, S, r, q, rate, sigma, T, curve):
    """Black-Scholes at one vol, on the market's forward curve when there is
    one (chain_iv, WP 32 F6: the Monte Carlo's curve at the expiry, with the
    rho and dividend risk per expiry)."""
    pillars = None
    if curve is not None:
        r, q, pillars = _on_the_curve(product, terms, S, rate, sigma, T, curve)
    npv, greeks, what = _black_scholes(product, terms, S, r, q, sigma, T)
    return npv, greeks, pillars, r, q, what


#: The strike step of the digital's derivative, relative to the strike: its
#: truncation error, h^2/6 x d3C/dK3, is far below 1e-8 of the price, and its
#: cancellation about 1e-16 x C / h.
DIGITAL_STRIKE_STEP = 1e-4


def _digital_on_the_smile(product, terms, S, r, q, rate, T, curve, smile_vol):
    """A cash-or-nothing digital priced on the market's smile (issue 555):
    the payout times minus the call's strike derivative (plus the put's for a
    put), each vanilla at the smile's own vol at its strike. That is the
    market's price of a tight call spread, so it holds the skew term,
    -vega x dsigma/dK, that Black-Scholes at one vol misses (about 0.13 of
    the payout at the money on SPY, 2026-12-11). Its greeks and per-expiry
    risks are the same difference of the vanillas' exact ones, so they sum
    as the price does: sticky strike, each vol held at its strike. Its vega,
    vanna and volga are then the derivatives in a parallel shift of the
    smile: every strike's vol moves by the same amount, the skew between
    the two strikes held."""
    call = product == "digital-call"
    vanilla = "european-call" if call else "european-put"
    k = float(terms["strike"])
    h = DIGITAL_STRIKE_STEP * k
    payout = float(terms["payout"])
    legs = []
    for kk in (k - h, k + h):
        vol = smile_vol(kk)
        legs.append(_closed_form(vanilla, {"strike": kk}, S, r, q, rate, vol, T, curve))
    (lo, glo, plo, r_eq, q_eq, _), (hi, ghi, phi, _, _, _) = legs
    # d/dK of the vanilla, K = k x S: a call's falls with K, a put's rises
    w = payout / (2 * h * S) * (1.0 if call else -1.0)
    npv = w * (lo - hi)
    greeks = {key: w * (glo[key] - ghi[key]) for key in glo}
    pillars = None
    if plo is not None:
        by = {p["label"]: p["value"] for p in phi}
        pillars = [
            {
                "label": p["label"],
                "value": w * (p["value"] - by[p["label"]]),
                "std_error": 0.0,
            }
            for p in plo
        ]
    what = (
        f"cash-or-nothing digital {'call' if call else 'put'}, the strike "
        "derivative of the market's vanilla (its skew included)"
    )
    return npv, greeks, pillars, r_eq, q_eq, what, smile_vol(k)


def _on_the_curve(product, terms, S, rate, sigma, T, curve):
    """The flat (rate, dividend) that reprice the market's forward curve at
    T, as the C++ ForwardCurve interpolates it (the Monte Carlo's), and the
    closed form's risks per pillar, exact, summing to its rho and dividend
    risk (qm.closed_form_on_curve)."""
    k = float(terms["strike"])
    if product == "equity-forward":
        kind, scale, payout = "forward", float(terms["notional"]), 1.0
    elif product.startswith("european"):
        kind, scale, payout = "vanilla", 1.0, 1.0
    else:
        kind, scale, payout = "digital", 1.0, float(terms["payout"])
    v = qm.closed_form_on_curve(
        kind,
        S,
        rate if rate is not None else 0.0,
        sigma,
        k * S,
        T,
        is_call=product.endswith("call"),
        payout=payout,
        **curve.kwargs(),
    )
    r = -math.log(v["discount"]) / T
    q = r - math.log(v["forward"] / S) / T
    pillars = [
        {"label": p["label"], "value": scale * p["value"], "std_error": 0.0}
        for p in v["pillars"]
    ]
    # the dividends' pillars booked on the expiries around them (#719)
    return r, q, curve.risks_on_expiries(pillars)


def _price_rates_on_the_curve(req: ScriptedProductRequest) -> PricingResponse:
    """engine='analytic' for a rates product of the library: the script
    valued on the curve alone, the short rate's volatility set to (almost)
    zero -- its cash flows are then deterministic, each discounted by the
    curve, exactly the sum of the flows' present values. Only for payoffs
    linear in the curve (bonds, a swap's legs): an option on rates has no
    such value and keeps Monte-Carlo."""
    hw = (req.hull_white or HullWhiteInputs()).model_copy(update={"sigma": 1e-12})
    flat = req.model_copy(
        update={
            "engine": "mc",
            "hull_white": hw,
            "n_paths": 1_000,
            "greeks_method": "none",
            "second_order": False,
        }
    )
    response = price_scripted_product(flat)
    return response.model_copy(
        update={
            "mc_std_error": 0.0,
            "risks": None,
            "diagnostics": (
                "Analytic: the cash flows discounted on the "
                + (
                    f"flat curve at {_required_rate(req):.4%} (typed)"
                    if hw.curve == "flat"
                    else f"{hw.currency} government curve"
                )
                + " (the script valued with no short-rate volatility: its flows "
                "are deterministic) | " + response.diagnostics
            ),
        }
    )


#: Library products on the SOFR curve with a closed form under the model
#: their Monte-Carlo simulates (single-curve Hull-White): the swap, its
#: value on the curve; the European swaption, Jamshidian's formula
#: generalised (engines/analytic/hull_white_swaption.hpp).
SOFR_CLOSED_FORM = ("interest-rate-swap", "european-swaption")

_DF_DATE = re.compile(r"df\((\d{4}-\d{2}-\d{2})\)")


def _swap_periods(script: str, valuation_date, day_count: str):
    """The fixed periods of a library swap or swaption, read off its script:
    the dates its df() reads, chained from the event that starts the swap
    (the last event before the first of them), on the script's own time
    axis (validate_script). Accruals are differences of those times: the
    script's yf() under an additive day count (ACT/365F, ACT/360)."""
    events = qm.validate_script(script, valuation_date.isoformat(), day_count)["events"]
    paid = sorted(set(_DF_DATE.findall(script)))
    if not paid:
        raise ValueError("the script reads no df(): not a swap")
    start = max((e for e in events if e["date"] < paid[0]), key=lambda e: e["t"])
    probe = "".join(f"{d}\n    x = 0\n" for d in paid)
    ends = [
        e["t"]
        for e in qm.validate_script(probe, valuation_date.isoformat(), day_count)[
            "events"
        ]
    ]
    starts = [start["t"]] + ends[:-1]
    return [(s0, e0, e0 - s0) for s0, e0 in zip(starts, ends)]


def _price_sofr_closed_form(req: ScriptedProductRequest) -> PricingResponse:
    """engine='analytic' for the swap and the European swaption of the
    library: the same model as their Monte-Carlo (Hull-White on the SOFR
    curve, calibrated to the traded swaptions), in closed form on the
    script's own dates. DV01 by moving every SOFR par quote 1bp and
    rebuilding the curve, (a, sigma) held; vega by moving sigma 1bp."""
    from . import product_templates, rates_derivatives

    start = time.perf_counter()
    template = product_templates.get(req.product)
    script = render_term_sheet(req, req.valuation_date)
    terms = {p.name: float(req.terms.get(p.name, p.default)) for p in template.params}
    rate_name = "fixed_rate" if "fixed_rate" in terms else "strike"
    strike, side = terms[rate_name], terms["side"]
    notional = terms["notional"] * abs(side)
    periods = _swap_periods(script, req.valuation_date, req.day_count)
    swaption = req.product == "european-swaption"

    hw = req.hull_white or HullWhiteInputs(curve="sofr")
    flat = hw.curve == "flat"
    if flat:
        # every input typed: a flat curve at `rate`, a and sigma as given
        grid = [0.25 * i for i in range(1, 241)]

        def flat_curve(r: float):
            return grid, [math.exp(-r * t) for t in grid]

        times, dfs = flat_curve(_required_rate(req))
        label, fit, m = f"flat curve at {_required_rate(req):.4%} (typed)", None, None
        a, sigma = hw.mean_reversion, hw.sigma
    else:
        with phase("market"):
            _, times, dfs, label, fit = _sofr_inputs(hw)
            m = _sofr_market()
        a, sigma = fit.mean_reversion, fit.sigma

    def value(curve_times, curve_dfs, s: float) -> dict:
        return qm.hull_white_swap_on_dates(
            curve_times,
            curve_dfs,
            a,
            s,
            periods,
            strike,
            side > 0,
            notional,
            [periods[0][0]] if swaption else [],
        )

    key = "european" if swaption else "swap"
    with phase("engine"):
        base = value(times, dfs, sigma)
        npv = base[key]
        bumped = {}
        for h in (_BP, -_BP):
            if flat:
                t, d = flat_curve(_required_rate(req) + h)
            else:
                t, d = rates_derivatives.sofr_curve(
                    [(x, r + h) for x, r in m.swap_quotes]
                )
            bumped[h] = value(t, d, sigma)[key]
        dv01 = (bumped[_BP] - bumped[-_BP]) / 2
        gamma_bp = bumped[_BP] - 2 * npv + bumped[-_BP]
        vega = (
            (value(times, dfs, sigma + _BP)[key] - value(times, dfs, sigma - _BP)[key])
            / 2
            if swaption
            else 0.0
        )
    what = (
        f"European {'payer' if side > 0 else 'receiver'} swaption under Hull-White in "
        f"closed form (a = {a:.4f}, sigma = {sigma * 1e4:.1f}bp)"
        if swaption
        else f"{'Payer' if side > 0 else 'Receiver'} swap on the curve"
    )
    diagnostics = (
        f"Analytic: {what} on the {label} | forward swap rate "
        f"{base['forward']:.4%}, annuity {base['annuity']:.4f} | DV01 {dv01:,.2f}"
        + (
            " per bp (the flat rate +1bp)"
            if flat
            else " per bp (every SOFR par quote +1bp, the curve rebuilt)"
        )
        + (f", vega {vega:,.2f} per bp of sigma" if swaption else "")
    )
    choice = ModelChoice(
        requested="hull_white",
        model="hull_white",
        code="swaption_calibrated" if fit is not None and fit.calibrated else "user",
        reason=(
            f"Hull-White on the {label}: a = {a:.4f}, sigma = {sigma * 1e4:.1f}bp"
            + (
                f", fitting the vols to {fit.rmse_bp:.1f}bp on average "
                f"({fit.worst_bp:.1f}bp at worst)."
                if fit is not None
                else ", typed."
            )
        ),
        rates_calibration=fit,
    )
    warnings = []
    if fit is not None and not fit.converged:
        warnings.append(
            ModelWarning(
                code="hull_white_fit",
                severity="warning",
                message="The Hull-White calibration to the swaption vols did not converge.",
            )
        )
    if swaption and fit is not None and fit.calibrated:
        warnings += rates_derivatives.hull_white_smile_warning(strike, base["forward"])
    return PricingResponse(
        npv=npv,
        greeks=Greeks(
            rho=dv01 / _BP,
            gamma=gamma_bp / _BP**2,
            vega=vega / _BP if swaption else None,
        ),
        bumped_greeks=["gamma", "rho", "vega"] if swaption else ["gamma", "rho"],
        diagnostics=diagnostics,
        mc_std_error=0.0,
        warnings=warnings,
        model_choice=choice,
        script=script,
        compute_ms=(time.perf_counter() - start) * 1e3,
        discretisation_bias=None,
    )


_BP = 1e-4


def _swaption_limits(req, script: str, choice) -> List[ModelWarning]:
    """What the Monte-Carlo price of a library swaption leaves out: the smile
    away from the money when Hull-White is calibrated to the at-the-money vols
    (issue #889; typed parameters are the user's), and for a Bermudan two
    conventions of its contract (issue #890)."""
    from . import product_templates, rates_derivatives

    if req.product not in ("european-swaption", "bermudan-swaption"):
        return []
    out: List[ModelWarning] = []
    fit = choice.rates_calibration if choice is not None else None
    if fit is not None and fit.calibrated:
        # The first swap that can still be entered: the longest one.
        periods = _swap_periods(script, req.valuation_date, req.day_count)
        params = product_templates.get(req.product).params
        terms = {p.name: float(req.terms.get(p.name, p.default)) for p in params}
        m = _sofr_market()
        forward = qm.hull_white_swap_on_dates(
            list(m.times),
            list(m.dfs),
            fit.mean_reversion,
            fit.sigma,
            periods,
            terms["strike"],
            terms["side"] > 0,
            1.0,
            [],
        )["forward"]
        out += rates_derivatives.hull_white_smile_warning(terms["strike"], forward)
    if req.product == "bermudan-swaption":
        out.append(
            rates_derivatives.bermudan_conventions_notice(req.day_count == "ACT/360")
        )
    return out


def price_scripted_product(req: ScriptedProductRequest) -> PricingResponse:
    """A library product from its term sheet (product_templates.py): the
    script is rendered with the terms, then priced like any script (or by
    its closed form, engine='analytic'). Started before the valuation date,
    its past events are fixed on the stored closes; every date past, the
    response is its settlement (place_term_sheet)."""
    from . import product_templates

    if req.precision is not None and req.engine == "mc":
        return precision.price_to_precision(
            req, price_scripted_product, _market_quotes(req)
        )
    template = product_templates.get(req.product)
    return _price_scripted_product(req, template)


def term_sheet_schedule(req) -> "product_templates.Schedule":
    """The dates a library request's term sheet gives (WP 36 lot 1)."""
    from . import product_templates

    return product_templates.Schedule(
        end=getattr(req, "end", None),
        observation_frequency=getattr(req, "observation_frequency", None),
        observation_dates=tuple(getattr(req, "observation_dates", None) or ()),
        event_dates=tuple(getattr(req, "event_dates", None) or ()),
    )


def dated(req) -> bool:
    """Whether the term sheet puts the product's dates in the calendar (a
    start or a schedule): they then stay where it puts them. Otherwise the
    product starts on the valuation date, its dates moving with it."""
    return (
        getattr(req, "start", None) is not None
        or not term_sheet_schedule(req).is_empty()
    )


def render_term_sheet(req, valuation_date, start=None) -> str:
    """The request's library script: its terms, its length and its dates.
    Dated (`dated`), the product starts on the term sheet's start, else on
    `start`, else on the valuation date."""
    from . import product_templates

    schedule = term_sheet_schedule(req)
    if dated(req):
        start = getattr(req, "start", None) or start or valuation_date
    return product_templates.render(
        req.product,
        req.terms,
        valuation_date,
        maturity=req.maturity,
        expiry=getattr(req, "expiry", None),
        start=start,
        schedule=schedule,
    )


class Placed:
    """A library term sheet placed against the valuation date (WP 36, D3)."""

    def __init__(self, script, fixings=None, settlement=None, warnings=()):
        #: the dated script
        self.script = script
        #: ISO date -> [close] of the events before the valuation date; None
        #: when the term sheet is not dated (the product then starts today)
        self.fixings = fixings
        #: every date past: the settled flows (schemas.Settlement)
        self.settlement = settlement
        self.warnings = list(warnings)


def place_term_sheet(req, template) -> Placed:
    """The term sheet's script and what the past fixed of it.

    - Not dated: the script started today, as the Pricing page's default.
    - Starting on or after the valuation date: nothing is fixed yet (an
      event on the valuation date is fixed on the day's spot when priced).
    - Started before: its events before the valuation date fixed on the
      ticker's stored closes (fixings.py), a missing close an error.
    - Every date on or before the valuation date: settled, on the closes
      (one on the valuation date itself must be stored for that day).
    """
    from . import fixings as fixings_of
    from . import portfolio_scripts

    val = req.valuation_date
    if not dated(req):
        return Placed(render_term_sheet(req, val))
    if template.market == "rates":
        raise ValueError(
            f"'{template.slug}' is a rates product: it starts a few days after the "
            "valuation date, its dates set by `maturity` and `expiry`; it takes no "
            "`start`"
        )
    script = render_term_sheet(req, val)
    start = req.start or val
    dates = portfolio_scripts.event_dates(script, start)
    if start >= val:
        return Placed(script, {})
    if template.underlyings > 1 or template.quanto:
        raise ValueError(
            f"'{template.title}' is on several underlyings or a quanto: it can only "
            "start on or after the valuation date (no correlated history of the "
            "underlyings is stored)"
        )
    if not req.ticker:
        raise ValueError(
            f"started on {start.isoformat()}, before the valuation date: its past "
            "fixings are the stored closes of a `ticker`, which this request lacks"
        )
    closes = fixings_of.stored(req.ticker, start)
    expired = dates[-1] <= val
    past = fixings_of.from_closes(
        [d for d in dates if d < val or (expired and d == val)],
        val,
        closes,
        req.ticker.upper(),
    )
    if expired and val in dates:
        got = closes.at(val)
        if got is None or got[0] != val:
            raise fixings_of.MissingFixing(
                f"the product's last date is the valuation date {val.isoformat()}, "
                f"whose close for {req.ticker.upper()} is not stored yet: its "
                "settlement waits for it"
            )
    warnings = []
    if past.stale:
        warnings.append(
            ModelWarning(
                code="stale_fixing",
                severity="info",
                message=f"{past.stale} past date(s) had no {req.ticker.upper()} "
                "close: each took the last close before it.",
            )
        )
    if re.search(r"\b(exercise|call)\(", script):
        warnings.append(
            ModelWarning(
                code="past_rights_unexercised",
                severity="info",
                message="Its past exercise dates are taken as rights not used: an "
                "exercise would have ended the product.",
            )
        )
    if expired:
        return Placed(script, past.fixings, _settle(req, script, past), warnings)
    warnings.append(
        ModelWarning(
            code="started",
            severity="info",
            message=f"Started on {start.isoformat()}: {len(past.done)} past "
            f"fixing(s) on {req.ticker.upper()}'s stored closes; the flows they "
            "paid are not in the price.",
        )
    )
    return Placed(script, past.fixings, None, warnings)


def _settle(req, script: str, past) -> "Settlement":
    """Every date past: what the fixings paid, flow by flow (WP 36, D3)."""
    try:
        out = qm.validate_script(
            script,
            req.valuation_date.isoformat(),
            req.day_count,
            historical_fixings=past.fixings,
            past_rights_unexercised=True,
        )
    except RuntimeError as exc:
        raise ValueError(f"the product cannot be settled: {exc}") from exc
    return Settlement(
        flows=[
            SettledFlow(date=date.fromisoformat(f["date"]), amount=f["amount"])
            for f in out["historical_flows"]
        ],
        total=out["historical_payments"],
        fixings={d: [c] for d, c in past.done},
    )


def _settled_response(req, placed: Placed) -> PricingResponse:
    s = placed.settlement
    when = s.flows[-1].date.isoformat() if s.flows else None
    return PricingResponse(
        npv=s.total,
        settlement=s,
        greeks=Greeks(),
        diagnostics=f"settled: every date of the product is on or before the "
        f"valuation date {req.valuation_date.isoformat()}; the flows its fixings "
        "paid, not compounded" + (f" (last on {when})" if when else ", none paid"),
        mc_std_error=0.0,
        warnings=placed.warnings,
        script=placed.script,
    )


#: Where the Monte-Carlo's flat Black-Scholes reads the smile for the
#: library product being priced (#595): (where, fraction of the initial
#: level or None at the money, the initial level or None for today's spot),
#: set by _price_scripted_product around its Monte-Carlo routes, which reach
#: price_script through several paths (parts, knock-out and last-step
#: fallbacks). Unset: a script a user wrote, priced at the money.
_SMILE_POINT: contextvars.ContextVar = contextvars.ContextVar(
    "smile_point", default=None
)


def _flat_vol_of(req, market, valuation_date, start_today):
    """The flat Black-Scholes vol of the Monte-Carlo and where it was read:
    a library product at the point the analytic and PDE tabs read it
    (pde_library.smile_point: its strike, its touch level, or the money),
    so that the three engines price one Black-Scholes (#595); a script a
    user wrote, or a library product outside that list, at the money."""
    point = _SMILE_POINT.get()
    if point is None:
        where = "at the money and the script's last date"
        return _atm_implied_vol(req, market, valuation_date, start_today), where
    where, fraction, s0 = point
    if fraction is None:
        return _atm_implied_vol(req, market, valuation_date, start_today), where
    strike = fraction * (market.spot if s0 is None else s0)
    vol = _atm_implied_vol(req, market, valuation_date, start_today, strike=strike)
    return vol, where.format(strike)


def _price_scripted_product(req, template) -> PricingResponse:
    from . import product_templates

    placed = place_term_sheet(req, template)
    if placed.settlement is not None:
        return _settled_response(req, placed)
    from . import method_coverage

    case = method_coverage.start_case(
        req.start if dated(req) else None, req.valuation_date
    )
    # typed: no ticker, and no underlying read from the database
    typed = not req.ticker and not any(
        u.ticker or u.fx for u in (req.underlyings or [])
    )
    why = method_coverage.refusal(req.product, req.engine, case, typed)
    if why is not None:
        raise ValueError(why + ".")
    if req.engine == "pde":
        from . import pde_library

        if req.model_overrides is not None and not req.model_overrides.is_empty():
            raise ValueError(
                "model_overrides edit a calibrated model of the Monte-Carlo "
                "engine; engine='pde' prices on the market's local vol"
            )
        return pde_library.price(req, placed)
    if req.engine == "analytic":
        if req.model_overrides is not None and not req.model_overrides.is_empty():
            raise ValueError(
                "model_overrides edit a calibrated model of the Monte-Carlo "
                "engine; engine='analytic' prices the closed form on the market"
            )
        if req.product in SOFR_CLOSED_FORM:
            return _price_sofr_closed_form(req)
        if template.market == "rates":
            return _price_rates_on_the_curve(req)
        return _price_scripted_analytic(req, placed)
    from . import pde_library

    point = pde_library.smile_point(req.product, req.terms)
    if point is None:
        point = ("at the money and the script's last date", None)
    s0 = None
    if placed.fixings and req.start is not None:
        s0 = (placed.fixings.get(req.start.isoformat()) or [None])[0]
    token = _SMILE_POINT.set((*point, s0))
    try:
        return _price_scripted_mc(req, template, placed)
    finally:
        _SMILE_POINT.reset(token)


def _price_scripted_mc(req, template, placed) -> PricingResponse:
    from . import product_templates

    script = placed.script
    fields = req.model_dump(
        exclude={"product", "terms", "engine", "maturity", "expiry", "start"}
        | SCHEDULE_FIELDS
    )
    if placed.fixings is not None:
        # dated: the dates stay, the past events fixed on the closes
        fields["historical_fixings"] = placed.fixings
    if req.hull_white is not None:
        # only what the request set: an unset sigma on the SOFR curve is the
        # calibrated one (_sofr_inputs)
        fields["hull_white"] = req.hull_white.model_dump(exclude_unset=True)
    # An equity product starts today, fixed on today's spot, or where its
    # term sheet puts it; a rates product a few days ahead (its first coupon
    # reads the curve, which a past date cannot).
    use_parts = bool(template.parts) and template.market != "rates"
    if use_parts and template.parts_models:
        # parts under their models only (#380), the hard script elsewhere
        use_parts = (
            _resolved_model(req, script, {**fields, "model": req.model}, True)
            in template.parts_models
        )
    if use_parts:
        schedule = term_sheet_schedule(req)
        parts = product_templates.render_parts(
            req.product,
            req.terms,
            req.valuation_date,
            maturity=req.maturity,
            expiry=req.expiry,
            start=(req.start or req.valuation_date) if dated(req) else None,
            schedule=schedule,
        )
        response = _price_parts(req, template, script, parts, fields)
    else:
        response = _price_library_script(
            req, template, script, fields, start_today=template.market != "rates"
        )
    if template.market == "rates" and response.risks:
        response = _rates_risks(response)
    update = {"script": response.script or script}
    limits = _swaption_limits(req, script, response.model_choice)
    if placed.warnings or limits:
        update["warnings"] = placed.warnings + list(response.warnings) + limits
    return response.model_copy(update=update)


def _price_library_script(
    req, template, script: str, fields: dict, start_today: bool = False
) -> PricingResponse:
    """A library product by Monte-Carlo. One whose conditions jump at a level
    carries a measured smoothing width for its adjoint greeks (`# eps:`,
    WP 26 §5): without it, the derivative of a step is zero path by path
    and the greeks miss what the jump contributes. `# greeks: joint` prices
    and differentiates one smoothed run (its price bias measured below half
    an error); `separate` takes the price from an unsmoothed run and the
    greeks from a second, smoothed one. A request that sets `fuzzy` or
    `default_eps` itself is priced as it asks.

    The width is relative (#376): `# eps:` is a fraction of the product's
    initial level, the ramp's half-width eps * s0 (_smoothing_width)."""
    from . import product_templates

    eps = template.eps
    asked = {"fuzzy", "default_eps"} & req.model_fields_set
    if template.greeks in ("knock-out", "knock-out-separate"):
        return _knock_out_library(
            req, template, script, fields, start_today, bool(asked)
        )
    if template.greeks == "last-step":
        if (
            req.greeks_method == "aad"
            and not asked
            and _resolved_model(req, script, fields, start_today)
            in product_templates.LAST_STEP_FALLBACK_MODELS
        ):
            return _last_step_fallback(req, template, script, fields, start_today)
        eps = None  # lastStepDigital's own greeks
    if eps is None or req.greeks_method != "aad" or asked:
        measured = (
            template.greeks == "unsmoothed" and req.greeks_method == "aad" and not asked
        )
        r = price_script(
            ScriptRequest(script=script, **fields),
            library=True,
            start_today=start_today,
            jumps_measured=measured,
        )
        if measured:
            return _unsmoothed_measured(r)
        return r
    width = _smoothing_width(req, template, script, fields, start_today)
    smoothed = {**fields, "fuzzy": True, "default_eps": width}
    if template.greeks == "joint":
        r = price_script(
            ScriptRequest(script=script, **smoothed),
            library=True,
            start_today=start_today,
        )
        return r.model_copy(
            update={
                "diagnostics": r.diagnostics
                + f" | price and greeks smoothed at {_width_note(eps, width, template.on_performances)}, the "
                "width measured for this product (its price moves by less than half "
                "an error)"
            }
        )
    plain = {**fields, "greeks_method": "none", "second_order": False}
    priced = price_script(
        ScriptRequest(script=script, **plain), library=True, start_today=start_today
    )
    risks = _preintegrated_greeks(template, script, fields, start_today, priced)
    if risks is not None:
        return _with_greeks_of(priced, risks, _PREINTEGRATED_NOTE)
    risks = price_script(
        ScriptRequest(script=script, **smoothed),
        library=True,
        start_today=start_today,
        greeks_only=True,
    )
    return priced.model_copy(
        update={
            "greeks": risks.greeks,
            "risks": risks.risks,
            "bumped_greeks": risks.bumped_greeks,
            "second_order_method": risks.second_order_method,
            "second_order": risks.second_order,
            "compute_ms": (priced.compute_ms or 0.0) + (risks.compute_ms or 0.0),
            "warnings": priced.warnings
            + [w for w in risks.warnings if w not in priced.warnings],
            "diagnostics": priced.diagnostics
            + f" | greeks from a second run smoothed at {_width_note(eps, width, template.on_performances)}, "
            "the width measured for this product: smoothing would move its price "
            "by more than half an error, so the price is the unsmoothed run's",
        }
    )


_PREINTEGRATED_NOTE = (
    "greeks from a second run that integrates the thresholds along the spot's "
    "own Brownian motion, with no smoothing (#747)"
)


def _preintegrated_greeks(
    template, script: str, fields: dict, start_today: bool, priced: PricingResponse
) -> Optional[PricingResponse]:
    """The greeks run of a library product under a model its header lists
    (`# greeks-preintegrated:`, #747): the script as it is priced, its
    thresholds integrated instead of smoothed. None, for the smoothed run,
    under another model or where the engine refuses it (a schedule with more
    levels than it integrates: a term sheet's own dates decide), or where a
    card asked for by name cannot run it. That last case is no refusal the
    engine foresees: it is logged and said in `priced`'s diagnostics."""
    model = priced.model_choice.model if priced.model_choice else fields["model"]
    if model not in template.preintegrated_models:
        return None
    try:
        return price_script(
            ScriptRequest(script=script, **{**fields, "model": model}),
            library=True,
            start_today=start_today,
            greeks_only=True,
            preintegrated=True,
        )
    except qm.PreintegrationRefused:
        return None
    except qm.InvalidInput as exc:
        _log.warning("preintegrated greeks failed, smoothed instead: %s", exc)
        priced.diagnostics += (
            f" | the thresholds could not be integrated ({exc}): greeks smoothed"
        )
        return None


def _unsmoothed_measured(r: PricingResponse) -> PricingResponse:
    """A library product whose jumps were measured to cost its unsmoothed
    adjoint greeks less than any smoothing width (`# greeks: unsmoothed`,
    WP 26 § #721): the himalaya, whose only jump is which of two tied best
    performers is frozen. Swapping two equal performances moves the payoff
    by an amount of either sign, so the pathwise greeks miss little (a bias
    of up to 4.0 % on the delta and 5.2 % on the vega against a bump of the
    price, the Pricing page's default request, Black-Scholes and local vol),
    while a
    ramp of any width adds a noise of the order of that jump over the width
    (Glasserman 2003 §7.2.3: smoothing trades a bias for a variance). The
    generic hard-threshold warning, which says they can read zero, is
    replaced by what was measured."""
    measured = ModelWarning(
        code="greeks_unsmoothed_measured",
        severity="info",
        message=(
            "This payoff jumps where it freezes its best performer, but those "
            "jumps nearly average out: its greeks come from the unsmoothed run, "
            "whose bias against a bump of the price was measured at up to about "
            "4 % on the delta and 5 % on the vega; smoothing them would add more "
            "noise than it removes."
        ),
    )
    return r.model_copy(
        update={
            "warnings": [measured]
            + [w for w in r.warnings if w.code != "greeks_hard_threshold"],
            "diagnostics": r.diagnostics
            + " | greeks unsmoothed: measured closer to a bump of the price than "
            "at any smoothing width (WP 26 § #721)",
        }
    )


def _initial_level(req, script: str, fields: dict, start_today: bool) -> float:
    """The level a library product's levels are fractions of (its `s0 =
    spot()` on its first date): that date's fixing when the product started
    in the past (a dated term sheet's historical fixings), else today's spot
    -- the fixing of a product started today (_fix_past), and the best
    estimate of a later start's. The spot is the one price_script prices on:
    the market's when it reads one, else the request's."""
    from . import market_snapshot

    fixings = fields.get("historical_fixings") or {}
    iso = re.findall(r"\d{4}-\d{2}-\d{2}", script)
    if fixings and iso:
        first = min(iso)
        for day, values in fixings.items():
            if str(day)[:10] == first and values:
                return float(list(values)[0])
    probe = ScriptRequest(script=script, **fields)
    if probe.ticker and (
        probe.model not in ("black_scholes", "hull_white") or probe.spot is None
    ):
        return market_snapshot.local_vol_market(
            probe.ticker,
            probe.rate,
            probe.valuation_date,
            _market_horizon(probe, start_today),
        ).spot
    return float(probe.spot)


def _smoothing_width(req, template, script: str, fields: dict, start_today: bool):
    """A library product's smoothing half-width in the units its conditions
    compare: on one underlying its `# eps:`, a fraction of the initial
    level, times that level (#376); on several, eps itself, its conditions
    comparing performances spot(i) / s_i (#721)."""
    from . import product_templates

    if template.on_performances:
        return product_templates.template_width(template, 1.0)
    return product_templates.template_width(
        template, _initial_level(req, script, fields, start_today)
    )


def _width_note(eps: float, width: float, on_performances: bool = False) -> str:
    """How the diagnostics name a library product's smoothing width."""
    if on_performances:
        return (
            f"+- {eps * 100:.3g} % of each underlying's initial level (on its "
            "performance)"
        )
    return f"+- {eps * 100:.3g} % of the initial level ({width:.4g})"


def _resolved_model(req, script: str, fields: dict, start_today: bool) -> str:
    """The model a library product is priced under: the request's, or what
    'auto' picks for its script on its market (price_script's choice, the
    stored market cached)."""
    return _resolved_choice(req, script, fields, start_today)[0]["model"]


def _stochastic_vol_of(model: str, market):
    """The calibration `model` ('heston' or 'slv') prices on, cached. Raises
    CalibrationUnavailable; under SLV also when the leverage does not reprice
    the surface (issue #881)."""
    from . import stochastic_vol

    if model == "slv":
        return stochastic_vol.calibrate_slv(market)
    return stochastic_vol.calibrate(market)


def _auto_choice(req: ScriptRequest, valuation_date, market, start_today: bool):
    """What 'auto' prices `req` under, its stochastic-vol calibration (None
    without one) and the warnings: when the model recommended cannot be
    calibrated, the best one still available, and a warning that says so."""
    from . import stochastic_vol

    choice = _recommend(req, valuation_date, market, True, start_today)
    sv, warnings = None, []
    if choice["model"] in ("heston", "slv"):
        try:
            with phase("calibration"):
                sv = _stochastic_vol_of(choice["model"], market)
        except stochastic_vol.CalibrationUnavailable as exc:
            choice = _recommend(req, valuation_date, market, False, start_today)
            warnings.append(
                {
                    "code": "stochastic_calibration_failed",
                    "severity": "warning",
                    "message": f"Stochastic-vol calibration failed ({exc}); "
                    f"priced under {choice['model']} instead.",
                }
            )
    return {"requested": "auto", **choice}, sv, warnings


def _resolved_choice(req, script: str, fields: dict, start_today: bool):
    """_resolved_model with the reason, and the warnings of the choice:
    'auto''s model once calibrated (_auto_choice), or the request's model
    chosen by hand."""
    from . import market_snapshot

    if req.model != "auto":
        return _user_choice(req.model), []
    probe = ScriptRequest(script=script, **fields)
    market, valuation_date = None, probe.valuation_date
    if probe.ticker:
        market = market_snapshot.local_vol_market(
            probe.ticker,
            probe.rate,
            probe.valuation_date,
            _market_horizon(probe, start_today),
        )
        valuation_date = market.valuation_date
    choice, _, warnings = _auto_choice(probe, valuation_date, market, start_today)
    return choice, warnings


def _with_greeks_of(priced: PricingResponse, risks: PricingResponse, note: str):
    """`priced`'s price with `risks`'s greeks: two runs of one product."""
    return priced.model_copy(
        update={
            "greeks": risks.greeks,
            "risks": risks.risks,
            "bumped_greeks": risks.bumped_greeks,
            "second_order_method": risks.second_order_method,
            "second_order": risks.second_order,
            "compute_ms": (priced.compute_ms or 0.0) + (risks.compute_ms or 0.0),
            "warnings": priced.warnings
            + [w for w in risks.warnings if w not in priced.warnings],
            "diagnostics": priced.diagnostics + " | " + note,
        }
    )


def _knock_out_library(
    req, template, script: str, fields: dict, start_today: bool, asked: bool
) -> PricingResponse:
    """A library product on knockOutAbove / Below (`# greeks: knock-out`,
    #369 L2). The model conditions its step into each date on survival:
    the price and its greeks, unbiased, with no smoothing. Except:

     - a model that cannot condition (KNOCK_OUT_THRESHOLD_MODELS): the hard
       threshold prices it and the greeks come from a second run smoothed
       at the product's measured eps -- the library's behaviour before;
     - Heston and SLV, whose conditioned greeks have infinite variance where
       Feller fails (#372): the price conditioned, the greeks smoothed, the
       knock-outs as their thresholds and the last step's quantities as
       theirs (smoothed_last_step) -- or those thresholds integrated, for a
       product whose header asks for it (_preintegrated_greeks, #747);
     - `# greeks: knock-out-separate` (the phoenix, #370 L3): a script that
       keeps comparisons besides its knock-outs (a coupon barrier). Its
       greeks always come from a second run with those smoothed at eps; the
       knock-outs stay conditioned there unless one of the two cases above
       applies."""
    from . import product_templates as pt

    model = _resolved_model(req, script, fields, start_today)
    thresholds = model in pt.KNOCK_OUT_THRESHOLD_MODELS
    feller = model in pt.LAST_STEP_FALLBACK_MODELS
    separate = template.greeks == "knock-out-separate"
    if asked or req.greeks_method != "aad" or not (thresholds or feller or separate):
        return price_script(
            ScriptRequest(script=script, **fields, knock_outs_as_thresholds=thresholds),
            library=True,
            start_today=start_today,
        )
    plain = {**fields, "greeks_method": "none", "second_order": False}
    priced = price_script(
        ScriptRequest(script=script, **plain, knock_outs_as_thresholds=thresholds),
        library=True,
        start_today=start_today,
    )
    risks = _preintegrated_greeks(template, script, fields, start_today, priced)
    if risks is not None:
        return _with_greeks_of(priced, risks, _PREINTEGRATED_NOTE)
    width = _smoothing_width(req, template, script, fields, start_today)
    smoothed = {
        **fields,
        "fuzzy": True,
        "default_eps": width,
        "model": priced.model_choice.model if priced.model_choice else model,
    }
    risks = price_script(
        ScriptRequest(
            script=pt.smoothed_last_step(script, width) if feller else script,
            **smoothed,
            knock_outs_as_thresholds=thresholds or feller,
        ),
        library=True,
        start_today=start_today,
        greeks_only=True,
    )
    if thresholds or feller:
        note = (
            "greeks from a second run on the thresholds smoothed at "
            f"{_width_note(template.eps, width, template.on_performances)}: "
            + (
                "this model cannot condition its step on a knock-out"
                if thresholds
                else "under this model the conditioned greeks have infinite variance "
                "where Feller fails"
            )
        )
    else:
        note = (
            "greeks from a second run with the comparisons smoothed at "
            f"{_width_note(template.eps, width, template.on_performances)}, the knock-outs still conditioned: "
            "smoothing would "
            "move the price by more than half an error, so the price is the "
            "unsmoothed run's"
        )
    return _with_greeks_of(priced, risks, note)


def _price_parts(req, template, script: str, parts, fields: dict) -> PricingResponse:
    """A library product of signed parts (Template.parts, #369 L2b): each
    part priced by Monte-Carlo as a library script -- a part on knock-outs
    as _knock_out_library prices one -- under the one model the product's
    script resolves to, on its own seed, and the price, the greeks and the
    risks summed with their signs, the errors in quadrature (the runs are
    independent)."""
    from . import product_templates

    choice, warnings = _resolved_choice(req, script, fields, True)
    model = choice["model"]
    runs = []
    for k, (sign, part) in enumerate(parts):
        if product_templates.closed_form_of(part) is not None:
            runs.append((sign, part, None))  # priced below, on the runs' labels
            continue
        f = {**fields, "model": model, "seed": fields.get("seed", 1) + k}
        r = (
            _knock_out_library(
                req.model_copy(update={"model": model}), template, part, f, True, False
            )
            if "knockOut" in part
            else price_script(
                ScriptRequest(script=part, **f), library=True, start_today=True
            )
        )
        runs.append((sign, part, r))
    simulated = [r for _, _, r in runs if r is not None]
    if not simulated:
        raise ValueError("a product of signed parts needs one part by Monte Carlo")
    runs = [
        (
            sign,
            part,
            (
                r
                if r is not None
                else _closed_form_part(part, {**fields, "model": model}, simulated[0])
            ),
        )
        for sign, part, r in runs
    ]
    summed = _signed_sum(runs, choice if req.model == "auto" else None)
    # The parts ran under a model already chosen: a fallback of 'auto' is only
    # known here.
    return summed.model_copy(
        update={"warnings": [ModelWarning(**w) for w in warnings] + summed.warnings}
    )


#: Risks a closed-form part under Heston does not depend on: the jumps of
#: the Bates model Heston is run as, at zero intensity and size.
_ZERO_RISKS = ("jump_intensity", "jump_mean", "jump_vol")


def _closed_form_part(
    part: str, fields: dict, like: PricingResponse
) -> PricingResponse:
    """A part declared `# closed-form:` (product_templates.closed_form_of,
    #380): its price under Heston by the closed form, on the market and the
    Heston parameters the Monte-Carlo parts are priced on (the same
    snapshot, carry, curve, scenario and vol scale), with every risk and
    greek `like` (a Monte-Carlo part of the same product) reports, under the
    same labels, so that _signed_sum adds them label by label. A risk or a
    greek it cannot give is an error, never a silent zero: the sum would
    drop the European part's share of it."""
    from . import market_snapshot, product_templates, stochastic_vol

    started = time.perf_counter()
    probe = ScriptRequest(script=part, **fields)
    if probe.model != "heston":
        raise ValueError(
            f"a closed-form part is priced under Heston only, not {probe.model}"
        )
    if not probe.ticker:
        raise ValueError("a closed-form part reads its market from a ticker")
    market = market_snapshot.local_vol_market(
        probe.ticker, probe.rate, probe.valuation_date, _market_horizon(probe, True)
    )
    sv = stochastic_vol.calibrate(market)
    heston = _heston_inputs(probe, market, sv)
    rate = market.rate if market.carry is not None else _required_rate(probe)
    val = market.valuation_date
    script, fixings = _fix_past(probe, part, val, [market.spot], True)
    events = qm.validate_script(
        script, val.isoformat(), probe.day_count, historical_fixings=fixings
    )["events"]
    T = events[-1]["t"]
    first = min(re.findall(r"\b\d{4}-\d{2}-\d{2}\b", script))
    names = {
        m.group(1): float(m.group(2))
        for m in re.finditer(
            r"^[^\S\n]+(\w+)[^\S\n]*=[^\S\n]*([-+0-9.eE]+)[^\S\n]*$", script, re.M
        )
    }
    names["s0"] = (fixings.get(first) or [market.spot])[0]
    kind, strike, units = product_templates.closed_form_of(script)
    c = qm.heston_closed_form_on_curve(
        kind,
        market.spot,
        rate,
        market.dividend,
        heston,
        product_templates.evaluate(strike, names),
        T,
        product_templates.evaluate(units, names),
        **(market.curve_kwargs() if market.curve is not None else {}),
    )
    values = {
        "spot": c["delta"],
        "rate": c["rho"],
        "div": c["dividend_risk"],
        # on the expiries, as the Monte Carlo's (#719)
        **{
            e["label"]: e["value"]
            for e in (
                market.curve.risks_on_expiries(c["pillars"])
                if market.curve is not None
                else c["pillars"]
            )
        },
        **c["heston"],
        **{name: 0.0 for name in _ZERO_RISKS},
    }
    risks = None
    if like.risks:
        missing = [e.label for e in like.risks if e.label not in values]
        if missing:
            raise ValueError(
                f"the closed-form part has no risk {', '.join(missing)}: the sum "
                "would leave out its share"
            )
        risks = [
            RiskEntry(label=e.label, value=values[e.label], std_error=0.0)
            for e in like.risks
        ]
    known = {"delta": c["delta"], "gamma": c["gamma"], "rho": c["rho"]}
    g = {}
    for n in ("delta", "gamma", "vega", "theta", "rho", "vanna", "volga"):
        if getattr(like.greeks, n) is None:
            g[n], g[n + "_std_error"] = None, None
        elif n in known:
            g[n], g[n + "_std_error"] = known[n], 0.0
        else:
            raise ValueError(
                f"the closed-form part has no {n}: the sum would leave out its share"
            )
    return like.model_copy(
        update={
            "npv": c["price"],
            "script": script,  # the part as priced, not `like`'s (#706)
            "mc_std_error": 0.0,
            "greeks": Greeks(**g),
            "risks": risks,
            "warnings": [],
            "discretisation_bias": 0.0,
            "compute_ms": 1e3 * (time.perf_counter() - started),
            "diagnostics": f"Heston closed form ({kind}, COS on F(T) = "
            f"{c['forward']:.4f} and DF(T) = {c['discount']:.6f}, T = {T:.4f} y; "
            "risks by central differences of it)",
        }
    )


def _signed_sum(runs, choice) -> PricingResponse:
    """The signed sum of independent runs of one product's parts."""
    import math

    first = runs[0][2]
    npv = sum(s * r.npv for s, _, r in runs)
    err = math.sqrt(sum(r.mc_std_error**2 for _, _, r in runs))
    names = ("delta", "gamma", "vega", "theta", "rho", "vanna", "volga")
    g = {}
    for n in names:
        values = [getattr(r.greeks, n) for _, _, r in runs]
        g[n] = (
            None
            if any(v is None for v in values)
            else sum(s * v for (s, _, _), v in zip(runs, values))
        )
        ses = [getattr(r.greeks, n + "_std_error") for _, _, r in runs]
        g[n + "_std_error"] = (
            None
            if g[n] is None or any(e is None for e in ses)
            else math.sqrt(sum(e * e for e in ses))
        )
    risks = None
    if all(r.risks for _, _, r in runs):
        labels = [e.label for e in first.risks]
        if all([e.label for e in r.risks] == labels for _, _, r in runs):
            risks = [
                RiskEntry(
                    label=lab,
                    value=sum(s * r.risks[i].value for s, _, r in runs),
                    std_error=math.sqrt(
                        sum(r.risks[i].std_error ** 2 for _, _, r in runs)
                    ),
                )
                for i, lab in enumerate(labels)
            ]
    biases = [r.discretisation_bias for _, _, r in runs]
    warnings = []
    for _, _, r in runs:
        warnings += [w for w in r.warnings if w not in warnings]
    model_choice = first.model_choice
    knock_out_run = next((r for _, p, r in runs if "knockOut" in p), first)
    if knock_out_run.model_choice is not None:
        model_choice = knock_out_run.model_choice
        if choice is not None:  # 'auto': the product's choice, not "chosen by hand"
            model_choice = model_choice.model_copy(
                update={
                    k: choice[k] for k in ("requested", "code", "reason") if k in choice
                }
            )
    sign = lambda s: "+" if s > 0 else "-"  # noqa: E731
    return first.model_copy(
        update={
            "npv": npv,
            "mc_std_error": err,
            "greeks": Greeks(**g),
            "risks": risks,
            "bumped_greeks": [],
            "second_order_method": None,
            "second_order": None,
            "warnings": warnings,
            "model_choice": model_choice,
            "compute_ms": sum((r.compute_ms or 0.0) for _, _, r in runs),
            "discretisation_bias": (
                None if any(b is None for b in biases) else sum(abs(b) for b in biases)
            ),
            "discretisation_bias_std_error": None,
            # each part as priced (its dates moved onto the valuation date
            # by _fix_past), not as rendered LEAD_DAYS ahead (#706)
            "script": "\n".join(
                f"# part: {sign(s)}\n{r.script or p}" for s, p, r in runs
            ),
            "diagnostics": f"signed parts ({len(runs)} runs, one model, the errors in quadrature) || "
            + " || ".join(f"part {sign(s)}: {r.diagnostics}" for s, _, r in runs),
        }
    )


def _last_step_fallback(
    req, template, script: str, fields: dict, start_today: bool
) -> PricingResponse:
    """A library digital on lastStepDigital under a model where its greeks
    fail (product_templates.LAST_STEP_FALLBACK_MODELS, #372): the price
    from lastStepDigital, unbiased, and the greeks from a second run on the
    threshold smoothed at the product's measured eps, as before #365, or
    integrated where the header asks for it (_preintegrated_greeks, #747)."""
    from . import product_templates

    eps = template.eps
    plain = {**fields, "greeks_method": "none", "second_order": False}
    priced = price_script(
        ScriptRequest(script=script, **plain), library=True, start_today=start_today
    )
    risks = _preintegrated_greeks(template, script, fields, start_today, priced)
    if risks is not None:
        return _with_greeks_of(priced, risks, _PREINTEGRATED_NOTE)
    width = _smoothing_width(req, template, script, fields, start_today)
    smoothed = product_templates.smoothed_last_step(script, width)
    if priced.model_choice:
        # the greeks under the model 'auto' priced with, as _knock_out_library
        fields = {**fields, "model": priced.model_choice.model}
    risks = price_script(
        ScriptRequest(script=smoothed, **fields),
        library=True,
        start_today=start_today,
        greeks_only=True,
    )
    said = {w.code for w in priced.warnings}
    return priced.model_copy(
        update={
            "greeks": risks.greeks,
            "risks": risks.risks,
            "bumped_greeks": risks.bumped_greeks,
            "second_order_method": risks.second_order_method,
            "second_order": risks.second_order,
            "compute_ms": (priced.compute_ms or 0.0) + (risks.compute_ms or 0.0),
            # by code: the smoothed script gets the same advice in other words
            "warnings": priced.warnings
            + [w for w in risks.warnings if w.code not in said],
            "diagnostics": priced.diagnostics
            + " | greeks from a second run on the threshold smoothed at "
            f"{_width_note(eps, width, template.on_performances)}: "
            "under this model lastStepDigital's own greeks have infinite variance "
            "(Heston, SLV), two to three times the noise (rough Bergomi) or read "
            "zero (the Hull-White models)",
        }
    )


#: The hybrid's stock, which a rates product never reads.
_EQUITY_RISKS = ("spot", "div", "vol")


def _rates_risks(response: PricingResponse) -> PricingResponse:
    """A rates product's adjoint risks: the curve's factors and the short
    rate's sigma, without the hybrid's unread stock; rho and vega their
    parallel and sigma risks, with their errors."""
    risks = [r for r in response.risks if r.label not in _EQUITY_RISKS]
    by = {r.label: r for r in risks}
    par, vol = by.get("curve_parallel"), by.get("rate_vol")
    greeks = response.greeks.model_copy(
        update={
            "delta": None,
            "delta_std_error": None,
            "rho": par.value if par else None,
            "rho_std_error": par.std_error if par else None,
            "vega": vol.value if vol else None,
            "vega_std_error": vol.std_error if vol else None,
        }
    )
    return response.model_copy(update={"risks": risks, "greeks": greeks})


def price_script(
    req: ScriptRequest,
    library: bool = False,
    start_today: bool = False,
    greeks_only: bool = False,
    jumps_measured: bool = False,
    preintegrated: bool = False,
) -> PricingResponse:
    """Choose the model (req.model, or the one the script needs for 'auto'),
    calibrate what it needs from the database, then price.

    `library`: the script is a library product rendered from its term sheet
    (product_templates.py). Its numbers are then the product's terms, which
    the GPU's compiled kernel reads as data: one kernel per product shape,
    whatever the terms, and the kernel warm-up has it ready
    (kernel_warmup.py). A script a user wrote keeps its numbers as
    constants.

    `greeks_only`: the caller keeps this run's greeks and risks and drops
    its price (a library product priced by one run and differentiated by a
    second, smoothed one). Under Heston and SLV the run then skips the QE
    price run _qe_price_euler_risks would add: its price and discretisation
    bias, a run at halved steps and one at the steps, were discarded (issue
    #419). The response's price is then the adjoint run's, with no
    discretisation bias.

    `jumps_measured`: a library product whose jumps were measured to cost
    its hard adjoint less than its error (`# greeks: unsmoothed`): its
    second order bumps that adjoint rather than being refused (WP 26
    § #744).

    `preintegrated`: the adjoint risks integrate the script's thresholds
    along the spot's own Brownian motion (#747); qm.PreintegrationRefused
    when the script or the model does not allow it (_preintegrated_greeks)."""
    from . import jump_models, market_snapshot, stochastic_vol

    if req.precision is not None:
        return precision.price_to_precision(
            req,
            lambda r: price_script(
                r,
                library=library,
                start_today=start_today,
                greeks_only=greeks_only,
                jumps_measured=jumps_measured,
                preintegrated=preintegrated,
            ),
            _market_quotes(req),
        )
    if req.underlyings is not None:
        return _price_multi_asset(req, library, start_today, jumps_measured)

    market_warnings: List[Dict] = []
    valuation_date = req.valuation_date
    market, jump_fit = None, None
    if req.ticker and (
        req.model not in ("black_scholes", "hull_white") or req.spot is None
    ):
        # Market data comes from the database data-ingest fills, never from a
        # live source. A stored snapshot is a market date, and that date is
        # the valuation date the script is priced on.
        with phase("market"):
            market = market_snapshot.local_vol_market(
                req.ticker,
                req.rate,
                req.valuation_date,
                _market_horizon(req, start_today),
            )
        valuation_date = market.valuation_date
        market_warnings = list(market.warnings)

    sv = None
    if req.model == "auto":
        choice, sv, failed = _auto_choice(req, valuation_date, market, start_today)
        market_warnings += failed
    else:
        choice = _user_choice(req.model)
        if req.model in ("heston", "slv"):
            try:
                with phase("calibration"):
                    sv = _stochastic_vol_of(req.model, market)
            except stochastic_vol.CalibrationUnavailable as exc:
                raise ValueError(
                    f"model='{req.model}' cannot be calibrated: {exc}"
                ) from exc
    model = choice["model"]
    rv = None
    if model == "rough_bergomi":
        from . import rough_vol

        try:
            with phase("calibration"):
                rv = rough_vol.calibrate(market)
        except rough_vol.RoughCalibrationUnavailable as exc:
            raise ValueError(
                f"model='rough_bergomi' cannot be calibrated: {exc}"
            ) from exc
    if model in jump_models.MODELS:
        try:
            with phase("calibration"):
                jump_fit = jump_models.calibrate(market, model)
        except jump_models.JumpCalibrationUnavailable as exc:
            raise ValueError(f"model='{model}' cannot be calibrated: {exc}") from exc
    if market is not None:
        choice["calibration"] = _calibration_of(market, sv, model)
        if jump_fit is not None:
            choice["calibration"]["seconds"] = jump_fit.seconds
            choice["calibration"]["jumps"] = _jumps_of(market, jump_fit)
        if rv is not None:
            choice["calibration"]["seconds"] = rv.seconds
            choice["calibration"]["rough_bergomi"] = {
                "H": rv.H,
                "eta": rv.eta,
                "rho": rv.rho,
                "xi_times": list(rv.xi_times),
                "xi_values": list(rv.xi_values),
                "xi_floored": rv.xi_floored,
                "iv_rmse": rv.iv_rmse,
                "iv_worst": rv.iv_worst,
                "n_quotes": rv.n_quotes,
                "n_maturities": rv.n_maturities,
                "mc_vol_error": rv.mc_vol_error,
            }
    if market is not None and model in (
        "heston",
        "slv",
        "heston_hull_white",
        *jump_models.MODELS,
    ):
        # Heston is fitted up to the last expiry with a market forward (#671).
        horizon = stochastic_vol.horizon_warning(market, model)
        if horizon is not None:
            market_warnings.append(horizon)

    # The market's carry when there is a market (WP 31 L6: under chain_iv
    # the rate and dividend fitted to its forward and discount at the
    # product's horizon; under legacy, req.rate and the stored yield).
    rate = (
        market.rate
        if getattr(market, "carry", None) is not None
        else _required_rate(req)
    )
    if market is not None:
        spot, dividend, vol = market.spot, market.dividend, 0.0
        k_grid, t_grid = market.K_grid, market.T_grid
        if model in ("black_scholes", "hull_white"):
            with phase("calibration"):
                vol, where = _flat_vol_of(req, market, valuation_date, start_today)
            choice["calibration"]["flat_vol"] = vol
            choice["calibration"]["flat_vol_point"] = where
    else:
        spot, dividend, vol = req.spot, req.dividend, req.vol
        k_grid, t_grid = [], []
    sigma = market.sigma_loc_flat if model == "local_vol" else []
    heston = sv.heston if sv is not None else {}
    hw_params, curve_times, curve_dfs = {}, [], []
    factor_basis, factor_labels = [], []
    factor_a, factor_sigma = [], []
    if model == "hull_white":
        with phase("market"):
            hw_params, curve_times, curve_dfs, label, rates_fit = _hull_white_inputs(
                req
            )
        if req.greeks_method == "aad":
            factor_basis, factor_labels, factor_a, factor_sigma = _curve_factors(
                req, curve_times, curve_dfs, rates_fit, hw_params
            )
        if rates_fit is not None and rates_fit.calibrated:
            choice["code"] = "swaption_calibrated"
            choice["reason"] = (
                f"Hull-White on the {label}: a = {hw_params['mean_reversion']:.4f}, "
                f"sigma = {hw_params['sigma'] * 1e4:.1f}bp, fitting the vols to "
                f"{rates_fit.rmse_bp:.1f}bp on average ({rates_fit.worst_bp:.1f}bp "
                "at worst)."
            )
        else:
            choice["reason"] = (
                f"Chosen by hand. Short rate: Hull-White (a = {hw_params['mean_reversion']:g}, "
                f"sigma = {hw_params['sigma']:g}, equity correlation {hw_params['rho']:g}) "
                f"fitted to the {label}."
            )
        if rates_fit is not None:
            choice["rates_calibration"] = rates_fit
        if market is None:
            choice["calibration"] = None
        else:
            choice["calibration"]["rates_curve"] = label
    if model == "heston_hull_white":
        with phase("calibration"):
            hw_params, curve_times, curve_dfs, hhw_fit, hhw_extra = (
                _heston_hull_white_inputs(req, market, choice)
            )
        market_warnings = market_warnings + hhw_extra["warnings"]
        heston = dict(hhw_fit.heston)
        if req.greeks_method == "aad":
            factor_basis, factor_labels, factor_a, factor_sigma = _curve_factors(
                req, curve_times, curve_dfs, hhw_extra["rates_fit"], hw_params
            )
    # The hybrids' equity carry (issue 635): the rates stay on the Hull-White
    # curve, the equity's forward is put on the option market's at every
    # expiry by an implied carry curve (hybrid_carry.py); under legacy the
    # stored dividend yield, said in a warning.
    carry_kwargs: Dict[str, List[float]] = {}
    if model in ("hull_white", "heston_hull_white") and market is not None:
        from . import hybrid_carry

        carry = hybrid_carry.of_market(
            market,
            model,
            curve_times,
            curve_dfs,
            rate,
            market.carry.horizon if market.carry is not None else None,
        )
        dividend = carry.dividend
        carry_kwargs = carry.kwargs()
        market_warnings = market_warnings + carry.warnings
    jumps = dict(jump_fit.params) if jump_fit is not None else {}
    leverage = list(sv.leverage_flat) if (sv is not None and model == "slv") else []
    rough = {"H": rv.H, "eta": rv.eta, "rho": rv.rho} if rv is not None else {}
    if (
        model == "heston_hull_white"
        and req.model_overrides is not None
        and not req.model_overrides.is_empty()
    ):
        raise ValueError(
            "model='heston_hull_white' takes no model scenario: edit "
            "hull_white.rho and hull_white.rho_variance instead"
        )
    if req.model_overrides is not None and not req.model_overrides.is_empty():
        # A model scenario (issue #402): the calibrated parameters replaced
        # by hand, and what that costs against the market's quotes.
        from . import model_scenario

        hw_curve = (req.hull_white or HullWhiteInputs()).curve
        edited = model_scenario.apply_single(
            req.model_overrides,
            model,
            market,
            sv,
            rv,
            vol,
            hw_params,
            hw_curve,
            jumps=jump_fit,
        )
        heston, rough, vol = edited.heston, edited.rough_bergomi, edited.vol
        jumps = edited.jumps
        hw_params = edited.hull_white
        choice["scenario"] = edited.scenario
        market_warnings = market_warnings + edited.warnings
    # A precision target's vega bump (precision.py): every vol of the model
    # scaled by the same factor -- the local-vol grid, the SLV leverage (its
    # spot vol L sqrt(v)), a flat vol, Heston's v0 and theta by its square and
    # xi by it (the variance process of the scaled vol).
    scale = precision.VOL_SCALE.get()
    if scale != 1.0:
        sigma = [x * scale for x in sigma]
        leverage = [x * scale for x in leverage]
        vol = vol * scale if vol else vol
        if model in ("heston", "heston_hull_white") and heston:
            heston = _scaled_heston(heston, scale)
        jumps = jump_models.scaled(jumps, scale)
    jump_kwargs: Dict = {}
    if jumps:
        engine = jump_models.engine_inputs(model, jumps)
        heston, vol = engine["heston"], engine["vol"]
        jump_kwargs = {"jumps": engine["jumps"]}

    script, fixings = _fix_past(req, req.script, valuation_date, [spot], start_today)
    with (
        phase("engine"),
        tracer.start_as_current_span(
            "engine.price",
            attributes={"qm.product": "script", "qm.model": model, "qm.engine": "mc"},
        ),
    ):

        price_steps = _steps_per_year(req, model, script, valuation_date)

        def run(greeks_method: str, second_order: bool, scheme: str, **over):
            cancellation.check()  # the QE price run, then the Euler risks run
            # A scenario's own model and draws (the rho_{S,r} sensitivity)
            run_heston = over.pop("heston", heston)
            run_hw = over.pop("hull_white", hw_params)
            run_paths = over.pop("n_paths", req.n_paths)
            run_seed = over.pop("seed", req.seed)
            run_steps = over.pop("steps_per_year", price_steps)
            run_device = over.pop("device", _device(req, model))
            return cancellation.stoppable(
                qm.price_script,
                script,
                spot,
                rate,
                dividend,
                vol,
                valuation_date.isoformat(),
                req.day_count,
                req.fuzzy,
                req.default_eps,
                run_paths,
                run_seed,
                req.sampler,
                greeks_method,
                model,
                (
                    list(sv.leverage_K_grid)
                    if model == "slv" and sv is not None
                    else k_grid if model == "local_vol" else []
                ),
                (
                    list(sv.leverage_T_grid)
                    if model == "slv" and sv is not None
                    else t_grid if model == "local_vol" else []
                ),
                sigma,
                run_steps,
                heston=run_heston,
                leverage_flat=leverage,
                device=run_device,
                rng=req.rng.value,
                control_variate=req.control_variate,
                antithetic=req.antithetic,
                importance_sampling=req.importance_sampling,
                rough_bergomi=rough,
                xi_times=list(rv.xi_times) if rv is not None else [],
                xi_values=list(rv.xi_values) if rv is not None else [],
                hull_white=run_hw,
                curve_times=curve_times,
                curve_dfs=curve_dfs,
                curve_factor_basis=factor_basis,
                curve_factor_labels=factor_labels,
                curve_factor_mean_reversion=factor_a,
                curve_factor_sigma=factor_sigma,
                milstein=req.milstein,
                second_order=second_order,
                second_order_jumps_measured=jumps_measured,
                terms_as_parameters=library,
                historical_fixings=fixings,
                past_rights_unexercised=getattr(req, "historical_fixings", None)
                is not None,
                variance_scheme=scheme,
                # An early exercise's greeks: their error counts the fitted
                # rule's own noise (#790).
                exercise_rule_error=req.greeks_method == "aad",
                knock_outs_as_thresholds=req.knock_outs_as_thresholds,
                **(
                    {"preintegration": True}
                    if preintegrated and greeks_method == "aad"
                    else {}
                ),
                **carry_kwargs,
                **jump_kwargs,
                # The market's forward curve (WP 32 F5): every date of the
                # script reads its own forward and discount.
                **(
                    market.curve_kwargs()
                    if market is not None and model in CURVE_MODELS
                    else {}
                ),
                **_step_scheme(req, model),
                **{**_multilevel(req, model), **over},
            )

        second = req.second_order and req.greeks_method == "aad"
        if model in ("heston", "slv", "bates"):
            risk_steps = _risk_run_steps(req, model, price_steps)
            if model == "bates" and req.greeks_method == "aad":
                risk_paths = _hhw_adjoint_paths(
                    req,
                    _script_steps(
                        req,
                        script,
                        valuation_date,
                        fixings,
                        risk_steps.get("steps_per_year", price_steps),
                    ),
                )
                if risk_paths < req.n_paths:
                    risk_steps["n_paths"] = risk_paths
            result = _qe_price_euler_risks(
                run,
                req.greeks_method,
                second,
                greeks_only,
                risk_steps,
                warn_of_the_step=model != "slv",
            )
            if model != "slv" and greeks_only and req.greeks_method == "aad":
                market_warnings += _coarse_step_note(req.steps_per_year)
        elif model == "heston_hull_white":
            risk_paths = req.n_paths
            if req.greeks_method == "aad":
                risk_paths = _hhw_adjoint_paths(
                    req,
                    _script_steps(req, script, valuation_date, fixings, price_steps),
                )
            result = _price_then_adjoint(
                run, req.greeks_method, greeks_only, risk_paths
            )
        else:
            result = run(req.greeks_method, second, "euler")
        if model == "heston_hull_white" and hhw_extra["risk"] and not greeks_only:
            choice["calibration"]["heston_hull_white"]["rho_spot_rate_risk"] = (
                _rho_spot_rate_risk(
                    run, market, hw_params, hhw_fit, hhw_extra, result, req
                )
            )
            market_warnings = market_warnings + hhw_extra["risk_warnings"]
    if (
        result.get("risks")
        and market is not None
        and market.curve is not None
        and model in CURVE_MODELS
    ):
        # The tape's risks on the dividends' pillars, booked on the market
        # expiries around them (#719).
        result["risks"] = market.curve.risks_on_expiries(result["risks"])
    result["warnings"] = (
        (
            []
            if preintegrated  # its greeks have the jumps
            else _hard_threshold_greeks(req, valuation_date, model, script, fixings)
        )
        + _fuzzy_self_referencing_flags(req, valuation_date, script, fixings)
        + market_warnings
        + list(result.get("warnings", []))
    )
    response = _pricing_response_from_dict(result)
    return response.model_copy(
        update={
            "model_choice": ModelChoice(**choice),
            **({"script": script} if start_today else {}),
        }
    )


def _scaled_heston(heston: Dict, scale: float) -> Dict:
    """Heston's parameters with every vol scaled by `scale` (precision.py's
    vega bump): v0 and theta by its square, xi by it."""
    return {
        **heston,
        "v0": heston["v0"] * scale**2,
        "theta": heston["theta"] * scale**2,
        "xi": heston["xi"] * scale,
    }


def _heston_inputs(req, market, sv) -> Dict:
    """The Heston parameters price_script prices a request under: the
    calibration's, edited by the request's model scenario (#402), scaled by
    a precision target's vega bump -- for a closed form that must read the
    same model as the Monte Carlo beside it (#380)."""
    heston = dict(sv.heston)
    if req.model_overrides is not None and not req.model_overrides.is_empty():
        from . import model_scenario

        hw_curve = (req.hull_white or HullWhiteInputs()).curve
        heston = model_scenario.apply_single(
            req.model_overrides, "heston", market, sv, None, 0.0, {}, hw_curve
        ).heston
    scale = precision.VOL_SCALE.get()
    return _scaled_heston(heston, scale) if scale != 1.0 else heston


#: The models that step on the market's forward curve (WP 32): the
#: single-underlying equity ones. Hull-White keeps its own rates curve.
CURVE_MODELS = frozenset(
    (
        "black_scholes",
        "local_vol",
        "heston",
        "slv",
        "rough_bergomi",
        "bates",
        "merton",
        "kou",
    )
)


def _market_quotes(req):
    """'market' precision's inputs, read when needed: the stored chain of the
    request's single ticker. None when there is none to read."""
    if (
        req.underlyings is not None
        or not req.ticker
        or req.model in ("black_scholes", "hull_white")
    ):
        return None
    from . import market_snapshot

    return lambda: market_snapshot.chain_quotes(
        req.ticker, req.rate, req.valuation_date, _market_horizon(req, False)
    )


def _required_rate(req) -> float:
    """The request's rate where no market supplies one (typed inputs, the
    multi-asset and rates paths)."""
    if req.rate is None:
        raise ValueError(
            "`rate` is required here: only a single-ticker market under "
            "QM_OPTION_DATA=chain_iv reads the market's discount when it is left empty"
        )
    return req.rate


def _market_horizon(req, start_today: bool) -> Optional[float]:
    """The years from the stored market date to the script's last date: the
    horizon the market's carry is fitted to (WP 31 L6). A library product
    started on the market date (`start_today`) lives its last date less its
    first. None under legacy, where the carry does not depend on it, and
    for a script with no date."""
    from . import market_snapshot

    if market_snapshot.option_data() != "chain_iv" or not req.ticker:
        return None
    snap = market_snapshot.snapshot_date(req.ticker, req.valuation_date)
    if getattr(req, "script", None) is None:  # a library product's term sheet
        return float(precision.horizon_years(req, snap))
    if getattr(req, "historical_fixings", None) is not None:
        # dated (a term sheet's start, a seasoned script): from the market
        # date to the last date, read before the first so none is past
        iso = re.findall(r"\d{4}-\d{2}-\d{2}", req.script)
        before = min(date.fromisoformat(d) for d in iso) - timedelta(days=1)
        events = qm.validate_script(req.script, before.isoformat(), req.day_count)[
            "events"
        ]
        if not events:
            return None
        last = date.fromisoformat(events[-1]["date"])
        return max((last - snap).days / 365.25, 1.0 / 365.0)
    events = qm.validate_script(req.script, snap.isoformat(), req.day_count)["events"]
    if not events:
        return None
    first = events[0]["t"] if start_today else 0.0
    return max(events[-1]["t"] - first, 1.0 / 365.0)


#: The Euler run's price against the QE run's: past this many standard errors
#: and this share of the price, the greeks are flagged. Our choice.
_SCHEMES_PART_ERRORS = 3.0
_SCHEMES_PART_SHARE = 0.01


def _coarse_step_note(steps_per_year: Optional[int]) -> List[Dict]:
    """Greeks from an Euler run of their own (`greeks_only`) at a step the
    request asked for: no price of the same script to compare with, so the
    step alone is said (issue #888)."""
    if steps_per_year is None or steps_per_year >= HESTON_ADJOINT_STEPS_PER_YEAR:
        return []
    return [
        {
            "code": "heston_greeks_time_step",
            "severity": "info",
            "message": (
                "The greeks come from a run that steps the variance by Euler, at "
                f"the {steps_per_year} steps a year asked for. Left empty, that "
                f"run takes {HESTON_ADJOINT_STEPS_PER_YEAR}: with fewer, the "
                "greeks can be biased."
            ),
        }
    ]


def _schemes_part_warning(
    priced: Dict,
    risks: Dict,
    finest: bool,
    default_steps: int = HESTON_ADJOINT_STEPS_PER_YEAR,
) -> List[Dict]:
    """The adjoint run differentiates its own price. When that price is away
    from the one shown by more than the two runs' noise, its time step is too
    long for Euler and the greeks carry the same bias (issue #888). `finest`:
    that run already takes the most steps a request may ask for.
    `default_steps`: those it takes when the request names none."""
    gap = risks["npv"] - priced["npv"]
    noise = math.hypot(priced["mc_std_error"], risks["mc_std_error"])
    if not (
        abs(gap) > _SCHEMES_PART_ERRORS * noise
        and abs(gap) > _SCHEMES_PART_SHARE * abs(priced["npv"])
    ):
        return []
    return [
        {
            "code": "heston_greeks_time_step",
            "severity": "warning",
            "message": (
                "The greeks come from a second run that steps the variance by "
                f"Euler. Its price is {risks['npv']:.6g}, against "
                f"{priced['npv']:.6g} for the price shown: more than noise. At "
                "this time step the greeks are biased."
                + (
                    ""
                    if finest
                    else " More steps a year bring the two together; left empty, "
                    f"the second run takes {default_steps}."
                )
            ),
        }
    ]


def _qe_price_euler_risks(
    run,
    greeks_method: str,
    second_order: bool,
    greeks_only: bool = False,
    risk_steps: Optional[Dict] = None,
    warn_of_the_step: bool = True,
    default_risk_steps: int = HESTON_ADJOINT_STEPS_PER_YEAR,
) -> Dict:
    """Heston, Bates and SLV (#317): the price run steps the variance by Andersen's
    QE, nearly unbiased at the page's steps where full-truncation Euler is
    not (SPY's fit, 2 kappa theta / xi^2 = 0.13: Euler +0.3 % on a 1y ATM
    call at 252 steps a year, QE within its noise at 32). The adjoint risks
    keep Euler, QE's branches having no pathwise derivative: with AAD greeks
    the price comes from a QE run and the greeks from a second, Euler run,
    and the diagnostics say so. `greeks_only` (price_script's): the Euler
    run alone, its price dropped by the caller.

    An early exercise is decided by the price run's rule in both: the greeks
    are then those of the price shown, and the rule, most of the request's
    time under SLV, is fitted once. `greeks_only` has no price run and fits
    that same rule, under QE.

    `risk_steps` (_risk_run_steps): the adjoint run's own steps (Heston), and
    how the bumped prices behind its variance risks step; its paths, when fewer
    than the price's (Bates). `warn_of_the_step`:
    say when the two runs' prices part (_schemes_part_warning, Heston).
    `default_risk_steps`: the adjoint run's steps a year when the request names
    none."""
    risk_steps = risk_steps or {}
    if greeks_method != "aad":
        return run(greeks_method, second_order, "qe")
    if greeks_only:
        return run(
            "aad",
            second_order,
            "euler",
            bias_estimate=False,
            exercise_variance_scheme="qe",
            **risk_steps,
        )
    priced = run("none", False, "qe", return_exercise_rule=True)
    rule = priced.pop("exercise_rule", None)
    risks = run(
        "aad",
        second_order,
        "euler",
        bias_estimate=False,
        exercise_rule=rule,
        **risk_steps,
    )
    merged = dict(priced)
    for key in ("greeks", "risks", "second_order_method", "second_order"):
        if key in risks:
            merged[key] = risks[key]
    merged["warnings"] = list(priced.get("warnings", [])) + [
        w for w in risks.get("warnings", []) if w not in priced.get("warnings", [])
    ]
    if risk_steps and warn_of_the_step:
        merged["warnings"] += _schemes_part_warning(
            priced,
            risks,
            finest=risk_steps.get("steps_per_year", 0) >= HESTON_ADJOINT_STEPS_PER_YEAR,
            default_steps=default_risk_steps,
        )
    steps = risk_steps.get("steps_per_year")
    merged["diagnostics"] = (
        priced.get("diagnostics", "")
        + " | greeks from a second, adjoint run stepping the variance by Euler"
        + (f" at {steps} steps/yr" if steps else "")
        + (
            f"{path_budget.CAPPED_ADJOINT}{risk_steps['n_paths']:,}"
            if "n_paths" in risk_steps
            else ""
        )
        + f" (its price {risks['npv']:.6g}); the price is the QE run's"
    )
    refused = re.search(
        r" \| no second-order risks \(.+\)", risks.get("diagnostics", "")
    )
    if second_order and refused:  # why, where the page looks for it
        merged["diagnostics"] += refused.group(0)
    return merged


def _price_then_adjoint(
    run, greeks_method: str, greeks_only: bool, risk_paths: int
) -> Dict:
    """A price run and, on fewer paths, an adjoint run of the same scheme
    (Heston-Hull-White, issue #749): the price is the one shown without greeks,
    and the risks come with their own standard errors. An early exercise is
    decided by the price run's rule in both. The adjoint is the CPU's tape,
    whatever the device of the price."""
    if greeks_method != "aad":
        return run(greeks_method, False, "qe")
    if greeks_only:
        return run("aad", False, "qe", n_paths=risk_paths, device="cpu")
    priced = run("none", False, "qe", return_exercise_rule=True)
    rule = priced.pop("exercise_rule", None)
    risks = run(
        "aad", False, "qe", n_paths=risk_paths, exercise_rule=rule, device="cpu"
    )
    merged = {**priced, "greeks": risks["greeks"], "risks": risks["risks"]}
    seen = list(priced.get("warnings", []))
    merged["warnings"] = seen + [w for w in risks.get("warnings", []) if w not in seen]
    merged["diagnostics"] = (
        priced.get("diagnostics", "")
        + f"{path_budget.ADJOINT_RUN} on {risk_paths:,} paths (its price "
        f"{risks['npv']:.6g}); the price is the price run's"
    )
    return merged


def _curve_factors(req, times, dfs, rates_fit=None, hw_params=None) -> tuple:
    """The directions the tape differentiates a Hull-White curve in (the
    model's CurveFactors: pillar zero-rate moves per unit of each factor,
    row-major, and each factor's move of a and sigma). On the SOFR curve, one
    factor per par swap rate it was bootstrapped from -- the bootstrap's
    Jacobian dz/dq, so each risk is to a quote (a bucketed DV01) -- and
    `curve_parallel`, every quote together, (a, sigma) held. On a government
    curve, one per pillar's zero rate and `curve_parallel`, every zero rate
    together. Each comes with its own Monte-Carlo error.

    With (a, sigma) calibrated to the swaptions (issue #320), also the risks
    a desk hedges with, the calibration followed (_calibration_factors):
    `swap_rate_recal[t]` and `curve_parallel_recal`, the DV01s with (a,
    sigma) refitted to the same vols on the moved curve, `swaption_vol[xXt]`
    per quoted vol, and `mean_reversion`, the risk to a itself."""
    hw = req.hull_white or HullWhiteInputs()
    if hw.curve == "sofr":
        from . import rates_derivatives

        jac, tenors = rates_derivatives.sofr_curve_jacobian(_sofr_market().swap_quotes)
        labels = [f"swap_rate[{t:g}]" for t in tenors]
        rows = [row + [sum(row)] for row in jac]
        labels = labels + ["curve_parallel"]
        if rates_fit is not None and rates_fit.calibrated:
            return _calibration_factors(
                jac, tenors, rows, labels, times, dfs, hw_params
            )
    elif not times:  # a flat rate: the model's own parallel factor
        return [], [], [], []
    else:
        labels = [f"zero[{t:g}]" for t in times]
        rows = [
            [1.0 if k == j else 0.0 for k in range(len(times))] + [1.0]
            for j in range(len(times))
        ]
        labels = labels + ["curve_parallel"]
    return [x for row in rows for x in row], labels, [], []


@lru_cache(maxsize=8)
def _calibration_sensitivity(times, dfs, a, sigma, vols) -> dict:
    """(da, dsigma) per swaption vol and per pillar zero rate, at the
    calibration's optimum (qm.hull_white_calibration_sensitivity): a few
    milliseconds, the same for every product priced on one market."""
    return qm.hull_white_calibration_sensitivity(
        list(times), list(dfs), a, sigma, list(vols), 1, 1, False
    )


def _calibration_factors(jac, tenors, rows, labels, times, dfs, hw_params) -> tuple:
    """The SOFR factors (a, sigma) held, then those that follow the
    calibration (WP 23 §14.13's implicit-function map, lot X8):

    - swap_rate_recal[t]: the curve column of swap_rate[t] (dz/dq), with a
      and sigma moving by d(a, sigma)/dz . dz/dq -- the curve rebuilt and the
      model refitted to the same vols on it;
    - curve_parallel_recal: their sum;
    - swaption_vol[xXt]: no curve column, a and sigma moving by
      d(a, sigma)/dvol -- the model refitted to the vol moved.

    Each a direction of the tape, so each keeps its own Monte-Carlo error."""
    m = _sofr_market()
    sens = _calibration_sensitivity(
        tuple(times),
        tuple(dfs),
        hw_params["mean_reversion"],
        hw_params["sigma"],
        tuple((x, t, v) for x, t, v, _ in m.vols),
    )
    to_zero, to_vols = sens["to_zero_rates"], sens["to_vols"]
    n_pillars, n_quotes = len(jac), len(tenors)
    # d(a, sigma)/dq_i = sum_k d(a, sigma)/dz_k dz_k/dq_i
    recal = [
        [sum(to_zero[k][p] * jac[k][i] for k in range(n_pillars)) for p in (0, 1)]
        for i in range(n_quotes)
    ]
    held = len(labels)
    extra = n_quotes + 1 + len(to_vols)
    rows = [
        row + jac[k] + [sum(jac[k])] + [0.0] * len(to_vols)
        for k, row in enumerate(rows)
    ]
    labels = (
        labels
        + [f"swap_rate_recal[{t:g}]" for t in tenors]
        + ["curve_parallel_recal"]
        + [f"swaption_vol[{x:g}x{t:g}]" for x, t, _, _ in m.vols]
    )
    moves = (
        recal
        + [[sum(r[0] for r in recal), sum(r[1] for r in recal)]]
        + [list(d) for d in to_vols]
    )
    assert len(moves) == extra
    factor_a = [0.0] * held + [d[0] for d in moves]
    factor_sigma = [0.0] * held + [d[1] for d in moves]
    return [x for row in rows for x in row], labels, factor_a, factor_sigma


def _hull_white_inputs(req) -> tuple:
    """model='hull_white': the parameters, and the discount curve the short
    rate is fitted to -- the currency's government curve from the database
    (the only free full term structure; rates.py). Missing curve: an error
    naming why, never a flat-rate stand-in."""
    from . import rates
    from .audit.payloads import MarketInputStatus
    from .valuation import record_market_input

    hw = req.hull_white or HullWhiteInputs()
    if hw.curve == "sofr":
        return _sofr_inputs(hw)
    if hw.curve == "flat":
        # every input typed: a flat curve at `rate` (the C++ model's own flat
        # curve when no pillar is given), a and sigma as the request says
        params = {"mean_reversion": hw.mean_reversion, "sigma": hw.sigma, "rho": hw.rho}
        return params, [], [], f"flat curve at {_required_rate(req):.4%} (typed)", None
    try:
        curve = rates.currency_discount_curve(hw.currency)
    except rates.RatesUnavailable as exc:
        raise ValueError(
            f"model='hull_white' needs the {hw.currency} discount curve: {exc}"
        ) from exc
    record_market_input(
        f"curve:{hw.currency}",
        "db:macro.government_curve",
        curve.as_of.isoformat(),
        MarketInputStatus.OBSERVED,
        list(zip(curve.times, curve.dfs)),
    )
    params = {"mean_reversion": hw.mean_reversion, "sigma": hw.sigma, "rho": hw.rho}
    label = f"{hw.currency} government curve of {curve.as_of.isoformat()}"
    return params, list(curve.times), list(curve.dfs), label, None


def _heston_hull_white_inputs(req, market, choice: Dict) -> tuple:
    """model='heston_hull_white' (issue 616): the Hull-White rates as
    model='hull_white' reads them (_hull_white_inputs: the curve, a and
    sigma, swaption-calibrated on the SOFR curve), rho_{S,r} typed or
    historical (the default) or typed, rho_{v,r} typed (0 by default), then
    Heston fitted to the ticker's surface
    under them (heston_hull_white.py). Fills `choice` with the fit, its
    error and each parameter's source."""
    from . import heston_hull_white, stochastic_vol

    if req.second_order and req.greeks_method == "aad":
        raise ValueError(
            "model='heston_hull_white' has first-order greeks only: gamma, vanna "
            "and volga are bumps of the GPU's adjoint, which this model does not have"
        )
    if market is None:
        raise ValueError("model='heston_hull_white' requires a ticker")
    hw = req.hull_white or HullWhiteInputs()
    with phase("market"):
        hw_params, curve_times, curve_dfs, label, rates_fit = _hull_white_inputs(req)
    a, sigma = hw_params["mean_reversion"], hw_params["sigma"]
    warnings: List[Dict] = []
    interval: Optional[Tuple[float, float]] = None
    # rho_{S,r}: the historical estimate by default (decided 2026-12-15,
    # heston_hull_white.py), a typed `rho` overriding it.
    typed_rho = "rho" in hw.model_fields_set and not hw.rho_historical
    if typed_rho:
        rho_sr, rho_sr_source = hw.rho, "typed"
    else:
        try:
            rho = heston_hull_white.historical_spot_rate_correlation(
                market.ticker, market.valuation_date
            )
            rho_sr, rho_sr_source = rho.value, rho.source
            if rho.low is not None and rho.high is not None:
                interval = (rho.low, rho.high)
        except ValueError as exc:
            if hw.rho_historical:
                raise
            # The default, not asked for: priced at 0, and said so.
            rho_sr = 0.0
            rho_sr_source = f"default 0: no historical estimate ({exc})"
            warnings.append(
                {
                    "code": "rho_spot_rate_default",
                    "severity": "warning",
                    "message": (
                        f"No history to estimate the correlation of {market.ticker} "
                        "with the 5-year Treasury yield, so rho_S,r is 0. Type "
                        "hull_white.rho to set it."
                    ),
                }
            )
    rho_vr = hw.rho_variance
    rho_vr_source = (
        "typed"
        if "rho_variance" in hw.model_fields_set
        else "default 0 (VIX's weekly history against rates gives no estimate "
        "that beats 0 on every rate series, issue 665; "
        "de Graaf, Kandhai and Reisinger 2016, §5.5)"
    )
    try:
        fit = heston_hull_white.calibrate(market, a, sigma, rho_sr, rho_vr)
    except heston_hull_white.CalibrationUnavailable as exc:
        raise ValueError(
            f"model='heston_hull_white' cannot be calibrated: {exc}"
        ) from exc
    if not fit.converged:
        warnings.append(
            {
                "code": "heston_hull_white_fit",
                "severity": "warning",
                "message": (
                    f"The Heston-Hull-White fit to the {market.ticker} surface stopped "
                    "before converging: at its iteration limit, or next to parameters "
                    "the model has no price at. Its parameters, and the price, are "
                    "approximate."
                ),
            }
        )
    if fit.n_unpriced:
        missing = ", ".join(f"{t:.2f}" for t in fit.unpriced_maturities)
        warnings.append(
            {
                "code": "heston_hull_white_unpriced",
                "severity": "warning",
                "message": (
                    f"The Heston-Hull-White fit has no model price for {fit.n_unpriced} "
                    f"of the {fit.n_quotes} quotes of the {market.ticker} surface "
                    f"(maturities in years: {missing}). Its implied-vol error leaves "
                    "them out, so nothing says how far it is from them."
                ),
            }
        )
    hw_params = {**hw_params, "rho": rho_sr, "rho_variance": rho_vr}
    if rates_fit is not None and rates_fit.calibrated:
        rates_source = (
            f"calibrated to the traded swaptions ({rates_fit.rmse_bp:.1f}bp rms)"
        )
    else:
        rates_source = (
            "typed" if {"mean_reversion", "sigma"} & hw.model_fields_set else "default"
        )
    surface = (
        f"fitted to the {market.ticker} surface of "
        f"{market.valuation_date.isoformat()} under these rates"
    )
    params = [
        *({"name": k, "value": v, "source": surface} for k, v in fit.heston.items()),
        {"name": "mean_reversion", "value": a, "source": rates_source},
        {"name": "sigma_r", "value": sigma, "source": rates_source},
        {"name": "rho_spot_rate", "value": rho_sr, "source": rho_sr_source},
        {"name": "rho_variance_rate", "value": rho_vr, "source": rho_vr_source},
    ]
    choice["calibration"]["rates_curve"] = label
    choice["calibration"]["seconds"] = fit.seconds
    choice["calibration"]["heston_hull_white"] = {
        "iv_rmse": fit.iv_rmse,
        "iv_worst": fit.iv_worst,
        # The quotes the RMSE covers; the others are in the warning above.
        "n_quotes": fit.n_quotes - fit.n_unpriced,
        "n_maturities": fit.n_priced_maturities,
        "feller": fit.feller,
        "rho_bounds": list(fit.rho_bounds),
        "parameters": params,
        "horizon": stochastic_vol.fit_horizon(market),
    }
    if rates_fit is not None:
        choice["rates_calibration"] = rates_fit
    if choice.get("code") == "user":
        choice["reason"] = (
            f"Chosen by hand. Heston fitted under Hull-White rates (a = {a:.4g}, "
            f"sigma = {sigma * 1e4:.1f}bp) on the {label}, rho_S,r = {rho_sr:.2f}, "
            f"rho_v,r = {rho_vr:.2f}: implied-vol RMSE {fit.iv_rmse * 100:.2f} "
            f"vol points ({fit.iv_worst * 100:.2f} at worst)."
        )
    extra = {
        "warnings": warnings,
        "interval": interval,
        "risk": hw.rho_spot_rate_risk,
        "risk_warnings": [],
        "rates_fit": rates_fit,
    }
    return hw_params, curve_times, curve_dfs, fit, extra


def _rho_spot_rate_risk(run, market, hw_params, fit, extra, result, req) -> Dict:
    """The price at rho_{S,r} -/+ 0.2 and at the historical estimate's 95 %
    interval bounds (heston_hull_white.rho_scenarios): common random numbers,
    Heston re-fitted at each correlation, on the request's device."""
    from . import heston_hull_white

    start = time.perf_counter()
    a, sigma, rho_vr = (
        hw_params["mean_reversion"],
        hw_params["sigma"],
        fit.rho_variance_rate,
    )
    base_rho = fit.rho_spot_rate

    def price(heston: Dict[str, float], rho: float, n_paths: int, seed: int) -> float:
        return float(
            run(
                "none",
                False,
                "euler",
                heston=heston,
                hull_white={**hw_params, "rho": rho},
                n_paths=n_paths,
                seed=seed,
            )["npv"]
        )

    doubtful: List[float] = []  # refits that did not converge, or left quotes out

    def refit(rho: float) -> Dict[str, float]:
        refitted = heston_hull_white.calibrate(market, a, sigma, rho, rho_vr)
        if not refitted.converged or refitted.n_unpriced:
            doubtful.append(rho)
        return dict(refitted.heston)

    rows = heston_hull_white.paired_changes(
        price,
        refit,
        dict(fit.heston),
        base_rho,
        heston_hull_white.rho_scenarios(base_rho, extra["interval"]),
        req.n_paths,
        req.seed,
    )
    if doubtful:
        extra["risk_warnings"].append(
            {
                "code": "heston_hull_white_rho_refit",
                "severity": "warning",
                "message": (
                    "The price at rho_S,r = "
                    + ", ".join(f"{rho:.2f}" for rho in doubtful)
                    + " uses a Heston fit that did not converge or has no model "
                    "price for some quotes: its change is approximate."
                ),
            }
        )
    npv = float(result["npv"])
    for row in rows:
        if "change" in row:
            row["npv"] = npv + row["change"]
    se = float(result.get("mc_std_error") or 0.0)
    return {
        "base_rho": base_rho,
        "method": (
            f"common random numbers ({heston_hull_white.RHO_REPLICATES} paired "
            "runs of the same paths at both correlations), Heston re-fitted "
            "at each correlation"
        ),
        "replicates": heston_hull_white.RHO_REPLICATES,
        "independent_std_error": math.sqrt(2.0) * se,
        "scenarios": rows,
        "seconds": time.perf_counter() - start,
    }


def _sofr_market():
    from . import rates_derivatives

    try:
        return rates_derivatives.sofr_hull_white()
    except rates_derivatives.RatesMarketUnavailable as exc:
        raise ValueError(f"hull_white.curve='sofr' cannot be built: {exc}") from exc


def _sofr_inputs(hw: HullWhiteInputs) -> tuple:
    """hull_white.curve='sofr': the USD SOFR curve of the traded swaps, and
    Hull-White calibrated to the traded swaptions (rates_derivatives.
    sofr_hull_white) -- mean reversion and sigma the calibrated ones, unless
    the request set them (the Analytic engine of a swap sets sigma ~ 0)."""
    from .audit.payloads import MarketInputStatus
    from .valuation import record_market_input

    m = _sofr_market()
    record_market_input(
        "curve:USD-SOFR",
        "db:rates.dtcc_swap_rates",
        m.as_of.isoformat(),
        MarketInputStatus.OBSERVED,
        list(m.swap_quotes),
    )
    record_market_input(
        "swaption-vols:USD-SOFR",
        "db:rates.dtcc_swaptions",
        m.as_of.isoformat(),
        MarketInputStatus.OBSERVED,
        [list(v) for v in m.vols],
    )
    given = hw.model_fields_set
    a = hw.mean_reversion if "mean_reversion" in given else m.mean_reversion
    sigma = hw.sigma if "sigma" in given else m.sigma
    params = {"mean_reversion": a, "sigma": sigma, "rho": hw.rho}
    return params, list(m.times), list(m.dfs), m.label, _rates_fit(m, a, sigma, given)


def _rates_fit(m, a: float, sigma: float, given=frozenset()) -> HullWhiteRatesFit:
    return HullWhiteRatesFit(
        curve=m.label,
        as_of=m.as_of,
        window_start=m.window_start,
        mean_reversion=a,
        sigma=sigma,
        calibrated=not ({"mean_reversion", "sigma"} & set(given)),
        rmse_bp=m.rmse_bp,
        worst_bp=m.worst_bp,
        converged=m.converged,
        points=[
            SwaptionVolFit(expiry=x, tenor=t, market_vol=v, trades=n)
            for x, t, v, n in m.vols
        ],
        trades_used=m.trades_used,
        seconds=m.seconds,
    )


def _atm_implied_vol(
    req, market, valuation_date, start_today: bool = False, strike=None, horizon=None
) -> float:
    """Flat Black-Scholes on a ticker: the implied vol of the stored SVI
    smile at the script's last event and at `strike` (sticky strike; None:
    at the money, K = spot). `start_today`: the script is a library product
    started on the valuation date -- its expiry is the last date's distance
    from the first."""
    from . import product_templates, vol_smile
    from .audit.payloads import MarketInputStatus
    from .valuation import record_market_input

    if horizon is None and getattr(req, "historical_fixings", None) is not None:
        # dated (a term sheet's start, a seasoned script): its last date from
        # the valuation date, its past fixed
        past = {
            str(d): v
            for d, v in req.historical_fixings.items()
            if date.fromisoformat(str(d)) <= valuation_date
        }
        past.setdefault(valuation_date.isoformat(), [market.spot])
        parsed = qm.validate_script(
            req.script,
            valuation_date.isoformat(),
            req.day_count,
            historical_fixings=past,
            past_rights_unexercised=True,  # only the dates matter here
        )
        horizon = parsed["events"][-1]["t"] if parsed["events"] else 0.0
    if horizon is None:
        script = req.script
        if start_today:  # a day later, so that no date is past yet
            script = product_templates.start_on(
                script, valuation_date + timedelta(days=1)
            )
        parsed = qm.validate_script(script, valuation_date.isoformat(), req.day_count)
        horizon = parsed["events"][-1]["t"] if parsed["events"] else 0.0
        if start_today and parsed["events"]:
            horizon -= parsed["events"][0]["t"]
    smile = vol_smile.Smile(
        ticker=market.ticker,
        snapshot=market.valuation_date,
        spot=market.spot,
        rate=market.rate,
        dividend=market.dividend,
        slices=tuple(market.surface_slices()),
        K_grid=(),
        T_grid=(),
        sigma_loc_flat=(),
        # k measured at the forwards the slices were fitted at (#687)
        curve=getattr(market, "curve", None),
    )
    vol = smile.implied_vol(
        market.spot if strike is None else strike, max(horizon, 1e-4)
    )
    record_market_input(
        f"vol:{market.ticker}",
        "db:options.chain_snapshot",
        market.valuation_date.isoformat(),
        MarketInputStatus.OBSERVED,
        vol,
    )
    return vol


def _recommend(
    req: ScriptRequest,
    valuation_date,
    market,
    stochastic: bool,
    start_today: bool = False,
) -> Dict:
    """What 'auto' picks for the script as it is priced: a library product
    started today is read with its first date on the valuation date, fixed on
    today's spot (a strike struck there is a constant, so a European stays a
    European and is not mistaken for a forward start)."""
    spot = market.spot if market is not None else (req.spot or 1.0)
    script, fixings = _fix_past(req, req.script, valuation_date, [spot], start_today)
    return qm.recommend_script_model(
        script,
        valuation_date.isoformat(),
        req.day_count,
        market_surface=market is not None,
        stochastic=stochastic,
        historical_fixings=fixings,
    )
