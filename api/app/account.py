"""What the GDPR gives an account holder: a copy of their data (art. 15 and
20) and its erasure (art. 17).

An account owns three things on the server: its record in the user store, its
portfolios, and its research families with their rows of the trial ledger
(issue #623). The ledger is append-only by design (quant-backtest ADR-014): the
export carries it; the erasure deletes the account's owner key, the only link
from its rows to the account inside the ledger, and the rows stay without a
name. The assistants keep no history server-side (the browser sends it with
each message).

The audit trail is append-only by design, so it outlives the account: it keeps
the username, and its `backtest.run` events hold the username beside the family
and the ledger rows, which is a link to those rows for as long as the event is
kept. That is until its monthly partition expires: 12 months after the month
ends (quant-platform `AUDIT_RETENTION_MONTHS`), or 60 when the month holds a
`trading.*` event of quant-trading (its migration `0007_retention_policy.sql`).
The privacy policy says so (issue #835; `api/tests/test_privacy_claims.py`).
"""

from __future__ import annotations

from datetime import datetime, timezone
from typing import List

from pydantic import BaseModel

from . import owner_files
from .auth import UserInfo, forget_user, user_info
from .backtest import family as research
from .backtest import ledger
from .backtest.schemas import LedgerTrial, ResearchFamily
from .portfolio_schemas import Portfolio
from .portfolio_storage import delete_all_portfolios, get_portfolio, list_portfolios


class ExportedFamily(BaseModel):
    family: ResearchFamily
    trials: List[LedgerTrial]


class AccountExport(BaseModel):
    exported_at: str
    account: UserInfo
    portfolios: List[Portfolio]
    research_families: List[ExportedFamily] = []
    not_included: List[str]


_NOT_INCLUDED = [
    "Portfolios made without an account, the last underlying picked and the "
    "theme are stored in your browser only. The server receives such a "
    "portfolio to compute on it and does not save it, but an xVA run records "
    "its trades in the audit trail.",
    "The audit trail (sign-ins, API requests, pricings, xVA runs, backtests, "
    "assistant conversations without their text) is not part of this export. "
    "It is deleted by whole months, normally 12 months after the month ends; "
    "a month that also holds records of the publisher's paper-trading service "
    "is kept for 60 months. Most backtest entries hold your username with the "
    "research family and the ledger entries of the run, also after the account "
    "is deleted.",
    "Web server logs (30 days) and request traces (3 days) are not part of "
    "this export.",
]


def export_account(username: str) -> AccountExport:
    portfolios = [
        pf
        for summary in list_portfolios(username)
        if (pf := get_portfolio(summary.id, username)) is not None
    ]
    book = ledger.get_ledger()
    owner = research.owner_key(username, create=False)
    default = research.default_family_id(username)
    families = [
        ExportedFamily(
            family=research.family_out(f, default),
            trials=[research.trial_out(t) for t in book.trials(f.id)],
        )
        for f in (book.families(owner) if owner else [])
    ]
    return AccountExport(
        exported_at=datetime.now(timezone.utc).isoformat(),
        account=user_info(username),
        portfolios=portfolios,
        research_families=families,
        not_included=_NOT_INCLUDED,
    )


def delete_account(username: str) -> None:
    """Data first, then the record: an interruption in between leaves an
    account without portfolios, never portfolios without an account."""
    delete_all_portfolios(username)
    research.forget_owner(username)
    forget_user(username)
    owner_files.forget(username)
