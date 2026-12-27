"""Writes the measured numbers into the validation files.

    PYTHONPATH=. python -m validation.render            # rewrites docs/validation/*.md
    PYTHONPATH=. python -m validation.render --check    # fails if one is not up to date

`validation/<file>/document.md` is the text; `validation/<file>/results/*.json`
the numbers. In the text, `{{ section.key.key | .2f }}` is one number (any
Python format, or `+.1f`; `0.key` indexes a list; `x100` before the format
multiplies by 100) and `{{ table name }}` a function `name` of
`validation/<file>/tables.py`, which returns Markdown. No number is typed by
hand where a computation gives it.
"""

from __future__ import annotations

import importlib
import json
import re
import sys
from pathlib import Path
from typing import Any, Dict

HERE = Path(__file__).resolve().parent
DOCS = HERE.parent / "docs/validation"
#: Every folder that holds a document.md: folder name -> document name.
FILES = {
    p.parent.name: p.parent.name.replace("_", "-") + ".md"
    for p in sorted(HERE.glob("*/document.md"))
}
FIELD = re.compile(r"\{\{\s*(.+?)\s*\}\}")


def results(name: str) -> Dict[str, Any]:
    found = sorted((HERE / name / "results").glob("*.json"))
    return {p.stem: json.loads(p.read_text()) for p in found}


def lookup(data: Any, path: str) -> Any:
    for key in path.split("."):
        data = data[int(key)] if isinstance(data, list) else data[key]
    return data


def render(name: str) -> str:
    data = results(name)
    tables = importlib.import_module(f"validation.{name}.tables")

    def field(match: re.Match) -> str:
        text = match.group(1)
        if text.startswith("table "):
            return getattr(tables, text.split()[1])(data)
        path, _, fmt = (x.strip() for x in text.partition("|"))
        value = lookup(data, path)
        if fmt.startswith("x100"):
            value, fmt = 100 * value, fmt[4:].strip()
        return (
            format(value, fmt).replace("-", "\N{MINUS SIGN}", 1) if fmt else str(value)
        )

    text = (HERE / name / "document.md").read_text()
    note = f"<!-- Written by validation/render.py from validation/{name}/. Do not edit here. -->\n\n"
    return note + FIELD.sub(field, text)


def main(check: bool) -> int:
    stale = []
    for name, target in FILES.items():
        text, path = render(name), DOCS / target
        if check:
            if not path.exists() or path.read_text() != text:
                stale.append(target)
        else:
            DOCS.mkdir(parents=True, exist_ok=True)
            path.write_text(text)
    for target in stale:
        print(f"{target} is not up to date: run python -m validation.render")
    return 1 if stale else 0


if __name__ == "__main__":
    sys.exit(main("--check" in sys.argv))
