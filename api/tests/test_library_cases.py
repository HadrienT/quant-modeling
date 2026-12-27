"""The C++ tests' term sheets are the site's renderings (blueprint WP 36,
lot 6): tests/library_cases/rendered.json is what the site's renderer gives
for tests/library_cases/cases.json today. A template or renderer change
fails here until `python scripts/gen_library_cases.py` rewrites it."""

import importlib.util
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def _generator():
    spec = importlib.util.spec_from_file_location(
        "gen_library_cases", ROOT / "scripts" / "gen_library_cases.py"
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_the_rendered_cases_are_current():
    gen = _generator()
    assert gen.RENDERED.read_text() == gen.rendered(), (
        "tests/library_cases/rendered.json is stale: "
        "run python scripts/gen_library_cases.py"
    )
