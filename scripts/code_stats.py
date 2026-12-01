#!/usr/bin/env python3
"""The Infrastructure page's code figures (issue #404), counted, never typed.

Writes web/public/code-stats.json: the non-blank lines and files of each
layer of this repository and of its siblings (~/data-ingest,
~/quant-platform, ~/quant-backtest, when present), the C++ split
(instruments / models / engines / pricers), and the tests (GoogleTest cases,
pytest functions, vitest cases, CI jobs). scripts/deploy.sh runs it before
building the image, on the server where every repository is checked out; a
build without it shows "—" on the page.

    python3 scripts/code_stats.py [--out web/public/code-stats.json]
"""

from __future__ import annotations

import argparse
import json
import os
import re
from datetime import datetime, timezone
from pathlib import Path
from typing import Iterable, List, Sequence

ROOT = Path(__file__).resolve().parents[1]
HOME = Path(os.environ.get("QM_SIBLINGS_DIR", Path.home()))

CPP = (".hpp", ".h", ".cpp", ".cc", ".cu", ".cuh")
PY = (".py",)
TS = (".ts", ".tsx")
SKIP = {"node_modules", "__pycache__", ".venv", "build", "dist", ".git", "vcpkg"}


def files(root: Path, exts: Sequence[str]) -> Iterable[Path]:
    if not root.exists():
        return
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [
            d for d in dirnames if d not in SKIP and not d.startswith("build")
        ]
        for f in filenames:
            if f.endswith(tuple(exts)) and not f.endswith(".gen.ts"):
                yield Path(dirpath) / f


def lines(paths: Iterable[Path]) -> tuple[int, int]:
    n = count = 0
    for p in paths:
        try:
            text = p.read_text(errors="ignore")
        except OSError:
            continue
        count += 1
        n += sum(1 for line in text.splitlines() if line.strip())
    return n, count


def layer(name: str, roots: List[Path], exts: Sequence[str]) -> dict:
    n, count = lines(p for r in roots for p in files(r, exts))
    return {"name": name, "lines": n, "files": count}


def occurrences(paths: Iterable[Path], pattern: str) -> int:
    rx = re.compile(pattern, re.M)
    return sum(len(rx.findall(p.read_text(errors="ignore"))) for p in paths)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", default=str(ROOT / "web/public/code-stats.json"))
    out = Path(parser.parse_args().out)

    qm = [
        layer("C++ core", [ROOT / "include", ROOT / "src"], CPP),
        layer("Bindings", [ROOT / "bindings"], CPP),
        layer("API", [ROOT / "api/app"], PY),
        layer("Front end", [ROOT / "web/src"], TS),
        layer("Tests", [ROOT / "tests", ROOT / "api/tests"], CPP + PY),
    ]
    repos = [{"name": "quant-modeling", "layers": [x for x in qm if x["lines"]]}]
    siblings = {
        "data-ingest": [
            ("Ingestion", ["src"], PY),
            ("Airflow", ["airflow"], PY),
            ("Tests", ["tests"], PY),
        ],
        "quant-platform": [
            ("Services", ["sink", "data_quality", "common"], PY),
            (
                "Config",
                [
                    "grafana",
                    "prometheus",
                    "otel",
                    "loki",
                    "tempo",
                    "alerts",
                    "schemas",
                    "migrations",
                    "qm-audit",
                ],
                (".json", ".yml", ".yaml", ".sql", ".avsc"),
            ),
        ],
        "quant-backtest": [
            ("C++ engine", ["include", "src"], CPP),
            ("Bindings", ["bindings"], CPP),
            ("Tests", ["tests"], CPP + PY),
        ],
    }
    for name, parts in siblings.items():
        base = HOME / name
        if not base.exists():
            continue
        layers = [layer(n, [base / d for d in dirs], exts) for n, dirs, exts in parts]
        layers = [x for x in layers if x["lines"]]
        if layers:
            repos.append({"name": name, "layers": layers})

    split = []
    for d, role in (
        ("instruments", "payoff"),
        ("models", "model"),
        ("engines", "numerical method"),
        ("pricers", "orchestration"),
    ):
        n, _ = lines(
            p
            for r in (ROOT / "include/quantModeling" / d, ROOT / "src" / d)
            for p in files(r, CPP)
        )
        split.append({"name": d, "role": role, "lines": n})

    workflows = list((ROOT / ".github/workflows").glob("*.y*ml"))
    tests = {
        "cpp_cases": occurrences(
            files(ROOT / "tests", CPP), r"^\s*(?:TEST|TEST_F|TEST_P|TYPED_TEST)\s*\("
        ),
        "pytest": occurrences(
            files(ROOT / "api/tests", PY), r"^\s*(?:async\s+)?def test_"
        ),
        "vitest": occurrences(
            (p for p in files(ROOT / "web", TS) if ".test." in p.name),
            r"^\s*(?:it|test)\s*\(",
        ),
        "ci_jobs": occurrences(workflows, r"^  [A-Za-z0-9_-]+:\s*$"),
    }
    data = {
        "generated": datetime.now(timezone.utc).isoformat(timespec="seconds"),
        "repos": repos,
        "cpp_split": split,
        "tests": tests,
    }
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(data, indent=1) + "\n")
    print(f"code stats → {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
