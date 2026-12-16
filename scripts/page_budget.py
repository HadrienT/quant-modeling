#!/usr/bin/env python3
"""Fail when a Pricing page default request on several underlyings would not
fit the pricing route's budget on the production container's cores (#615).

Under model 'auto', those requests (api/app/page_requests.json) resolve to
local vol on several underlyings. Since #644 their adjoint risks run on the
GPU (28-111 ms a product on one V100, 16384 Sobol paths); the CPU tape stays
the fallback of a server without a GPU, or with its kernels off, and that
fallback is what this gate times: the one page default whose engine time
grows with the core count the container is given (docker-compose.prod.yml,
cpus: 2.0). For each of them,
qm_multi_asset_lv_bench prices the library script with the page's
paths, AAD greeks and Sobol RQMC on three synthetic Dupire grids of the
page's size (100 x 50), 252 steps a year, pinned to two cores, and the
median of three runs must stay under the engine's share of the route's
timeout (routers/pricing.py's 20 s x path_budget.ENGINE_SHARE): the rest is
for the market reads and the calibrations.

Not a CI job (CI's runners are not the production's cores, and a timing
assert in ctest would be flaky): run it before a PR that touches the CPU
tape, the local-vol step or the multi-asset model, on an otherwise quiet
pair of cores:

    cmake --build build-cuda --target qm_multi_asset_lv_bench
    scripts/page_budget.py [--cpus 40,41] [--build build-cuda] [product ...]

The bench is looked up in build-cuda/, the server's one build tree, when it
exists, else in build/ (as scripts/test_affected.py does, #670); --build
names another tree.

Exit status 1 when a product is over budget.
"""

from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
#: routers/pricing.py's _PRICING_TIMEOUT_SECONDS
ROUTE_TIMEOUT_S = 20.0
#: path_budget.ENGINE_SHARE
ENGINE_SHARE = 0.75
#: The production container's cores (docker-compose.prod.yml).
PRODUCTION_CORES = 2
BENCH = "qm_multi_asset_lv_bench"


def default_build_dir(root: Path = ROOT) -> str:
    """build-cuda/ when it exists (the server's one build tree), else build/:
    scripts/test_affected.py's default."""
    return "build-cuda" if (root / "build-cuda").exists() else "build"


def page_defaults() -> list[tuple[str, int]]:
    """(product, paths) of every page default on several underlyings."""
    requests = json.loads((ROOT / "api/app/page_requests.json").read_text())
    out = []
    for r in requests["requests"]:
        body = r["body"]
        if r["model"] == "auto" and len(body.get("underlyings") or []) > 1:
            out.append((r["product"], int(body["n_paths"])))
    return out


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("products", nargs="*")
    parser.add_argument(
        "--build",
        default=default_build_dir(),
        help="build tree holding the bench (default: build-cuda/ if it exists, else build/)",
    )
    parser.add_argument(
        "--cpus",
        default=",".join(
            str(c) for c in sorted(os.sched_getaffinity(0))[:PRODUCTION_CORES]
        ),
    )
    parser.add_argument("--reps", type=int, default=3)
    args = parser.parse_args()

    bench = ROOT / args.build / BENCH
    if not bench.exists():
        print(
            f"{bench} is missing: build the {BENCH} target first,\n"
            f"    cmake --build {args.build} --target {BENCH}",
            file=sys.stderr,
        )
        return 2
    budget_ms = 1000.0 * ROUTE_TIMEOUT_S * ENGINE_SHARE
    over = []
    for product, paths in page_defaults():
        if args.products and product not in args.products:
            continue
        run = subprocess.run(
            [
                "taskset",
                "-c",
                args.cpus,
                str(bench),
                product,
                str(paths),
                str(PRODUCTION_CORES),
                str(args.reps),
                "aad",
                str(budget_ms),
            ],
            capture_output=True,
            text=True,
        )
        m = re.search(r": (\d+) ms \(median", run.stdout)
        ms = float(m.group(1)) if m else float("nan")
        status = {0: "ok", 1: "OVER BUDGET"}.get(
            run.returncode, f"error {run.returncode}"
        )
        print(
            f"{product:30s} {paths:7d} paths  {ms:8.0f} ms / {budget_ms:.0f} ms  {status}"
        )
        if run.returncode != 0:
            over.append(product)
            if run.returncode != 1:
                print(run.stdout + run.stderr)
    return 1 if over else 0


if __name__ == "__main__":
    sys.exit(main())
