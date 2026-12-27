"""The backtest runs: read, call the `quantbacktest` wheel, hand back
(blueprint/wp/24-backtest.md, lot B8).

Rule of the split with the quant-backtest repository: every computation
there, every input and output here. What this module does to a number is
limited to changes of unit and of shape:

- a basis-point cost into a fraction, FRED's and French's percents into
  decimals;
- a value series into daily returns, `value[t] / value[t-1] - 1`, and a return
  less the risk-free rate of the same day;
- row indices into dates, NaN into null.

A metric, an interval, a test or a weight computed here would be a missing
function of the wheel: it belongs in an issue of quant-backtest.

A run is a pure function of its request: no clock, no state, the seed is in the
request. That is what `replay.py` relies on.
"""

from __future__ import annotations

import math
import re
import time
from dataclasses import dataclass
from datetime import date, timedelta
from typing import Any, Callable, Iterable, Optional

import numpy as np
import quantbacktest as qb

from ..valuation import value_hash
from . import market as mkt
from . import schemas as s

#: Threads handed to the engine's parallel calls. The result does not depend
#: on it (contract §3); the bound is this server's, shared with the pricers.
THREADS = 4

Error = qb.Error


def build() -> s.EngineBuild:
    return s.EngineBuild(**qb.build_info())


# ── Shapes ───────────────────────────────────────────────────────────────────


def _number(value: Any) -> Optional[float]:
    if value is None:
        return None
    value = float(value)
    return value if math.isfinite(value) else None


def _numbers(values: Iterable[Any]) -> list[Optional[float]]:
    return [_number(v) for v in values]


def _days(values: np.ndarray) -> list[date]:
    return [d.astype(object) for d in values]


def _metric(raw: Optional[dict]) -> Optional[s.Metric]:
    if raw is None:
        return None
    return s.Metric(
        **{k: _number(raw[k]) for k in s.Metric.model_fields if k not in _TEXT},
        **{k: raw[k] for k in _TEXT},
    )


_TEXT = ("method", "convention")


def _returns(value: np.ndarray) -> np.ndarray:
    return value[1:] / value[:-1] - 1.0


# ── What is read ─────────────────────────────────────────────────────────────


@dataclass(frozen=True)
class _Inputs:
    market: mkt.Market
    start_index: int
    cash_rate: np.ndarray  # simple rate of each period
    fingerprints: dict[str, str]
    #: days × tickers, True while a ticker may be held (the S&P 500 universe).
    universe: Optional[np.ndarray] = None

    @property
    def tables(self) -> dict:
        m = self.market
        return dict(
            open=m.open,
            high=m.high,
            low=m.low,
            volume=m.volume,
            cash_rate=self.cash_rate,
            dividends=m.dividends,
            splits=m.splits,
            delistings=m.delistings,
            start_index=self.start_index,
            **({} if self.universe is None else {"universe": self.universe}),
        )


def _fingerprint(m: mkt.Market) -> str:
    """Without delistings, the fingerprint is the one recorded before they
    were read (#799), so earlier runs still replay."""
    columns, days, kinds = m.delistings
    exits = (
        # The kinds as bytes: the fingerprint reads numeric buffers.
        (columns, days, np.frombuffer(",".join(kinds).encode(), dtype=np.uint8))
        if len(columns)
        else ()
    )
    return qb.fingerprint(
        m.dates,
        m.close,
        m.open,
        m.high,
        m.low,
        m.volume,
        *m.dividends,
        *m.splits,
        *exits,
    )


def _window(start: date, lookback: int) -> date:
    """First day to read: the estimation window ends on the first decision,
    so the bars before `start` are needed. Trading days into calendar days,
    with room for holidays; more than needed is harmless, `start_index` says
    where the book opens."""
    return start - timedelta(days=int(lookback * 1.6) + 15)


def _read(req: s._Window, lookback: int) -> _Inputs:
    return read_from(
        _window(req.start, lookback), req.start, req.end, req.universe, req.tickers
    )


def read_from(
    first: date, start: date, end: date, universe_name: str, chosen: list[str]
) -> _Inputs:
    """Read from `first` (the warm-up before `start`) to `end`: the chosen
    tickers, or every S&P 500 member of the window with its membership."""
    universe = None
    if universe_name == "sp500":
        tickers, spells = mkt.sp500_members(first, end)
        market = mkt.market(tickers, first, end)
        universe = mkt.membership(market, spells)
    else:
        market = mkt.market(chosen, first, end)
    start_index = int(np.searchsorted(market.dates, np.datetime64(start)))
    if len(market.dates) - start_index < 60:
        raise mkt.MissingData(f"Fewer than 60 trading days between {start} and {end}.")
    annual = mkt.annual_cash_rate(market.dates)
    return _Inputs(
        market=market,
        start_index=start_index,
        cash_rate=qb.period_rates(market.dates, annual, basis=mkt.CASH_BASIS),
        fingerprints={
            "market": _fingerprint(market),
            "cash_rate": qb.fingerprint(annual),
            **(
                {}
                if universe is None
                else {"universe": qb.fingerprint(universe.astype(np.float64))}
            ),
        },
        universe=universe,
    )


def _benchmark(inputs: _Inputs) -> tuple[np.ndarray, str]:
    """Daily total return of the benchmark on the run's days."""
    dates = inputs.market.dates
    bench = mkt.market(
        (mkt.BENCHMARK,), dates[0].astype(object), dates[-1].astype(object)
    )
    rows = np.searchsorted(bench.dates, dates)
    rows[rows == len(bench.dates)] = 0
    absent = dates[bench.dates[rows] != dates]
    if len(absent):
        raise mkt.MissingData(
            f"The benchmark {mkt.BENCHMARK} has no quote on {absent[0]}."
        )
    total = qb.total_returns(
        bench.dates, bench.close, dividends=bench.dividends, splits=bench.splits
    )
    return total[rows, 0], _fingerprint(bench)


def _data(inputs: _Inputs, fingerprints: dict[str, str]) -> s.DataRead:
    dates = inputs.market.dates[inputs.start_index :]
    return s.DataRead(
        first=dates[0].astype(object),
        last=dates[-1].astype(object),
        days=len(dates),
        fingerprints=fingerprints,
    )


# ── Strategy ─────────────────────────────────────────────────────────────────


def _report(raw: dict) -> s.Report:
    return s.Report(
        observations=raw["observations"],
        years=raw["years"],
        metrics={name: _metric(m) for name, m in raw["metrics"].items()},
        omitted=dict(raw["omitted"]),
        t_statistic=_number(raw["t_statistic"]),
        probabilistic_sharpe_ratio=_number(raw["probabilistic_sharpe_ratio"]),
        minimum_track_record_years=_number(raw["minimum_track_record_years"]),
    )


def _quality(flags: list[dict], tickers: tuple[str, ...]) -> list[s.QualityFlag]:
    """The engine names an asset by its column; the page names it by its
    ticker."""

    def named(match: re.Match) -> str:
        return tickers[int(match.group(1))]

    return [
        s.QualityFlag(
            severity=f["severity"],
            ticker=tickers[f["asset"]] if 0 <= f["asset"] < len(tickers) else None,
            count=f["count"],
            message=re.sub(r"\basset (\d+)\b", named, f["message"]),
        )
        for f in flags
    ]


def _factor_regression(
    req: s.Inference, dates: np.ndarray, returns: np.ndarray
) -> tuple[s.FactorRegression, str]:
    """On the days the factors exist for: French's library is published with
    a lag, so the regression window ends before the run does. The excess
    return uses French's own risk-free rate, the one his factors are net of."""
    f = mkt.factors(
        req.factor_dataset, dates[0].astype(object), dates[-1].astype(object)
    )
    _, ours, theirs = np.intersect1d(dates, f.dates, return_indices=True)
    if len(ours) < 60:
        raise mkt.MissingData(
            f"Fewer than 60 days of {req.factor_dataset} factors in the window."
        )
    raw = qb.factor_regression(
        returns[ours] - f.risk_free[theirs],
        f.values[theirs],
        newey_west_lags=req.newey_west_lags,
    )
    regression = s.FactorRegression(
        dataset=f.dataset,
        factors=list(f.names),
        first=dates[ours[0]].astype(object),
        last=dates[ours[-1]].astype(object),
        alpha=_metric(raw["alpha"]),
        betas=[_metric(b) for b in raw["betas"]],
        alpha_t_statistic=_number(raw["alpha_t_statistic"]),
        beta_t_statistics=_numbers(raw["beta_t_statistics"]),
        r_squared=_number(raw["r_squared"]),
        residual_volatility=_number(raw["residual_volatility"]),
        observations=raw["observations"],
        newey_west_lags=raw["newey_west_lags"],
    )
    return regression, qb.fingerprint(f.dates, f.values, f.risk_free)


def allocate(req: s.StrategyRequest) -> tuple[_Inputs, np.ndarray, str, dict]:
    """Read the request's data and run its allocation: what the strategy
    response and the strategy report (`report.py`) share. The benchmark's
    total returns are on the market's days."""
    inputs = _read(req, req.lookback)
    market = inputs.market
    benchmark, benchmark_print = _benchmark(inputs)
    result = qb.run_allocation(
        market.dates,
        market.close,
        method=req.method,
        lookback=req.lookback,
        rebalance=req.rebalance,
        initial_capital=req.initial_capital,
        proportional_cost=req.proportional_cost_bps / 1e4,
        max_weight=req.max_weight,
        timing=req.timing,
        **inputs.tables,
    )
    return inputs, benchmark, benchmark_print, result


def run_strategy(req: s.StrategyRequest) -> s.StrategyResponse:
    began = time.perf_counter()
    inputs, benchmark, benchmark_print, result = allocate(req)
    return respond(req, inputs, benchmark, benchmark_print, result, began)


def respond(
    req: s.Inference,
    inputs: _Inputs,
    benchmark: np.ndarray,
    benchmark_print: str,
    result: dict,
    began: float,
) -> s.StrategyResponse:
    """The strategy response of an allocation run, whether its method came
    from the request's fields (`run_strategy`) or from a strategy script
    (`script.py`): the comparison points, the metrics and their intervals."""
    market = inputs.market

    # Returns are on the days after the book opens.
    first = inputs.start_index + 1
    dates = market.dates[first:]
    cash = inputs.cash_rate[first:]
    benchmark = benchmark[first:]
    bootstrap = dict(
        bootstrap_replications=req.bootstrap_replications,
        mean_block_length=req.mean_block_length,
        seed=req.seed,
        threads=THREADS,
    )

    def run(name: str) -> Optional[s.Run]:
        book = result[name]
        if book is None:
            return None
        returns = _returns(book["value"])
        return s.Run(
            value=_numbers(book["value"]),
            returns=None,
            report=_report(
                qb.performance_report(returns, cash, benchmark, **bootstrap)
            ),
        )

    strategy = _returns(result["strategy"]["value"])
    equal_weight = _returns(result["equal_weight"]["value"])
    difference = qb.sharpe_difference(strategy - cash, equal_weight - cash, **bootstrap)
    regression, factors_print = _factor_regression(req, dates, strategy)

    allocations = result["allocations"]
    costs = result["cost_summary"]
    participation = costs["participation"]
    return s.StrategyResponse(
        tickers=list(market.tickers),
        dates=_days(market.dates[inputs.start_index :]),
        strategy=run("strategy"),
        gross=run("gross"),
        equal_weight=run("equal_weight"),
        buy_and_hold=run("buy_and_hold"),
        benchmark=s.Run(
            value=None,
            returns=_numbers(benchmark),
            report=_report(qb.performance_report(benchmark, cash, None, **bootstrap)),
        ),
        benchmark_ticker=mkt.BENCHMARK,
        allocations=s.Allocations(
            dates=_days(allocations["dates"]),
            weights=allocations["weights"].tolist(),
            eligible=allocations["eligible"].tolist(),
            in_sample_sharpe=_numbers(allocations["in_sample_sharpe"]),
            shrinkage=_numbers(allocations["shrinkage"]),
        ),
        cost_summary=s.CostSummary(
            annualized_turnover=_number(costs["annualized_turnover"]),
            annual_cost_bps=_number(costs["annual_cost_bps"]),
            break_even_cost=_metric(costs["break_even_cost"]),
            participation=participation
            and s.Participation(
                executions=participation["executions"],
                maximum=_number(participation["maximum"]),
                median=_number(participation["median"]),
            ),
        ),
        sharpe_difference=s.SharpeDifference(
            analytical=_metric(difference["analytical"]),
            z_statistic=_number(difference["z_statistic"]),
            p_value=_number(difference["p_value"]),
            correlation=_number(difference["correlation"]),
            bootstrap=_metric(difference["bootstrap"]),
            bootstrap_p_value=_number(difference["bootstrap_p_value"]),
        ),
        factor_regression=regression,
        conventions=dict(result["conventions"]),
        quality=_quality(result["quality"], market.tickers),
        rules=s.Rules(
            optimal_block_length=_number(qb.optimal_block_length(strategy)),
            newey_west_lag=qb.newey_west_lag(len(strategy)),
        ),
        data=_data(
            inputs,
            {
                **inputs.fingerprints,
                "benchmark": benchmark_print,
                "factors": factors_print,
            },
        ),
        engine=build(),
        compute_ms=(time.perf_counter() - began) * 1e3,
    )


# ── Validation ───────────────────────────────────────────────────────────────


#: Recorded runs read from the audit trail, and distinct configurations kept
#: from them (the most recent first): a bound on the work of a validation.
JOURNAL_EVENTS = 500
JOURNAL_MAX = 96


def _configuration_key(c: s.Configuration) -> tuple:
    return (c.method, c.lookback, str(c.rebalance), round(c.max_weight, 9))


def _journal(req: s.ValidationRequest) -> tuple[list[s.Configuration], str]:
    """The configurations tried before on this universe and period, from the
    audit trail's backtest.run events (strategy and validation), that are not
    in the request's grid. Every one of them is a trial the deflated Sharpe
    ratio has to count (Bailey and López de Prado 2014): choosing among them is
    what the deflation corrects."""
    from ..audit.store import AuditStoreUnavailable, get_store

    try:
        rows = get_store().backtest_requests(
            str(req.start),
            str(req.end),
            list(req.tickers),
            req.universe,
            JOURNAL_EVENTS,
        )
    except AuditStoreUnavailable as exc:
        return [], (
            f"The audit trail cannot be read here ({exc}): only this request's "
            "configurations are counted."
        )
    seen = {_configuration_key(c) for c in req.grid}
    found: list[s.Configuration] = []
    for row in rows:
        request = row["request"]
        raw = request.get("grid", []) if row["kind"] == "validation" else [request]
        for item in raw:
            try:
                c = s.Configuration.model_validate(
                    {k: item[k] for k in s.Configuration.model_fields if k in item}
                )
            except Exception:  # noqa: BLE001 -- a request of an older schema
                continue
            key = _configuration_key(c)
            if key not in seen:
                seen.add(key)
                found.append(c)
    kept = found[:JOURNAL_MAX]
    words = (
        f"{len(kept)} other configuration(s) tried on this universe and period, "
        f"read from the audit trail ({len(rows)} recorded run(s))"
        + (
            f"; the {JOURNAL_MAX} most recent of {len(found)} are kept"
            if len(found) > JOURNAL_MAX
            else ""
        )
        + ". They are run again here, at this request's cost and timing."
        if kept
        else f"No other configuration was tried on this universe and period ({len(rows)} recorded run(s) read from the audit trail)."
    )
    return kept, words


@dataclass(frozen=True)
class TrialTable:
    """The table the deflated Sharpe ratio counts in a research family
    (issue #737, `family.validation_trials`): every completed trial of the
    family on the grid's dates, this grid's columns among them."""

    returns: np.ndarray  # the grid's dates × columns
    #: Per column, the grid configuration it is, or None (an earlier trial).
    grid_columns: list[Optional[int]]
    #: Per column, what the page names it by.
    descriptions: list[str]
    ledger: s.DeflatedLedger
    words: str
    #: Trials of the family on another window: no column, one more in N
    #: (issue #739).
    other_trials: int = 0


#: (the grid's dates, its returns) → the family's table, or None outside a
#: family. Called once, before anything is judged; `family.run_validation`
#: records the grid's columns in the trial ledger first (issue #623).
OnGrid = Callable[[np.ndarray, np.ndarray], Optional[TrialTable]]


def _journal_deflated(
    req: s.ValidationRequest,
    inputs: _Inputs,
    table: np.ndarray,
    descriptions: list[str],
) -> tuple[s.DeflatedSharpe, dict[str, str]]:
    """Outside a family: this grid and the journal's configurations, on the
    same days. More columns for the deflated Sharpe ratio, and only for it
    (the walk-forward, the purged cross-validation and the overfitting
    probability judge this grid)."""
    market = inputs.market
    journal, journal_words = _journal(req)
    combined, journal_descriptions = table, []
    if journal:

        def run_grid(configs: list[s.Configuration]) -> dict:
            return qb.run_allocation_grid(
                market.dates,
                market.close,
                grid=[c.model_dump() for c in configs],
                initial_capital=req.initial_capital,
                proportional_cost=req.proportional_cost_bps / 1e4,
                timing=req.timing,
                threads=THREADS,
                **inputs.tables,
            )

        try:
            extra = run_grid(journal)
        except qb.Error:
            # A configuration tried on other terms the engine refuses on these
            # (no admissible maximum-Sharpe portfolio...): not a trial here.
            runnable = []
            for c in journal:
                try:
                    run_grid([c])
                except qb.Error:
                    continue
                runnable.append(c)
            refused = len(journal) - len(runnable)
            journal = runnable
            journal_words += f" {refused} of them the engine refuses on this request's data: not counted."
            extra = run_grid(journal) if journal else None
        if extra is not None:
            combined = np.hstack([table, extra["returns"]])
            journal_descriptions = list(extra["descriptions"])
    deflated = qb.deflated_sharpe(combined)
    n_grid = len(req.grid)
    best_index = int(deflated["best"])
    every = descriptions + journal_descriptions
    words = (
        f"Counted: the {n_grid} configuration(s) of this grid and "
        f"{len(journal)} from the audit-trail journal (no research family: "
        "run the validation in one to count its trial ledger instead). " + journal_words
    )
    return (
        s.DeflatedSharpe(
            best=best_index if best_index < n_grid else None,
            best_description=every[best_index],
            sharpe=_number(deflated["sharpe"]),
            expected_maximum=_number(deflated["expected_maximum"]),
            sharpe_deviation=_number(deflated["sharpe_deviation"]),
            trials=deflated["trials"],
            deflated_sharpe_ratio=_number(deflated["deflated_sharpe_ratio"]),
            source="journal",
            grid_trials=n_grid,
            journal_trials=len(journal),
            variance_trials=int(deflated["columns"]),
            journal=words,
        ),
        {"journal": value_hash([c.model_dump(mode="json") for c in journal])},
    )


def _family_deflated(
    trials: TrialTable, descriptions: list[str]
) -> tuple[s.DeflatedSharpe, dict[str, str]]:
    """In a family: the deflated Sharpe ratio of Bailey and López de Prado
    (2014, eq. 2; kbase `bailey-lopezdeprado-2014-deflated-sharpe-ratio`)
    takes N, the number of trials, and V[{SR_n}], the variance of their
    Sharpe ratios, from the family's ledger: the engine counts each column
    of the table as one trial and computes V over them (ADR-014: the engine
    computes no count, it takes the table of every trial). The family's
    trials on another window have no column: they are handed over as
    `other_trials`, which adds to N and leaves V that of the columns
    (issue #739)."""
    deflated = qb.deflated_sharpe(trials.returns, other_trials=trials.other_trials)
    best_column = int(deflated["best"])
    grid_index = trials.grid_columns[best_column]
    in_grid = sum(1 for g in trials.grid_columns if g is not None)
    return (
        s.DeflatedSharpe(
            best=grid_index,
            best_description=(
                descriptions[grid_index]
                if grid_index is not None
                else trials.descriptions[best_column]
            ),
            sharpe=_number(deflated["sharpe"]),
            expected_maximum=_number(deflated["expected_maximum"]),
            sharpe_deviation=_number(deflated["sharpe_deviation"]),
            trials=deflated["trials"],
            deflated_sharpe_ratio=_number(deflated["deflated_sharpe_ratio"]),
            source="family",
            grid_trials=in_grid,
            family_trials=len(trials.grid_columns) - in_grid,
            other_trials=int(deflated["other_trials"]),
            variance_trials=int(deflated["columns"]),
            ledger=trials.ledger,
            journal=trials.words,
        ),
        # The table enters the data fingerprint, as a report's does: a
        # replay that read other trials would say so.
        {"trials": qb.fingerprint(trials.returns)},
    )


def run_validation(
    req: s.ValidationRequest, on_grid: Optional[OnGrid] = None
) -> s.ValidationResponse:
    """`on_grid(dates, returns)` receives the grid's table, one column per
    configuration, before anything is judged: in a family it records each
    column in the trial ledger and returns the family's table, which the
    deflated Sharpe ratio then counts instead of the audit-trail journal
    (issues #623, #737)."""
    began = time.perf_counter()
    inputs = _read(req, max(c.lookback for c in req.grid))
    market = inputs.market
    grid = qb.run_allocation_grid(
        market.dates,
        market.close,
        grid=[c.model_dump() for c in req.grid],
        initial_capital=req.initial_capital,
        proportional_cost=req.proportional_cost_bps / 1e4,
        timing=req.timing,
        threads=THREADS,
        **inputs.tables,
    )
    dates, table = grid["dates"], grid["returns"]
    trials = on_grid(dates, table) if on_grid is not None else None

    forward = qb.walk_forward(table, train=req.train, test=req.test)
    purged = qb.combinatorial_purged_cv(
        table,
        groups=req.groups,
        test_groups=req.test_groups,
        purge=req.purge,
        embargo=req.embargo,
    )
    descriptions = list(grid["descriptions"])
    if trials is None:
        deflated, counted = _journal_deflated(req, inputs, table, descriptions)
    else:
        deflated, counted = _family_deflated(trials, descriptions)
    fingerprints = {**inputs.fingerprints, **counted}
    overfitting = qb.backtest_overfitting(table, blocks=req.blocks)

    def day(row: int) -> date:
        return dates[row].astype(object)

    return s.ValidationResponse(
        tickers=list(market.tickers),
        dates=_days(dates),
        descriptions=descriptions,
        final_values=_numbers(grid["final_values"]),
        walk_forward=s.WalkForward(
            folds=[
                s.Fold(
                    train_begin=day(f["train_begin"]),
                    train_end=day(f["train_end"] - 1),  # ends are exclusive rows
                    test_begin=day(f["test_begin"]),
                    test_end=day(f["test_end"] - 1),
                    chosen=f["chosen"],
                    in_sample_sharpe=_number(f["in_sample_sharpe"]),
                    out_of_sample_sharpe=_number(f["out_of_sample_sharpe"]),
                )
                for f in forward["folds"]
            ],
            first=day(forward["first_row"]),
            returns=_numbers(forward["returns"]),
        ),
        purged_cv=s.PurgedCv(
            splits=purged["splits"],
            paths=purged["paths"],
            path_sharpes=_numbers(purged["path_sharpes"]),
            in_sample_sharpes=_numbers(purged["in_sample_sharpes"]),
            out_of_sample_sharpes=_numbers(purged["out_of_sample_sharpes"]),
            chosen=[int(c) for c in purged["chosen"]],
        ),
        deflated_sharpe=deflated,
        overfitting=s.Overfitting(
            probability=_number(overfitting["probability"]),
            splits=overfitting["splits"],
            logits=_numbers(overfitting["logits"]),
            mean_in_sample_sharpe=_number(overfitting["mean_in_sample_sharpe"]),
            mean_out_of_sample_sharpe=_number(overfitting["mean_out_of_sample_sharpe"]),
        ),
        data=_data(inputs, fingerprints),
        engine=build(),
        compute_ms=(time.perf_counter() - began) * 1e3,
    )
