#!/usr/bin/env python3
"""Check the Infrastructure page's dataset description against data-ingest's
own registry (issue #404): every source data-ingest registers must have an
entry in api/app/infrastructure.py's DATASETS, with the same table.

data-ingest is not importable here (another repository, its own
dependencies): the registry is read from its Airflow container, where the
package is installed. The API also checks the description against the
database at run time (`undescribed` in GET /api/site/infrastructure).

    python3 scripts/check_infrastructure.py [--container data-ingest-airflow-scheduler-1]

Exit 1 when a source is missing or its table differs.
"""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "api"))

READ = (
    "import json; from data_ingest.registry import all_sources; "
    "print(json.dumps({s.name: s.table.schema + '.' + s.table.name "
    "for s in all_sources()}))"
)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--container", default="data-ingest-airflow-scheduler-1")
    container = parser.parse_args().container
    out = subprocess.run(
        ["docker", "exec", container, "python", "-c", READ],
        capture_output=True,
        text=True,
        check=True,
    )
    registry = json.loads(out.stdout.strip().splitlines()[-1])
    from app.infrastructure import DATASETS

    described = {d.source: d.table for d in DATASETS}
    missing = sorted(set(registry) - set(described))
    stale = sorted(set(described) - set(registry))
    tables = sorted(
        s for s in registry if s in described and registry[s] != described[s]
    )
    for name in missing:
        print(f"✗ {name} ({registry[name]}): no entry in DATASETS")
    for name in tables:
        print(
            f"✗ {name}: table {described[name]} here, {registry[name]} in data-ingest"
        )
    for name in stale:
        print(f"⚠ {name}: described here, no longer a data-ingest source")
    if not (missing or tables):
        print(f"✓ the {len(registry)} data-ingest sources are all described")
    return 1 if missing or tables else 0


if __name__ == "__main__":
    raise SystemExit(main())
