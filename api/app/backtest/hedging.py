"""The hedging tab (blueprint/wp/24-backtest.md, lot B8): an option bought or
sold and delta-hedged in a simulated world, each hedge on the same paths.

One of the hedges, the `focus`, is studied further on demand: the same hedge at
several rebalancing frequencies on one set of paths (what it leaves against
what it costs), and with a second option that takes the vega away. Every result
carries the margin to add to the price of an option sold, or to take off that
of an option bought.

The world is named and given by its parameters, typed or calibrated: a Heston
world can be the one fitted to a ticker's stored option chain
(stochastic_vol.py, the same fit the pricing page uses). No object of the
`quantmodeling` wheel crosses into the engine: it receives a dictionary.

As everywhere in `backtest/`, every computation is the wheel's
(`hedging_backtest`, `fit_minimum_variance_delta`). What this module does to
the numbers: the strike as a multiple of the spot into currency, and the paths'
P&L into a histogram on common bins for the chart (a change of shape: 20 000
numbers per hedge do not travel to a browser).
"""

from __future__ import annotations

import math
import time
from datetime import date
from typing import Any, Callable, Literal, Optional

import numpy as np
import quantbacktest as qb
from pydantic import BaseModel, Field, model_validator

from ..valuation import value_hash
from . import engine
from . import schemas as s
from ..tasks import Cancelled, Task

HedgeName = Literal[
    "black_scholes_fixed",
    "black_scholes_implied",
    "skew_adjusted",
    "minimum_variance",
    "true_model",
]

LABELS: dict[str, str] = {
    "black_scholes_fixed": "Black-Scholes delta, one fixed volatility",
    "black_scholes_implied": "Black-Scholes delta at each date's implied volatility",
    "skew_adjusted": "Skew-adjusted delta",
    "minimum_variance": "Minimum-variance delta (Hull & White, 2017)",
    "true_model": "The world's own delta",
}

#: Paths at most per world: a Heston world prices the option on every path at
#: every date (about 60 s for 20 000 paths and the true model's delta on four
#: threads of the development server, twice that on production's two CPUs).
MAX_PATHS = {
    "black_scholes": 50_000,
    "merton": 10_000,
    "heston": 10_000,
    "bates": 10_000,
}
HISTOGRAM_BINS = 60
#: Rebalancings of the frequency study. Each divides the last one, whose dates
#: the paths are drawn on: every frequency sees the same market.
FREQUENCIES = (10, 25, 50, 100, 200)
#: Largest quantity of the vega-hedging option per option hedged: near expiry
#: the ratio of two vegas has no bound. The engine counts the dates it binds.
MAX_OPTION_POSITION = 10.0
_JUMPS = ("jump_intensity", "jump_mean", "jump_vol")
_HESTON = ("v0", "kappa", "theta", "xi", "rho")
#: What the engine is given for each world, besides spot, rate and dividend.
WORLD_PARAMETERS = {
    "black_scholes": ("volatility",),
    "merton": ("volatility", *_JUMPS),
    "heston": _HESTON,
    "bates": (*_HESTON, *_JUMPS),
}
WORLD_NAMES = {
    "black_scholes": "Black-Scholes",
    "merton": "Merton",
    "heston": "Heston",
    "bates": "Bates",
}


class HedgingWorld(BaseModel):
    """The market the paths follow. With `ticker`, a Heston world calibrated on
    the stored chain of that ticker (spot, dividend and the five parameters
    from the database); otherwise the parameters typed."""

    model: Literal["black_scholes", "merton", "heston", "bates"] = "heston"
    ticker: Optional[str] = Field(None, min_length=1, max_length=12)
    spot: float = Field(100.0, gt=0)
    rate: float = Field(0.04, ge=-0.05, le=0.25, description="Continuous, per year.")
    dividend_yield: float = Field(0.0, ge=0, le=0.25)
    volatility: float = Field(
        0.2,
        gt=0,
        le=2,
        description="Between jumps, in a world without Heston's variance.",
    )
    v0: float = Field(0.04, gt=0, le=4)
    kappa: float = Field(2.0, gt=0, le=50)
    theta: float = Field(0.04, gt=0, le=4)
    xi: float = Field(0.5, gt=0, le=5)
    rho: float = Field(-0.7, ge=-1, le=1)
    jump_intensity: float = Field(
        1.0, ge=0, le=50, description="Jumps per year (merton and bates)."
    )
    jump_mean: float = Field(-0.1, ge=-1.5, le=1.5, description="Mean log jump.")
    jump_vol: float = Field(
        0.1, ge=0, le=1.5, description="Standard deviation of a log jump."
    )

    @model_validator(mode="after")
    def _ticker_is_heston(self) -> "HedgingWorld":
        if self.ticker and self.model != "heston":
            raise ValueError("a world calibrated on a ticker is a Heston world")
        return self


class VegaHedge(BaseModel):
    """A second option, of the same type, held against the vega of the first."""

    strike: float = Field(1.0, ge=0.5, le=1.5, description="As a multiple of the spot.")
    maturity: float = Field(
        1.0, ge=0.05, le=4.0, description="Years; not before the hedged option's."
    )
    cost_rate: float = Field(
        0.01,
        ge=0,
        le=0.1,
        description="Cost of a trade, as a fraction of the option's price.",
    )


class HedgingRequest(BaseModel):
    world: HedgingWorld = Field(default_factory=HedgingWorld)
    strike: float = Field(1.0, ge=0.5, le=1.5, description="As a multiple of the spot.")
    maturity: float = Field(0.5, ge=0.05, le=2.0, description="Years.")
    is_call: bool = True
    hedges: list[HedgeName] = Field(
        default_factory=lambda: [
            "black_scholes_implied",
            "skew_adjusted",
            "true_model",
        ],
        min_length=1,
        max_length=5,
    )
    hedge_volatility: Optional[float] = Field(
        None,
        gt=0,
        le=2,
        description="The fixed volatility of black_scholes_fixed. Default: the "
        "world's volatility today (sqrt(v0) in a Heston world).",
    )
    rebalances: int = Field(50, ge=4, le=252)
    paths: int = Field(5_000, ge=1_000, le=50_000)
    seed: int = Field(1, ge=1)
    cost_rate: float = Field(
        0.0, ge=0, le=0.01, description="Proportional cost of each rebalancing trade."
    )
    confidence: float = Field(0.95, gt=0.5, lt=1)
    side: Literal["buyer", "seller"] = Field(
        "buyer", description="Who holds the option and hedges it."
    )
    loss_probability: float = Field(
        0.05, ge=0.01, le=0.5, description="The tail the margins are set on."
    )
    focus: Optional[HedgeName] = Field(
        None,
        description="The hedge of `frequency_study` and `vega_hedge`, one of "
        "`hedges`. Default: the first.",
    )
    frequency_study: bool = Field(
        False, description="Run the focus at several rebalancing frequencies too."
    )
    vega_hedge: Optional[VegaHedge] = None

    @model_validator(mode="after")
    def _check(self) -> "HedgingRequest":
        if len(set(self.hedges)) != len(self.hedges):
            raise ValueError("each hedge at most once")
        cap = MAX_PATHS[self.world.model]
        if self.paths > cap:
            raise ValueError(f"at most {cap:,} paths in a {self.world.model} world")
        if self.focus is not None and self.focus not in self.hedges:
            raise ValueError("the hedge studied must be one of the hedges")
        if self.vega_hedge and self.vega_hedge.maturity < self.maturity:
            raise ValueError("the second option must not expire before the first")
        return self


class Margins(BaseModel):
    """To add to the price of an option sold, or to take off that of an option
    bought: currency, at inception."""

    break_even: s.Metric
    loss_probability: s.Metric
    expected_shortfall: s.Metric


class OptionPosition(BaseModel):
    """What the second option did."""

    strike: float = Field(..., description="In currency.")
    maturity: float
    initial_quantity: float = Field(
        ..., description="Per option hedged; negative: sold."
    )
    initial_price: float
    share_costs: s.Metric
    option_costs: s.Metric
    kept_fraction: float = Field(
        ...,
        description="Share of the dates on which the vega could not be brought to "
        "zero within the largest quantity allowed.",
    )


class HedgeResult(BaseModel):
    hedge: str
    label: str
    mean: s.Metric
    standard_deviation: s.Metric
    skewness: Optional[float]
    kurtosis: Optional[float]
    quantiles: dict[str, Optional[float]]
    step_error_autocorrelation: Optional[float]
    discretisation_noise: Optional[float] = Field(
        None, description="Derman and Kamal's floor for this number of rebalancings."
    )
    gamma_integral: Optional[s.Metric] = Field(
        None,
        description="black_scholes_fixed only: the P&L's expected gamma-weighted "
        "variance term, with its error.",
    )
    explanation: dict[str, s.Metric]
    unexplained_step_deviation: Optional[float]
    option_step_deviation: Optional[float]
    uncalibrated_steps: int = Field(
        ...,
        description="Dates where the implied volatility could not be read: not an error.",
    )
    convention: str
    histogram: list[int] = Field(
        ..., description="Paths per bin of HedgingResponse.bins."
    )
    costs: s.Metric
    margins: Margins
    inception_volatility: float
    inception_vega: float = Field(..., description="Per unit of volatility.")


class FrequencyPoint(BaseModel):
    rebalances: int
    standard_deviation: s.Metric
    costs: s.Metric
    margins: Margins


class FrequencyStudy(BaseModel):
    hedge: str
    points: list[FrequencyPoint]


class VegaHedgeResult(BaseModel):
    option: OptionPosition
    result: HedgeResult = Field(..., description="The focus with the second option.")


class HedgingData(BaseModel):
    source: str
    snapshot: Optional[date] = None
    fingerprints: dict[str, str]


class HedgingResponse(BaseModel):
    world: dict[str, Any] = Field(..., description="The world handed to the engine.")
    strike: float = Field(..., description="In currency.")
    maturity: float
    is_call: bool
    premium: float
    hedges: list[HedgeResult]
    bins: list[float] = Field(
        ..., description="Common bin edges of the P&L histograms."
    )
    coefficients: Optional[dict[str, float]] = Field(
        None,
        description="The minimum-variance delta's a, b, c, fitted on another seed.",
    )
    side: Literal["buyer", "seller"] = "buyer"
    loss_probability: float = 0.05
    focus: str = Field(..., description="The hedge studied further.")
    frequency: Optional[FrequencyStudy] = None
    vega_hedge: Optional[VegaHedgeResult] = None
    data: HedgingData
    engine: s.EngineBuild
    compute_ms: float


def _world(req: HedgingRequest, today: date) -> tuple[dict[str, Any], HedgingData]:
    w = req.world
    if w.ticker:
        from .. import market_snapshot, stochastic_vol

        try:
            m = market_snapshot.local_vol_market(w.ticker.upper(), w.rate, today)
            fit = stochastic_vol.calibrate(m)
        except (
            market_snapshot.MarketDataUnavailable,
            stochastic_vol.CalibrationUnavailable,
        ) as exc:
            raise UserError(str(exc)) from exc
        world = {
            "model": "heston",
            "spot": m.spot,
            "rate": w.rate,
            "dividend_yield": m.dividend,
            **{k: float(fit.heston[k]) for k in ("v0", "kappa", "theta", "xi", "rho")},
        }
        source = f"Heston calibrated on the stored option chain of {m.ticker}"
        snapshot = m.valuation_date
    else:
        names = ("spot", "rate", "dividend_yield", *WORLD_PARAMETERS[w.model])
        world = {"model": w.model, **{k: getattr(w, k) for k in names}}
        source, snapshot = f"{WORLD_NAMES[w.model]}, parameters typed", None
    return world, HedgingData(
        source=source, snapshot=snapshot, fingerprints={"world": value_hash(world)}
    )


class UserError(ValueError):
    """A refusal to show as it is (missing data, a calibration that failed)."""

    user_facing = True


def _engine_world(world: dict[str, Any]) -> dict[str, Any]:
    """The same world in the engine's names."""
    return {("jump_deviation" if k == "jump_vol" else k): v for k, v in world.items()}


def _margins(raw: dict) -> Margins:
    return Margins(**{k: engine._metric(raw[k]) for k in Margins.model_fields})


def _hedge_result(name: str, raw: dict, edges: np.ndarray) -> HedgeResult:
    explanation = raw["explanation"]
    counts, _ = np.histogram(raw["pnl"], bins=edges)
    return HedgeResult(
        hedge=name,
        label=LABELS[name],
        mean=engine._metric(raw["mean"]),
        standard_deviation=engine._metric(raw["standard_deviation"]),
        skewness=engine._number(raw["skewness"]),
        kurtosis=engine._number(raw["kurtosis"]),
        quantiles={k: engine._number(v) for k, v in raw["quantiles"].items()},
        step_error_autocorrelation=engine._number(raw["step_error_autocorrelation"]),
        discretisation_noise=engine._number(raw["discretisation_noise"]),
        gamma_integral=engine._metric(raw["gamma_integral"]),
        explanation={
            k: engine._metric(v) for k, v in explanation.items() if isinstance(v, dict)
        },
        unexplained_step_deviation=engine._number(
            explanation.get("unexplained_step_deviation")
        ),
        option_step_deviation=engine._number(explanation.get("option_step_deviation")),
        uncalibrated_steps=int(raw["uncalibrated_steps"]),
        convention=raw["convention"],
        histogram=[int(c) for c in counts],
        costs=engine._metric(raw["costs"]),
        margins=_margins(raw["margins"]),
        inception_volatility=float(raw["inception_volatility"]),
        inception_vega=float(raw["inception_vega"]),
    )


def _vega_hedge(
    focus: str, second: dict, raw: dict, edges: np.ndarray
) -> VegaHedgeResult:
    held = raw["option_hedge"]
    return VegaHedgeResult(
        option=OptionPosition(
            strike=second["strike"],
            maturity=second["maturity"],
            initial_quantity=float(held["initial_quantities"][0]),
            initial_price=float(held["initial_prices"][0]),
            share_costs=engine._metric(held["share_costs"]),
            option_costs=engine._metric(held["option_costs"]),
            kept_fraction=float(held["kept_fraction"]),
        ),
        result=_hedge_result(focus, raw, edges),
    )


def run_hedging(req: HedgingRequest, task: Optional[Task] = None) -> HedgingResponse:
    """The run, a pure function of its request (the seeds are in it). With a
    task, progress is reported to it and its cancellation stops the engine."""
    started = time.perf_counter()
    report = task.report if task is not None else (lambda *_a, **_k: False)
    report(0.0, "Reading the world")
    world, data = _world(req, date.today())
    strike = req.strike * world["spot"]
    focus = req.focus or req.hedges[0]
    fits = "minimum_variance" in req.hedges
    steps = (
        int(fits)
        + len(req.hedges)
        + (len(FREQUENCIES) if req.frequency_study else 0)
        + (1 if req.vega_hedge else 0)
    )
    done = {"i": 0}
    common = dict(
        strike=strike,
        maturity=req.maturity,
        paths=req.paths,
        is_call=req.is_call,
        threads=engine.THREADS,
    )
    coefficients: Optional[dict] = None

    def call(function: Callable[..., dict], label: str, **kwargs: Any) -> dict:
        i = done["i"]
        result = function(
            _engine_world(world),
            progress=lambda fraction: report((i + float(fraction)) / steps, label),
            cancel=lambda: bool(task and task.cancel_requested),
            **common,
            **kwargs,
        )
        done["i"] += 1
        return result

    def hedged(name: str, label: str, **kwargs: Any) -> dict:
        if name == "black_scholes_fixed":
            kwargs["hedge_volatility"] = req.hedge_volatility or (
                world["volatility"] if "volatility" in world else math.sqrt(world["v0"])
            )
        if name == "minimum_variance":
            kwargs["coefficients"] = coefficients
        return call(
            qb.hedging_backtest,
            label,
            hedge=name,
            seed=req.seed,  # every hedge on the same paths
            cost_rate=req.cost_rate,
            confidence=req.confidence,
            side=req.side,
            loss_probability=req.loss_probability,
            **{"rebalances": req.rebalances, **kwargs},
        )

    raws: dict[str, dict] = {}
    frequency: dict[int, dict] = {}
    with_option: Optional[dict] = None
    try:
        if fits:
            # Fitted on another seed than the hedges are measured on
            # (contract §5): in-sample it would flatter itself.
            coefficients = call(
                qb.fit_minimum_variance_delta,
                "Fitting the minimum-variance delta on another seed",
                seed=req.seed + 1_000_003,
                rebalances=req.rebalances,
            )
        for name in req.hedges:
            raws[name] = hedged(name, f"Hedging with: {LABELS[name].lower()}")
        if req.vega_hedge:
            v = req.vega_hedge
            second = {
                "strike": v.strike * world["spot"],
                "maturity": v.maturity,
                "is_call": req.is_call,
            }
            with_option = hedged(
                focus,
                "Hedging the vega with a second option",
                hedging_options=[second],
                neutralize=["vega"],
                max_option_position=MAX_OPTION_POSITION,
                option_cost_rate=v.cost_rate,
            )
        if req.frequency_study:
            for n in FREQUENCIES:
                frequency[n] = hedged(
                    focus,
                    f"Rebalancing {n} times",
                    rebalances=n,
                    path_steps=FREQUENCIES[-1],
                )
    except qb.Cancelled as exc:
        raise Cancelled() from exc
    except qb.Error as exc:
        raise UserError(str(exc)) from exc

    # Common bins: from the lowest 0.5 % to the highest 99.5 % point of the hedges.
    drawn = [*raws.values(), *([with_option] if with_option else [])]
    lows = [float(np.percentile(r["pnl"], 0.5)) for r in drawn]
    highs = [float(np.percentile(r["pnl"], 99.5)) for r in drawn]
    lo, hi = min(lows), max(highs)
    if not hi > lo:
        lo, hi = lo - 1.0, hi + 1.0
    edges = np.linspace(lo, hi, HISTOGRAM_BINS + 1)
    return HedgingResponse(
        world=world,
        strike=strike,
        maturity=req.maturity,
        is_call=req.is_call,
        premium=float(raws[focus]["premium"]),
        hedges=[_hedge_result(n, raws[n], edges) for n in req.hedges],
        bins=[float(e) for e in edges],
        coefficients=(
            # The engine also returns the option type they were fitted on
            # (is_call, already in this response): not a coefficient.
            {k: float(coefficients[k]) for k in ("a", "b", "c")}
            if coefficients
            else None
        ),
        side=req.side,
        loss_probability=req.loss_probability,
        focus=focus,
        frequency=(
            FrequencyStudy(
                hedge=focus,
                points=[
                    FrequencyPoint(
                        rebalances=n,
                        standard_deviation=engine._metric(raw["standard_deviation"]),
                        costs=engine._metric(raw["costs"]),
                        margins=_margins(raw["margins"]),
                    )
                    for n, raw in frequency.items()
                ],
            )
            if frequency
            else None
        ),
        vega_hedge=(
            _vega_hedge(focus, second, with_option, edges) if with_option else None
        ),
        data=data,
        engine=engine.build(),
        compute_ms=(time.perf_counter() - started) * 1e3,
    )
