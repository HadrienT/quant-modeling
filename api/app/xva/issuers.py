"""The credit curve of a named issuer in the xVA, from its traded CDS (#928).

**Off by default.** `QM_XVA_CDS=1` turns it on for a server; without it a request
that names an issuer is refused, and every curve is a rating's, as before. The
switch alone moves no figure of the site: it lets a request name an issuer, which
the front end does not do.

With it on, a request may name the counterparty or the bank among `ISSUERS`. Its
curve is then the one `issuer_credit.py` builds from the CDS trades DTCC
publishes. The rating of the request still sets what is regulatory: the
probability of default of the capital and the risk weight of its class.

**Two methods side by side.** A named issuer keeps its rating's spread when its
trades give no curve that day, when they give one whose last maturity is too
short to say anything of a long netting set (`MIN_LAST_YEARS`), or when nothing
says on which side of the coupon they lie, which is the case of every European
bank (`REFERENCE_MISSING`). `CreditInput.source` says which method was used and
`CreditInput.not_cds` why it is not the CDS: a rating spread is a bond spread,
so the two are not comparable to within a basis.

**After the last maturity**, five years for most, the hazard rate is held at its
mean up to there, which is holding the spread flat; not at its last step, as
`IssuerCurve` does. The last step lies between two quotes and depends on which
maturities traded: with four and a half and five years it can be nearly twice
the five-year spread, with five years alone it is that spread. Held at the last
step, the CVA of a ten-year swap moved by 27 % of the rating's from one day to
the next while the five-year spread moved by a basis point. The price is a level
that is rather too low, since spreads mostly rise with maturity. Measurements:
WP 20, last section.
"""

from __future__ import annotations

import logging
import math
import os
import threading
from dataclasses import dataclass
from datetime import date, timedelta
from typing import Dict, List, Optional, Tuple

import quantmodeling as qm

from .. import db, issuer_credit, rates_derivatives
from ..xva_schemas import CdsQuoteOut, CreditInput
from .base import XvaInputError

logger = logging.getLogger(__name__)

#: Days of messages read behind a curve: its window of trades, and enough before
#: it for a correction to find its trade and for a UPI to be given its issuer.
MESSAGE_DAYS = 45
#: The last messages may be this old: a long weekend and a day.
MAX_AGE_DAYS = 5
#: A curve that stops before this says nothing of the five-year point, on which
#: single-name CDS trade: past its last maturity it is only held flat.
MIN_LAST_YEARS = 4.0
#: Where the hazard rate held after the last maturity ends, in years: later than
#: any netting set.
HELD_UNTIL = 100.0
#: The maturity of `CreditInput.spread`, the one of the rating's spread.
SPREAD_MATURITY = 5.0


@dataclass(frozen=True)
class Issuer:
    name: str
    red_entity: str
    #: Its trades publish no spread and nothing settles their amounts.
    reference_missing: bool = False


#: The large banks whose senior CDS trade, by the entity code of data-ingest's
#: docs/sources.md.
ISSUERS: Dict[str, Issuer] = {
    "bank_of_america": Issuer("Bank of America", "0G655D"),
    "citigroup": Issuer("Citigroup", "189BFD"),
    "goldman_sachs": Issuer("Goldman Sachs", "3B955H"),
    "jpmorgan_chase": Issuer("JPMorgan Chase", "4C933G"),
    "morgan_stanley": Issuer("Morgan Stanley", "678B8A"),
    "wells_fargo": Issuer("Wells Fargo", "9DDGBA"),
    "barclays": Issuer("Barclays", "GG8839", True),
    "bnp_paribas": Issuer("BNP Paribas", "05ABBF", True),
    "credit_agricole": Issuer("Crédit Agricole", "FH49GG", True),
    "deutsche_bank": Issuer("Deutsche Bank", "2H6677", True),
    "hsbc": Issuer("HSBC Holdings", "4E46A8", True),
    "societe_generale": Issuer("Société Générale", "8B69AP", True),
    "ubs": Issuer("UBS Group", "HL629G", True),
}

REFERENCE_MISSING = (
    "DTCC publishes the amount of its CDS trades without a spread or a sign, and "
    "no source says on which side of the coupon they trade"
)


def enabled() -> bool:
    return os.environ.get("QM_XVA_CDS", "") == "1"


def find(key: str) -> Issuer:
    """The issuer a request names, refused when the server does not take them."""
    if not enabled():
        raise XvaInputError(
            "This server takes credit curves by rating only: leave the issuer out."
        )
    if key not in ISSUERS:
        raise XvaInputError(
            f"Unknown issuer {key!r}: one of {', '.join(sorted(ISSUERS))}."
        )
    return ISSUERS[key]


# ── The trades of the day ────────────────────────────────────────────────────

_lock = threading.Lock()
_Days = Tuple[date, Optional[date]]
_last: Optional[Tuple[_Days, issuer_credit.TradeBook, issuer_credit.SwapCurves]] = None


def _market(
    today: date,
) -> Tuple[issuer_credit.TradeBook, issuer_credit.SwapCurves]:
    """The trades and the swap curves of the last day stored. One day is kept:
    reading them takes seconds, and they change once a day. The two sources are
    loaded apart, so a new day of either is a new entry."""
    global _last
    as_of = db.table_last_date("credit.dtcc_cds_trades", "report_date")
    if as_of is None or (today - as_of).days > MAX_AGE_DAYS:
        raise issuer_credit.IssuerCurveUnavailable(
            "No CDS trade in the store"
            if as_of is None
            else f"The latest CDS trades in the store are from {as_of.isoformat()}"
        )
    days = (as_of, db.table_last_date("rates.dtcc_swap_rates", "date"))
    with _lock:
        if _last is None or _last[0] != days:
            since = as_of - timedelta(days=MESSAGE_DAYS)
            _last = (
                days,
                issuer_credit.TradeBook(db.dtcc_cds_messages(since, as_of), as_of),
                issuer_credit.SwapCurves(
                    db.dtcc_swap_curves(rates_derivatives.SOFR_SWAP, since)
                ),
            )
        return _last[1], _last[2]


def cds_curve(
    issuer: Issuer, rating: str, recovery: float, today: Optional[date]
) -> CreditInput:
    """The curve of `issuer`; IssuerCurveUnavailable, with the reason, when its
    trades give none that the xVA can use."""
    if issuer.reference_missing:
        raise issuer_credit.IssuerCurveUnavailable(REFERENCE_MISSING)
    book, curves = _market(today or date.today())
    with _lock:  # SwapCurves builds its curves when asked for
        try:
            c = issuer_credit.issuer_curve(
                book, curves, issuer.red_entity, recovery=recovery
            )
        except issuer_credit.IssuerCurveUnavailable as exc:
            # The details, by entity code, are for the log; this is for a reader.
            logger.info("no CDS curve for %s: %s", issuer.name, exc)
            raise issuer_credit.IssuerCurveUnavailable(
                f"The CDS trades of {issuer.name} published up to "
                f"{book.as_of.isoformat()} give no curve: too few of them, or their "
                "spread cannot be told from the amount"
            ) from exc
        discount = curves.on(c.discount_as_of)
    last = (c.quotes[-1].maturity - c.as_of).days / 365.0
    if last < MIN_LAST_YEARS:
        raise issuer_credit.IssuerCurveUnavailable(
            f"The longest CDS of {issuer.name} with enough trades up to "
            f"{c.as_of.isoformat()} has {last:.1f} years left, under {MIN_LAST_YEARS:g}"
        )
    times, hazards = c.pillars()
    [survival] = qm.survival_probabilities(times, hazards, times[-1:])
    times = [*times, HELD_UNTIL]
    hazards = [*hazards, -math.log(survival) / times[-2]]
    survival = qm.survival_probabilities(times, hazards, [SPREAD_MATURITY])[0]
    return CreditInput(
        rating=rating,
        spread=par_spread(times, hazards, SPREAD_MATURITY, discount, recovery),
        hazard=-math.log(survival) / SPREAD_MATURITY,
        as_of=c.as_of,
        source="cds",
        issuer=issuer.name,
        times=times,
        hazards=hazards,
        quotes=[
            CdsQuoteOut(
                maturity=q.maturity,
                spread=q.quoted_spread,
                trades=q.trades,
                last_trade=q.last_trade,
            )
            for q in c.quotes
        ],
    )


def par_spread(
    times: List[float],
    hazards: List[float],
    maturity: float,
    discount: Tuple[List[float], List[float]],
    recovery: float,
) -> float:
    return qm.cds_legs(maturity, 0.01, times, hazards, *discount, recovery)[
        "par_spread"
    ]
