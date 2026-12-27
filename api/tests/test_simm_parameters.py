"""The ISDA SIMM parameters are data (#154 item S6, WP 38): the C++ compiles
what src/risk/simm_parameters/*.json holds, every table names its paragraph,
and the default version is the same everywhere."""

import copy
import importlib.util
import json
import math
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


# ── Every figure is one a margin can be computed with (#871) ────────────────


def _figures(node, path=()):
    """(path, "positive" | "correlation") of one figure per table: the first
    cell off the diagonal of a matrix."""
    tables = {
        "risk_weight": "positive",
        "concentration_threshold": "positive",
        "historical_volatility_ratio": "positive",
        "correlation": "correlation",
    }
    for key, child in node.items():
        here = (*path, key)
        if isinstance(child, dict):
            yield from _figures(child, here)
            continue
        if key in ("value", "values", "matrix"):
            name = path[-1] if path[-1] != "risk_class_correlation" else "correlation"
        else:
            name = key
        kind = next((k for part, k in tables.items() if part in name), None)
        if kind and key == "matrix":
            yield (*here, 0, 1), kind
        elif kind and isinstance(child, list):
            yield (*here, 0), kind
        elif kind:
            yield here, kind


def _name(path) -> str:
    return "".join(f"[{p}]" if isinstance(p, int) else f".{p}" for p in path)[1:]


FULL = json.loads(
    (ROOT / "src/risk/simm_parameters/isda-simm-2.9+2606.json").read_text("utf-8")
)
BAD = {
    "positive": (0.0, -1.0, math.nan, math.inf, None),
    "correlation": (1.01, -1.01, math.nan, math.inf, None),
}
CASES = [
    pytest.param(path, x, id=f"{_name(path)}={x}")
    for path, kind in _figures(FULL)
    for x in BAD[kind]
]


def _damaged(path, x) -> dict:
    given = copy.deepcopy(FULL)
    node = given
    for step in path[:-1]:
        node = node[step]
    node[path[-1]] = x
    return given


def _generator():
    spec = importlib.util.spec_from_file_location(
        "gen_simm_parameters", ROOT / "scripts/gen_simm_parameters.py"
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_the_cases_cover_every_table_of_the_file():
    text = json.dumps(FULL)
    tables = sum(text.count(f'"{k}":') for k in ("value", "values", "matrix"))
    # And, per currency group, the weights and the two thresholds.
    assert len({path for path, _ in _figures(FULL)}) == tables + 4 * 3


@pytest.mark.parametrize("path, x", CASES)
def test_a_figure_no_margin_can_use_is_refused_by_name_by_the_generator(path, x):
    with pytest.raises(ValueError) as error:
        _generator().check_figures(_damaged(path, x))
    assert str(error.value).startswith(f"{_name(path)}: ")


@pytest.mark.parametrize("path, x", CASES)
def test_a_figure_no_margin_can_use_is_refused_by_name_by_the_library(path, x):
    qm = pytest.importorskip("quantmodeling")
    with pytest.raises(RuntimeError) as error:
        qm.simm_margin([], "USD", FULL["version"], "collect", _damaged(path, x))
    assert f"SIMM parameters: '{_name(path)}' " in str(error.value)


def test_the_generator_refuses_a_vertex_that_is_not_a_time():
    given = _damaged(("interest_rate", "vertices", "years", 0), "0/365")
    with pytest.raises(ValueError, match=r"^interest_rate\.vertices\.years\[0\]: "):
        _generator().check_figures(given)
