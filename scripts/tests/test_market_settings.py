"""benchmarks/market_settings.py: a measurement runs on production's market
settings and says so (issue #762)."""

from __future__ import annotations

import importlib.util
import re
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]


def load():
    spec = importlib.util.spec_from_file_location(
        "market_settings", ROOT / "benchmarks" / "market_settings.py"
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_the_unset_variables_take_productions_value_and_are_printed(
    monkeypatch, capsys
):
    ms = load()
    production = ms.production_settings()
    for name in ms.VARIABLES:
        # setenv first: monkeypatch then restores what the call sets
        monkeypatch.setenv(name, "x")
        monkeypatch.delenv(name)
    assert ms.production_market() == production
    out = capsys.readouterr()
    assert out.out == ""  # a script's output may be a data file
    for name, value in production.items():
        assert f"{name}={value}" in out.err


def test_an_explicit_setting_wins(monkeypatch, capsys):
    ms = load()
    monkeypatch.setenv("QM_OPTION_DATA", "legacy")
    monkeypatch.setenv("QM_VOL_SURFACE", "svi")
    assert ms.production_market() == {
        "QM_OPTION_DATA": "legacy",
        "QM_VOL_SURFACE": "svi",
    }
    assert "QM_OPTION_DATA=legacy" in capsys.readouterr().err


def test_a_compose_file_without_the_default_is_an_error():
    with pytest.raises(RuntimeError, match="QM_OPTION_DATA"):
        load().production_settings("services: {}\n")


def test_every_benchmark_that_prices_a_ticker_calls_it():
    """A script that imports the API's market snapshot or prices the page's
    requests reads the stored market. The exceptions give every input by hand."""
    frozen = {"knock_in_heston_route.py", "gpu_call_floor.py"}
    reads = re.compile(r"from app import .*(market_snapshot|pricing_service)")
    missing = [
        p.name
        for p in sorted((ROOT / "benchmarks").glob("*.py"))
        if p.name not in frozen
        and reads.search(p.read_text(encoding="utf-8"))
        and "production_market()" not in p.read_text(encoding="utf-8")
    ]
    assert missing == []
