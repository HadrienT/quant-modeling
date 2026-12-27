"""Request and response models of the backtest endpoints
(blueprint/wp/24-backtest.md, lot B8).

A parameter the engine has no default for is a field of the request with no
default either: the cost, the look-back, the rebalancing rule, the three
bootstrap arguments and the Newey-West lags are chosen by whoever runs the
backtest, shown on the page and recorded with the run.
"""

from __future__ import annotations

from datetime import date
from typing import Any, Literal, Optional, Union

from pydantic import BaseModel, Field, field_validator, model_validator

Method = Literal["minimum_variance", "maximum_sharpe", "risk_parity", "equal_weight"]
Timing = Literal["next_close", "next_open"]
Rebalance = Union[Literal["monthly"], int]

#: Methods that take bounds on the weights; the engine refuses a bound on the
#: other two (a bounded portfolio has no equal weights or risk contributions).
BOUNDED_METHODS = ("minimum_variance", "maximum_sharpe")


class Metric(BaseModel):
    """A figure as the engine returns it: never without its interval, the
    method that produced the interval, and its convention."""

    value: Optional[float]
    standard_error: Optional[float]
    lower: Optional[float]
    upper: Optional[float]
    confidence: Optional[float]
    method: str
    convention: str


#: "chosen": the tickers of the request. "sp500": every S&P 500 member of the
#: window that has prices, each held only while it is a member
#: (`prices.sp500_membership`): no look-ahead in the composition. Survivorship
#: remains, since a delisted company has no prices (186 of the 491 members of
#: January 2000 do), and the response says so.
Universe = Literal["chosen", "sp500"]

#: Methods too slow on some 500 names: risk parity took 107 s on 532 names over
#: fourteen years on the development server, against 12 s for the minimum
#: variance and 2 s for equal weights.
SP500_REFUSED_METHODS = ("risk_parity",)


def clean_tickers(value: list[str]) -> list[str]:
    cleaned = [t.strip().upper() for t in value]
    if any(not t or len(t) > 12 for t in cleaned):
        raise ValueError("a ticker is 1 to 12 characters")
    if len(set(cleaned)) != len(cleaned):
        raise ValueError("a ticker is listed twice")
    return cleaned


class _Window(BaseModel):
    tickers: list[str] = Field(
        default_factory=list,
        max_length=30,
        description="2 to 30 tickers with universe 'chosen'; empty with 'sp500'.",
    )
    universe: Universe = "chosen"
    start: date = Field(..., description="First day the strategy is invested")
    end: date
    initial_capital: float = Field(..., gt=0, le=1e12)
    proportional_cost_bps: float = Field(
        ...,
        ge=0,
        le=500,
        description="Cost of a trade, in basis points of the amount traded",
    )
    timing: Timing = "next_close"

    @field_validator("tickers")
    @classmethod
    def _tickers(cls, value: list[str]) -> list[str]:
        return clean_tickers(value)

    @model_validator(mode="after")
    def _dates(self):
        if self.end <= self.start:
            raise ValueError("end must be after start")
        if self.universe == "chosen" and len(self.tickers) < 2:
            raise ValueError("choose at least two tickers")
        if self.universe == "sp500" and self.tickers:
            raise ValueError(
                "the S&P 500 universe takes no tickers: its members are read at each date"
            )
        return self


class Configuration(BaseModel):
    method: Method
    lookback: int = Field(..., ge=20, le=1260, description="Trading days")
    rebalance: Rebalance = Field(
        ..., description='"monthly", or a number of trading days'
    )
    max_weight: float = Field(1.0, gt=0, le=1)

    @field_validator("rebalance")
    @classmethod
    def _rebalance(cls, value: Rebalance) -> Rebalance:
        if isinstance(value, int) and not 1 <= value <= 252:
            raise ValueError("rebalance is between 1 and 252 trading days")
        return value


class Inference(BaseModel):
    """What the intervals and the factor regression of a run take: the
    bootstrap's three arguments and the Newey-West lags have no default."""

    bootstrap_replications: int = Field(..., ge=0, le=10_000)
    mean_block_length: float = Field(..., ge=1, le=250)
    seed: int = Field(..., ge=0, le=2**31 - 1)
    newey_west_lags: int = Field(..., ge=0, le=60)
    factor_dataset: Literal["ff3", "ff5"] = "ff3"


class StrategyRequest(_Window, Configuration, Inference):

    @model_validator(mode="after")
    def _sp500_method(self):
        if self.universe == "sp500" and self.method in SP500_REFUSED_METHODS:
            raise ValueError(
                f"{self.method} on the S&P 500 takes minutes (some 500 names): "
                "choose equal weights, minimum variance or maximum Sharpe"
            )
        return self


class ValidationRequest(_Window):
    """Every configuration tried is in `grid`: the number of columns is the
    number of trials the deflated Sharpe ratio corrects for."""

    grid: list[Configuration] = Field(..., min_length=2, max_length=48)
    train: int = Field(..., ge=60, le=2520, description="Walk-forward: choosing window")
    test: int = Field(..., ge=20, le=1260, description="Walk-forward: applied period")
    groups: int = Field(..., ge=3, le=16)
    test_groups: int = Field(..., ge=1, le=8)
    purge: int = Field(..., ge=0, le=252)
    embargo: int = Field(..., ge=0, le=252)
    blocks: int = Field(..., ge=4, le=20)

    @model_validator(mode="after")
    def _shape(self):
        if self.universe == "sp500":
            raise ValueError(
                "the S&P 500 universe runs one strategy at a time: a grid of "
                "configurations on some 500 names takes minutes"
            )
        if self.blocks % 2:
            raise ValueError("blocks must be even")
        if self.test_groups >= self.groups:
            raise ValueError("test_groups must be below groups")
        return self


# ── Universe ─────────────────────────────────────────────────────────────────


class Asset(BaseModel):
    ticker: str
    name: str
    first: date
    last: date


class EngineBuild(BaseModel):
    version: str
    git_sha: str
    quantmodeling_sha: str


class UniverseResponse(BaseModel):
    etfs: list[Asset]
    stocks: list[Asset]
    benchmark: str
    cash_series: str
    first: date
    last: date
    engine: EngineBuild
    #: Whether the installed wheel has `strategy_report()` (quant-backtest
    #: B14): an older pin has not, and the page then hides the report.
    report_available: bool = False


# ── Strategy ─────────────────────────────────────────────────────────────────


class Report(BaseModel):
    observations: int
    years: float
    metrics: dict[str, Metric]
    #: A metric that could not be bracketed, with the reason: absent, not zero.
    omitted: dict[str, str]
    t_statistic: Optional[float]
    probabilistic_sharpe_ratio: Optional[float]
    minimum_track_record_years: Optional[float]


class Run(BaseModel):
    #: A book: its value on each day of `dates`. The benchmark is not a book
    #: but a return series, one per day after the first; exactly one is set.
    value: Optional[list[float]]
    returns: Optional[list[Optional[float]]]
    report: Report


class Allocations(BaseModel):
    dates: list[date]
    weights: list[list[float]]
    eligible: list[int]
    #: Measured on the estimation window: a maximum taken over the data that
    #: measure it, not a forecast.
    in_sample_sharpe: list[Optional[float]]
    shrinkage: list[Optional[float]]


class Participation(BaseModel):
    executions: int
    maximum: Optional[float]
    median: Optional[float]


class CostSummary(BaseModel):
    annualized_turnover: Optional[float]
    annual_cost_bps: Optional[float]
    break_even_cost: Optional[Metric]
    participation: Optional[Participation]


class QualityFlag(BaseModel):
    severity: str
    ticker: Optional[str]
    count: int
    message: str


class SharpeDifference(BaseModel):
    analytical: Metric
    z_statistic: Optional[float]
    p_value: Optional[float]
    correlation: Optional[float]
    bootstrap: Optional[Metric]
    bootstrap_p_value: Optional[float]


class FactorRegression(BaseModel):
    dataset: str
    factors: list[str]
    first: date
    last: date
    alpha: Metric
    betas: list[Metric]
    alpha_t_statistic: Optional[float]
    beta_t_statistics: list[Optional[float]]
    r_squared: Optional[float]
    residual_volatility: Optional[float]
    observations: int
    newey_west_lags: int


class Rules(BaseModel):
    """What a rule would propose for two fields the request sets itself."""

    optimal_block_length: Optional[float]
    newey_west_lag: int


class DataRead(BaseModel):
    first: date
    last: date
    days: int
    #: SHA-256 of each table handed to the engine, in the order it was read.
    fingerprints: dict[str, str]


# ── Research families and the trial ledger (issue #623, ADR-014) ─────────────


class FamilyRun(BaseModel):
    """Where a run stands in its research family (`backtest/family.py`)."""

    family_id: str
    family_name: str
    #: The ledger rows that hold this run: those it added, one per
    #: configuration it ran; asked not to record (`record=false`, issue
    #: #764), the row an earlier identical run left, or none: not a trial of
    #: the family yet.
    trial_ids: list[int]
    #: Whether this run added those rows.
    added: bool = True
    #: Every run of the family recorded so far, failed ones included: the
    #: count never decreases.
    recorded: int
    failed: int


class ReportTrials(FamilyRun):
    """The table of trials the report received, and what stayed out of it."""

    #: Columns of the table: the distinct return series on the run's periods.
    columns: int
    #: The column of the table that is this run (`chosen_trial`).
    chosen_trial: int
    #: Completed runs whose series does not cover every period of this run.
    not_aligned: int
    #: Distinct trials on another window, among these and among the
    #: `duplicates` (a longer window, equal on these periods), handed to the
    #: report as `other_trials`: counted in N but not in the variance of the
    #: Sharpe ratios (issues #739, #767).
    other_trials: int = 0
    #: Completed runs equal to the bit to another column on these periods.
    duplicates: int
    #: The ledger as read: every row up to this one (a replay reads the same).
    up_to: int
    #: The counts above in one sentence, as the page shows them.
    note: str


class FamilyCreate(BaseModel):
    name: str = Field(
        ...,
        min_length=1,
        max_length=120,
        description="e.g. 12-1 momentum on the S&P 500",
    )
    question: str = Field(
        "", max_length=2000, description="The research question the family tests."
    )

    @field_validator("name", "question")
    @classmethod
    def _strip(cls, value: str) -> str:
        return value.strip()


class FamilyClose(BaseModel):
    reason: str = Field("", max_length=500)


class ResearchFamily(BaseModel):
    id: str
    #: The account's default family (issue #736): the one the page runs in
    #: when no other is picked. A closed default is replaced by a new one.
    default: bool = False
    name: str
    question: str
    created_at: str
    closed: bool
    closed_at: Optional[str]
    close_reason: Optional[str]
    #: Every run recorded in the family, failed ones included.
    trials: int
    failed: int


class LedgerTrial(BaseModel):
    """One row of the trial ledger, as recorded."""

    id: int
    kind: str
    status: Literal["completed", "failed"]
    #: SHA-256 of the strategy's canonical script (`validate_strategy`): the
    #: rules alone, the same on any ticker list.
    strategy_fingerprint: str
    #: The tickers it ran on, sorted; empty when the script names its universe
    #: (the S&P 500 members).
    tickers: list[str]
    #: The strategy and its tickers: rows with the same one are the same
    #: experiment (issue #765). Equal to `strategy_fingerprint` when `tickers`
    #: is empty.
    trial_fingerprint: str
    script: str
    request_hash: str
    window_start: date
    window_end: date
    #: Content address of the return series (`qb.fingerprint`); None when
    #: the run failed.
    series_digest: Optional[str]
    error: Optional[str]
    created_at: str
    row_hash: str


class StrategyResponse(BaseModel):
    tickers: list[str]
    dates: list[date]
    strategy: Run
    gross: Optional[Run]
    equal_weight: Run
    buy_and_hold: Run
    benchmark: Run
    benchmark_ticker: str
    allocations: Allocations
    cost_summary: CostSummary
    sharpe_difference: SharpeDifference
    factor_regression: FactorRegression
    conventions: dict[str, str]
    quality: list[QualityFlag]
    rules: Rules
    data: DataRead
    engine: EngineBuild
    compute_ms: float
    #: Set when the run was made in a research family (`?family=`).
    family: Optional[FamilyRun] = None


# ── Validation ───────────────────────────────────────────────────────────────


class Fold(BaseModel):
    train_begin: date
    train_end: date
    test_begin: date
    test_end: date
    chosen: int
    in_sample_sharpe: Optional[float]
    out_of_sample_sharpe: Optional[float]


class WalkForward(BaseModel):
    folds: list[Fold]
    first: date
    returns: list[Optional[float]]


class PurgedCv(BaseModel):
    splits: int
    paths: int
    path_sharpes: list[Optional[float]]
    in_sample_sharpes: list[Optional[float]]
    out_of_sample_sharpes: list[Optional[float]]
    chosen: list[int]


class DeflatedLedger(BaseModel):
    """The family's trial ledger as the deflated Sharpe ratio read it: the
    counts behind its columns (see blueprint/wp/24-backtest.md)."""

    family_id: str
    #: Every row of the family up to `up_to`, failed runs and this grid's
    #: columns included.
    recorded: int
    #: Failed runs: shown, not in N (issue #767). Without returns there is no
    #: Sharpe ratio to select or to spread.
    failed: int
    #: Completed runs whose series does not cover every date of the grid.
    not_aligned: int
    #: Distinct trials on another window, among these and among the
    #: `duplicates` (a longer window, equal on these dates): counted in N
    #: (`DeflatedSharpe.other_trials`, issues #739, #767).
    other_trials: int = 0
    #: Completed runs equal to the bit to another column on the grid's dates.
    duplicates: int
    #: The last row read (this grid's last column): a replay reads the same.
    up_to: int


class DeflatedSharpe(BaseModel):
    #: Index into the request's grid; None when the best is a trial counted
    #: from elsewhere (then `best_description` says which).
    best: Optional[int]
    best_description: str
    sharpe: Optional[float]
    expected_maximum: Optional[float]
    sharpe_deviation: Optional[float]
    #: N of Bailey and López de Prado (2014, eq. 2): every column of the
    #: table plus the trials without one, `grid_trials` + `journal_trials` +
    #: `family_trials` + `other_trials`.
    trials: int
    deflated_sharpe_ratio: Optional[float]
    #: Where the columns other than the grid's come from: `family` (the
    #: research family's trial ledger, issue #737) or `journal` (outside a
    #: family: the configurations tried before on this universe and period,
    #: read from the audit trail's backtest.run events and run again).
    source: Literal["family", "journal"] = "journal"
    #: Columns of this request's grid (in a family, its distinct ones that no
    #: earlier trial already holds).
    grid_trials: int = 0
    #: Columns from the audit-trail journal (0 in a family).
    journal_trials: int = 0
    #: Columns from earlier trials of the family (0 outside one).
    family_trials: int = 0
    #: Trials of the family on another window: they add to N but have no
    #: column of their own and no part in V (issues #739, #767; 0 outside a
    #: family).
    other_trials: int = 0
    #: The trials V, the variance of the Sharpe ratios, and so
    #: `sharpe_deviation` are estimated on: the columns, all on the grid's
    #: dates (N - `other_trials`).
    variance_trials: int = 0
    #: In a family: the ledger's counts.
    ledger: Optional[DeflatedLedger] = None
    #: What was counted and from where, in words (or why the journal could not
    #: be read).
    journal: str = ""


class Overfitting(BaseModel):
    #: A frequency over overlapping splits: no standard error exists for it.
    probability: Optional[float]
    splits: int
    logits: list[Optional[float]]
    mean_in_sample_sharpe: Optional[float]
    mean_out_of_sample_sharpe: Optional[float]


class ValidationResponse(BaseModel):
    tickers: list[str]
    dates: list[date]
    descriptions: list[str]
    final_values: list[Optional[float]]
    walk_forward: WalkForward
    purged_cv: PurgedCv
    deflated_sharpe: DeflatedSharpe
    overfitting: Overfitting
    data: DataRead
    engine: EngineBuild
    compute_ms: float
    #: Set when the grid was run in a research family: one trial per column.
    family: Optional[FamilyRun] = None


# ── Strategy report (quant-backtest B14, ADR-016) ────────────────────────────

#: A cell or an abscissa: a date as "YYYY-MM-DD", a number, or None for NaN /
#: NaT (an empty cell, never filled).
Cell = Union[float, str, None]


class ReportChart(BaseModel):
    """A chart as data: the page draws it (ADR-016). `x` holds dates when
    `x_unit` is "date"; `lower` and `upper` are its band, when it has one."""

    x: list[Cell]
    y: list[Optional[float]]
    lower: Optional[list[Optional[float]]] = None
    upper: Optional[list[Optional[float]]] = None
    x_unit: str
    unit: str
    convention: str


class ReportTable(BaseModel):
    convention: str
    #: Unit of each column ("date", "return", "count", ...).
    units: dict[str, str]
    #: The table by column, every column the same length.
    values: dict[str, list[Cell]]


class ReportSection(BaseModel):
    name: str
    figures: dict[str, Metric]
    charts: dict[str, ReportChart]
    tables: dict[str, ReportTable]
    #: A metric this section does not give, with the reason: never blank.
    omitted: dict[str, str]


class UndefinedDays(BaseModel):
    """The days without a portfolio, and the rule the run applied to them."""

    rule: str
    count: int
    dates: list[date]
    messages: list[str]


class ReportScript(BaseModel):
    """The strategy as a script of quant-backtest B11: for a configuration
    of the page, the script that is the same run to the bit."""

    text: str
    #: The wheel's fingerprint of it, the one a trial and a promotion carry.
    fingerprint: str
    #: Written by the engine from the script.
    read_back: str


class ReportIdentity(BaseModel):
    #: None only in a report recorded before issue #768.
    script: Optional[ReportScript] = None
    data_fingerprint: Optional[str]
    conventions: dict[str, str]
    undefined_days: UndefinedDays
    build_info: dict[str, str]
    #: Every parameter the report used, its defaults included.
    settings: dict[str, Any]


class StrategyReportResponse(BaseModel):
    """`strategy_report()` of the wheel, reshaped only: dates into strings,
    NaN into null, the sections into a list in the engine's order."""

    tickers: list[str]
    benchmark_ticker: str
    sections: list[ReportSection]
    identity: ReportIdentity
    quality: list[QualityFlag]
    #: Every omission of the report, as "section.name" → reason.
    omitted: dict[str, str]
    #: Columns of the table of trials handed to the report: those of the
    #: research family (`family`), or 1 for a run in no family, whose
    #: validation section the engine then omits.
    trials: int
    #: SHA-256 of the fingerprints of every table read: the identity of the
    #: data, in the report and in its `backtest.run` event.
    data_fingerprint: str
    data: DataRead
    engine: EngineBuild
    compute_ms: float
    #: The research family's trials the report received (issue #623).
    family: Optional[ReportTrials] = None
