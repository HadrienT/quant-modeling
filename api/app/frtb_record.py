"""The audit record of a market risk capital, and its replay
(blueprint/wp/37-frtb-sa.md §13).

Every run of `POST /api/frtb/capital` emits a `frtb.capital` event: the
request with its day, the date and the hash of each market input, and the
charges under each text. `replay` runs it again **on the values of the recorded
dates**, so a capital stays reproducible after data-ingest has added days; it
reports `drifted_inputs` only when a stored value was revised.
"""

from __future__ import annotations

from datetime import date
from typing import Any, Dict, List

from pydantic import BaseModel, ValidationError

from . import frtb_capital
from . import replay as valuation_replay
from . import valuation
from .audit.payloads import (
    CodeVersion,
    FrtbCapitalPayload,
    FrtbCharges,
    MarketInput,
    ValuationTiming,
)
from .frtb_market import Input
from .frtb_schemas import FrtbRequest, FrtbResponse
from .request_context import current_ip_hash
from .xva_record import DriftedFigure

EVENT_TYPE = "frtb.capital"


def _market_inputs(inputs: List[Input]) -> List[MarketInput]:
    return [
        MarketInput(
            name=i.name,
            source=i.source,
            as_of=i.as_of.isoformat(),
            status=i.status,
            value_hash=valuation.value_hash(i.content),
        )
        for i in inputs
    ]


def _charges(response: FrtbResponse) -> List[FrtbCharges]:
    return [
        FrtbCharges(
            rules=c.rules,
            sensitivities=c.sensitivities,
            default_risk=c.default_risk,
            residual_risk=c.residual_risk,
            total=c.total,
        )
        for c in response.capital
    ]


def payload(response: FrtbResponse, inputs: List[Input]) -> FrtbCapitalPayload:
    # The day is part of what was asked: "today" is not today at a replay.
    request = FrtbRequest(
        portfolio=response.portfolio, as_of=response.as_of
    ).model_dump(mode="json")
    return FrtbCapitalPayload(
        request=request,
        request_hash=valuation.value_hash(request),
        currency=response.currency,
        market_inputs=_market_inputs(inputs),
        result=_charges(response),
        timing=ValuationTiming(duration_ms=response.compute_ms),
        code=CodeVersion.current(),
        ip_hash=current_ip_hash(),
    )


class FrtbReplayResponse(BaseModel):
    event_id: str
    portfolio: str
    as_of: date
    outcome: valuation_replay.ReplayOutcome
    recorded: List[FrtbCharges]
    replayed: List[FrtbCharges]
    #: The charges that differ, "UK.default_risk", whatever the outcome.
    differences: List[DriftedFigure]
    drifted_inputs: List[valuation_replay.DriftedInput]
    recorded_code: valuation_replay.CodeBuild
    current_code: valuation_replay.CodeBuild


def _figures(charges: List[FrtbCharges]) -> Dict[str, float]:
    return {
        f"{c.rules}.{name}": value
        for c in charges
        for name, value in c.model_dump(exclude={"rules"}).items()
    }


def replay(event: Dict[str, Any]) -> FrtbReplayResponse:
    body = event["payload"]
    try:
        req = FrtbRequest.model_validate(body.get("request", {}))
        recorded = [FrtbCharges.model_validate(c) for c in body.get("result", [])]
    except ValidationError as exc:
        raise valuation_replay.NotAValuation(
            f"the recorded request is no longer valid for a capital: {exc}"
        ) from exc
    if req.as_of is None or not recorded:
        raise valuation_replay.NotAValuation(
            "this event has no day or no result: it cannot be run again"
        )
    before = body.get("market_inputs", [])
    response, inputs = frtb_capital.compute(
        req, {i["name"]: date.fromisoformat(i["as_of"]) for i in before}
    )
    replayed = _charges(response)
    was, now = _figures(recorded), _figures(replayed)
    differences = [
        DriftedFigure(name=n, recorded=was[n], replayed=now[n])
        for n in was
        if n in now and not valuation_replay._same(was[n], now[n])
    ]
    drifted = valuation_replay._drifted(before, _market_inputs(inputs))
    recorded_code, current_code = valuation_replay.code_builds(body)
    if drifted:
        outcome = valuation_replay.ReplayOutcome.DRIFTED_INPUTS
    elif recorded_code != current_code:
        outcome = valuation_replay.ReplayOutcome.DRIFTED_CODE
    elif differences or was.keys() != now.keys():
        outcome = valuation_replay.ReplayOutcome.NOT_REPRODUCED
    else:
        outcome = valuation_replay.ReplayOutcome.REPRODUCED
    return FrtbReplayResponse(
        event_id=str(event["event_id"]),
        portfolio=req.portfolio,
        as_of=response.as_of,
        outcome=outcome,
        recorded=recorded,
        replayed=replayed,
        differences=differences,
        drifted_inputs=drifted,
        recorded_code=recorded_code,
        current_code=current_code,
    )
