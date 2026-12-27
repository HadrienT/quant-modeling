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
page's order of size (100 x 50; since #880 the page's eSSVI grids carry more
strikes below the quotes, 162 on SPY and 199 at most), 252 steps a year, pinned to two cores, and the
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

A product whose greeks are smoothed (`# eps:` in its template, #721) makes
the runs pricing_service._price_library_script makes: the adjoint run with
its comparisons smoothed at the template's width, and for `# greeks:
separate` an unsmoothed price-only run besides (the bench's `price` mode);
their sum is held to the budget.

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


def smoothing(product: str) -> tuple[float, bool]:
    """(width, separate) of a library product's greeks run: its `# eps:`
    width in the units its comparisons use (product_templates.template_width;
    a performance on several underlyings) and whether a price-only run comes
    besides; (0, False) for a product whose greeks are not smoothed."""
    sys.path.insert(0, str(ROOT / "api"))
    from app import product_templates  # noqa: E402  (pure Python, no module)

    t = product_templates.get(product)
    if t.eps is None:
        return 0.0, False
    return product_templates.template_width(t, 1.0), t.greeks != "joint"


def run_bench(
    bench: Path,
    cpus: str,
    product: str,
    paths: int,
    reps: int,
    mode: str,
    budget_ms: float,
    eps: float,
) -> tuple[float, int, str]:
    """(median ms, exit status, output) of one bench run on `cpus`."""
    run = subprocess.run(
        [
            "taskset",
            "-c",
            cpus,
            str(bench),
            product,
            str(paths),
            str(PRODUCTION_CORES),
            str(reps),
            mode,
            str(budget_ms),
            str(eps),
        ],
        capture_output=True,
        text=True,
    )
    m = re.search(r": (\d+) ms \(median", run.stdout)
    return (
        (float(m.group(1)) if m else float("nan")),
        run.returncode,
        run.stdout + run.stderr,
    )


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
        eps, separate = smoothing(product)
        ms, code, out = run_bench(
            bench, args.cpus, product, paths, args.reps, "aad", budget_ms, eps
        )
        what = "aad" + (f" smoothed at {eps:g}" if eps else "")
        if separate and code in (0, 1):
            price_ms, price_code, price_out = run_bench(
                bench, args.cpus, product, paths, args.reps, "price", 0.0, 0.0
            )
            ms += price_ms
            what += f" + price {price_ms:.0f} ms"
            if price_code != 0:
                code, out = price_code, price_out
            else:
                code = 1 if ms > budget_ms else 0
        status = {0: "ok", 1: "OVER BUDGET"}.get(code, f"error {code}")
        print(
            f"{product:30s} {paths:7d} paths  {ms:8.0f} ms / {budget_ms:.0f} ms  "
            f"{status}  ({what})"
        )
        if code != 0:
            over.append(product)
            if code != 1:
                print(out)
    return 1 if over else 0


if __name__ == "__main__":
    sys.exit(main())
