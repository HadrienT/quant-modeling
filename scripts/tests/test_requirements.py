"""CI tests the API on the versions production installs (issue #841): the
development pins are the production ones, plus the test tools."""

from __future__ import annotations

import re
from pathlib import Path

API = Path(__file__).resolve().parents[2] / "api"
PIN_RE = re.compile(r"^([A-Za-z0-9][\w.-]*)(?:\[[^\]]*\])?==([^\s;\\]+)")


def pins(name: str) -> dict[str, str]:
    found = {}
    for line in (API / name).read_text(encoding="utf-8").splitlines():
        if m := PIN_RE.match(line):
            found[re.sub(r"[-_.]+", "-", m.group(1)).lower()] = m.group(2)
    return found


def test_the_development_pins_are_productions():
    production, development = pins("requirements.txt"), pins("requirements-dev.txt")
    assert {"fastapi", "numpy", "pandas", "scipy"} <= production.keys()
    differences = {
        package: (version, development.get(package))
        for package, version in production.items()
        if development.get(package) != version
    }
    assert not differences, (
        f"package: (production, development) = {differences}. Run: uv pip compile "
        "api/requirements-dev.in --python-version 3.12 -o api/requirements-dev.txt"
    )
