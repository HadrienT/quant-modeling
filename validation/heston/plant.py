"""Builds a copy of the library with mistakes in it, and runs a file's checks
on each. Used by the Heston and the Bermudan files.

A patch adds the mistakes, one switched on at a time by the environment
variable QM_PLANTED. Nothing of it is ever merged: it is applied in a git
worktree of its own and the module installed apart, where only the checks read
it.
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
from typing import Callable, Dict, List

from .. import common as co


def build(patch: Path, target: Path) -> None:
    with tempfile.TemporaryDirectory() as tmp:
        tree = Path(tmp) / "tree"
        git = ["git", "-C", str(co.ROOT), "worktree"]
        subprocess.run([*git, "add", "--detach", str(tree), "HEAD"], check=True)
        try:
            apply = ["git", "-C", str(tree), "apply", str(patch)]
            subprocess.run(apply, check=True)
            pip = [sys.executable, "-m", "pip", "install", str(tree)]
            flags = ["--no-build-isolation", "--no-deps", "--upgrade"]
            subprocess.run([*pip, *flags, "--target", str(target)], check=True)
        finally:
            subprocess.run([*git, "remove", "--force", str(tree)], check=True)


def run(module: str, target: Path, arg: str, **env: str):
    """What `python -m module arg` prints last, on the copy in `target`."""
    path = f"{target}{os.pathsep}{co.ROOT}"
    env = {**os.environ, "PYTHONPATH": path, **env}
    r = subprocess.run(
        [sys.executable, "-m", module, arg],
        env=env,
        cwd=co.ROOT,
        check=True,
        stdout=subprocess.PIPE,
        text=True,
    )
    return json.loads(r.stdout.splitlines()[-1])


def row(check: str, what: str, value: float, exact: float, limit: float) -> Dict:
    gap = float(value - exact)
    seen = not abs(gap) <= limit  # a price that is not a number is seen
    return {"check": check, "what": what, "gap": gap, "limit": limit, "seen": seen}


def campaign(
    module: str, target: Path, mistakes: Dict[int, str], parallel: int = 4
) -> List[Dict]:
    def one(n: int) -> Dict:
        rows = run(module, target, "check", QM_PLANTED=str(n))
        seen = sorted({x["check"] for x in rows if x["seen"]})
        print(n, mistakes[n], seen, flush=True)
        return {"mistake": n, "label": mistakes[n], "seen_by": seen, "rows": rows}

    with ThreadPoolExecutor(parallel) as pool:
        return list(pool.map(one, mistakes))


def main(module: str, patch: Path, target: Path, checks: Callable, all_: Callable):
    what = sys.argv[1] if len(sys.argv) > 1 else ""
    if what == "build":
        build(patch, target)
    elif what:
        out = checks(what)
        used = sys.modules["quantmodeling"].__file__
        assert str(target) in used, "not the copy with the mistakes"
        print(json.dumps(out))
    else:
        all_()
