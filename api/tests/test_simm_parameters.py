"""The ISDA SIMM parameters are data (#154 item S6, WP 38): the C++ compiles
what src/risk/simm_parameters/*.json holds, every table names its paragraph,
and the default version is the same everywhere."""

import json
import re
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
DATA = sorted((ROOT / "src/risk/simm_parameters").glob("isda-simm-*.json"))


def _default_version() -> str:
    header = (ROOT / "include/quantModeling/risk/simm_parameters.hpp").read_text(
        encoding="utf-8"
    )
    return re.search(r'default_version = "([^"]+)"', header).group(1)


def test_the_generated_simm_source_is_in_sync():
    run = subprocess.run(
        [sys.executable, str(ROOT / "scripts/gen_simm_parameters.py"), "--check"],
        capture_output=True,
        text=True,
    )
    assert run.returncode == 0, run.stdout + run.stderr


@pytest.mark.parametrize("path", DATA, ids=lambda p: p.stem)
def test_every_table_names_its_paragraph(path):
    def walk(node, where):
        if not isinstance(node, dict):
            return
        if {"value", "values", "matrix"} & node.keys():
            assert node.get("paragraph", "").startswith("§"), where
        for key, child in node.items():
            walk(child, f"{where}.{key}")

    data = json.loads(path.read_text(encoding="utf-8"))
    walk(data, data["version"])
    assert path.name == f"isda-simm-{data['version']}.json"


@pytest.mark.parametrize("version", [p.stem.removeprefix("isda-simm-") for p in DATA])
def test_the_methodology_text_names_the_version_of_the_run(version):
    from api.app.xva.methodology_text import methodology

    text = " ".join(p for s in methodology(version) for p in s.paragraphs)
    assert re.findall(r"methodology version (\S+),", text) == [version]
    assert "{simm_version}" not in text


def test_the_api_and_the_library_agree_on_the_versions_and_the_default():
    from typing import get_args

    from api.app.xva_schemas import DEFAULT_SIMM_VERSION, XvaRequest

    qm = pytest.importorskip("quantmodeling")
    versions = qm.simm_versions()
    field = XvaRequest.model_fields["simm_version"]
    assert [v["version"] for v in versions] == list(get_args(field.annotation))
    (default,) = [v["version"] for v in versions if v["default"]]
    assert default == XvaRequest().simm_version == DEFAULT_SIMM_VERSION
    assert default == _default_version()
