"""The `asan` preset's flags make undefined behaviour fail a test (issue #845):
by default UBSan prints one line and the program exits 0, so ctest passes it and
--output-on-failure hides the line. The CI does not build the preset itself."""

from __future__ import annotations

import json
import shlex
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
OVERFLOW = """\
#include <climits>
int main(int argc, char**) {
  int x = INT_MAX;
  x += argc;
  return x == 0;
}
"""


@pytest.mark.skipif(shutil.which("g++") is None, reason="g++ not installed")
def test_undefined_behaviour_fails_a_program_built_with_the_asan_flags(tmp_path):
    presets = json.loads((ROOT / "CMakePresets.json").read_text(encoding="utf-8"))
    [asan] = [p for p in presets["configurePresets"] if p["name"] == "asan"]
    flags = shlex.split(asan["cacheVariables"]["CMAKE_CXX_FLAGS"])
    source, program = tmp_path / "overflow.cpp", tmp_path / "overflow"
    source.write_text(OVERFLOW, encoding="utf-8")
    subprocess.run(["g++", *flags, str(source), "-o", str(program)], check=True)
    run = subprocess.run([str(program)], capture_output=True, text=True)
    assert "signed integer overflow" in run.stderr
    assert run.returncode != 0
