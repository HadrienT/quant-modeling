"""User-scoped portfolio persistence on the pluggable Storage backend (WP 04)."""

from typing import List, Optional

from .owner_names import directory
from .portfolio_ledger import QTY_EPS, holdings, migrate
from .portfolio_schemas import Portfolio, PortfolioSummary
from .storage import get_storage

_BASE_PREFIX = "portfolios"


def _key(portfolio_id: str, owner: str) -> str:
    return f"{_BASE_PREFIX}/{directory(owner)}/{portfolio_id}"


def _prefix_for(owner: str) -> str:
    return f"{_BASE_PREFIX}/{directory(owner)}/"


def _owned(pf: Portfolio, owner: str) -> bool:
    """A portfolio saved without an owner is its directory's."""
    return not pf.owner or pf.owner == owner.strip().lower()


def list_portfolios(owner: str) -> List[PortfolioSummary]:
    store = get_storage()
    summaries: List[PortfolioSummary] = []
    for key in store.list_keys(_prefix_for(owner)):
        data = store.read_json(key)
        if not data:
            continue
        try:
            pf = migrate(Portfolio(**data))
        except Exception:
            continue
        if not _owned(pf, owner):
            continue
        # Open positions come from the ledger. The value needs market data
        # (the valuation endpoints), so the list does not carry one.
        n_open = sum(1 for h in holdings(pf).values() if abs(h.quantity) > QTY_EPS)
        summaries.append(
            PortfolioSummary(
                id=pf.id,
                name=pf.name,
                created_at=pf.created_at,
                updated_at=pf.updated_at,
                n_positions=n_open + len(pf.positions),
                total_value=0.0,
            )
        )
    return summaries


def get_portfolio(portfolio_id: str, owner: str) -> Optional[Portfolio]:
    data = get_storage().read_json(_key(portfolio_id, owner))
    if not data:
        return None
    # An older form (positions before the ledger, hand-written derivatives
    # before the term sheets) is read in the current one.
    stored = Portfolio(**data)
    pf = migrate(stored)
    if not _owned(pf, owner):
        return None
    if pf.version != stored.version:
        # migrated once: written back, so a later read does not redo it
        save_portfolio(pf)
    return pf


def save_portfolio(portfolio: Portfolio) -> None:
    get_storage().write_json(
        _key(portfolio.id, portfolio.owner), portfolio.model_dump(mode="json")
    )


def delete_portfolio(portfolio_id: str, owner: str) -> bool:
    return get_storage().delete(_key(portfolio_id, owner))


def delete_all_portfolios(owner: str) -> int:
    store = get_storage()
    return sum(store.delete(key) for key in store.list_keys(_prefix_for(owner)))
