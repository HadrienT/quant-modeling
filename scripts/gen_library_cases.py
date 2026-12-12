#!/usr/bin/env python3
"""Render the product library's templates on the C++ tests' term sheets.

The C++ tests price the payoffs the site prices (blueprint WP 36, lot 6): a
test that needs a template on given terms and dates names a case in
tests/library_cases/cases.json, and this script renders each case with the
site's own renderer (api/app/product_templates.render) into
tests/library_cases/rendered.json, which tests/support/library_product.hpp
reads. api/tests/test_library_cases.py fails until it is current.

A case: {"product": slug, "terms": {...}, "valuation_date": ISO, and either
"maturity" (years) or "end" (ISO), optionally "observation_frequency" or
"observation_dates"}. The product starts on the valuation date (the
Pricing page's "starts today").

    python scripts/gen_library_cases.py          # rewrite rendered.json
    python scripts/gen_library_cases.py --check  # exit 1 if it is stale
"""

from __future__ import annotations

import json
import sys
from datetime import date
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from api.app import product_templates  # noqa: E402
from api.app.term_schedule import Schedule  # noqa: E402

CASES = ROOT / "tests" / "library_cases" / "cases.json"
RENDERED = ROOT / "tests" / "library_cases" / "rendered.json"


def render(case: dict) -> str:
    valuation = date.fromisoformat(case["valuation_date"])
    schedule = Schedule(
        end=date.fromisoformat(case["end"]) if "end" in case else None,
        observation_frequency=case.get("observation_frequency"),
        observation_dates=tuple(
            date.fromisoformat(d) for d in case.get("observation_dates", ())
        ),
    )
    return product_templates.render(
        case["product"],
        case.get("terms", {}),
        valuation,
        lead_days=0,
        maturity=case.get("maturity"),
        start=valuation,
        schedule=schedule,
    )


def rendered() -> str:
    cases = json.loads(CASES.read_text())
    out = {
        cid: {
            "product": c["product"],
            "valuation_date": c["valuation_date"],
            "script": render(c),
        }
        for cid, c in sorted(cases.items())
    }
    return json.dumps(out, indent=2) + "\n"


def main(argv: list[str]) -> int:
    text = rendered()
    if "--check" in argv:
        if not RENDERED.exists() or RENDERED.read_text() != text:
            print(f"{RENDERED} is stale: run scripts/gen_library_cases.py")
            return 1
        return 0
    RENDERED.write_text(text)
    print(f"wrote {RENDERED}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
