"""Per-event payload models (contract §1, WP §4.2 / §5.1).

Each event type owns a closed Pydantic model. A field that isn't declared here
can never reach the audit trail — that is the "by construction" guarantee
against a password, token, or Authorization header leaking into an event.
`api/tests/test_audit.py` checks this on the models themselves (their declared
fields), not on example instances, exactly as the WP's acceptance criterion
asks for.
"""

from __future__ import annotations

from enum import Enum
from typing import Any, Literal

from pydantic import BaseModel, model_serializer


class FallbackKind(str, Enum):
    """A closed enumeration (WP §5.1): adding a member means touching this
    file, which is what keeps a fallback from becoming silent again."""

    LIVE_YFINANCE_CHAIN = "live_yfinance_chain"
    LIVE_YFINANCE_SPOT = "live_yfinance_spot"
    LIVE_YFINANCE_DIVIDEND = "live_yfinance_dividend"
    DEFAULT_RATE = "default_rate"
    STALE_DATA = "stale_data"
    PROXIED_INPUT = "proxied_input"


class FallbackPayload(BaseModel):
    kind: FallbackKind
    detail: str = ""
    context: dict[str, str | int | float | None] = {}


class AuthOutcome(str, Enum):
    LOGIN_OK = "login_ok"
    LOGIN_FAILED = "login_failed"
    REGISTER = "register"
    RATE_LIMITED = "rate_limited"
    TOKEN_INVALID = "token_invalid"
    ACCOUNT_DELETED = "account_deleted"


class AuthEventPayload(BaseModel):
    outcome: AuthOutcome
    ip_hash: str | None = None


class HttpAccessPayload(BaseModel):
    route: str
    method: str
    status_code: int
    duration_ms: float
    cache_hit: bool
    ip_hash: str | None = None


# ── pricing.valuation (WP §6, lot 18e) ───────────────────────────────────────


class MarketInputStatus(str, Enum):
    """The desks' vocabulary for the quality of a market input (WP §6): a
    price computed on a `default` input is not forbidden, it is labelled."""

    OBSERVED = "observed"  # read at the source, and fresh
    STALE = "stale"  # read, but older than its freshness rule allows
    PROXIED = "proxied"  # replaced by a neighbouring input
    DEFAULT = "default"  # a fallback constant


class MarketInput(BaseModel):
    """One market datum a valuation read from the database. Only its hash is
    kept: enough for a replay to tell whether the data was revised since
    (`drifted_inputs`), without copying the market database into the audit.
    Inputs the caller typed in (spot, vol… of a manual pricing) are not market
    inputs: they are in `request`, verbatim."""

    name: str  # e.g. "spot:SPY", "dividend:SPY", "option_chain:SPY"
    source: str  # e.g. "db:prices.sp500_daily"
    as_of: str | None
    status: MarketInputStatus
    value_hash: str


class ModelSpec(BaseModel):
    name: str
    params: dict[str, str | int | float | None] = {}
    calibration_id: str | None = None


class EngineSpec(BaseModel):
    name: str
    n_paths: int | None = None
    seed: int | None = None
    scheme: str | None = None
    #: Monte-Carlo only: where the paths ran, "cpu" or "gpu" (WP 19 §8).
    device: str | None = None
    #: GPUs the paths were shared between (WP 19 lot G4); None off the GPU.
    #: Optional with a default: a BACKWARD-compatible addition (contract §5).
    gpus: int | None = None


class ValuationResult(BaseModel):
    npv: float
    mc_std_error: float
    greeks: dict[str, float | None]


class ValuationTiming(BaseModel):
    duration_ms: float


class CodeVersion(BaseModel):
    api_sha: str
    lib_build: str

    @classmethod
    def current(cls) -> "CodeVersion":
        """The version of the code running now."""
        from .envelope import api_sha, lib_build_sha

        return cls(api_sha=api_sha(), lib_build=lib_build_sha())


class ValuationPayload(BaseModel):
    """prix = f(instrument, données de marché, configuration du modèle, version
    du code, graine) (WP §6): with the five recorded, a valuation can be
    replayed (`POST /api/admin/replay/{event_id}`).

    `request` is the pricing request as received; the pricing request models
    carry no credential (asserted by test_audit.py on the models themselves)."""

    product: str
    request: dict[str, Any]
    request_hash: str
    model: ModelSpec
    engine: EngineSpec
    market_inputs: list[MarketInput]
    result: ValuationResult
    timing: ValuationTiming
    code: CodeVersion
    ip_hash: str | None = None


# ── xva.valuation (blueprint/wp/23-xva.md, lot X3) ──────────────────────────


class XvaResult(BaseModel):
    cva: float
    cva_std_error: float
    dva: float
    dva_std_error: float
    epe: float
    peak_pfe: float


class XvaValuationPayload(BaseModel):
    """The xVA of a netting set, with what it takes to run it again: the
    request (portfolio, ratings, CSA, seed and paths — no credential), the
    model the store calibrated, and the hashes of the market inputs."""

    request: dict[str, Any]
    request_hash: str
    model: ModelSpec
    engine: EngineSpec
    market_inputs: list[MarketInput]
    result: XvaResult
    timing: ValuationTiming
    code: CodeVersion
    ip_hash: str | None = None


# ── frtb.capital (blueprint/wp/37-frtb-sa.md §13) ───────────────────────────


class FrtbCharges(BaseModel):
    """The charges under one text, in the payload's currency."""

    rules: str
    sensitivities: float
    default_risk: float
    residual_risk: float
    total: float


class FrtbCapitalPayload(BaseModel):
    """The market risk capital of a trial portfolio under each text, with what
    it takes to run it again: the request with its day (no credential), and the
    date and hash of each market input."""

    request: dict[str, Any]
    request_hash: str
    currency: str
    market_inputs: list[MarketInput]
    result: list[FrtbCharges]
    timing: ValuationTiming
    code: CodeVersion
    ip_hash: str | None = None


# ── backtest.run (blueprint/wp/24-backtest.md, lot B8) ───────────────────────


class BacktestEngine(BaseModel):
    """The `quantbacktest` wheel that ran: its version, its commit, and the
    commit of quantModeling it prices with (its hedging module)."""

    version: str
    git_sha: str
    quantmodeling_sha: str


class BacktestRunPayload(BaseModel):
    """A backtest, with what it takes to run it again and compare: the whole
    request (seeds included, no credential), the fingerprint of every table
    handed to the engine, the engine's build, and the headline figures.

    These events are also the journal of the configurations tried on a
    universe and a period, which the deflated Sharpe ratio counts."""

    kind: str  # "strategy" | "validation" | "hedging" | "risk_model" | "report" | "script" | "options" | "option_starts"
    request: dict[str, Any]
    request_hash: str
    fingerprints: dict[str, str]
    #: A strategy report's data fingerprint (SHA-256 of `fingerprints`, keys
    #: sorted), the one its identity section and its HTML export show: what
    #: matches an exported report to this event. None for the other kinds.
    data_fingerprint: str | None = None
    engine: BacktestEngine
    headline: dict[str, float | None]
    timing: ValuationTiming
    code: CodeVersion
    ip_hash: str | None = None
    #: The research family the run was made in, and the rows of the trial
    #: ledger it added (issue #623): what ties each ledger row to its event.
    #: Absent for a run in no family. Optional fields of the producer's
    #: payload (the contract leaves payloads to the producer), so version 1.
    family_id: str | None = None
    trial_ids: list[int] | None = None
    #: A report made on a trial the family already held (issue #764) adds no
    #: row (`trial_ids` is empty): the row it is the report of, and the last
    #: row of the ledger it counted, which its replay reads again.
    chosen_trial_id: int | None = None
    ledger_up_to: int | None = None


# ── backtest.trial (quant-platform contract §7, issue #856) ──────────────────


class TrialPayload(BaseModel):
    """One row of the trial ledger, stated so that a later change of the file
    contradicts it. No owner key, script, request nor error text: the ledger
    names nobody, and neither does this (emitted with `anonymous=True`).

    The hashes and the status are the row's as they are, malformed or not: the
    platform reports a malformed row, this side must not hide it."""

    reason: Literal["recorded", "head", "resent"]
    trial_id: int
    #: None on a failed row: `backtest.run` has the family beside a username,
    #: and a failed trial must not be tied to an account (ADR-023 §3 there).
    family_id: str | None
    kind: str
    status: str
    recorded_at: str
    previous_hash: str
    row_hash: str
    #: On a `head` only: what `TrialLedger.verify()` answered just before.
    first_broken_id: int | None = None

    @model_serializer(mode="wrap")
    def _only_a_head_says_it_verified(self, handler: Any) -> dict[str, Any]:
        out = handler(self)
        if self.reason != "head":
            del out["first_broken_id"]  # a null would claim a check nobody made
        return out


# ── backtest.promotion (quant-platform contract §2, issue #856) ──────────────


class PromotionCheckResult(BaseModel):
    """A check without its `detail`: the sentence is the page's."""

    key: str
    kind: str
    passed: bool
    value: float | None
    threshold: float | None


class BacktestPromotionPayload(BaseModel):
    """One promotion request, granted or not. No script, no name or question
    of the family, no ticker, no IP hash, no owner key."""

    outcome: Literal["granted", "refused", "not_judged"]
    reason: Literal["run_failed", "not_promotable"] | None = None
    family_id: str
    trial_id: int | None = None
    up_to: int | None = None
    strategy_fingerprint: str | None = None
    #: The package's: what quant-trading copies on registration. Granted only.
    report_sha256: str | None = None
    checks: list[PromotionCheckResult] = []


# ── assistant.chat ───────────────────────────────────────────────────────────


class AssistantOutcome(str, Enum):
    COMPLETED = "completed"
    FAILED = "failed"


class AssistantChatPayload(BaseModel):
    """Metadata only — never the prompt nor the answer (WP §7)."""

    outcome: AssistantOutcome
    turns: int
    has_script: bool
    has_error: bool
    duration_ms: float
    scripts_proposed: int
    scripts_valid: int
    #: Which assistant answered: the payoff-scripting one, or the backtest
    #: strategy one (issue #622). Added with a default: version 1 still reads.
    assistant: Literal["scripting", "strategy"] = "scripting"


# ── admin.site_pages ─────────────────────────────────────────────────────────


class SitePagesPayload(BaseModel):
    """The pages an administrator left hidden, after the change."""

    hidden: list[str]
