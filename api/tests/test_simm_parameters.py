"""The ISDA SIMM parameters are data (#154, item S6): the header the C++
compiles is generated from src/risk/simm_parameters/*.json and must be the one
the data file gives."""

import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def test_the_generated_simm_header_is_in_sync():
    run = subprocess.run(
        [sys.executable, str(ROOT / "scripts/gen_simm_parameters.py"), "--check"],
        capture_output=True,
        text=True,
    )
    assert run.returncode == 0, run.stdout + run.stderr


def test_the_methodology_text_names_the_version_the_library_uses():
    import re

    header = (ROOT / "include/quantModeling/risk/simm_parameters.hpp").read_text(
        encoding="utf-8"
    )
    version = re.search(r'version = "([^"]+)"', header).group(1)
    text = (ROOT / "api/app/xva/methodology_text.py").read_text(encoding="utf-8")
    assert f"methodology version {version}" in text
