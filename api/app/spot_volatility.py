"""The volatility of the exchange rate or of a share in the exposure engine,
constant by period and fitted expiry by expiry to the market's
(blueprint/wp/23-xva.md §20, M1): the request's `volatility_term_structure`.

Without it the spot has one volatility, which reprices one option. With it the
library solves one volatility per period (`cross_currency_fx_volatility_curve`)
and every expiry kept is repriced exactly. A quote under what the expiries
before it already give would need a negative variance: it is left out and
named, never clipped.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from typing import List, Optional, Sequence, Tuple

import quantmodeling as qm


@dataclass(frozen=True)
class Quote:
    """The Black volatility of an option on the forward to its expiry."""

    expiry: float
    volatility: float
    strike: Optional[float] = None


@dataclass(frozen=True)
class Point:
    quote: Quote
    #: The model's Black volatility at this expiry: the quote's when fitted.
    model: float
    #: The volatility of the spot over the period that ends here; None for a
    #: quote left out.
    spot_volatility: Optional[float]
    #: For a quote left out: the lowest volatility it could have had.
    lowest: Optional[float]


@dataclass(frozen=True)
class TermStructure:
    points: Tuple[Point, ...]

    @property
    def fitted(self) -> List[Point]:
        return [p for p in self.points if p.spot_volatility is not None]

    @property
    def periods(self) -> List[Tuple[float, float]]:
        """What qm.xva_netting_set takes as a volatility."""
        return [(p.quote.expiry, p.spot_volatility) for p in self.fitted]

    @property
    def quotes(self) -> List[Tuple[float, float]]:
        """What qm.xva_sensitivities takes as `market_volatilities`."""
        return [(p.quote.expiry, p.quote.volatility) for p in self.fitted]

    def average(self, expiry: float = math.inf) -> float:
        """The constant volatility of the same variance to `expiry`, or to the
        last one fitted when it comes before."""
        variance, last = 0.0, 0.0
        for end, volatility in self.periods:
            until = min(end, expiry)
            if until <= last:
                break
            variance += volatility**2 * (until - last)
            last = until
        return math.sqrt(variance / last)

    def warnings(self, name: str) -> List[str]:
        return [
            f"The market volatility of {name} at {years(p.quote.expiry)}, "
            f"{100 * p.quote.volatility:.1f} %, is left out of the calibration: with "
            f"the expiries before it and the interest rates it could not be under "
            f"{100 * p.lowest:.1f} %, or the variance in between would be negative."
            for p in self.points
            if p.lowest is not None
        ]


def years(t: float) -> str:
    months = 12.0 * t
    if t < 1.0 and abs(months - round(months)) < 0.05 and round(months) > 0:
        return f"{round(months)} month{'s' if round(months) > 1 else ''}"
    text = f"{t:.2f}".rstrip("0").rstrip(".")
    return f"{text} year{'' if text == '1' else 's'}"


def fit(
    domestic_hull_white: Tuple[float, float],
    foreign_hull_white: Tuple[float, float],
    correlations: Tuple[float, float, float],
    quotes: Sequence[Quote],
) -> TermStructure:
    """`quotes` by increasing expiry. RuntimeError when none can be fitted."""
    got = qm.cross_currency_fx_volatility_curve(
        domestic_hull_white,
        foreign_hull_white,
        correlations,
        [(q.expiry, q.volatility) for q in quotes],
        [q.expiry for q in quotes],
    )
    periods = dict(got["spot_volatility"])
    lowest = {expiry: least for expiry, _, least in got["left_out"]}
    return TermStructure(
        tuple(
            Point(q, model, periods.get(q.expiry), lowest.get(q.expiry))
            for q, model in zip(quotes, got["implied_volatilities"], strict=True)
        )
    )


__all__ = ["Point", "Quote", "TermStructure", "fit", "years"]
