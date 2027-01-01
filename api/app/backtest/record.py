"""The `backtest.run` audit event and its replay
(blueprint/wp/24-backtest.md, lot B8, slice 5).

Same request, same data (equal fingerprints) and same build give the same
figures to the bit: the engine is deterministic at a fixed seed and its result
does not depend on the number of threads. The verdicts are those of a
valuation's replay (`replay.py`): `drifted_inputs` names the tables whose
fingerprint moved, `drifted_code` the builds.
"""

from __future__ import annotations

from typing import Any, Callable

from pydantic import BaseModel, ValidationError

from .. import replay as valuation_replay
from ..audit.payloads import (
    BacktestEngine,
    BacktestRunPayload,
    CodeVersion,
    ValuationTiming,
)
from ..request_context import current_ip_hash
from ..valuation import value_hash
from . import engine, market  # noqa: F401 — market: re-exported for the router
from . import script
from . import schemas as s

EVENT_TYPE = "backtest.run"


def _strategy_headline(r: s.StrategyResponse) -> dict[str, float | None]:
    metrics = r.strategy.report.metrics

    def value(name: str) -> float | None:
        return metrics[name].value if name in metrics else None

    return {
        "final_value": r.strategy.value[-1],
        "sharpe_ratio": value("sharpe_ratio"),
        "sharpe_ratio_lower": (
            metrics["sharpe_ratio"].lower if "sharpe_ratio" in metrics else None
        ),
        "annualized_return": value("annualized_return"),
        "max_drawdown": value("max_drawdown"),
        "factor_alpha": r.factor_regression.alpha.value,
        "sharpe_difference": r.sharpe_difference.analytical.value,
        "bootstrap_p_value": r.sharpe_difference.bootstrap_p_value,
    }


def _validation_headline(r: s.ValidationResponse) -> dict[str, float | None]:
    return {
        "trials": float(r.deflated_sharpe.trials),
        "best_sharpe": r.deflated_sharpe.sharpe,
        "deflated_sharpe_ratio": r.deflated_sharpe.deflated_sharpe_ratio,
        "overfitting_probability": r.overfitting.probability,
        "walk_forward_folds": float(len(r.walk_forward.folds)),
    }


def _hedging_headline(r: Any) -> dict[str, float | None]:
    out: dict[str, float | None] = {"premium": r.premium}
    for h in r.hedges:
        out[f"{h.hedge}.mean"] = h.mean.value
        out[f"{h.hedge}.standard_deviation"] = h.standard_deviation.value
    if r.vega_hedge is not None:
        result = r.vega_hedge.result
        out["vega_hedge.standard_deviation"] = result.standard_deviation.value
    for point in r.frequency.points if r.frequency is not None else []:
        margin = point.margins.loss_probability
        out[f"frequency.{point.rebalances}.margin"] = margin.value
    return out


def _run_hedging(req: BaseModel) -> Any:
    from . import hedging

    return hedging.run_hedging(req)


def _hedging_request() -> type[BaseModel]:
    from . import hedging

    return hedging.HedgingRequest


def _options_headline(r: Any) -> dict[str, float | None]:
    out: dict[str, float | None] = {
        "final_equity": r.equity[-1] if r.equity else None,
        "unusable_days": float(len(set(r.unusable_days.date))),
        "dispersed_forward_days": float(len(set(r.dispersed_forwards.date))),
    }
    out.update({f"pnl.{k}": v for k, v in r.pnl_parts.items()})
    return out


def _run_options(req: BaseModel) -> Any:
    from . import options

    return options.run_option_strategy(req)


def _options_request() -> type[BaseModel]:
    from . import options

    return options.OptionStrategyRequest


def _option_starts_headline(r: Any) -> dict[str, float | None]:
    return {
        "starts": float(len(r.starts)),
        "lowest": r.lowest,
        "median": r.median,
        "highest": r.highest,
        "from_the_first_day": r.growth[0],
    }


def _run_option_starts(req: BaseModel) -> Any:
    from . import option_starts

    return option_starts.run_option_starts(req)


def _risk_model_headline(r: Any) -> dict[str, float | None]:
    return {
        "observations": float(r.observations),
        "exceptions": float(r.exceptions),
        "kupiec_p_value": r.unconditional_coverage.p_value,
        "christoffersen_p_value": r.conditional_coverage.p_value,
        "last_var": r.value_at_risk[-1] if r.value_at_risk else None,
    }


def _run_risk_model(req: BaseModel) -> Any:
    from . import risk_model

    return risk_model.run_risk_model(req)


def _risk_model_request() -> type[BaseModel]:
    from . import risk_model

    return risk_model.RiskModelRequest


def _report_headline(r: s.StrategyReportResponse) -> dict[str, float | None]:
    figures = {
        f"{section.name}.{name}": m
        for section in r.sections
        for name, m in section.figures.items()
    }

    def value(name: str, field: str = "value") -> float | None:
        m = figures.get(name)
        return getattr(m, field) if m is not None else None

    return {
        "sharpe_ratio": value("headline.sharpe_ratio"),
        "sharpe_ratio_lower": value("headline.sharpe_ratio", "lower"),
        "annualized_return": value("headline.annualized_return"),
        "max_drawdown": value("drawdowns.max_drawdown"),
        "current_drawdown": value("drawdowns.current_drawdown"),
        "expected_max_drawdown": value("drawdowns.expected_max_drawdown"),
        "omitted": float(len(r.omitted)),
    }


def _run_report(req: BaseModel) -> Any:
    from . import report

    if not report.available():
        raise valuation_replay.NotAValuation(report.unavailable_reason())
    return report.run_report(req)


#: kind → (request model, run, headline)
KINDS: dict[str, tuple[type[BaseModel], Callable, Callable]] = {
    "strategy": (s.StrategyRequest, engine.run_strategy, _strategy_headline),
    "validation": (s.ValidationRequest, engine.run_validation, _validation_headline),
    "hedging": (_hedging_request(), _run_hedging, _hedging_headline),
    "risk_model": (_risk_model_request(), _run_risk_model, _risk_model_headline),
    # A strategy script over options (quant-backtest B18): the request holds
    # the script, the root, the source and the filter of the chain read.
    "options": (_options_request(), _run_options, _options_headline),
    # The same request started on each day of one of its cycles.
    "option_starts": (_options_request(), _run_option_starts, _option_starts_headline),
    "report": (s.StrategyRequest, _run_report, _report_headline),
    # A strategy script (issue #622): the request holds the script itself,
    # whose fingerprint is the strategy's identity.
    "script": (script.StrategyScriptRequest, script.run_script, _strategy_headline),
}


def payload(kind: str, req: BaseModel, response: Any) -> BacktestRunPayload:
    request = req.model_dump(mode="json")
    family = getattr(response, "family", None)
    reused = isinstance(family, s.ReportTrials) and not family.added
    return BacktestRunPayload(
        kind=kind,
        request=request,
        request_hash=value_hash(request),
        fingerprints=response.data.fingerprints,
        data_fingerprint=getattr(response, "data_fingerprint", None),
        engine=BacktestEngine(**response.engine.model_dump()),
        headline=KINDS[kind][2](response),
        timing=ValuationTiming(duration_ms=response.compute_ms),
        code=CodeVersion.current(),
        ip_hash=current_ip_hash(),
        family_id=family.family_id if family is not None else None,
        trial_ids=(
            None if family is None else list(family.trial_ids) if family.added else []
        ),
        chosen_trial_id=family.trial_ids[0] if reused else None,
        ledger_up_to=family.up_to if reused else None,
    )


# ── Replay ───────────────────────────────────────────────────────────────────


class DriftedFigure(BaseModel):
    name: str
    recorded: float | None
    replayed: float | None


class DriftedTable(BaseModel):
    name: str
    recorded_fingerprint: str | None
    current_fingerprint: str | None


class BacktestReplayResponse(BaseModel):
    event_id: str
    kind: str
    outcome: valuation_replay.ReplayOutcome
    recorded_headline: dict[str, float | None]
    replayed_headline: dict[str, float | None]
    #: The figures that differ, whatever the outcome.
    differences: list[DriftedFigure]
    drifted_inputs: list[DriftedTable]
    recorded_engine: BacktestEngine
    current_engine: BacktestEngine
    recorded_code: valuation_replay.CodeBuild
    current_code: valuation_replay.CodeBuild
    #: Why a figure moved, when the cause is known: a change of what N counts.
    explanation: str | None = None


def _trials_explanation(recorded: Any, response: Any) -> str | None:
    """A validation recorded before #739 counted the table's columns alone.
    Its replay reads the same rows and adds the family's trials on another
    window to N: say so, rather than leave an unexplained difference
    (issue #767, maintainer decision)."""
    deflated = getattr(response, "deflated_sharpe", None)
    if deflated is None or recorded is None or not deflated.other_trials:
        return None
    if int(recorded) != deflated.variance_trials:
        return None
    return (
        f"N, the number of trials, went from {int(recorded)} to {deflated.trials}: "
        f"{deflated.other_trials} trial(s) of the family on other windows were "
        "added to N by issue #739, after this run was recorded. The deflated "
        "Sharpe ratio is lower for it; the ledger's rows are the same."
    )


def _same(a: float | None, b: float | None) -> bool:
    if a is None or b is None:
        return a is None and b is None
    return valuation_replay._same(a, b)


def replay(event: dict[str, Any]) -> BacktestReplayResponse:
    body = event["payload"]
    kind = body.get("kind")
    if kind not in KINDS:
        raise valuation_replay.NotAValuation(f"unknown backtest kind {kind!r}")
    model, run, headline = KINDS[kind]
    try:
        req = model.model_validate(body["request"])
    except ValidationError as exc:
        raise valuation_replay.NotAValuation(
            f"the recorded request is no longer valid for a {kind} backtest: {exc}"
        ) from exc

    chosen = body.get("chosen_trial_id") or next(
        iter(body.get("trial_ids") or []), None
    )
    if kind == "report" and body.get("family_id") and chosen:
        # The report received its family's trials: read the ledger as it was
        # when the report ran (append-only, so the rows it read are
        # unchanged), recording nothing.
        from . import family, report

        if not report.available():
            raise valuation_replay.NotAValuation(report.unavailable_reason())
        response = report.run_report(
            req,
            family.replay_trials(
                body["family_id"], int(chosen), body.get("ledger_up_to")
            ),
        )
    elif kind == "validation" and body.get("family_id") and body.get("trial_ids"):
        # The deflated Sharpe ratio counted the family's ledger up to the
        # grid's last row (issue #737): read it as it was, recording nothing.
        from . import family

        response = engine.run_validation(
            req, family.replay_validation(body["family_id"], body["trial_ids"])
        )
    else:
        response = run(req)

    recorded = dict(body.get("headline", {}))
    replayed = headline(response)
    differences = [
        DriftedFigure(name=n, recorded=recorded.get(n), replayed=replayed.get(n))
        for n in sorted(recorded.keys() | replayed.keys())
        if not _same(recorded.get(n), replayed.get(n))
    ]
    before = dict(body.get("fingerprints", {}))
    after = response.data.fingerprints
    drifted = [
        DriftedTable(
            name=n,
            recorded_fingerprint=before.get(n),
            current_fingerprint=after.get(n),
        )
        for n in sorted(before.keys() | after.keys())
        if before.get(n) != after.get(n)
    ]
    recorded_engine = BacktestEngine(**body["engine"])
    current_engine = BacktestEngine(**response.engine.model_dump())
    recorded_code, current_code = valuation_replay.code_builds(body)

    # The engine's build decides the figures; the API's only reshapes them.
    if drifted:
        outcome = valuation_replay.ReplayOutcome.DRIFTED_INPUTS
    elif recorded_engine != current_engine:
        outcome = valuation_replay.ReplayOutcome.DRIFTED_CODE
    elif not differences:
        outcome = valuation_replay.ReplayOutcome.REPRODUCED
    elif recorded_code != current_code:
        outcome = valuation_replay.ReplayOutcome.DRIFTED_CODE
    else:
        outcome = valuation_replay.ReplayOutcome.NOT_REPRODUCED

    return BacktestReplayResponse(
        event_id=str(event["event_id"]),
        kind=kind,
        outcome=outcome,
        recorded_headline=recorded,
        replayed_headline=replayed,
        differences=differences,
        drifted_inputs=drifted,
        recorded_engine=recorded_engine,
        current_engine=current_engine,
        recorded_code=recorded_code,
        current_code=current_code,
        explanation=_trials_explanation(recorded.get("trials"), response),
    )
