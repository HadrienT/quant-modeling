"""The market settings a measurement runs on: production's, and printed.

The option data (QM_OPTION_DATA) and the implied-vol surface (QM_VOL_SURFACE)
decide the local vol, hence every number on a ticker. A script that ran on the
code's defaults measured a surface production never serves (issue #742, traced
by #762). One call at the top of a script that reads the market:

    from market_settings import production_market
    production_market()

takes docker-compose.prod.yml's values for the variables the environment does
not set (an explicit one wins, to measure the rollback for instance) and
prints the settings in force. The values are read from the compose file, so
they cannot drift from it.
"""

from __future__ import annotations

import os
import re
import sys
from pathlib import Path

COMPOSE = Path(__file__).resolve().parents[1] / "docker-compose.prod.yml"
VARIABLES = ("QM_OPTION_DATA", "QM_VOL_SURFACE")


def production_settings(text: str | None = None) -> dict[str, str]:
    """The defaults of `- NAME=${NAME:-value}` in the production compose file."""
    text = COMPOSE.read_text(encoding="utf-8") if text is None else text
    out = {}
    for name in VARIABLES:
        found = re.findall(rf"^\s*-\s*{name}=\$\{{{name}:-(\w+)\}}\s*$", text, re.M)
        if len(found) != 1:
            raise RuntimeError(f"{COMPOSE.name}: expected one default for {name}")
        out[name] = found[0]
    return out


def production_market() -> dict[str, str]:
    """Sets production's value for each unset variable and prints them all on
    stderr: a script's standard output may be a data file."""
    for name, value in production_settings().items():
        os.environ.setdefault(name, value)
    settings = {name: os.environ[name] for name in VARIABLES}
    print(
        "market settings: " + " ".join(f"{k}={v}" for k, v in settings.items()),
        file=sys.stderr,
        flush=True,
    )
    return settings
