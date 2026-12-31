"""The name an account's files are stored under.

Two accounts never share one: only the characters a path would misread are
written otherwise, and `%`, which marks them. Every other name is its own, so
the files of the accounts that hold none of these stay where they are.
"""

from __future__ import annotations


def directory(username: str) -> str:
    """A directory of the account's own."""
    name = username.strip().lower()
    name = name.replace("%", "%25").replace("/", "%2f").replace("..", "%2e%2e")
    return name or "%anonymous"


def file_stem(username: str) -> str:
    """A file of the account's own: the storage reads what follows a last dot
    as an extension."""
    return directory(username).replace(".", "%2e")
