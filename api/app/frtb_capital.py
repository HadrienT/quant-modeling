"""Market risk capital of a trial portfolio under the FRTB standardised
approach, for the five rule sets of the library (blueprint/wp/37-frtb-sa.md
§13): the sensitivities-based method, the default risk charge and the residual
risk add-on, from the trades.

The library computes (`qm.frtb_*`); this module says, for each text, in which
bucket and with which rating a trade goes, and adds the three charges up.
"""

from __future__ import annotations

import logging
import time
from dataclasses import dataclass
from datetime import date
from typing import Any, Dict, List, Mapping, Optional, Tuple, get_args

import quantmodeling as qm

from . import frtb_book, frtb_market
from .frtb_book import Deal
from .frtb_market import FrtbUnavailable
from .frtb_schemas import (
    FrtbCapital,
    FrtbClassCharge,
    FrtbDefaultBucket,
    FrtbMarketInput,
    FrtbRequest,
    FrtbResponse,
    FrtbRiskClass,
    FrtbScenarioTotal,
    FrtbTrade,
)
from .frtb_text import METHODOLOGY

logger = logging.getLogger("quantmodeling.api")

CURRENCY = "USD"

#: The library also has the two classes of securitisations, which no trade of the
#: page can reach.
SHOWN_CLASSES = get_args(FrtbRiskClass)


@dataclass(frozen=True)
class RuleSet:
    label: str
    text: str
    #: The bucket of an industrial company, investment grade and not: the texts
    #: number the credit buckets differently (MAR21.51, Table 3; Art. 325ah(1),
    #: Table 4, of the CRR and of the UK; US § .209(b)(2)(ii), Table 3).
    industrial: Tuple[str, str]
    #: The default risk quality of each rating used: MAR22.24, Table 2, and UK
    #: Art. 325y(1); CRR Art. 325y(1), Table 2, with the credit quality steps
    #: of S&P and Moody's (Implementing Regulation (EU) 2016/1799, Annex III);
    #: US § .210(b)(3), Table 1.
    qualities: Mapping[str, str]


_AGENCY = {"AAA": "AAA", "BBB": "BBB", "BB": "BB"}
_STEPS = {"AAA": "CQS1", "BBB": "CQS3", "BB": "CQS4"}
_GRADES = {"AAA": "INVESTMENT_GRADE", "BBB": "INVESTMENT_GRADE", "BB": "SPECULATIVE"}

RULES: Dict[str, RuleSet] = {
    "BASEL": RuleSet(
        "Basel",
        "Basel framework, MAR21 to MAR23, which each jurisdiction transposes",
        ("4", "12"),
        _AGENCY,
    ),
    "EU": RuleSet(
        "EU",
        "Regulation (EU) No 575/2013, Art. 325c to 325ay, without the relief",
        ("5", "14"),
        _STEPS,
    ),
    "EU_RELIEF": RuleSet(
        "EU, relief",
        "Regulation (EU) No 575/2013 with the relief of Delegated Regulation (EU) 2026/1221",
        ("5", "14"),
        _STEPS,
    ),
    "UK": RuleSet(
        "UK",
        "PRA Rulebook, PRA2026/1, Market Risk: Advanced Standardised Approach (CRR)",
        ("4", "12"),
        _AGENCY,
    ),
    "US": RuleSet(
        "US",
        "Final rule of the OCC, the Federal Reserve and the FDIC of 10 December 2026",
        ("4", "12"),
        _GRADES,
    ),
}

#: Large market capitalisation, advanced economy, "financials including
#: government-backed financials, real estate activities, technology": bucket 8 of
#: MAR21.77, Table 10, of Art. 325ap(1), Table 8, of the CRR and of the UK, and of
#: US § .209(b)(5)(ii), Table 8.
SHARE_BUCKET = "8"


def _factor_classes(book: List[Deal], rules: RuleSet) -> Dict[str, Any]:
    investment, speculative = rules.industrial
    issuers = {
        key: {
            "bucket": speculative if issuer.rating == "BB" else investment,
            "name": issuer.name,
            "factor": key.rsplit(":", 1)[1],
        }
        for deal in book
        for key, issuer in deal.issuers
    }
    return {"equities": {frtb_market.SHARE: SHARE_BUCKET}, "issuers": issuers}


def _default_exposures(
    book: List[Deal], values: List[float], rules: RuleSet
) -> List[Dict[str, Any]]:
    return [
        {
            "obligor": issuer.name,
            "bucket": "CORPORATE",
            "quality": rules.qualities[issuer.rating],
            "value": value,
            **terms,
        }
        for deal, value in zip(book, values)
        if deal.default
        for issuer, terms in [deal.default]
    ]


def _day(text: Optional[str]) -> Optional[date]:
    return date.fromisoformat(text) if text else None


def _capital(
    name: str, book: List[Deal], market: Dict[str, Any]
) -> Tuple[FrtbCapital, List[float]]:
    """The capital under one text, and the value of each trade."""
    rules = RULES[name]
    positions = qm.frtb_trade_sensitivities(
        [d.trade for d in book], market, _factor_classes(book, rules), rules=name
    )
    sbm = qm.frtb_sbm_capital(
        positions["sensitivities"],
        positions["curvature"],
        rules=name,
        reporting_currency=CURRENCY,
    )
    drc = qm.frtb_default_risk_charge(
        _default_exposures(book, positions["values"], rules), rules=name
    )
    # Every trade is vanilla: none has a residual risk (MAR23).
    residual = qm.frtb_residual_risk_add_on([], rules=name)
    binding = sbm["binding_scenario"]
    capital = FrtbCapital(
        rules=name,
        label=rules.label,
        text=rules.text,
        applies_from=_day(sbm["applies_from"]),
        applies_to=_day(sbm["applies_to"]),
        sensitivities=sbm["requirement"],
        binding_scenario=binding,
        multiplier=sbm["multiplier"],
        scenarios=[
            FrtbScenarioTotal(scenario=s, total=sbm["scenarios"][s]["total"])
            for s in ("LOW", "MEDIUM", "HIGH")
        ],
        classes=[
            FrtbClassCharge(
                risk_class=c,
                delta=charges["DELTA"]["value"],
                vega=charges["VEGA"]["value"],
                curvature=charges["CURVATURE"]["value"],
            )
            for c, charges in sbm["scenarios"][binding]["classes"].items()
            if c in SHOWN_CLASSES
        ],
        default_risk=drc["requirement"],
        default_buckets=[
            FrtbDefaultBucket(bucket=b, **charge)
            for b, charge in drc["buckets"].items()
            if charge["net_long"] or charge["net_short"]
        ],
        residual_risk=residual,
        total=sbm["requirement"] + drc["requirement"] + residual,
    )
    return capital, list(positions["values"])


def _unusable(exc: Exception) -> FrtbUnavailable:
    """The request holds no figure: what the library refuses is a stored one."""
    logger.warning("no market risk capital from the stored data: %s", exc)
    return FrtbUnavailable(f"The stored market data gives no capital: {exc}")


def compute(
    req: FrtbRequest, dates: Mapping[str, date] | None = None
) -> Tuple[FrtbResponse, List[frtb_market.Input]]:
    """The capital, and the market inputs it read. `dates`: the last day each
    input may come from, for a replay."""
    started = time.perf_counter()
    market = frtb_market.Market(req.as_of or date.today(), dates or {})
    try:
        book = frtb_book.deals(req.portfolio, market)
        argument = frtb_book.market_argument(book, market)
        results = [_capital(name, book, argument) for name in RULES]
    except (qm.InvalidInput, ArithmeticError) as exc:
        raise _unusable(exc) from exc
    values = results[0][1]
    inputs = list(market.inputs.values())
    response = FrtbResponse(
        portfolio=req.portfolio,
        as_of=market.as_of,
        trades=[
            FrtbTrade(label=d.label, terms=d.terms, value=v)
            for d, v in zip(book, values)
        ],
        capital=[capital for capital, _ in results],
        market=[
            FrtbMarketInput(
                label=i.label,
                value=i.value,
                unit=i.unit,
                source=i.source,
                as_of=i.as_of,
                status=i.status.value,
            )
            for i in inputs
        ],
        warnings=market.warnings,
        methodology=METHODOLOGY,
        compute_ms=(time.perf_counter() - started) * 1e3,
    )
    return response, inputs
