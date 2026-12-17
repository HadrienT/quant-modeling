"""scripts/page_budget.py's build tree (#670): build-cuda/ when it exists, as
scripts/test_affected.py does, and a missing bench names the target to build."""

from __future__ import annotations

import importlib.util
import sys
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parents[1]


def load(name: str):
    spec = importlib.util.spec_from_file_location(name, SCRIPTS / f"{name}.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


pb = load("page_budget")


def test_build_cuda_is_the_default_when_it_exists(tmp_path):
    assert pb.default_build_dir(tmp_path) == "build"
    (tmp_path / "build-cuda").mkdir()
    assert pb.default_build_dir(tmp_path) == "build-cuda"


def test_a_missing_bench_names_the_target_to_build(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(sys, "argv", ["page_budget.py", "--build", str(tmp_path)])
    assert pb.main() == 2
    err = capsys.readouterr().err
    assert f"cmake --build {tmp_path} --target qm_multi_asset_lv_bench" in err


def test_the_smoothed_products_time_the_runs_the_page_makes():
    # #721: a separate product's greeks run is smoothed at its width (a
    # performance's, on several underlyings) and a price-only run comes
    # besides; an unsmoothed one is its one adjoint run.
    assert pb.smoothing("worst-of-autocall") == (0.05, True)
    assert pb.smoothing("altiplano") == (0.01, True)
    assert pb.smoothing("himalaya") == (0.0, False)
    assert pb.smoothing("basket-call") == (0.0, False)
