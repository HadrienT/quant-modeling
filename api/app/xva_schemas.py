"""Request and response models of the xVA endpoint (the xva package). Rates, spreads
and vols are decimals; times in years; money in the portfolio's currency, with
the cash-flow sign convention: a cost to the bank is negative."""

from __future__ import annotations

from datetime import date
from typing import Annotated, Dict, List, Literal, Optional

from pydantic import BaseModel, ConfigDict, Field

from .schemas import MethodologySection

Rating = Literal["AAA", "AA", "A", "BBB", "BB", "B", "CCC"]
PortfolioId = Literal[
    "single_swap",
    "bought_swaption",
    "sold_swaption",
    "directional",
    "balanced",
    "bermudan",
    "cancellable",
    "scripted_swap",
    "fx_forward",
    "cross_currency",
    "cross_currency_floating",
    "cross_currency_resets",
    "two_currencies",
    "custom",
    # A netting set of a portfolio's ledger (portfolio_xva.py): not one of
    # the teaching portfolios, and not offered among them.
    "ledger",
]

# ── Request ──────────────────────────────────────────────────────────────────


class CsaInput(BaseModel):
    """Terms of the collateral agreement. Thresholds and the minimum transfer
    amount are in currency units."""

    threshold_counterparty: float = Field(default=0.0, ge=0)
    threshold_bank: float = Field(default=0.0, ge=0)
    minimum_transfer_amount: float = Field(default=0.0, ge=0)
    margin_period_of_risk_days: int = Field(
        default=10, ge=1, le=60, description="Business days"
    )
    cashflows: Literal["paid", "withheld", "only_bank_pays"] = "paid"
    initial_margin: bool = Field(
        default=False,
        description="Both parties also post initial margin, as the margin rules "
        "for non-cleared derivatives require: projected by regression, 99 % of "
        "the move over the margin period of risk",
    )
    initial_margin_model: Literal["auto", "simm", "regression"] = Field(
        default="auto",
        description="simm: ISDA SIMM from the sensitivities of each scenario "
        "(swaps, European and Bermudan swaptions, scripts). regression: a model of the "
        "margin, fitted on the simulated values. auto: the "
        "regression when a trade is a script, SIMM otherwise",
    )
    initial_margin_today: Optional[float] = Field(
        default=None,
        gt=0,
        description="The initial margin actually computed today (a SIMM amount): "
        "the projected profile is scaled to start from it, the margin received and "
        "the margin posted alike",
    )
    collateral_rate_spread: float = Field(
        default=0.0,
        ge=-0.05,
        le=0.05,
        description="What the agreement pays on cash collateral, over the rate "
        "the trades are discounted at; 0 for a CSA paying the overnight rate",
    )


class HistoricalInput(BaseModel):
    """The real-world dynamics of the short rate, dr = a (θ − r) dt + σ dW.
    Any field left out takes the value estimated on the stored history."""

    mean_reversion: Optional[float] = Field(default=None, gt=0, le=5)
    long_run_rate: Optional[float] = Field(default=None, ge=-0.02, le=0.2)
    sigma: Optional[float] = Field(default=None, gt=0, le=0.05)
    #: With two currencies (#154 M2): the three above are the dollar rate's,
    #: these are the euro rate's and the exchange rate's, dS/S = μ dt + σ dW.
    foreign_mean_reversion: Optional[float] = Field(default=None, gt=0, le=5)
    foreign_long_run_rate: Optional[float] = Field(default=None, ge=-0.02, le=0.2)
    foreign_sigma: Optional[float] = Field(default=None, gt=0, le=0.05)
    fx_drift: Optional[float] = Field(
        default=None,
        ge=-0.2,
        le=0.2,
        description="Expected relative change of the exchange rate per year. Left "
        "out it is 0, not the estimate, which a sample determines poorly",
    )
    fx_volatility: Optional[float] = Field(default=None, gt=0, le=1)


Sector = Literal[
    "sovereign",
    "local_government",
    "financial",
    "basic_materials_energy_industrials",
    "consumer_transport_administrative",
    "technology_telecommunications",
    "health_care_utilities_professional",
    "other",
]


class ScriptTradeInput(BaseModel):
    """A trade written in the payoff language of the Scripting page, on
    interest rates only: its events are dated, read the curve with df(DATE)
    and pay with `pays`."""

    script: str = Field(min_length=1, max_length=4000)
    quantity: float = Field(
        default=1.0, ge=-1000, le=1000, description="Negative for the other side"
    )
    label: str = Field(default="Scripted trade", min_length=1, max_length=80)


class StressedCalibrationInput(BaseModel):
    """The stressed calibration of the internal models method (CRE53.7): the
    capital is then the larger of the one under the current volatility of the
    interest rate and the one under this one."""

    sigma: Optional[float] = Field(
        default=None,
        gt=0,
        le=0.05,
        description="Hull-White volatility of the stress period, absolute and "
        "per square root of a year; unset takes the realised volatility of the "
        "most volatile three years on record during which credit spreads were "
        "above their average",
    )


FutureEad = Literal["expected_profile", "path_by_path"]


class CapitalInput(BaseModel):
    """What the regulatory capital of the netting set depends on, besides its
    exposure, and what that capital costs."""

    cost_of_capital: float = Field(
        default=0.10,
        ge=0,
        le=0.5,
        description="Return required on the capital held, a year",
    )
    sector: Sector = Field(
        default="other", description="The counterparty's sector, for BA-CVA"
    )
    method: Literal["auto", "sa_ccr", "internal_model"] = Field(
        default="auto",
        description="How the exposure at default is measured. sa_ccr: the "
        "standardised approach, from a supervisory description of each trade. "
        "internal_model: 1.4 × the Effective EPE of the simulation, which needs "
        "no description. auto: sa_ccr unless a trade is a script, which has none",
    )
    stressed: Optional[StressedCalibrationInput] = Field(
        default=None,
        description="Internal models method only: also compute the capital under "
        "a stressed calibration and hold the larger (CRE53.7). None, the "
        "default, does not",
    )
    future_ead: FutureEad = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: "expected_profile",
        description="Internal models method only: the exposure at default of a "
        "future date. expected_profile, the default: the Effective EPE of the "
        "profile expected today, the same in every scenario. path_by_path: the "
        "one the bank would compute then, from where each scenario is, by "
        "regression",
    )
    pd: Optional[float] = Field(
        default=None,
        gt=0,
        lt=1,
        description="One-year probability of default for the IRB formula; unset "
        "takes the historical default rate of the counterparty's rating",
    )
    lgd: Optional[float] = Field(
        default=None,
        ge=0,
        le=1,
        description="Regulatory loss given default; unset takes the foundation "
        "approach's 45 % for a financial counterparty, 40 % otherwise",
    )
    leverage_ratio: Optional[float] = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: None,
        gt=0,
        le=0.2,
        description="Also compute the Tier 1 capital under the leverage ratio and "
        "its cost, in `capital.leverage`, for this minimum ratio, buffers included "
        "(0.03 in the Basel text, LEV20.7). With sa_ccr alone. No other figure "
        "moves; None, the default, does not",
    )


#: The version of the ISDA SIMM methodology used when a request names none:
#: the library's default (`qm.simm_versions()`, checked by a test).
DEFAULT_SIMM_VERSION = "2.8+2512"


VOLATILITY_TERM_STRUCTURE_DESCRIPTION = (
    "For a netting set with euros or shares: the volatility of the exchange rate "
    "and of each share changes with time, one per period, so that the simulation "
    "reprices the at-the-money option of every expiry traded (for a share, the "
    "smile at the calibration option's distance from the forward). False, the "
    "default: one volatility, that of the longest option"
)


EURO_TWO_CURVES_DESCRIPTION = (
    "For a netting set with euros: €STR swaps give the curve that discounts euros "
    "and Euribor swaps the one that sets the floating coupons. False, the default: "
    "the Euribor curve does both. The sensitivities refuse it when there are euros"
)


ISSUER_DESCRIPTION = (
    "A named issuer, whose credit curve is then built from its traded CDS (keys: "
    "`ISSUERS` in xva/issuers.py), its rating keeping the regulatory parameters. "
    "Refused unless the server turned these curves on. None: the curve of the "
    "rating"
)


WRONG_WAY_RATES_DESCRIPTION = (
    "Wrong-way risk through the level of dollar rates: the counterparty's hazard rate "
    "is multiplied by exp(this × change of the 5-year zero rate in percentage "
    "points). 0 is independence; 0.5 means the hazard rises by about 65 % when "
    "rates rise by one point, a name that suffers when they do: wrong-way for a "
    "payer swap, right-way for a receiver. It adds to wrong_way_risk and reaches "
    "the same figures. Not together with jump_at_default"
)


class XvaRequest(BaseModel):
    portfolio: PortfolioId = "single_swap"
    counterparty_rating: Rating = "BBB"
    own_rating: Rating = "A"
    counterparty_issuer: Optional[str] = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: None,
        description=ISSUER_DESCRIPTION,
    )
    own_issuer: Optional[str] = Field(
        default_factory=lambda: None, description=ISSUER_DESCRIPTION
    )
    recovery: float = Field(default=0.4, ge=0.0, le=0.9)
    csa: Optional[CsaInput] = Field(
        default=None, description="None for an uncollateralised netting set"
    )
    borrowing_spread: float = Field(default=0.0, ge=0, le=0.1)
    lending_spread: float = Field(default=0.0, ge=0, le=0.1)
    capital: CapitalInput = Field(default_factory=lambda: CapitalInput())
    scripts: List[ScriptTradeInput] = Field(
        default_factory=list,
        max_length=3,
        description="Scripted trades added to the portfolio's; with the "
        "portfolio `custom` they are the whole netting set",
    )
    wrong_way_risk: float = Field(
        default=0.0,
        ge=-30.0,
        le=30.0,
        description="Wrong-way risk (Hull & White 2012): the counterparty's hazard "
        "rate is multiplied by exp(this × change of the netting set's value / 10 M). "
        "0 is independence, > 0 wrong-way, < 0 right-way; 10 means the hazard "
        "rises by about 65 % when the value rises by 5 % of the reference notional",
    )
    wrong_way_rates: float = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: 0.0,
        ge=-1.5,
        le=1.5,
        description=WRONG_WAY_RATES_DESCRIPTION,
    )
    jump_at_default: Dict[str, Annotated[float, Field(ge=-0.95, le=2.0)]] = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=dict,
        description="Wrong-way risk by a jump, for a netting set with euros or "
        "shares: what the counterparty's default does to the euro ('EUR') or to a "
        "share (its ticker), as a relative move, right after the last margin call. "
        "-0.2: it loses 20 %. A scenario, not an estimate; empty for none, what is "
        "left out does not move. Not together with wrong_way_risk or wrong_way_rates",
    )
    volatility_term_structure: bool = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: False,
        description=VOLATILITY_TERM_STRUCTURE_DESCRIPTION,
    )
    euro_two_curves: bool = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: False,
        description=EURO_TWO_CURVES_DESCRIPTION,
    )
    wrong_way_everywhere: bool = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: False,
        description="Also compute every adjustment -- funding, margin, capital, "
        "the unilateral CVA -- under the scenario of wrong_way_risk, "
        "wrong_way_rates or jump_at_default, in `adjustments.wrong_way`. No other figure moves. "
        "Not with a stressed calibration of the capital's exposure model",
    )
    funding_detail: bool = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: False,
        description="Also compute the funding adjustments on the collateral called "
        "on the day's value, and the FVA of a desk that funds it as well, in "
        "`adjustments.funding`. No other figure moves",
    )
    own_wrong_way_risk: float = Field(
        default_factory=lambda: 0.0,
        ge=-30.0,
        le=30.0,
        description="The same as wrong_way_risk for the bank's own default, seen "
        "from the counterparty: > 0, the bank defaults more often where it owes. "
        "Read by `adjustments.wrong_way` alone: needs wrong_way_everywhere, and "
        "no jump_at_default",
    )
    historical: HistoricalInput = Field(default_factory=HistoricalInput)
    paths: int = Field(default=10000, ge=1000, le=50000)
    seed: int = Field(default=42, ge=0, le=2**31 - 1)
    pfe_confidence: float = Field(default=0.95, gt=0.5, lt=1.0)
    device: Literal["auto", "cpu", "gpu"] = Field(
        default="auto",
        description="Where the paths are valued. auto: the GPU when the server "
        "has one, no trade is a script and the margin is not SIMM to market "
        "rates or with a Bermudan, the CPU otherwise; the "
        "response says which and why. gpu refuses to fall back",
    )
    simm_version: Literal["2.8+2512", "2.9+2606"] = Field(
        # A factory, so that the generated client may leave the field out: the
        # site follows the server's default instead of holding its own.
        default_factory=lambda: DEFAULT_SIMM_VERSION,
        description="Version of the ISDA SIMM methodology, when the initial "
        "margin is SIMM: its parameters, recalibrated by ISDA. The current "
        "default when left out; the response names it",
    )
    simm_rates: Literal["zero", "market"] = Field(
        default="market",
        description="The rates SIMM's delta is a sensitivity to: the cash and par "
        "swap rates the curve is built from, as the methodology asks (on the CPU), "
        "or its zero rates. Read when the initial margin is SIMM",
    )


# ── Response ─────────────────────────────────────────────────────────────────


class XvaTrade(BaseModel):
    description: str
    kind: Literal[
        "swap",
        "swaption",
        "bermudan",
        "script",
        "fx_forward",
        "cross_currency_swap",
        "cross_currency_basis_swap",
        "equity_option",
        "american_option",
        "equity_digital",
        "equity_script",
        "cashflow",
    ]
    currency: str = Field(
        description="The currency of the notional: the trade's own for a rate "
        "trade, the foreign one for an FX trade"
    )
    quantity: float = Field(description="-1 for a sold option")
    underlying: Optional[str] = Field(
        default=None, description="The share an equity option is on"
    )
    exercise_times: Optional[List[float]] = Field(
        default=None,
        description="Years to each exercise date of an American option that has "
        "its own dates; none when it is exercisable on any day, taken on the "
        "dates of the simulation",
    )
    #: The terms of a swap or a swaption; a script has only its text.
    payer: Optional[bool]
    notional: Optional[float]
    fixed_rate: Optional[float] = Field(
        description="The fixed rate of a swap; the delivery rate of an FX forward, "
        "in domestic units per foreign unit; the domestic coupon of a "
        "cross-currency swap"
    )
    foreign_rate: Optional[float] = Field(
        default=None, description="The foreign coupon of a cross-currency swap"
    )
    foreign_spread: Optional[float] = Field(
        default=None,
        description="The basis of a floating cross-currency swap: the spread over "
        "the foreign floating rate",
    )
    resets: Optional[bool] = Field(
        default=None,
        description="Of a floating cross-currency swap: true when its domestic "
        "notional is set back to the value of the foreign one every period",
    )
    start: Optional[float] = Field(
        description="Start of a swap, expiry of a swaption, first exercise date "
        "of a Bermudan (then exercisable each year)"
    )
    tenor: Optional[float]
    script: Optional[str] = Field(description="The text of a scripted trade")
    fixings: Optional[Dict[str, float]] = Field(
        default=None,
        description="The closes a script on a share has already read, by date",
    )
    maturity: float = Field(description="Years to the trade's last payment")
    value_today: float
    value_today_error: Optional[float] = Field(
        description="Monte-Carlo standard error of the value today of a scripted "
        "trade or of an American option, which are simulated; none for a value in "
        "closed form or on a lattice"
    )
    standalone_cva: float
    incremental_cva: float
    marginal_cva: Optional[float] = Field(
        description="Euler share of the CVA (under wrong-way risk, with each "
        "scenario's default probability held); none under a CSA"
    )
    standalone_cva_error: float = Field(
        description="Monte-Carlo standard error of the stand-alone CVA, path by path"
    )
    incremental_cva_error: float = Field(
        description="Monte-Carlo standard error of the incremental CVA: that of "
        "the paired difference path by path, not of two independent estimates"
    )
    marginal_cva_error: Optional[float] = Field(
        description="Monte-Carlo standard error of the marginal CVA; none when "
        "it is none"
    )


class Estimate(BaseModel):
    value: float
    error: float = Field(description="Monte-Carlo standard error")


class ExposureProfileOut(BaseModel):
    times: List[float]
    ee: List[float]
    ene: List[float]
    pfe: List[float]
    epe: float
    eepe: float
    epe_error: float = Field(
        description="Monte-Carlo standard error of the EPE, by batch means"
    )
    eepe_error: float = Field(
        description="Monte-Carlo standard error of the Effective EPE, by batch means"
    )
    pfe_error: List[float] = Field(
        description="Standard error of the PFE at each date, from the order "
        "statistics around the quantile"
    )

    quantile_levels: List[float] = Field(
        description="Levels of the quantiles of the netting set's value"
    )
    value_quantiles: List[List[float]] = Field(
        description="value_quantiles[k][i]: the quantile quantile_levels[k] of "
        "the value at times[i] — the distribution the profiles summarise"
    )


class PricingExposure(ExposureProfileOut):
    """Risk-neutral scenarios: what the adjustments integrate."""

    discounted_ee: List[float]
    discounted_ene: List[float]
    discounted_ee_error: List[float]


class WrongWayAdjustments(BaseModel):
    """Every adjustment under the request's scenario of wrong-way risk. With a
    hazard that follows the value or rates, each scenario's own survival weighs its
    costs, in place of the market's; with a jump at default the costs are read
    while the counterparty is alive and the CVAs after the jump."""

    cva: Estimate = Field(
        description="`adjustments.cva`, unless own_wrong_way_risk is set"
    )
    dva: Estimate
    cva_unilateral: Estimate
    fca: Estimate
    fba: Estimate
    fva: Estimate = Field(description="FCA + FBA")
    colva: Estimate
    mva: Estimate
    kva: Estimate


class FundingDetail(BaseModel):
    """Funding on the collateral called on the day's value: the lag of the
    margin period of risk is that of a default, not of funding."""

    fca: Estimate
    fba: Estimate
    fva: Estimate = Field(description="FCA + FBA")
    fva_recursive: Estimate = Field(
        description="The FVA when the desk funds the value adjusted for the FVA "
        "itself: not linear once the borrowing and lending spreads differ"
    )


class Adjustments(BaseModel):
    cva: Estimate
    dva: Estimate
    cva_independent: Estimate = Field(
        description="CVA with the counterparty's default independent of the "
        "exposure; equal to cva unless wrong_way_risk, wrong_way_rates or "
        "jump_at_default is set"
    )
    dva_independent: Estimate
    cva_unilateral: float
    cva_unilateral_error: float = Field(
        description="Monte-Carlo standard error of the unilateral CVA, path by path"
    )
    fca: float
    fba: float
    colva: float = Field(description="Rate paid on the collateral; 0 without a CSA")
    mva: float = Field(description="Funding of the initial margin posted")
    kva: float = Field(description="Cost of the regulatory capital held")
    fca_error: float = Field(
        description="Monte-Carlo standard error of the FCA, path by path"
    )
    fba_error: float
    fva_error: float = Field(
        description="Standard error of FCA + FBA: less than the sum of the two, "
        "which come from opposite scenarios"
    )
    colva_error: float
    mva_error: float = Field(
        description="Standard error of the MVA, with the noise of the regression "
        "that fitted the margin model"
    )
    kva_error: float = Field(
        description="Standard error of the KVA, by batch means: the capital is "
        "not an average over paths"
    )
    cva_rule_of_thumb: float = Field(description="−spread × EPE × T")
    funding: Optional[FundingDetail] = Field(
        default=None, description="When the request asks for funding_detail"
    )
    wrong_way: Optional[WrongWayAdjustments] = Field(
        default=None,
        description="Every adjustment under the scenario, when the request asks "
        "for wrong_way_everywhere: to be read beside the figures above, of which "
        "only the CVA, the DVA and the trades' CVA hold the scenario",
    )


class SimmToday(BaseModel):
    """Today's ISDA SIMM of the netting set, by margin type: the margin
    received, and the margin posted, which is the SIMM of the opposite
    sensitivities (the counterparty's own calculation). Delta and vega are the
    same both ways, curvature is not."""

    delta: float
    vega: float
    curvature: float = Field(description="Of the margin received")
    total: float = Field(description="Margin received")
    curvature_posted: float = Field(description="Of the margin posted")
    total_posted: float = Field(description="Margin posted")
    version: str = Field(description="Version of the ISDA SIMM methodology")
    rates: Literal["zero", "market"] = Field(
        description="The rates the delta is a sensitivity to"
    )


class InitialMarginOut(BaseModel):
    """The initial margins on the dates of the exposure: the one received from
    the counterparty (CVA and KVA are under it) and the one posted to it (DVA is
    under it, the MVA is its cost). They differ when the margin is SIMM and the
    netting set holds options."""

    today: float = Field(description="Margin received today")
    posted_today: float = Field(description="Margin posted today")
    times: List[float]
    expected: List[float] = Field(description="E[IM(t)], margin received")
    expected_posted: List[float] = Field(description="E[IM(t)], margin posted")
    expected_posted_error: List[float] = Field(
        description="Monte-Carlo standard error of expected_posted, as expected_error"
    )
    expected_error: List[float] = Field(
        description="Monte-Carlo standard error of E[IM(t)] at each date. Under "
        "the regression model it holds the regression's own noise (the delta "
        "method on the fitted coefficients)"
    )
    requested: Literal["auto", "simm", "regression"]
    model: Literal["simm", "regression"] = Field(
        description="What the margin of each scenario is computed with"
    )
    reason: str = Field(description="Why this model, in plain terms")
    simm_today: Optional[SimmToday] = Field(
        description="Today's SIMM, when the margin is SIMM"
    )


class StressWindow(BaseModel):
    """The three years the stressed volatility was estimated on."""

    series: str
    start: date
    end: date
    observations: int
    spread_series: str = Field(description="What says that credit was stressed")
    average_spread: float = Field(description="Over the window, a decimal")
    long_run_spread: float = Field(description="Over the whole history, a decimal")
    history_start: date
    recent_sigma: float = Field(
        description="Volatility of the same series over the latest three years: "
        "what the stressed one compares with, both being realised"
    )


class StressedCapitalOut(BaseModel):
    """Capital under the current and the stressed calibration, side by side."""

    sigma: float = Field(description="Stressed Hull-White volatility")
    sigma_source: Literal["historical", "entered"]
    sigma_reason: str = Field(description="Where it comes from, in plain terms")
    current_sigma: float
    mean_reversion: float = Field(description="The same under both calibrations")
    window: Optional[StressWindow] = Field(
        description="None when the request gave the volatility"
    )
    retained_today: Literal["current", "stressed"]
    stressed_dates: List[bool] = Field(
        description="Whether each date's capital is the stressed calibration's"
    )
    ead_today_current: float
    ead_today_stressed: float
    default_capital_today_current: float
    default_capital_today_stressed: float
    kva_current: Estimate = Field(description="KVA under the current calibration alone")
    kva_stressed: Estimate = Field(
        description="KVA under the stressed calibration alone"
    )


class LeverageOut(BaseModel):
    """The netting set under the leverage ratio (Basel framework, LEV30.14 to
    30.25). An alternative to the risk-based capital, not an addition to it: the
    bank holds the larger of the two, for all its business."""

    ratio: float
    exposure_today: float = Field(
        description="1.4 × (value less the cash variation margin, floored at zero, "
        "+ the SA-CCR add-on with a multiplier of one)"
    )
    tier1_today: float
    risk_based_tier1_today: float = Field(
        description="What it is compared with: the Tier 1 part, 6/8, of the default "
        "risk and CVA capital today"
    )
    times: List[float]
    expected_exposure: List[float]
    expected_exposure_error: List[float]
    cost: Estimate = Field(
        description="Cost of that Tier 1 over the life of the netting set, for a "
        "bank bound by its leverage ratio"
    )
    risk_based_cost: Estimate = Field(
        description="6/8 of the KVA: the same for a bank bound by its risk-weighted "
        "assets"
    )


class CapitalOut(BaseModel):
    """Regulatory capital of the netting set: today's, and projected."""

    method: Literal["sa_ccr", "internal_model"] = Field(
        description="How the exposure at default is measured"
    )
    method_reason: str = Field(description="Why this method, in plain terms")
    ead_today: float = Field(description="Exposure at default")
    default_capital_today: float = Field(description="IRB capital on that EAD")
    cva_capital_today: float = Field(description="BA-CVA capital on that EAD")
    times: List[float]
    expected_ead: List[float]
    expected_ead_error: List[float] = Field(
        description="Monte-Carlo standard error of E[EAD(t)] at each date: path "
        "by path under SA-CCR, by batch means under the internal models method"
    )
    discounted_capital: List[float] = Field(
        description="E[D(t) K(t)], both charges: what KVA integrates"
    )
    pd: float = Field(description="After the regulatory floor of 0.05 %")
    pd_source: Literal["historical", "entered"] = Field(
        description="historical: the default rate of the rating; entered: the "
        "request's own"
    )
    pd_reason: str = Field(description="Where the PD comes from, in plain terms")
    lgd: float
    sector: str
    investment_grade: bool
    margined: bool = Field(description="The netting set is under a margin agreement")
    cost_of_capital: float
    future_ead: Optional[FutureEad] = Field(
        default=None,
        description="How the EAD of a future date was taken; None under SA-CCR, "
        "whose EAD is path by path",
    )
    kva_expected_profile: Optional[Estimate] = Field(
        default=None,
        description="With future_ead path_by_path: the KVA the expected profile gives",
    )
    kva_dispersion: Optional[Estimate] = Field(
        default=None,
        description="With future_ead path_by_path: what the dispersion of the "
        "future capital adds to the KVA, with the error of the paired difference",
    )
    stressed: Optional[StressedCapitalOut] = Field(
        default=None,
        description="Both calibrations, when a stressed one was asked for",
    )
    leverage: Optional[LeverageOut] = Field(
        default=None, description="When the request gives a leverage_ratio"
    )


class CdsQuoteOut(BaseModel):
    maturity: date
    spread: float = Field(description="Median quoted spread of the trades")
    trades: int
    last_trade: date


class CreditInput(BaseModel):
    """The credit curve of one party: one hazard rate from its rating's spread,
    or, for a named issuer, a curve from its traded CDS."""

    rating: str
    spread: float = Field(description="Par spread of a five-year CDS")
    hazard: float = Field(
        description="Mean hazard rate over five years; at every date for a rating"
    )
    as_of: date
    source: Literal["rating", "cds"] = "rating"
    issuer: Optional[str] = None
    not_cds: Optional[str] = Field(
        default=None,
        description="Why a named issuer is given its rating's spread",
    )
    times: Optional[List[float]] = Field(
        default=None,
        description="With source cds: the end, in years, of each period of the "
        "piecewise-constant hazard rate. The last one, a hundred years, is the rate "
        "held after the last quote: the mean up to there",
    )
    hazards: Optional[List[float]] = None
    quotes: List[CdsQuoteOut] = Field(default_factory=list)


class HullWhiteInput(BaseModel):
    mean_reversion: float
    sigma: float
    rmse_bp: float
    vol_points: int
    swaption_trades: int


class HistoricalDynamics(BaseModel):
    mean_reversion: float
    long_run_rate: float
    sigma: float
    #: The estimate on the stored series, whatever the request overrode.
    estimated_mean_reversion: Optional[float]
    estimated_long_run_rate: Optional[float]
    estimated_sigma: float
    mean_reversion_std_error: Optional[float]
    long_run_rate_std_error: Optional[float]
    series: str
    since: date
    observations: int
    overridden: List[str]


class HistoricalRate(BaseModel):
    """One of the two short rates of a netting set in two currencies."""

    currency: str
    series: str
    mean_reversion: float = Field(
        description="0 for a random walk from today's rate: the history shows no "
        "mean reversion"
    )
    long_run_rate: Optional[float] = Field(description="None for a random walk")
    sigma: float
    #: The joint estimate, whatever the request overrode; None when the history
    #: shows no mean reversion.
    estimated_mean_reversion: Optional[float]
    estimated_long_run_rate: Optional[float]
    estimated_sigma: float
    mean_reversion_std_error: Optional[float]
    long_run_rate_std_error: Optional[float]
    sigma_std_error: float


class HistoricalCurrencies(BaseModel):
    """The real-world dynamics of the two short rates and of the exchange rate,
    estimated together on weekly observations."""

    domestic: HistoricalRate
    foreign: HistoricalRate
    fx_drift: float = Field(
        description="Expected relative change per year: 0 unless the request sets it"
    )
    estimated_fx_drift: float
    fx_drift_std_error: float
    fx_volatility: float
    estimated_fx_volatility: float
    fx_volatility_std_error: float
    correlation_rates: float
    correlation_domestic_fx: float
    correlation_foreign_fx: float
    since: date
    until: date
    observations: int
    overridden: List[str]


class HistoricalDefaultRate(BaseModel):
    """The default rate of a rating category on record: the average of the
    yearly rates the agency reported to ESMA (CEREP)."""

    agency: str
    rating: str
    first_year: int
    last_year: int
    years: int
    defaults: int = Field(description="Defaults of the category over those years")
    rate: float = Field(description="Average one-year default rate, a decimal")


class CorrelationEstimate(BaseModel):
    value: float
    low: float = Field(description="Lower bound of the 95 % confidence interval")
    high: float
    weeks: int = Field(description="Weekly changes the estimate rests on")


class FxVolatilityPoint(BaseModel):
    expiry: float
    market: float = Field(
        description="Median at-the-money volatility of the straddles traded"
    )
    low: float = Field(description="Lower quartile")
    high: float
    straddles: int
    model: float = Field(
        description="Black volatility of the model at this expiry: the market's "
        "at the calibration expiry only"
    )


class SpotVolatilityPoint(BaseModel):
    """One expiry the volatility of a spot was fitted to."""

    expiry: float
    strike: Optional[float] = Field(
        description="Of the option read on the smile of a share; None at the money"
    )
    market: float = Field(description="Black volatility of the market")
    model: float = Field(
        description="Black volatility of the model: the market's unless left out"
    )
    spot_volatility: Optional[float] = Field(
        description="The model's volatility of the spot over the period that ends "
        "here; None for an expiry left out"
    )
    lowest: Optional[float] = Field(
        description="For an expiry left out: the lowest market volatility the "
        "expiries before it allowed"
    )


class ForeignMarket(BaseModel):
    """The second currency of a two-currency netting set (lot X10)."""

    currency: str
    curve_as_of: date
    curve_label: str
    discount_curve_label: Optional[str] = Field(
        default=None,
        description="The curve that discounts, with `euro_two_curves`; none when "
        "the curve of `curve_label` does both",
    )
    hull_white: HullWhiteInput
    spot: float = Field(description="Domestic units per unit of foreign currency")
    spot_as_of: date
    spot_volatility: float = Field(
        description="The model's volatility of the spot, calibrated on the "
        "straddles of `calibration_expiry`; with `volatility_term_structure`, "
        "its average to that expiry"
    )
    calibration_expiry: float
    fx_volatilities: List[FxVolatilityPoint]
    volatility_term_structure: List[SpotVolatilityPoint] = Field(
        default_factory=list, description="Empty unless the request asks for it"
    )
    fx_window_start: date
    #: Historical estimates on weekly changes: no free market price implies them.
    correlation_rates: CorrelationEstimate
    correlation_domestic_fx: CorrelationEstimate
    correlation_foreign_fx: CorrelationEstimate
    correlation_start: date
    correlation_end: date
    correlation_series: List[str]


class OptionSmileOut(BaseModel):
    """The smile the options of one expiry on a share are valued on, each at
    its own implied volatility."""

    expiry: float
    strikes: List[float]
    volatilities: List[float] = Field(description="Black, one per strike")
    low: float = Field(description="The lowest strike the volatilities are followed to")
    high: float = Field(description="The highest one")
    cut_low: bool = Field(
        description="True when an arbitrage in the volatilities stops them at `low`"
    )
    cut_high: bool = Field(description="The same at `high`")


class EquityMarket(BaseModel):
    """A share of a netting set that holds equity options (lot X14): a
    lognormal price under the Hull-White rate, with a known dividend yield."""

    ticker: str
    spot: float
    spot_as_of: date
    dividend_yield: float
    dividend_as_of: Optional[date] = Field(
        description="None when no yield is stored: it is then taken as zero"
    )
    market_volatility: float = Field(
        description="The Black volatility the model is calibrated to"
    )
    volatility_source: str
    volatility_proxied: bool = Field(
        description="True when it is a realised volatility, for want of options"
    )
    calibration_strike: float
    calibration_expiry: float
    spot_volatility: float = Field(
        description="The volatility of the share in the model: below the "
        "market's when rates add to the forward's; with "
        "`volatility_term_structure`, its average to the calibration expiry"
    )
    volatility_term_structure: List[SpotVolatilityPoint] = Field(
        default_factory=list,
        description="Empty unless the request asks for it, or for a proxied volatility",
    )
    option_smiles: List[OptionSmileOut] = Field(
        default_factory=list,
        description="What its European, American and digital options are valued on, "
        "one per expiry. Empty for a proxied volatility and with a jump at default: "
        "they are then valued at `spot_volatility`",
    )
    correlation: CorrelationEstimate = Field(
        description="Of the interest rate and the share, on weekly changes"
    )
    correlation_series: List[str]
    correlation_start: date
    correlation_end: date
    correlation_foreign_rate: Optional[CorrelationEstimate] = Field(
        default=None,
        description="Next to a second currency: of its interest rate and the share",
    )
    correlation_fx: Optional[CorrelationEstimate] = Field(
        default=None,
        description="Next to a second currency: of the exchange rate (dollars per "
        "euro) and the share",
    )


class EquityCorrelation(BaseModel):
    """The correlation of two shares of the netting set, on weekly returns."""

    first: str
    second: str
    estimate: CorrelationEstimate


class XvaMarket(BaseModel):
    currency: str
    curve_as_of: date
    curve_label: str
    hull_white: HullWhiteInput
    counterparty: CreditInput
    own: CreditInput
    recovery: float
    #: None with two currencies, which have `historical_currencies`, and with a
    #: share.
    historical: Optional[HistoricalDynamics]
    historical_currencies: Optional[HistoricalCurrencies] = None
    foreign: Optional[ForeignMarket] = None
    #: The shares of its equity options, and the correlation of each pair of
    #: them, on the same weeks as their correlations with the interest rate.
    equities: List[EquityMarket] = []
    equity_correlations: List[EquityCorrelation] = []
    #: What the capital's PD rests on; None when the request gave its own.
    default_rate: Optional[HistoricalDefaultRate] = None


class JumpAtDefaultOut(BaseModel):
    """The scenario of the request's `jump_at_default`. `adjustments.cva`, the
    trades' CVA and the exposure here are with the jump; `adjustments.dva` is on
    the scenarios where the counterparty is alive; `adjustments.cva_independent`
    and every other figure of the response are without it."""

    jumps: Dict[str, float] = Field(description="Relative move at default, by name")
    explanation: str = Field(description="What the scenario assumes, in plain terms")
    exposure: PricingExposure = Field(
        description="The exposure given that the counterparty defaults at each "
        "date: the trades after the jump, the collateral called before it"
    )
    exposure_uncollateralised: Optional[PricingExposure] = Field(
        description="The same without the CSA (CSA only)"
    )


class XvaResponse(BaseModel):
    portfolio: PortfolioId
    portfolio_label: str
    lesson: str
    value_today: float
    value_today_error: Optional[float] = Field(
        description="Upper bound of the Monte-Carlo standard error of the value "
        "today: the sum of the trades' errors, reached when they come from the "
        "same random numbers, as several scripts' do; none when no trade's "
        "value is simulated"
    )
    trades: List[XvaTrade]
    #: Exposure after collateral when there is a CSA.
    exposure: PricingExposure
    #: The same netting set on the same paths without the CSA (CSA only).
    exposure_uncollateralised: Optional[PricingExposure]
    #: Real-world scenarios: the risk measures (PFE, EPE, EEPE). None when the
    #: historical measure does not cover the netting set, with the reason.
    risk: Optional[ExposureProfileOut]
    risk_unavailable: Optional[str] = None
    adjustments: Adjustments
    adjustments_uncollateralised: Optional[Adjustments]
    jump_at_default: Optional[JumpAtDefaultOut] = Field(
        default=None, description="None unless the request asks for the scenario"
    )
    initial_margin: Optional[InitialMarginOut]
    capital: CapitalOut
    capital_uncollateralised: Optional[CapitalOut]
    market: XvaMarket
    paths: int
    pilot_paths: int = Field(
        description="Independent paths the regressions (of a script, an American "
        "option) were fitted on; 0 when no trade needs one"
    )
    seed: int
    device: Literal["cpu", "gpu"] = Field(
        description="Where the paths were actually valued"
    )
    gpus: int = Field(
        description="GPUs that shared the paths (0 on the CPU); the result is "
        "the same bits for any count"
    )
    device_reason: str = Field(description="Why this device, in plain terms")
    evaluation: Literal["reduction", "cube"] = Field(
        description="How the figures were read off the paths. reduction: on the "
        "GPUs that drew them, the paths never coming back. cube: on the CPU, from "
        "the value of every trade at every date of every path. The same figures "
        "to 1e-9 on the same paths"
    )
    evaluation_reason: str = Field(description="Why this route, in plain terms")
    compute_ms: float
    warnings: List[str]
    methodology: List[MethodologySection]


class XvaPortfolioInfo(BaseModel):
    id: PortfolioId
    label: str
    lesson: str


class WrongWayScenario(BaseModel):
    """A value of the wrong-way parameter offered as a button, with the text
    shown when the pointer is on it."""

    id: str
    label: str
    wrong_way_risk: float = Field(description="The request's `wrong_way_risk`")
    explanation: str


class XvaPortfoliosResponse(BaseModel):
    portfolios: List[XvaPortfolioInfo]
    ratings: List[str]
    wrong_way_scenarios: List[WrongWayScenario]


# ── Sensitivities (lot X8) ───────────────────────────────────────────────────


#: By ticker, the bucket of Table 11 of MAR50.70.
EquityBuckets = Dict[str, Annotated[int, Field(ge=1, le=13)]]

EQUITY_BUCKETS_DESCRIPTION = (
    "The SA-CVA bucket of each share, by ticker (MAR50.70, Table 11): 1 to 4 large "
    "caps of emerging markets and 5 to 8 of advanced economies, by sector; 9 and 10 "
    "small caps; 11 other sector; 12 and 13 qualified indices. A share left out is "
    "in bucket 11, the S&P 500 in bucket 12"
)

EquityBucketSource = Literal["given", "index", "unassigned"]


HedgeShare = Annotated[float, Field(ge=0.0, le=1.0)]


class CvaHedgesInput(BaseModel):
    """The share of each sensitivity of the CVA that hedges offset, tenor by
    tenor: 0 for none, 1 for all of it."""

    # A misspelt name would otherwise be a hedge silently left out.
    model_config = ConfigDict(extra="forbid")

    interest_rate_delta: HedgeShare = 0.0
    interest_rate_vega: HedgeShare = 0.0
    credit_spread: HedgeShare = Field(
        default=0.0, description="By protection bought on the counterparty itself"
    )
    fx_delta: HedgeShare = 0.0
    fx_vega: HedgeShare = 0.0
    equity_delta: HedgeShare = 0.0
    equity_vega: HedgeShare = 0.0


class XvaSensitivitiesRequest(BaseModel):
    """The netting set whose adjustments are differentiated to every market
    quote: every trade but a script, with or without margin."""

    portfolio: PortfolioId = "single_swap"
    counterparty_rating: Rating = "BBB"
    own_rating: Rating = "A"
    counterparty_issuer: Optional[str] = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: None,
        description=ISSUER_DESCRIPTION,
    )
    own_issuer: Optional[str] = Field(
        default_factory=lambda: None, description=ISSUER_DESCRIPTION
    )
    recovery: float = Field(default=0.4, ge=0.0, le=0.9)
    csa: Optional[CsaInput] = Field(
        default=None, description="None for an uncollateralised netting set"
    )
    borrowing_spread: float = Field(default=0.0, ge=0, le=0.1)
    lending_spread: float = Field(default=0.0, ge=0, le=0.1)
    sector: Sector = Field(
        default="other", description="The counterparty's sector, for SA-CVA"
    )
    equity_buckets: EquityBuckets = Field(
        default_factory=dict, description=EQUITY_BUCKETS_DESCRIPTION
    )
    volatility_term_structure: bool = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: False,
        description=VOLATILITY_TERM_STRUCTURE_DESCRIPTION,
    )
    cva_hedges: Optional[CvaHedgesInput] = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: None,
        description="Also compute the capital of the hedged CVA, in "
        "`sa_cva.hedged`. No other figure moves",
    )
    capital: Optional[CapitalInput] = Field(
        default_factory=lambda: None,
        description="Also differentiate the KVA, on this capital. Not with a "
        "stressed calibration, an exposure at default path by path or a "
        "leverage_ratio; sa_ccr takes neither a Bermudan nor an option beside a "
        "second factor: `auto` then leaves the KVA out and says so. None: no KVA",
    )
    wrong_way_risk: float = Field(
        default_factory=lambda: 0.0,
        ge=-30.0,
        le=30.0,
        description="As in the valuation: the CVA and the DVA, and their "
        "sensitivities, are then those of this scenario",
    )
    wrong_way_everywhere: bool = Field(
        default_factory=lambda: False,
        description="Every adjustment under the scenario of wrong_way_risk, the "
        "unilateral CVA and the SA-CVA capital included. Not with the capital of "
        "the internal models method",
    )
    own_wrong_way_risk: float = Field(
        default_factory=lambda: 0.0,
        ge=-30.0,
        le=30.0,
        description="As in the valuation; needs wrong_way_everywhere",
    )
    euro_two_curves: bool = Field(
        # A factory, so that the generated client may leave the field out.
        default_factory=lambda: False,
        description="As in the valuation; refused here for a netting set with euros: "
        "the sensitivities are computed under one euro curve",
    )
    paths: int = Field(default=5000, ge=1000, le=20000)
    seed: int = Field(default=42, ge=0, le=2**31 - 1)


class AdjustmentRisks(BaseModel):
    """The sensitivity of each adjustment to one quantity, per unit of it
    (multiply by 0.0001 for a basis point), with its Monte-Carlo error."""

    label: str
    expiry: float = Field(
        description="Expiry of a swaption, or of a market volatility of a spot that "
        "has several; 0 otherwise"
    )
    tenor: float = Field(description="Tenor of the swap, the swaption or the spread")
    level: float = Field(description="The quantity today")
    cva: Estimate
    dva: Estimate
    fca: Estimate
    fba: Estimate
    cva_unilateral: Estimate = Field(
        description="The regulatory CVA's: the bank assumed default-free"
    )
    mva: Optional[Estimate] = Field(
        default=None, description="With an initial margin only"
    )
    kva: Optional[Estimate] = Field(default=None, description="With a capital only")
    move: Optional[float] = Field(
        default=None,
        description="For a quantity that is not a rate: the move the page shows "
        "the sensitivity for (1 % of a price, a volatility point, 0.01 of a "
        "correlation). None: a basis point",
    )
    move_label: Optional[str] = None
    trades: Optional[int] = Field(
        default=None,
        description="For a swaption volatility: the number of trades whose median it is",
    )


class SensitivityAdjustments(BaseModel):
    cva: Estimate
    dva: Estimate
    fca: Estimate
    fba: Estimate
    cva_unilateral: Estimate
    mva: Optional[Estimate] = Field(
        default=None, description="With an initial margin only"
    )
    kva: Optional[Estimate] = Field(default=None, description="With a capital only")


class SaCvaCurrency(BaseModel):
    """A currency other than the dollar: its bucket of the interest-rate class
    and that of the FX class (MAR50.54, 50.59)."""

    currency: str
    interest_rate_delta: List[float] = Field(
        description="Sensitivity to the risk-free yield of each tenor, per unit"
    )
    interest_rate_vega: float
    fx_delta: float = Field(
        description="Sensitivity to a relative shift of the exchange rate, per unit"
    )
    fx_vega: float = Field(
        description="Sensitivity to a relative shift of its volatility, per unit"
    )
    fx_delta_risk_weight: float
    fx_vega_risk_weight: float


class SaCvaEquity(BaseModel):
    """A share and its bucket of the equity class (MAR50.70)."""

    name: str
    bucket: int
    bucket_source: EquityBucketSource = Field(
        description="`given` by the request, `index` for a qualified index, "
        "`unassigned` for a share whose sector is not known: bucket 11"
    )
    delta: float = Field(
        description="Sensitivity to a relative shift of the price, per unit"
    )
    vega: float = Field(
        description="Sensitivity to a relative shift of the volatility, per unit"
    )
    delta_risk_weight: float
    vega_risk_weight: float


class SaCvaHedgedOut(BaseModel):
    """The capital of the CVA with the hedges asked for, by class."""

    capital_interest_rate_delta: float
    capital_interest_rate_vega: float
    capital_credit_spread_delta: float
    capital_fx_delta: float
    capital_fx_vega: float
    capital_equity_delta: float
    capital_equity_vega: float
    capital: float = Field(
        description="SA-CVA, which recognises every hedge above; a perfect one still "
        "leaves the hedging disallowance (MAR50.53)"
    )
    market_risk_if_ineligible: float = Field(
        description="Under BA-CVA the hedges of the exposure -- rates, currency, "
        "shares -- are not eligible (MAR50.18): the market-risk capital they then "
        "add (MAR50.11), by the FRTB standardised approach, on a trading book that "
        "holds nothing else, a vega at an expiry of one year"
    )


class SaCvaOut(BaseModel):
    """The standardised approach for CVA risk (MAR50), from the sensitivities
    of the unilateral CVA. The reporting currency is the dollar."""

    interest_rate_tenors: List[float]
    interest_rate_delta: List[float] = Field(
        description="Sensitivity to the risk-free yield of each tenor, per unit"
    )
    interest_rate_risk_weights: List[float]
    interest_rate_vega: float = Field(
        description="Sensitivity to a relative shift of every volatility, per unit"
    )
    credit_spread_tenors: List[float]
    credit_spread_delta: List[float]
    credit_spread_risk_weight: float
    capital_interest_rate_delta: float
    capital_interest_rate_vega: float
    capital_credit_spread_delta: float
    currencies: List[SaCvaCurrency] = Field(
        description="The second currency of the netting set, if any"
    )
    equities: List[SaCvaEquity] = Field(
        description="The shares of the netting set, if any"
    )
    capital_fx_delta: float
    capital_fx_vega: float
    capital_equity_delta: float
    capital_equity_vega: float
    capital: float
    hedged: Optional[SaCvaHedgedOut] = Field(
        default=None, description="When the request gives cva_hedges"
    )
    sector: str
    investment_grade: bool


class XvaSensitivitiesResponse(BaseModel):
    portfolio: PortfolioId
    portfolio_label: str
    adjustments: SensitivityAdjustments
    #: To what the market quotes.
    swap_rates: List[AdjustmentRisks]
    swaption_vols: List[AdjustmentRisks]
    counterparty_spreads: List[AdjustmentRisks]
    own_credit: List[AdjustmentRisks]
    others: List[AdjustmentRisks] = Field(
        description="Losses given default and funding spreads; the initial margin's "
        "spread, the cost of capital and the wrong-way parameters when they are used"
    )
    foreign_swap_rates: List[AdjustmentRisks] = Field(
        default_factory=list,
        description="With a second currency: its par swap rates (Euribor)",
    )
    foreign_swaption_vols: List[AdjustmentRisks] = Field(
        default_factory=list,
        description="With a second currency: the swaption volatilities its rate "
        "model is calibrated on",
    )
    second_factor: List[AdjustmentRisks] = Field(
        default_factory=list,
        description="With a second currency or a share: the exchange rate or the "
        "share's price, its market volatility, the share's dividend yield and the "
        "correlations",
    )
    #: To what the model is written in.
    model_risks: List[AdjustmentRisks]
    sa_cva: SaCvaOut
    hull_white: HullWhiteInput
    market_as_of: date
    paths: int
    seed: int
    threads: int
    inputs: int = Field(description="Inputs of the model differentiated to")
    seconds_adjoint: float = Field(
        description="Wall time of the paths with every sensitivity, regressions "
        "included"
    )
    seconds_valuation: float = Field(
        description="Wall time of the same without sensitivities"
    )
    cost_ratio: float = Field(description="seconds_adjoint / seconds_valuation")
    bump_valuations: int = Field(
        description="Valuations a central difference of every input would take"
    )
    compute_ms: float
    warnings: List[str]
    methodology: List[MethodologySection]
