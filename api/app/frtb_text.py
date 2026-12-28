"""The methodology shown on the FRTB page, next to the code it describes."""

from __future__ import annotations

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
        "No bank publishes its capital under the UK and US texts: their figures "
        "were checked against a second, independent implementation, not against a "
        "supervisor. The aggregation under the EU text was compared with the "
        "results of the 2025 benchmarking exercise of the EBA. Where a text is "
        "unclear, the reading taken is written in the project's work package 37.",
        "A teaching tool, not a regulatory calculation.",
    ),
]
