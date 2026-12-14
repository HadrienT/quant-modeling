"""GPU script kernels made ready before anyone asks (WP 27 lot L1b, issue #560).

A catalogue product priced on the GPU runs a kernel compiled for its *shape*
(the product's statements, the model, the sampler); its terms, its dates and
the market's numbers are data -- the forward curve's number of pillars too
since issue #560, so a kernel depends on product x model x the library's
build and on nothing a day's market changes. The compiled kernels are kept
on disk (QM_KERNEL_CACHE_DIR) and read back by the next process.

So the known set is compiled once, on the CPU, where the library is built:

- `python -m api.app.kernel_warmup --compile` runs every product of the
  script library (product_library/*.qms, the products of the Pricing page,
  page_requests.json) under each model the page offers it with and each run
  the page makes of it (pricing_service decides the device, the sampler and
  the variants), on synthetic market inputs with a forward curve (the
  market's under QM_OPTION_DATA=chain_iv, production's), in a compile-only
  process (QM_KERNEL_COMPILE_ONLY=70): NVRTC and nvJitLink build each kernel
  for sm_70 and store it, and nothing is launched -- no GPU, no driver, no
  GPU memory. The production image runs it in a build stage and bakes the
  kernels into /app/kernels (web/Dockerfile.prod).
- A process reads a kernel its cache (QM_KERNEL_CACHE_DIR, the data volume)
  lacks among the image's (QM_KERNEL_BAKED_DIR, read-only) before compiling
  it, and copies it into the cache (src/gpu/script_jit.cpp).
- At API start (QM_KERNEL_WARMUP=1, warm_once) the kernels the cache holds
  from an older build (the scripts users wrote) are compiled again from the
  source stored with them, on the CPU. Nothing is priced, and no GPU memory
  is taken.

A kernel that is not ready (a script a user wrote, a model or a rollback the
known set does not cover) is compiled by the request that needs it, a few
seconds a kernel. The Pricing page's own requests (page_requests.json, built
by the page's pricingBody and checked by a front-end test) are what the
known set must cover: api/tests/test_kernel_warmup_page.py checks that every
product and model they name is compiled.
"""

from __future__ import annotations

import json
import logging
import math
import os
import threading
import time
from pathlib import Path
from typing import Callable, List, Optional, Tuple

from .logging_utils import LOGGER_NAME

_log = logging.getLogger(LOGGER_NAME)
_stop = threading.Event()
_thread: Optional[threading.Thread] = None

#: Paths of a seed: a compile-only run launches nothing, a priced one (the
#: tests, on the CPU) as few as gives a number.
SEED_PATHS = 4096

#: The Pricing page's requests (web/src/features/pricing/pageRequests.test.ts
#: writes it from the page's own request builder).
PAGE_REQUESTS = Path(__file__).with_name("page_requests.json")

#: The architecture the known set is compiled for: the V100s'.
DEFAULT_ARCH = 70

#: Where the production image keeps the kernels compiled at its build
#: (read-only; read by the library when QM_KERNEL_CACHE_DIR lacks a kernel).
BAKED_DIR_ENV = "QM_KERNEL_BAKED_DIR"


def page_requests() -> Tuple[str, List[dict]]:
    """(the page's default product, its requests: product, model, default,
    body), in the page's order."""
    data = json.loads(PAGE_REQUESTS.read_text())
    return data["default_product"], data["requests"]


#: The models the pricing page offers a library product with that the GPU
#: runs, by its number of underlyings (rough Bergomi and Hull-White, and
#: local vol on several underlyings, run on the CPU: no kernel to build).
LIBRARY_MODELS = {1: ("black_scholes", "local_vol", "heston", "slv")}
LIBRARY_MODELS_MULTI = ("black_scholes",)
#: The page's requests: greeks by default, without, and with second order.
LIBRARY_VARIANTS = (("aad", False), ("none", False), ("aad", True))
#: The models `auto` picks for a product on a ticker with a stored smile
#: (local vol, stochastic-local vol for a path that carries state): their
#: kernels are compiled first.
AUTO_MODELS = ("local_vol", "slv")


def _page_variants(t) -> List[Tuple[str, bool, bool]]:
    """(greeks_method, second_order, fuzzy) of the runs the Price page makes
    for a product by default (pricing_service._price_library_script): the
    adjoint run, smoothed at the product's width when it has one, and for
    a `separate` product the unsmoothed price run too."""
    if t.eps is None:
        return [("aad", False, False)]
    if t.greeks == "joint":
        return [("aad", False, True)]
    return [("none", False, False), ("aad", False, True)]


def _synthetic_curve(spot: float, rate: float, div: float) -> dict:
    """A forward curve as market_snapshot.LocalVolMarket.curve_kwargs()
    gives it under QM_OPTION_DATA=chain_iv (WP 32): its number of pillars is
    data, so any count compiles the market's kernels (issue #560)."""
    times = [7 / 365, 14 / 365, 30 / 365, 0.25, 0.5, 0.75, 1.0, 1.5, 2.0, 3.0, 5.0]
    return {
        "forward_times": times,
        "forwards": [spot * math.exp((rate - div) * t) for t in times],
        "forward_dfs": [math.exp(-rate * t) for t in times],
    }


def _library_seeds(q, today=None, curve: bool = True) -> List[Tuple[str, Callable]]:
    """Every library product, at its default terms, under each model and
    each request of LIBRARY_VARIANTS that pricing_service sends to the GPU:
    the same arguments as pricing_service.price_script, on synthetic market
    inputs (a kernel depends on the script, the model's kind, the number of
    assets and the sampler; the market's numbers are data). `curve`: a
    product on one underlying steps on a forward curve, as on the market
    under QM_OPTION_DATA=chain_iv (pricing_service.CURVE_MODELS)."""
    from datetime import date as _date

    from . import pricing_service as ps
    from . import product_templates
    from .schemas import ScriptedProductRequest

    today = today or _date.today()
    spot, rate, div, vol = 100.0, 0.03, 0.01, 0.2
    strikes = [40.0 + 10.0 * i for i in range(17)]
    tenors = [0.1, 0.25, 0.5, 0.75, 1.0, 1.5, 2.0, 3.0, 5.0]
    sigma = [
        max(0.08, 0.2 - 0.12 * math.log(k / spot) + 0.01 * t)
        for k in strikes
        for t in tenors
    ]
    heston = dict(v0=0.04, kappa=2.0, theta=0.04, xi=0.5, rho=-0.7)
    # (rank, label, pricing): rank 0 the page's default runs under the models
    # `auto` picks, 1 the same under the others, 2 every other variant.
    ranked: List[Tuple[int, str, Callable]] = []
    for slug, t in sorted(product_templates.templates().items()):
        if t.market == "rates":
            continue  # Hull-White on the curve: the CPU prices it, no kernel
        if "exercise(" in t.script or "call(" in t.script:
            continue  # Longstaff-Schwartz runs on the CPU: no kernel
        # as the Price page prices it: started today, fixed on today's spot
        script = product_templates.render(slug, {}, today, start=today)
        n = t.underlyings
        fixings = {today.isoformat(): [spot] * n}
        page = _page_variants(t)
        variants = page + [
            (g, sec, False)
            for g, sec in LIBRARY_VARIANTS
            if (g, sec, False) not in page
        ]
        for model in LIBRARY_MODELS.get(n, LIBRARY_MODELS_MULTI):
            for greeks, second, fuzzy in variants:
                # Only for pricing_service's choices (device, multilevel):
                # never priced, so its ticker reads no market.
                req = ScriptedProductRequest(
                    product=slug,
                    ticker="WARMUP",
                    rate=rate,
                    spot=spot,
                    vol=vol,
                    model=model,
                    greeks_method=greeks,
                    second_order=second,
                    n_paths=SEED_PATHS,
                )
                device = ps._device(req, model)
                if device == "cpu":
                    continue  # no kernel: the CPU prices it
                kw = dict(
                    day_count=req.day_count,
                    fuzzy=fuzzy,
                    default_eps=t.eps if fuzzy else req.default_eps,
                    n_paths=SEED_PATHS,
                    seed=1,
                    sampler=req.sampler,
                    greeks_method=greeks,
                    model=model,
                    steps_per_year=ps._steps_per_year(req, model),
                    device=device,
                    rng=req.rng.value,
                    control_variate=req.control_variate,
                    antithetic=req.antithetic,
                    importance_sampling=req.importance_sampling,
                    second_order=second and greeks == "aad",
                    terms_as_parameters=True,
                    historical_fixings=fixings,
                    **ps._multilevel(req, model),
                )
                if n > 1:
                    kw.update(
                        spots=[spot] * n,
                        dividends=[div] * n,
                        vols=[vol + 0.05 * i for i in range(n)],
                        correlation=[
                            1.0 if i == j else 0.5 for i in range(n) for j in range(n)
                        ],
                    )
                elif model in ("local_vol", "slv"):
                    kw.update(K_grid=strikes, T_grid=tenors)
                    kw.update(
                        sigma_loc_flat=(
                            sigma if model == "local_vol" else [1.0] * len(sigma)
                        )
                    )
                if model == "slv":
                    kw["leverage_flat"] = kw.pop("sigma_loc_flat")
                if model in ("heston", "slv"):
                    kw["heston"] = heston
                    # the page's price runs step the variance by QE, its
                    # adjoint runs by Euler (pricing_service, #317)
                    kw["variance_scheme"] = "qe" if greeks == "none" else "euler"
                if curve and n == 1 and model in ps.CURVE_MODELS:
                    kw.update(_synthetic_curve(spot, rate, div))
                variant = (
                    greeks
                    + (" second order" if second else "")
                    + (f" smoothed at {t.eps:g}" if fuzzy else "")
                )
                default = (greeks, second, fuzzy) in page
                rank = (0 if model in AUTO_MODELS else 1) if default else 2
                ranked.append(
                    (
                        rank,
                        f"library {slug} {model} {variant}",
                        lambda script=script, kw=kw: q.price_script(
                            script, spot, rate, div, vol, today.isoformat(), **kw
                        ),
                    )
                )
    ranked.sort(key=lambda r: r[0])  # stable: by product within a rank
    return [(label, price) for _, label, price in ranked]


# ── compile only, without a GPU (issue #560) ────────────────────────────────


def _compile_share(args) -> dict:
    """Worker `k` of `jobs`: compile its share of the seeds (every jobs-th)
    in this compile-only process."""
    k, jobs, today_iso, curve = args
    from datetime import date as _date

    import quantmodeling as qm

    done = {"seeds": 0, "compiled": 0, "nothing": [], "failed": []}
    seeds = _library_seeds(qm, _date.fromisoformat(today_iso), curve=curve)
    for i, (label, price) in enumerate(seeds):
        if i % jobs != k:
            continue
        done["seeds"] += 1
        try:
            price()
        except qm.KernelsCompiledOnly as exc:
            if "no kernel to compile" in str(exc):
                done["nothing"].append(f"{label}: {exc}")
            else:
                done["compiled"] += 1
            continue
        except Exception as exc:  # noqa: BLE001 -- reported, the others go on
            done["failed"].append(f"{label}: {exc}")
            continue
        # priced without the GPU: a run the CPU takes (no kernel to build)
        done["nothing"].append(f"{label}: priced on the CPU")
    return done


def compile_known_set(
    arch: int = DEFAULT_ARCH, jobs: int = 1, curve: bool = True, today=None
) -> dict:
    """Compile every kernel of the known set (_library_seeds) for `arch` into
    QM_KERNEL_CACHE_DIR, in `jobs` compile-only processes (NVRTC and
    nvJitLink on the CPU: no GPU, no driver). Returns {"seeds", "compiled",
    "nothing": [labels], "failed": [labels], "seconds", "kernels"}: `kernels`
    the files the cache directory holds at the end."""
    import multiprocessing as mp
    from datetime import date as _date

    started = time.perf_counter()
    os.environ["QM_KERNEL_COMPILE_ONLY"] = str(arch)
    today = (today or _date.today()).isoformat()
    shares = [(k, jobs, today, curve) for k in range(jobs)]
    if jobs == 1:
        import quantmodeling as qm

        if qm.gpu_compile_only_arch() != arch:
            raise RuntimeError(
                "quantmodeling was imported before QM_KERNEL_COMPILE_ONLY was set: "
                "compile the known set in a process of its own"
            )
        parts = [_compile_share(shares[0])]
    else:
        # spawned: each worker imports the module with the variable set
        with mp.get_context("spawn").Pool(jobs) as pool:
            parts = pool.map(_compile_share, shares)
    done = {"seeds": 0, "compiled": 0, "nothing": [], "failed": []}
    for p in parts:
        done["seeds"] += p["seeds"]
        done["compiled"] += p["compiled"]
        done["nothing"] += p["nothing"]
        done["failed"] += p["failed"]
    directory = os.environ.get("QM_KERNEL_CACHE_DIR", "")
    done["kernels"] = len(list(Path(directory).glob("*.qmk"))) if directory else 0
    done["seconds"] = time.perf_counter() - started
    return done


# ── at API start ────────────────────────────────────────────────────────────


def warm_once() -> dict:
    """The kernels the cache holds from an older build (the scripts users
    wrote, the image's previous kernels) compiled again on the CPU, each
    read from the image's own (QM_KERNEL_BAKED_DIR) when it has it. Nothing
    is priced and no GPU memory is taken. Returns {"rebuilt": {...},
    "seconds": s}."""
    import quantmodeling as qm

    started = time.perf_counter()
    done = {"rebuilt": {}, "seconds": 0.0}
    if not qm.gpu_devices():
        return done
    done["rebuilt"] = dict(qm.rebuild_script_kernels())
    done["seconds"] = time.perf_counter() - started
    return done


def _run() -> None:
    try:
        done = warm_once()
        _log.info(
            "kernel warm-up: %s stale kernels rebuilt (%s current, %s failed), "
            "the image's kernels in %s, %.1f s",
            done["rebuilt"].get("rebuilt", 0),
            done["rebuilt"].get("current", 0),
            done["rebuilt"].get("failed", 0),
            os.environ.get(BAKED_DIR_ENV) or "(none)",
            done["seconds"],
        )
    except Exception:  # noqa: BLE001
        _log.exception("kernel warm-up failed")


def enabled() -> bool:
    return os.getenv("QM_KERNEL_WARMUP", "0").lower() in ("1", "true", "yes")


def start() -> None:
    global _thread
    if _thread is not None or not enabled():
        return
    _stop.clear()
    _thread = threading.Thread(target=_run, name="kernel-warmup", daemon=True)
    _thread.start()


def stop() -> None:
    global _thread
    _stop.set()
    _thread = None


def main(argv: Optional[List[str]] = None) -> int:
    """`python -m api.app.kernel_warmup --compile`: compile the known set
    into QM_KERNEL_CACHE_DIR (or --out) without a GPU, for the production
    image's build. Prints the seeds that fail to compile (the API then
    compiles them live); --strict exits 1 on any. Without --compile, the
    start-up warm-up (copy the image's kernels, rebuild the stale ones)."""
    import argparse
    import sys

    parser = argparse.ArgumentParser(description=main.__doc__)
    parser.add_argument(
        "--compile", action="store_true", help="compile the known set, no GPU"
    )
    parser.add_argument("--arch", type=int, default=DEFAULT_ARCH)
    parser.add_argument(
        "--jobs", type=int, default=int(os.environ.get("QM_KERNEL_COMPILE_JOBS", 4))
    )
    parser.add_argument("--out", help="the kernel cache directory to fill")
    parser.add_argument("--strict", action="store_true", help="exit 1 if a seed fails")
    parser.add_argument(
        "--no-curve",
        action="store_true",
        help="QM_OPTION_DATA=legacy's kernels: no forward curve",
    )
    args = parser.parse_args(argv)
    logging.basicConfig(level=logging.INFO, stream=sys.stdout)
    if args.out:
        os.makedirs(args.out, exist_ok=True)
        os.environ["QM_KERNEL_CACHE_DIR"] = args.out
    if not args.compile:
        _run()
        return 0
    done = compile_known_set(args.arch, max(1, args.jobs), curve=not args.no_curve)
    for line in done["failed"]:
        print(f"failed: {line}")
    print(
        f"known set for sm_{args.arch}: {done['seeds']} runs, {done['compiled']} reached "
        f"their kernel, {len(done['nothing'])} need none, {len(done['failed'])} failed; "
        f"{done['kernels']} kernels in {os.environ.get('QM_KERNEL_CACHE_DIR', '')}, "
        f"{done['seconds']:.0f} s"
    )
    return 1 if args.strict and done["failed"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
