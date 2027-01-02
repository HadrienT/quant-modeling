"""Which pages of the site are shown to visitors.

An administrator hides a page from the admin panel; the front drops it from
the navigation and the command palette, and a visitor who follows a link to it
sees a "not available" page. Administrators keep seeing every page.

This is presentation, not access control: the API routes behind a hidden page
stay open. The list lives in the key/value store (`storage.py`), so it
survives a restart and is shared by every worker.
"""

from __future__ import annotations

from datetime import datetime, timezone

from pydantic import BaseModel, Field

from .storage import get_storage

#: The pages that can be hidden: the navigation's (`web/src/shared/config/pages.ts`,
#: checked by `api/tests/test_site_pages.py`). The home page, the legal pages,
#: the profile and the admin panel itself are always shown.
HIDEABLE_PAGES: tuple[str, ...] = (
    "/price",
    "/scripting",
    "/market",
    "/credit",
    "/market-making",
    "/xva",
    "/frtb",
    "/desk",
    "/simulation",
    "/portfolio",
    "/backtest",
    "/visualize",
    "/products",
    "/infrastructure",
    "/about",
)

#: Hidden until an administrator shows them: pages delivered but not opened yet.
HIDDEN_AT_FIRST: tuple[str, ...] = ("/frtb", "/desk")

_KEY = "site/pages"


class SitePages(BaseModel):
    hidden: list[str] = Field(default_factory=list)
    updated_at: str | None = None
    updated_by: str | None = None


class _Stored(SitePages):
    #: The pages of `HIDDEN_AT_FIRST` that existed at the last change: a
    #: decision was then made about them. Absent before the first of them.
    decided: list[str] = Field(default_factory=list)


class SitePagesUpdate(BaseModel):
    hidden: list[str]
    #: The pages the caller's panel lists. A panel opened before a page was
    #: delivered sends a list without it, which must not show it.
    known: list[str] | None = None


class UnknownPage(ValueError):
    pass


def _load() -> _Stored:
    raw = get_storage().read_json(_KEY)
    return _Stored() if raw is None else _Stored.model_validate(raw)


def load() -> SitePages:
    stored = _load()
    hidden = set(stored.hidden) | (set(HIDDEN_AT_FIRST) - set(stored.decided))
    return SitePages(
        # A page removed from the site since it was hidden must not linger.
        hidden=[p for p in HIDEABLE_PAGES if p in hidden],
        updated_at=stored.updated_at,
        updated_by=stored.updated_by,
    )


def save(hidden: list[str], *, by: str, known: list[str] | None = None) -> SitePages:
    """Replaces the hidden pages. A page of `HIDDEN_AT_FIRST` is shown only by
    a caller that knows it."""
    unknown = sorted(set(hidden) - set(HIDEABLE_PAGES))
    if unknown:
        raise UnknownPage(f"cannot hide unknown page(s): {', '.join(unknown)}")
    before = _load()
    decided = set(before.decided) | set(known or ()) | set(hidden)
    pages = _Stored(
        # Navigation order, without duplicates.
        hidden=[p for p in HIDEABLE_PAGES if p in set(hidden)],
        updated_at=datetime.now(timezone.utc).isoformat(timespec="seconds"),
        updated_by=by,
        decided=[p for p in HIDDEN_AT_FIRST if p in decided],
    )
    get_storage().write_json(_KEY, pages.model_dump())
    return load()
