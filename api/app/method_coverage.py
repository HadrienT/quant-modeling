"""Which method prices which library product, and in which start case
(blueprint/wp/36-term-sheet-schedules.md, D4 and D5).

Monte Carlo prices any script. A closed form (engine 'analytic') or the 1D
PDE (engine 'pde') prices a template it recognises; each entry here
declares the start cases it covers:

- `now`: the product starts on the valuation date;
- `later`: a forward start;
- `already`: started before the valuation date, its past fixed on the
  stored closes (the strike struck on the start's close, a barrier already
  crossed or not).

An entry may cover a case on typed inputs only (`typed_only`): a forward
start depends on the forward smile, which no closed form here reads, so
Rubinstein's formula prices it under a flat Black-Scholes vol and not on a
ticker's smile.

The Pricing page reads these declarations (the catalog's `methods`) to grey
out a method with its reason; the API refuses a request outside them with
the same reason. Neither ever prices with another method in its place.
"""

from __future__ import annotations

from dataclasses import dataclass, field
from datetime import date
from typing import Dict, Optional, Tuple

NOW, LATER, ALREADY = "now", "later", "already"
CASES = (NOW, LATER, ALREADY)
METHODS = ("analytic", "pde", "mc")
NAMES = {"analytic": "Analytic", "pde": "PDE", "mc": "Monte Carlo"}
CASE_WORDS = {
    NOW: "starting on the valuation date",
    LATER: "starting later (a forward start)",
    ALREADY: "already started",
}


@dataclass(frozen=True)
class Coverage:
    starts: Tuple[str, ...]
    #: cases covered on typed inputs only, with the reason a market is not
    typed_only: Dict[str, str] = field(default_factory=dict)


_EQUITY_VANILLA = Coverage(
    (NOW, LATER, ALREADY),
    typed_only={
        LATER: "a forward start depends on the forward smile, which the closed "
        "form does not read: it prices one under a flat vol, typed"
    },
)

#: engine='analytic' (pricing_service._price_scripted_analytic and the
#: rates closed forms).
ANALYTIC: Dict[str, Coverage] = {
    "european-call": _EQUITY_VANILLA,
    "european-put": _EQUITY_VANILLA,
    "digital-call": Coverage((NOW, ALREADY)),
    "digital-put": Coverage((NOW, ALREADY)),
    "equity-forward": Coverage((NOW, ALREADY)),
    # issue 629: Andersen-Lake-Offengenden, continuous exercise (the
    # script's exercise dates, weekly by default, are the PDE's and the
    # Monte Carlo's)
    "american-call": Coverage((NOW, ALREADY)),
    "american-put": Coverage((NOW, ALREADY)),
    "variance-swap": Coverage(
        (NOW,),
        typed_only={
            NOW: "its fair variance on a market is the smile's log-contract, "
            "which the closed form does not replicate: it takes a typed flat vol",
        },
    ),
    # issue 606 (multi_asset_closed_form.py): started today, on performances;
    # rainbow-call stays Monte Carlo
    "basket-call": Coverage((NOW,)),
    "outperformance-option": Coverage((NOW,)),
    "worst-of-call": Coverage((NOW,)),
    "best-of-call": Coverage((NOW,)),
    "zero-coupon-bond": Coverage((NOW,)),
    "fixed-rate-bond": Coverage((NOW,)),
    "interest-rate-swap": Coverage((NOW,)),
    "european-swaption": Coverage((NOW,)),
}

#: engine='pde' (pde_library.PDE_PRODUCTS): a product already started has
#: its strike and barriers on the start's close, a barrier crossed or not.
_PDE = Coverage((NOW, ALREADY))
PDE: Dict[str, Coverage] = {
    slug: _PDE
    for slug in (
        "european-call",
        "european-put",
        "digital-call",
        "digital-put",
        "american-call",
        "american-put",
        "up-and-out-call",
        "double-barrier-call",
        "down-and-in-put",
        "one-touch",
        "double-no-touch",
    )
}


def start_case(start: Optional[date], valuation_date: date) -> str:
    if start is None or start == valuation_date:
        return NOW
    return LATER if start > valuation_date else ALREADY


def refusal(slug: str, method: str, case: str, typed: bool) -> Optional[str]:
    """Why `method` does not price `slug` in `case`, or None when it does."""
    from . import product_templates

    t = product_templates.get(slug)
    name = NAMES[method]
    if t.market == "rates" and case != NOW:
        return f"{name}: a rates product starts a few days after the valuation date"
    if case == ALREADY and (t.underlyings > 1 or t.quanto):
        return (
            f"{name}: no correlated history of its underlyings is stored, so it "
            "cannot start in the past"
        )
    if case == ALREADY and typed:
        return (
            f"{name}: started in the past, its fixings are a ticker's stored "
            "closes, which typed inputs lack"
        )
    if method == "mc":
        return None
    table = ANALYTIC if method == "analytic" else PDE
    cov = table.get(slug)
    if cov is None:
        what = "closed form" if method == "analytic" else "PDE"
        return f"{name}: no {what} for {t.title}"
    if case not in cov.starts:
        return f"{name}: does not cover a product {CASE_WORDS[case]}"
    if not typed and case in cov.typed_only:
        return f"{name}: {cov.typed_only[case]}"
    return None


#: The models a method prices under (pde_library): absent, any. The closed
#: forms are Black-Scholes whatever the model chosen.
MODELS = {"pde": ("auto", "local_vol", "black_scholes")}


def methods(slug: str) -> dict:
    """The catalog's declaration: method -> case -> {market, typed}, each
    the refusal's reason or None (covered), and the `models` it prices
    under when not all."""
    out = {}
    for m in METHODS:
        out[m] = {
            c: {
                "market": refusal(slug, m, c, False),
                "typed": refusal(slug, m, c, True),
            }
            for c in CASES
        }
        if m in MODELS:
            out[m]["models"] = list(MODELS[m])
    return out


def default_method(slug: str) -> str:
    """The method a product opens on (the maintainer, 2026-12-12, Q1): the
    PDE when it covers the product started today, Monte Carlo otherwise;
    never Analytic, which the user picks."""
    return "pde" if refusal(slug, "pde", NOW, False) is None else "mc"
