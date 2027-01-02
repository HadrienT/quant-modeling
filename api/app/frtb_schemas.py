"""Request and response of the FRTB page (routers/frtb.py)."""

from __future__ import annotations

from datetime import date
from typing import List, Literal, Optional

from pydantic import BaseModel, ConfigDict, Field

from .schemas import MethodologySection

FrtbPortfolioId = Literal["desk", "rates", "credit", "equity"]
FrtbRulesId = Literal["BASEL", "EU", "EU_RELIEF", "UK", "US"]
FrtbRiskClass = Literal["GIRR", "CSR_NON_SEC", "EQUITY", "COMMODITY", "FX"]
FrtbScenario = Literal["LOW", "MEDIUM", "HIGH"]


class FrtbRequest(BaseModel):
    model_config = ConfigDict(extra="forbid")

    portfolio: FrtbPortfolioId = "desk"
    as_of: Optional[date] = Field(
        None,
        ge=date(2000, 1, 1),
        description="The day the trades are dealt and valued on, on the last data "
        "stored up to it; today when absent.",
    )


class FrtbPortfolioInfo(BaseModel):
    id: FrtbPortfolioId
    label: str
    lesson: str


class FrtbTextCheck(BaseModel):
    """Where a text is published, and whether banks' own figures exist for it."""

    rules: FrtbRulesId
    url: str
    compared: bool
    statement: str


class FrtbCheck(BaseModel):
    """One comparison the calculation went through."""

    question: str
    result: str
    detail: str
    source: str
    url: str


class FrtbEvidence(BaseModel):
    texts: List[FrtbTextCheck]
    checks: List[FrtbCheck]
    limits: List[str]


class FrtbPortfoliosResponse(BaseModel):
    portfolios: List[FrtbPortfolioInfo]
    #: How far the figures can be trusted: no run is needed to say it.
    evidence: FrtbEvidence


class FrtbTrade(BaseModel):
    label: str
    terms: str
    value: float


class FrtbMarketInput(BaseModel):
    label: str
    value: float
    unit: Literal["rate", "price", "vol"]
    source: str
    as_of: date
    status: Literal["observed", "stale", "proxied"]


class FrtbClassCharge(BaseModel):
    """The charges of one risk class in the binding scenario."""

    risk_class: FrtbRiskClass
    delta: float
    vega: float
    curvature: float


class FrtbScenarioTotal(BaseModel):
    scenario: FrtbScenario
    total: float


class FrtbDefaultBucket(BaseModel):
    bucket: str
    net_long: float
    net_short: float
    hedge_benefit_ratio: float
    requirement: float


class FrtbCapital(BaseModel):
    """The capital of the portfolio under one rule set, in USD."""

    rules: FrtbRulesId
    label: str
    text: str
    applies_from: Optional[date]
    applies_to: Optional[date]
    #: Sensitivities-based method: the largest scenario times the multiplier.
    sensitivities: float
    binding_scenario: FrtbScenario
    multiplier: float
    scenarios: List[FrtbScenarioTotal]
    classes: List[FrtbClassCharge]
    default_risk: float
    default_buckets: List[FrtbDefaultBucket]
    residual_risk: float
    total: float


class FrtbResponse(BaseModel):
    portfolio: FrtbPortfolioId
    as_of: date
    currency: Literal["USD"] = "USD"
    trades: List[FrtbTrade]
    capital: List[FrtbCapital]
    market: List[FrtbMarketInput]
    warnings: List[str]
    methodology: List[MethodologySection]
    compute_ms: float
