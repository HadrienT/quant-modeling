"""The name an account's files are stored under.

Two accounts never share one: only the characters a path would misread are
written otherwise, with a capital that no account name holds (they are in lower
case). Every other name is its own, so the files of the accounts that hold none
of these stay where they are; `owner_files.py` moves the others.
"""

from __future__ import annotations


def directory(username: str) -> str:
    """A directory of the account's own."""
    name = username.strip().lower()
    return name.replace("/", "%S").replace("..", "%D%D") or "%NONE"


def file_stem(username: str) -> str:
    """A file of the account's own: the storage reads what follows a last dot
    as an extension."""
    return directory(username).replace(".", "%D")
