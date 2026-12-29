"""The smile between the options on a share in the exposure engine
(blueprint/wp/23-xva.md, "The smile between the options on a share", #173).

The share has one volatility in the simulation, that of the option it is
calibrated on (or one per period). Its European, American and digital options
are not valued at it: for each of their expiries the library is given the day's
smile and writes them on the share that has the market's law at that expiry
(`qm.xva_share_smile`, models/rates/smile_map.hpp), so that each is worth its
own implied volatility.

Where that cannot be done the options keep the volatility of the simulation,
and it is said: a proxied volatility has no smile, a jump at default is not
computed with one, and the quotes of an expiry may hold an arbitrage. A
product written as a script always reads the simulated share itself.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Callable, Dict, List, Optional, Sequence, Tuple

import quantmodeling as qm

from .spot_volatility import years

#: The trades on a share that are valued on its smile.
KINDS = ("equity_option", "american_option", "equity_digital")


@dataclass(frozen=True)
class OptionSmile:
    """What the options of one expiry on a share are valued on."""

    expiry: float
    #: (strike, Black volatility, its derivative to the strike), by strike.
    quotes: Tuple[Tuple[float, float, float], ...]
    #: The strikes between which the quotes are followed.
    low: float
    high: float
    #: Whether an arbitrage in the quotes stopped them there.
    cut_low: bool
    cut_high: bool

    def beyond(self, strike: float) -> bool:
        """Whether an arbitrage keeps this strike from its own volatility."""
        return (self.cut_low and strike < self.low) or (
            self.cut_high and strike > self.high
        )


def read(
    name: str,
    volatility: Callable[[float, float], float],
    strikes: Dict[float, List[float]],
    discount: Tuple[Sequence[float], Sequence[float]],
    hull_white: Tuple[float, float],
    asset: dict,
) -> Tuple[Tuple[OptionSmile, ...], List[str]]:
    """The smile of each expiry of `strikes`, {expiry: the strikes of its
    options}, on the share `asset` as qm.xva_netting_set takes it, and what has
    to be said of them. `volatility(strike, expiry)` is the market's."""
    found: List[OptionSmile] = []
    said: List[str] = []
    for expiry in sorted(strikes):
        try:
            got = qm.xva_share_smile(
                lambda strike, at=expiry: volatility(strike, at),
                *discount,
                hull_white,
                asset,
                expiry,
            )
        except RuntimeError as exc:
            said.append(
                f"The smile of {name} at {years(expiry)} cannot be used ({exc}): its "
                "options of that expiry are valued at the volatility the share is "
                "simulated with."
            )
            continue
        smile = OptionSmile(
            expiry,
            tuple(got["quotes"]),
            got["low"],
            got["high"],
            got["cut_low"],
            got["cut_high"],
        )
        found.append(smile)
        beyond = sorted({k for k in strikes[expiry] if smile.beyond(k)})
        if beyond:
            said.append(
                f"The smile of {name} at {years(expiry)} holds an arbitrage outside "
                f"the strikes {smile.low:g} to {smile.high:g}, and is not followed "
                f"there: the options struck at {', '.join(f'{k:g}' for k in beyond)} "
                "are not worth their own implied volatility."
            )
    return tuple(found), said


def at(smiles: Sequence[OptionSmile], expiry: float) -> Optional[OptionSmile]:
    """The smile of this expiry, as the library looks it up."""
    return next((s for s in smiles if abs(s.expiry - expiry) < 1e-9), None)


__all__ = ["KINDS", "OptionSmile", "at", "read"]
