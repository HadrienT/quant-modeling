"""How far the figures of the FRTB page can be trusted, and where the rules come
from (blueprint/wp/37-frtb-sa.md §6, §7, §10, §11, §12, §15).

Nothing here depends on a run, so it goes with the list of portfolios. The
counts are those the comparisons assert: api/tests/test_frtb_evidence.py holds
each against them.
"""

from __future__ import annotations

from .frtb_schemas import FrtbCheck, FrtbEvidence, FrtbTextCheck

_EBA = "European Banking Authority, results of the 2025 benchmarking exercise"
_EBA_URL = (
    "https://eba.europa.eu/sites/default/files/2026-06/"
    "15f27c99-5c42-429b-bbac-d64cce671672/EBA%20Report%20results%20from%20the%20"
    "2025%20Market%20Risk%20Benchmarking%20Exercise%20-%20ASA.pdf"
)
_WP_URL = (
    "https://github.com/HadrienT/quant-modeling/blob/main/blueprint/wp/37-frtb-sa.md"
)
_CRR_URL = "https://eur-lex.europa.eu/eli/reg/2013/575/oj"

#: (agree, compared): the aggregation from given sensitivities, the charge from
#: the trades, the default risk.
AGGREGATION = (378, 393)
TRADES = (122, 151)
DEFAULT_RISK = (24, 35)
#: Portfolios of the second whose gap no cause was found for.
UNEXPLAINED = ("3009", "5027")

EVIDENCE = FrtbEvidence(
    texts=[
        FrtbTextCheck(
            rules="BASEL",
            url="https://www.bis.org/basel_framework/standard/MAR.htm",
            compared=False,
            statement="The exercise run by the European Banking Authority is under "
            "the EU text, which shares Basel's method. What is Basel's own was "
            "checked against a second calculation only.",
        ),
        FrtbTextCheck(
            rules="EU",
            url=_CRR_URL,
            compared=True,
            statement="The European Banking Authority publishes what banks compute "
            "under this text on common portfolios, and ours were put next to them.",
        ),
        FrtbTextCheck(
            rules="EU_RELIEF",
            url="https://eur-lex.europa.eu/eli/reg_del/2026/1221/oj",
            compared=True,
            statement="The EU calculation was compared with banks. The relief, a "
            "factor of 0.9 on the sensitivities, is later than that exercise.",
        ),
        FrtbTextCheck(
            rules="UK",
            url="https://www.prarulebook.co.uk/pra-rules/"
            "market-risk-advanced-standardised-approach-crr/01-01-2027",
            compared=False,
            statement="No bank publishes its capital under this text. It was "
            "checked against a second calculation only.",
        ),
        FrtbTextCheck(
            rules="US",
            url="https://www.occ.treas.gov/news-issuances/news-releases/2026/"
            "nr-ia-2026-112a.pdf",
            compared=False,
            statement="No bank publishes its capital under this text. It was "
            "checked against a second calculation only.",
        ),
    ],
    checks=[
        FrtbCheck(
            question="Are the weights and correlations applied correctly?",
            result=f"{AGGREGATION[0]} of {AGGREGATION[1]} charges equal the banks' "
            "median",
            detail="The authority gives sensitivities ready-made, so only the "
            "formulas are tested. All of our charges are within the range of the "
            "banks, 8 to 10 of them for each. EU text, high correlations.",
            source=_EBA,
            url=_EBA_URL,
        ),
        FrtbCheck(
            question="Is a trade turned into the right charge?",
            result=f"{TRADES[0]} of {TRADES[1]} portfolios agree with the banks",
            detail="Swaps, options, bonds, credit default swaps and shares, from the "
            "trade to the charge. A portfolio agrees when it is in the central half "
            "of the banks, or within 1 % of it; half of them are within 1.7 % of the "
            "median. Inputs the authority does not give were solved from the values "
            "it publishes, and many portfolios share the same trades.",
            source=_EBA,
            url=_EBA_URL,
        ),
        FrtbCheck(
            question="Is a default charged correctly?",
            result=f"{DEFAULT_RISK[0]} of {DEFAULT_RISK[1]} portfolios agree with "
            "the banks",
            detail="Same rule of agreement. Most of the others are a small "
            "difference between two large positions, which a small change of a "
            "price moves a lot.",
            source=_EBA,
            url=_EBA_URL,
        ),
        FrtbCheck(
            question="Were the five texts read correctly?",
            result="Two separate calculations agree on 20,000 random portfolios",
            detail="The second was written from the texts without seeing the first. "
            "Where a passage can be read two ways, both were set to the same "
            "reading. They could still share a mistake.",
            source="Work package 37, in the project's repository",
            url=_WP_URL,
        ),
    ],
    limits=[
        f"{TRADES[1] - TRADES[0]} of the {TRADES[1]} portfolios do not agree with the "
        f"banks. Most of the gaps have a known cause, at least in part; two have none "
        f"({' and '.join(UNEXPLAINED)} in the authority's numbering).",
        "The banks' figures test the size of a charge. They do not test its "
        "direction, and hardly how a hedge reduces a default charge: these rest on "
        "cases worked out by hand and on the second calculation.",
        "The portfolios of this page are ours. No bank has computed them.",
    ],
)
