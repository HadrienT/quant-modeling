"""Replay of a recorded valuation — blueprint WP 18e.

Re-runs the pricing a `pricing.valuation` event describes, and says what came
of it. Never a silent "it passes": the verdict names its cause.

| Outcome           | Meaning                                                        |
|-------------------|----------------------------------------------------------------|
| `reproduced`      | same market inputs (equal hashes), same code, same price       |
| `drifted_inputs`  | a market datum was revised since (data-ingest upserts): which  |
| `drifted_code`    | the API or the native library changed: from which build to which, and the price gap |
| `not_reproduced`  | same inputs, same code, different price                        |

The fourth outcome is a departure from the WP's three: with identical inputs
and code, a different price means the pricing is not deterministic at a fixed
seed — "a bug to fix, not a tolerance to widen" (WP 18e). Folding it into one
of the other three would hide exactly that bug.

The tolerance is relative 1e-12, i.e. equality up to the last bits of a
double: a replay runs the same code on the same inputs with the same seed, so
anything larger is a real difference.

An event of a hand-written payoff route retired by WP 36 lot 5 (`RETIRED`) is
replayed as the equivalent library term sheet on the same typed market and
by the same method (`replayed_as` names it); its code build differs from the
recording's, so the outcome says `drifted_code` with the price gap. A request
the library does not price the same way (a tree, an asset-or-nothing digital,
an Asian...) is answered "not replayable", with its recorded price, and is
never priced by another method.
"""

from __future__ import annotations

import math
from enum import Enum
from typing import Any

from pydantic import BaseModel, ValidationError

from . import valuation
from .audit.envelope import api_sha, lib_build_sha

REPRODUCTION_RTOL = 1e-12


class ReplayOutcome(str, Enum):
    REPRODUCED = "reproduced"
    DRIFTED_INPUTS = "drifted_inputs"
    DRIFTED_CODE = "drifted_code"
    NOT_REPRODUCED = "not_reproduced"


class CodeBuild(BaseModel):
    api_sha: str
    lib_build: str


class DriftedInput(BaseModel):
    name: str
    recorded_hash: str | None
    current_hash: str | None
    recorded_as_of: str | None
    current_as_of: str | None


class ReplayResponse(BaseModel):
    event_id: str
    product: str
    #: For an event of a retired route (WP 36 lot 5): the library product it
    #: was replayed as, `scripted_product:<slug>`; None for a current route.
    replayed_as: str | None = None
    outcome: ReplayOutcome
    recorded_npv: float
    replayed_npv: float
    npv_difference: float
    drifted_inputs: list[DriftedInput]
    recorded_code: CodeBuild
    current_code: CodeBuild


class NotAValuation(ValueError):
    """The event exists but cannot be replayed (wrong type, unknown product,
    a request the current API no longer accepts)."""


def code_builds(payload: dict[str, Any]) -> tuple[CodeBuild, CodeBuild]:
    """The build a recorded event names, and the build running now."""
    code = payload.get("code", {})
    recorded = CodeBuild(
        api_sha=str(code.get("api_sha", "unknown")),
        lib_build=str(code.get("lib_build", "unknown")),
    )
    current = CodeBuild(api_sha=api_sha(), lib_build=lib_build_sha())
    return recorded, current


def _same(a: float, b: float) -> bool:
    if math.isnan(a) or math.isnan(b):
        return math.isnan(a) and math.isnan(b)
    return abs(a - b) <= REPRODUCTION_RTOL * max(1.0, abs(a), abs(b))


def _drifted(
    recorded: list[dict[str, Any]], current: list[valuation.MarketInput]
) -> list[DriftedInput]:
    before = {i["name"]: i for i in recorded}
    after = {i.name: i for i in current}
    drifted = []
    # An input read on one side only is a change of code (a datum the pricer
    # started or stopped reading, WP 32 F5's forward curve), which the code
    # builds tell; a revision is the same input with another value.
    for name in sorted(before.keys() & after.keys()):
        b, a = before.get(name), after.get(name)
        b_hash = b["value_hash"] if b else None
        a_hash = a.value_hash if a else None
        if b_hash != a_hash:
            drifted.append(
                DriftedInput(
                    name=name,
                    recorded_hash=b_hash,
                    current_hash=a_hash,
                    recorded_as_of=b.get("as_of") if b else None,
                    current_as_of=a.as_of if a else None,
                )
            )
    return drifted


#: The products of the hand-written payoff routes, retired by WP 36 lot 5.
RETIRED = frozenset(
    {
        "vanilla",
        "american_vanilla",
        "asian",
        "dated_asian",
        "barrier",
        "digital",
        "lookback",
        "basket",
        "future",
        "zero_coupon_bond",
        "fixed_rate_bond",
        "autocall",
        "mountain",
        "variance_swap",
        "volatility_swap",
        "dispersion_swap",
        "fx_forward",
        "fx_option",
        "commodity_forward",
        "commodity_option",
        "quanto",
        "rainbow",
    }
)

#: The day the hand-written payoff routes left the API (WP 36 lot 5).
ROUTES_RETIRED_ON = "2026-12-12"

#: The engines of a retired route the library prices the same way.
_SAME_METHOD = {"analytic": "analytic", "pde": "pde", "mc": "mc"}


def _term_sheet(product_id: str, request: dict[str, Any]) -> dict[str, Any] | None:
    """The `scripted_product` request equivalent to a request of a retired
    route, on the same typed market (spot, rate, dividend, flat vol) and with
    the same method; None when the library has no such term sheet or does not
    price it by that method (blueprint/wp/36-term-sheet-schedules.md D7, the
    mapping of lot 4's portfolio migration)."""
    r = request
    spot = r.get("spot")
    if not spot or "strike" not in r or "maturity" not in r:
        return None
    side = "call" if r.get("is_call", True) else "put"
    k = float(r["strike"]) / float(spot)
    engine = str(r.get("engine", "analytic"))
    if product_id == "vanilla" and not r.get("is_american"):
        slug, terms = f"european-{side}", {"strike": k}
    elif product_id in ("vanilla", "american_vanilla"):
        slug, terms = f"american-{side}", {"strike": k}
    elif product_id == "digital" and r.get("payoff_type", "cash_or_nothing") == (
        "cash_or_nothing"
    ):
        slug, terms = f"digital-{side}", {
            "strike": k,
            "payout": float(r.get("cash_amount", 1.0)),
        }
        engine = "analytic"
    elif product_id == "future":
        slug, terms = "equity-forward", {
            "strike": k,
            "notional": float(r.get("notional", 1.0)),
        }
        engine = "analytic"
    else:
        return None
    method = _SAME_METHOD.get(engine)
    if method is None:  # a binomial or trinomial tree: no library engine
        return None
    sheet: dict[str, Any] = {
        "product": slug,
        "terms": terms,
        "maturity": float(r["maturity"]),
        "engine": method,
        "model": "black_scholes",
        "spot": float(spot),
        "rate": float(r.get("rate", 0.0)),
        "dividend": float(r.get("dividend", 0.0)),
        "vol": float(r.get("vol") or 0.2),
    }
    if method == "mc":
        sheet["n_paths"] = min(max(int(r.get("n_paths", 50_000)), 1_000), 5_000_000)
        sheet["seed"] = int(r.get("seed", 1))
    return sheet


def _retired(product_id: str, payload: dict[str, Any]) -> NotAValuation:
    npv = payload.get("result", {}).get("npv")
    return NotAValuation(
        f"not replayable: route retired on {ROUTES_RETIRED_ON}; the library has "
        f"no term sheet priced the same way for this {product_id} request "
        f"(recorded npv {npv})"
    )


def replay(event: dict[str, Any]) -> ReplayResponse:
    if event.get("type") != "pricing.valuation":
        raise NotAValuation(
            f"event {event.get('event_id')} is a {event.get('type')!r}, "
            "not a pricing.valuation"
        )
    payload = event["payload"]
    product_id = payload.get("product")
    request = payload["request"]
    run_as, replayed_as = product_id, None
    if product_id not in valuation.PRODUCTS:
        sheet = _term_sheet(product_id, request) if product_id in RETIRED else None
        if sheet is None:
            if product_id in RETIRED:
                raise _retired(product_id, payload)
            raise NotAValuation(f"unknown product {product_id!r}")
        run_as, request = "scripted_product", sheet
        replayed_as = f"scripted_product:{sheet['product']}"
    product = valuation.PRODUCTS[run_as]
    try:
        req = product.request.model_validate(request)
    except ValidationError as exc:
        raise NotAValuation(
            f"the recorded request is no longer valid for {product_id}: {exc}"
        ) from exc

    priced = valuation.price(run_as, req)

    recorded_npv = float(payload["result"]["npv"])
    replayed_npv = float(priced.response.npv)
    recorded_code, current_code = code_builds(payload)
    drifted = _drifted(payload.get("market_inputs", []), priced.market_inputs)

    if drifted:
        outcome = ReplayOutcome.DRIFTED_INPUTS
    elif recorded_code != current_code:
        outcome = ReplayOutcome.DRIFTED_CODE
    elif _same(recorded_npv, replayed_npv):
        outcome = ReplayOutcome.REPRODUCED
    else:
        outcome = ReplayOutcome.NOT_REPRODUCED

    return ReplayResponse(
        event_id=str(event["event_id"]),
        product=product_id,
        replayed_as=replayed_as,
        outcome=outcome,
        recorded_npv=recorded_npv,
        replayed_npv=replayed_npv,
        npv_difference=replayed_npv - recorded_npv,
        drifted_inputs=drifted,
        recorded_code=recorded_code,
        current_code=current_code,
    )
