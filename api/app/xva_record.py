"""The audit record of an xVA run, and its replay (blueprint/wp/23-xva.md
§14.5, issue #141).

Every run of `/api/xva/netting-set` and `/api/xva/portfolio` emits an
`xva.valuation` event: the request, the seed, the calibrated model and the
hashes of what was read from the store. `replay` runs the request again and
says what came of it, with the verdicts of the pricing replay (`replay.py`).

Four limits, stated in the response or as an explicit refusal:

- The market is the one the store holds **now**: the xVA service reads the
  latest curve, vols and spreads, not those of a past date. A replay made
  after data-ingest has run again reports `drifted_inputs` and names them; it
  is `reproduced` only while the market inputs are unchanged.
- A run under initial margin recorded before 2026-12-27 took the margin received
  for the margin posted as well (#824), and scaled an option's curvature at its
  own expiry instead of the standard ones (#825). On a netting set with options
  any figure read under its margins may differ: the DVA of a book that sells
  options, all of them for one that buys. There is no switch to bring the
  defects back: `differences` gives both figures of those that moved, and
  `limits` says why. The outcome is `drifted_code` if the market inputs are
  unchanged, `drifted_inputs` otherwise, which is read first.
- A run that names an issuer (#928) holds both credit curves, and is replayed on
  them: neither the CDS trades published since nor a revision of a rating's
  spread is reported.
- A netting set of a portfolio is recorded with the terms of its trades, not
  with the ledger they came from: it cannot be run again, and is refused.
"""

from __future__ import annotations

from typing import Any

from pydantic import BaseModel, ValidationError

from . import replay as valuation_replay
from . import valuation, xva
from .audit.payloads import (
    CodeVersion,
    EngineSpec,
    MarketInput,
    MarketInputStatus,
    ModelSpec,
    ValuationTiming,
    XvaResult,
    XvaValuationPayload,
)
from .request_context import current_ip_hash
from .xva_schemas import CreditInput, XvaRequest, XvaResponse

EVENT_TYPE = "xva.valuation"
#: Where the recorded request holds the credit curves of the counterparty and of
#: the bank, when the request names an issuer.
CREDIT_CURVES = "credit_curves"

#: The version of ISDA SIMM the runs recorded before a request named one were
#: computed under. A fact about the past: it does not follow the default.
FIRST_RECORDED_SIMM_VERSION = "2.8+2512"
#: The scheme an event names: how the state is drawn, how the exposure is
#: integrated over the dates (#886: the mean of each period on a grid that
#: brackets the payments; a record without it counted each period for its last
#: date) and, under initial margin, that each side has its own amount (#824)
#: and that an option's curvature is scaled at the standard expiries (#825). A
#: record under initial margin without the suffix comes from an engine that did
#: neither. Under wrong-way risk it also names what the hazard is solved for
#: (#896: the market's CDS, period by period; a record without it averaged the
#: survival under the measure of the simulation).
SCHEME = "exact"
INTEGRAL_SCHEME = "mean exposure of each period"
MARGIN_SCHEME = "two-sided margin at standard expiries"
HAZARD_SCHEME = "hazard solved on the CDS of each period"
#: The options on a share are each worth their own volatility of its smile
#: (#173); a record without it valued them all at one.
SMILE_SCHEME = "options on the smile of their share"


def _market_inputs(response: XvaResponse) -> list[MarketInput]:
    return [
        MarketInput(
            name=name,
            source=source,
            as_of=as_of,
            status=MarketInputStatus.OBSERVED,
            value_hash=valuation.value_hash(value),
        )
        for name, source, as_of, value in xva.market_inputs(response)
    ]


def _result(response: XvaResponse) -> XvaResult:
    return XvaResult(
        cva=response.adjustments.cva.value,
        cva_std_error=response.adjustments.cva.error,
        dva=response.adjustments.dva.value,
        dva_std_error=response.adjustments.dva.error,
        epe=response.exposure.epe,
        peak_pfe=max(response.exposure.pfe),
    )


def _scheme(req: XvaRequest, response: XvaResponse) -> str:
    parts = [SCHEME, INTEGRAL_SCHEME]
    if response.initial_margin is not None:
        parts.append(MARGIN_SCHEME)
    if req.wrong_way_risk or req.wrong_way_rates or req.own_wrong_way_risk:
        parts.append(HAZARD_SCHEME)
    if any(e.option_smiles for e in response.market.equities):
        parts.append(SMILE_SCHEME)
    return ", ".join(parts)


def payload(
    req: XvaRequest, response: XvaResponse, trades: bool = False
) -> XvaValuationPayload:
    request = req.model_dump(mode="json")
    if trades:
        # A netting set of a portfolio is not named by its id: its trades
        # are part of what was asked. The portfolio itself is not recorded.
        request["trades"] = [
            t.model_dump(
                mode="json",
                include={
                    "kind", "currency", "quantity", "payer", "notional",
                    "fixed_rate", "foreign_rate", "start", "tenor", "maturity",
                },
            )
            | ({"underlying": t.underlying} if t.underlying else {})
            | ({"exercise_times": t.exercise_times} if t.exercise_times else {})
            | ({"script": t.script} if t.kind == "equity_script" else {})
            for t in response.trades
        ]  # fmt: skip
    curves = (response.market.counterparty, response.market.own)
    if any(c.issuer is not None for c in curves):
        # The trades behind these curves leave their window day after day, and a
        # day may have a usable curve or not: both curves are recorded whole,
        # those of a rating included, and a replay runs on them.
        request[CREDIT_CURVES] = [c.model_dump(mode="json") for c in curves]
    hw = response.market.hull_white
    return XvaValuationPayload(
        request=request,
        request_hash=valuation.value_hash(request),
        model=ModelSpec(
            name="hull_white_one_factor",
            params={"mean_reversion": hw.mean_reversion, "sigma": hw.sigma},
        ),
        engine=EngineSpec(
            name="hull_white_exposure",
            n_paths=response.paths,
            seed=response.seed,
            scheme=_scheme(req, response),
            device=response.device,
        ),
        market_inputs=_market_inputs(response),
        result=_result(response),
        timing=ValuationTiming(duration_ms=response.compute_ms),
        code=CodeVersion.current(),
        ip_hash=current_ip_hash(),
    )


# ── Replay ───────────────────────────────────────────────────────────────────


class DriftedFigure(BaseModel):
    name: str
    recorded: float
    replayed: float


class XvaReplayResponse(BaseModel):
    event_id: str
    portfolio: str
    outcome: valuation_replay.ReplayOutcome
    recorded: XvaResult
    replayed: XvaResult
    #: The figures that differ, whatever the outcome.
    differences: list[DriftedFigure]
    drifted_inputs: list[valuation_replay.DriftedInput]
    #: Where the paths ran: the GPU and the CPU agree to 1e-12, not bit for bit.
    recorded_device: str | None
    replayed_device: str
    #: What this engine cannot reproduce of the record, in plain terms.
    limits: list[str]
    recorded_code: valuation_replay.CodeBuild
    current_code: valuation_replay.CodeBuild


def _limits(body: dict[str, Any], response: XvaResponse) -> list[str]:
    margin = response.initial_margin
    recorded_scheme = body.get("engine", {}).get("scheme") or ""
    limits = []
    if INTEGRAL_SCHEME not in recorded_scheme:
        limits.append(
            "This run was recorded by an engine that counted the exposure of each "
            "period at its last date, on a grid without a date on either side of "
            "each payment. Where payments are made during the margin period of a "
            "collateral agreement its CVA was too large (by a quarter on a ten-year "
            "swap without threshold); without an agreement, about 3 % too small. "
            "This engine cannot give it back."
        )
    if (
        body.get("request", {}).get("wrong_way_risk")
        and HAZARD_SCHEME not in recorded_scheme
    ):
        limits.append(
            "This run was recorded by an engine that solved the hazard of the "
            "wrong-way risk scenario on the plain average of the scenarios, which "
            "did not reprice the counterparty's CDS. Its CVA was off by about 8 % "
            "on a ten-year swap at a parameter of 10: too large where the netting "
            "set gains when rates rise, too small where it gains when they fall, "
            "and the other way round for a negative parameter. This engine cannot "
            "give it back."
        )
    if (
        margin is None
        or MARGIN_SCHEME in recorded_scheme
        or margin.expected_posted == margin.expected
    ):
        return limits
    return limits + [
        "This run was recorded by an engine that took the margin received for the "
        "margin posted as well, and that gave too low a curvature margin to an "
        "option expiring between two of ISDA SIMM's standard expiries. The netting "
        "set holds options: a figure computed under those margins may differ from "
        "the recorded one for that reason, and this engine cannot give it back."
    ]


#: The demo netting sets that hold a Bermudan.
_BERMUDAN_PORTFOLIOS = ("bermudan", "cancellable")


def replay(event: dict[str, Any]) -> XvaReplayResponse:
    body = event["payload"]
    request = dict(body.get("request", {}))
    if request.get("portfolio") == "ledger":
        raise valuation_replay.NotAValuation(
            "this xVA is that of a netting set of a portfolio: the event records "
            "the terms of its trades, not the ledger they came from, so it cannot "
            "be run again"
        )
    request.setdefault("simm_version", FIRST_RECORDED_SIMM_VERSION)
    if "simm_rates" not in request:
        # Before the choice existed (#154 S1, S2), SIMM was computed to zero
        # rates, and `auto` gave the regression model to a Bermudan.
        request["simm_rates"] = "zero"
        csa = request.get("csa")
        if (
            csa
            and request.get("portfolio") in _BERMUDAN_PORTFOLIOS
            and csa.get("initial_margin_model", "auto") == "auto"
        ):
            request["csa"] = {**csa, "initial_margin_model": "regression"}
    try:
        req = XvaRequest.model_validate(request)
    except ValidationError as exc:
        raise valuation_replay.NotAValuation(
            f"the recorded request is no longer valid for an xVA: {exc}"
        ) from exc

    recorded_curves = request.get(CREDIT_CURVES)
    if recorded_curves:
        counterparty, own = map(CreditInput.model_validate, recorded_curves)
        response = xva.compute(req, credit_curves=(counterparty, own))
    else:
        response = xva.compute(req)

    recorded = XvaResult(**body["result"])
    replayed = _result(response)
    before, after = recorded.model_dump(), replayed.model_dump()
    differences = [
        DriftedFigure(name=n, recorded=before[n], replayed=after[n])
        for n in before
        if not valuation_replay._same(before[n], after[n])
    ]
    drifted = valuation_replay._drifted(
        body.get("market_inputs", []), _market_inputs(response)
    )
    recorded_code, current_code = valuation_replay.code_builds(body)

    if drifted:
        outcome = valuation_replay.ReplayOutcome.DRIFTED_INPUTS
    elif recorded_code != current_code:
        outcome = valuation_replay.ReplayOutcome.DRIFTED_CODE
    elif not differences:
        outcome = valuation_replay.ReplayOutcome.REPRODUCED
    else:
        outcome = valuation_replay.ReplayOutcome.NOT_REPRODUCED

    return XvaReplayResponse(
        event_id=str(event["event_id"]),
        portfolio=req.portfolio,
        outcome=outcome,
        recorded=recorded,
        replayed=replayed,
        differences=differences,
        drifted_inputs=drifted,
        recorded_device=body.get("engine", {}).get("device"),
        replayed_device=response.device,
        limits=_limits(body, response),
        recorded_code=recorded_code,
        current_code=current_code,
    )
