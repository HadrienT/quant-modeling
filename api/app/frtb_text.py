"""The methodology of the FRTB page, next to the code it describes, and how far
its figures were checked: the counts are those of the tests, which hold them to
this text (`test_frtb_page.py`)."""

from __future__ import annotations

from .frtb_schemas import FrtbCheck, FrtbSource
from .schemas import MethodologySection


def _section(title: str, *paragraphs: str) -> MethodologySection:
    return MethodologySection(title=title, paragraphs=list(paragraphs))


METHODOLOGY = [
    _section(
        "What is computed",
        "The own funds a bank would hold for the market risk of the portfolio under "
        "the standardised approach of the Fundamental Review of the Trading Book. "
        "It is the sum of three charges: the sensitivities-based method, the "
        "default risk charge and the residual risk add-on.",
        "The same trades go through five texts: the Basel standard, the EU "
        "regulation, the EU regulation with its temporary relief, the UK rule and "
        "the US rule. The figure is in US dollars, taken as the reporting currency "
        "under every text, so that the texts can be compared.",
    ),
    _section(
        "Sensitivities-based method",
        "Each trade is valued and differentiated by the library in every quote it "
        "reads. The derivatives are assigned to the tenors and buckets of the text, "
        "weighted, and aggregated with its correlations: delta, vega, and curvature "
        "for the options, the loss under a large shock beyond what the delta says.",
        "The aggregation is done three times, with low, medium and high "
        "correlations, and the largest total is kept. The charges by risk class are "
        "those of that scenario.",
        "The EU relief multiplies the result by 0.9 from 2027 to 2029. Its options "
        "on the maturities of the default risk charge are not taken.",
    ),
    _section(
        "Default risk charge",
        "The loss if each issuer defaulted at once, beyond what the spread already "
        "pays for. A short position offsets a long one on the same issuer in full, "
        "and those on others only in part, by the hedge benefit ratio.",
        "The weights depend on the rating. The US rule replaces the ratings by "
        "three grades.",
    ),
    _section(
        "Residual risk add-on",
        "A share of the notional of exotic trades. Every trade here is a plain one, "
        "so it is zero.",
    ),
    _section(
        "Trades and market",
        "The trades are dealt on the day shown, at the market: swaps at par, "
        "options at the money. The bond and the CDS are not those of real "
        "companies: each has, at every maturity, the spread of the ICE BofA index "
        "of its rating, and a recovery of 40 %.",
        "Dollar rates are SOFR swaps and swaptions traded and published by DTCC; "
        "the euro curve is the AAA government curve of the ECB, which stands for "
        "the risk-free one. Options are valued at one volatility each, moved in "
        "parallel: the smile does not move with the spot.",
    ),
    _section(
        "Limits",
        "Securitisations, and indices or funds looked through, are not covered. The "
        "US rule has other components of market risk, which are not here.",
        "Where a text is unclear, the reading taken is written in the project's "
        "work package 37.",
        "A teaching tool, not a regulatory calculation.",
    ),
]

VERDICT = (
    "Good enough to learn from and to compare the texts, not to report a bank's "
    "capital. The EU text is the best tested: its figures were compared with those of "
    "real banks. Basel, the EU relief, the UK and the US rest on a second reading of "
    "the texts, because we found no bank figures to compare them with."
)

_EU = "EU, without the relief"

CHECKS = [
    FrtbCheck(
        what="The rules, from sensitivities given in advance",
        against="Up to 10 banks, 2025 exercise of the European Banking Authority",
        covers=_EU,
        result="378 of 393 figures equal the banks' median to the unit, and all 393 "
        "are between the lowest and the highest bank.",
        limit="Four of the 378 follow the banks' practice where the letter of the text "
        "gives another figure. Only one of the three correlation scenarios is "
        "published. 158 of the figures hold a single instrument and test little more "
        "than a weight.",
    ),
    FrtbCheck(
        what="The sensitivities charge, from the trades",
        against="The banks of the same exercise, on real shares, bonds, swaps and "
        "options",
        covers=_EU,
        result="122 of 151 portfolios fall in the central half of the banks (between "
        "the lower and upper quartiles), or within 1 % of it. Half of the 151 are "
        "within 1.7 % of the median.",
        limit="29 disagree: most gaps have a cause, two have none that we found. Before "
        "corrections made once the banks' figures were known, 50 of the first 77 and 59 "
        "of the 74 added later agreed. Many portfolios combine the same instruments. "
        "Prices missing from our data were solved from the banks' own values, so this "
        "tests the capital and not the prices. It would not notice every sign reversed.",
    ),
    FrtbCheck(
        what="The default risk charge",
        against="The banks of the same exercise",
        covers=_EU,
        result="24 of 35 portfolios fall in the central half of the banks, or within "
        "1 % of it.",
        limit="It was 23 of 34 before two corrections made once the banks' figures were "
        "read. They hardly test how a short position offsets a long one, which the "
        "Credit portfolio shows: that rests on cases worked by hand and on the second "
        "implementation.",
    ),
    FrtbCheck(
        what="The rules, written twice",
        against="A second implementation, made from the texts without seeing the first",
        covers="All five",
        result="The same figures on thousands of random portfolios.",
        limit="Both can misread a passage in the same way. It happened twice in the "
        "rules of default and residual risk, and a review found both.",
    ),
    FrtbCheck(
        what="The four portfolios of this page",
        against="Nothing: they are ours, and no bank reports them",
        covers="None",
        result="Not checked directly. Under the EU text they go through the code that "
        "the EBA's portfolios test.",
        limit="How each trade is filed under a text, by sector and rating, is ours. The "
        "issuers of the bond and of the CDS are not real companies but averages by "
        "rating, and each option has one volatility.",
    ),
]

_REPOSITORY = "https://github.com/HadrienT/quant-modeling/blob/main/"

SOURCES = [
    FrtbSource(
        title="Basel framework, market risk (MAR)",
        url="https://www.bis.org/basel_framework/standard/MAR.htm",
    ),
    FrtbSource(
        title="EU: Regulation (EU) No 575/2013, as of 1 January 2027",
        url="https://eur-lex.europa.eu/legal-content/EN/TXT/"
        "?uri=CELEX:02013R0575-20270101",
    ),
    FrtbSource(
        title="EU, relief: Delegated Regulation (EU) 2026/1221",
        url="https://eur-lex.europa.eu/eli/reg_del/2026/1221/oj/eng",
    ),
    FrtbSource(
        title="UK: PRA Rulebook, in force on 1 January 2027",
        url="https://www.prarulebook.co.uk/pra-rules/"
        "market-risk-advanced-standardised-approach-crr/01-01-2027",
    ),
    FrtbSource(
        title="US: final rule of 10 December 2026",
        url="https://www.occ.gov/news-issuances/news-releases/2026/nr-ia-2026-112a.pdf",
    ),
    FrtbSource(
        title="EBA: report on the 2025 benchmarking exercise",
        url="https://www.eba.europa.eu/sites/default/files/2026-06/"
        "15f27c99-5c42-429b-bbac-d64cce671672/EBA%20Report%20results%20from%20the%20"
        "2025%20Market%20Risk%20Benchmarking%20Exercise%20-%20ASA.pdf",
    ),
    FrtbSource(
        title="Every comparison, gap and reading (work package 37)",
        url=_REPOSITORY + "blueprint/wp/37-frtb-sa.md",
    ),
    FrtbSource(
        title="The code of the rules",
        url=_REPOSITORY + "src/risk/regulatory/frtb_sbm.cpp",
    ),
]
