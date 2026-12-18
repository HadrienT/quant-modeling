#!/usr/bin/env python3
"""Write the product library the site shows, from api/app/product_library.

The .qms files are the single source (api/app/product_templates.py reads
them to price a term sheet); the front end reads this generated, committed
JSON for the pricing catalog and the scripting page's library. CI regenerates
it and fails on drift, like web/openapi.json.

Usage:
    python scripts/gen_product_library.py web/src/shared/products/scripted.gen.json
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def main(out: str) -> None:
    # app.product_templates and the term_schedule it reads import only the
    # standard library: no quantmodeling wheel is needed here. The templates'
    # smoothing check (#743, #755) needs it; the API's start and pytest run
    # it on every template, the catalog's text does not depend on it.
    sys.path.insert(0, str(ROOT / "api"))
    from app import product_templates

    product_templates.CHECK_SMOOTHING = False

    products = product_templates.catalog()
    Path(out).write_text(json.dumps(products, indent="\t", ensure_ascii=True) + "\n")
    print(f"wrote {out} — {len(products)} products")


if __name__ == "__main__":
    main(
        sys.argv[1]
        if len(sys.argv) > 1
        else "web/src/shared/products/scripted.gen.json"
    )
