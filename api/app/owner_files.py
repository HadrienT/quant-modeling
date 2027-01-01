"""Moves the files of the accounts whose name is no longer stored as it was
(owner_names.py), when the API starts.

The account store says who owns what: a portfolio names its owner, and an owner
key goes with the account that alone could have written it. A file two accounts
may claim stays where it is, and the log counts it. Running it again changes
nothing.
"""

from __future__ import annotations

from pathlib import PurePosixPath

from .auth import _load_users
from .backtest.family import _OWNERS
from .logging_utils import get_logger
from .owner_names import directory, file_stem
from .portfolio_storage import _BASE_PREFIX
from .storage import Storage, get_storage

logger = get_logger()


def _old_directory(username: str) -> str:
    return username.strip().lower().replace("/", "_").replace("..", "_")


def _old_file(username: str) -> str:
    """The storage read what follows the last dot as an extension."""
    return PurePosixPath(_old_directory(username)).with_suffix("").name


def _move(store: Storage, old: str, new: str) -> int:
    """Written first: an interruption leaves the file in both places, and the
    next start removes the old one. 1 when both exist and differ (an older
    version ran meanwhile): the new one is read, and the old one stays."""
    value = store.read_json(old)
    if value is None:
        return 0
    if store.read_json(new) is None:
        store.write_json(new, value)
    if store.read_json(new) != value:
        return 1
    store.delete(old)
    return 0


def _move_owner_key(store: Storage, name: str, names: list[str]) -> int:
    """Files left for a doubt: 0 or 1."""
    old, new = _old_directory(name), file_stem(name)
    if new == old or store.read_json(f"{_OWNERS}/{old}") is None:
        return 0
    held = _old_file(name)
    if any(n != name and _old_file(n) == held for n in names):
        return 1
    return _move(store, f"{_OWNERS}/{old}", f"{_OWNERS}/{new}")


def _move_portfolios(store: Storage, name: str, names: list[str]) -> int:
    old, new = _old_directory(name), directory(name)
    if new == old:
        return 0
    alone = not any(n != name and _old_directory(n) == old for n in names)
    left = 0
    for key in store.list_keys(f"{_BASE_PREFIX}/{old}/"):
        try:
            owner = (store.read_json(key) or {}).get("owner")
            if owner == name or (not owner and alone):
                left += _move(
                    store, key, f"{_BASE_PREFIX}/{new}/{key.rsplit('/', 1)[1]}"
                )
            elif not owner:
                left += 1
        except Exception:  # one unreadable file does not keep the others
            logger.exception("account files: a portfolio cannot be moved")
    return left


def forget(username: str) -> None:
    """After the account is deleted: the owner key it left under its old name
    goes with the last account that could claim it, so that no later one of
    that name finds it."""
    old = _old_directory(username)
    if old != file_stem(username) and not any(
        _old_file(n) == _old_file(username) for n in _load_users()
    ):
        get_storage().delete(f"{_OWNERS}/{old}")


def move_all() -> None:
    try:
        store, names = get_storage(), list(_load_users())
    except Exception:  # the site starts without its accounts, as before
        logger.exception("account files: the account store cannot be read")
        return
    left = 0
    for name in names:
        for move in (_move_owner_key, _move_portfolios):
            try:
                left += move(store, name, names)
            except Exception:
                logger.exception("account files: a move failed")
    if left:
        logger.warning(
            "account files: %d left in place: two accounts may claim them, or a "
            "newer one is there",
            left,
        )
