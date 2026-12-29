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
- `python -m api.app.kernel_warmup --compile --page` (compile_page) sends
  the Pricing page's own requests through pricing_service on the real
  market, compile-only too: what synthetic inputs cannot reach (the
  service's rewriting of a request: a product's signed parts, a smoothed
  price run, a term at 0 folded into the script). scripts/deploy.sh runs it
  in the new image before the swap; it compiles only what the image lacks.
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
    data = json.loads(PAGE_REQUESTS.read_text(encoding="utf-8"))
    return data["default_product"], data["requests"]


#: The models the pricing page offers a library product with that the GPU
#: runs, by its number of underlyings (Hull-White runs on the CPU: no
#: kernel to build). Local vol on several underlyings runs on
#: the GPU since #644, one Dupire grid per asset.
LIBRARY_MODELS = {1: ("black_scholes", "local_vol", "heston", "slv", "rough_bergomi")}
LIBRARY_MODELS_MULTI = ("black_scholes", "local_vol")
#: The page's requests: greeks by default, without, and with second order.
LIBRARY_VARIANTS = (("aad", False), ("none", False), ("aad", True))
#: The models `auto` picks for a product on a ticker with a stored smile
#: (local vol, stochastic-local vol for a path that carries state): their
#: kernels are compiled first.
AUTO_MODELS = ("local_vol", "slv")


def _page_variants(t) -> List[Tuple[str, bool, bool]]:
    """(greeks_method, second_order, fuzzy) of the runs the Price page makes
    for a product by default (pricing_service._price_library_script): the
    adjoint run, smoothed at the product's width when it has one (or
    integrated, under the models of its `preintegrated_models`), and for
    a `separate` product the unsmoothed price run too."""
    if t.eps is None:
        return [("aad", False, False)]
    if t.greeks == "joint":
        return [("aad", False, True)]
    return [("none", False, False), ("aad", False, True)]


def _page_terms() -> dict:
    """{product: its terms and maturity} as the Pricing page sends them
    (page_requests.json: every model of a product shares them)."""
    _, requests = page_requests()
    out: dict = {}
    for r in requests:
        b = r["body"]
        if "product" in b and b["product"] not in out:
            out[b["product"]] = {
                k: b[k] for k in ("terms", "maturity", "expiry", "rng") if k in b
            }
    return out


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
    page_terms = _page_terms()
    for slug, t in sorted(product_templates.templates().items()):
        if t.market == "rates":
            continue  # Hull-White on the curve: the CPU prices it, no kernel
        # As the Price page prices it: started today, fixed on today's spot,
        # with the page's terms and maturity -- the number of dates is the
        # script's, so the kernel's -- and the template's defaults when they
        # differ. Early exercise is not skipped: pricing_service sends it to
        # the GPU like the rest (a run the CPU takes is reported, no kernel).
        scripts = [product_templates.render(slug, {}, today, start=today)]
        # the terms each script was rendered with, for its parts
        sheets: List[dict] = [{}]
        if slug in page_terms:
            page_script = ps.render_term_sheet(
                ScriptedProductRequest(
                    product=slug, ticker="WARMUP", **page_terms[slug]
                ),
                today,
                start=today,
            )
            if page_script not in scripts:
                scripts.insert(0, page_script)
                sheets.insert(0, page_terms[slug])
        n = t.underlyings
        # the page's generator (philox), else the request's default
        page_rng = (
            {"rng": page_terms[slug]["rng"]}
            if "rng" in page_terms.get(slug, {})
            else {}
        )
        fixings = {today.isoformat(): [spot] * n}
        page = _page_variants(t)
        variants = page + [
            (g, sec, False)
            for g, sec in LIBRARY_VARIANTS
            if (g, sec, False) not in page
        ]
        for which, script in enumerate(scripts):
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
                        **page_rng,
                    )
                    device = ps._device(req, model)
                    if device == "cpu":
                        continue  # no kernel: the CPU prices it
                    kw = dict(
                        day_count=req.day_count,
                        fuzzy=fuzzy,
                        default_eps=(
                            product_templates.template_width(t, spot)
                            if fuzzy
                            else req.default_eps
                        ),
                        n_paths=SEED_PATHS,
                        seed=1,
                        sampler=req.sampler,
                        greeks_method=greeks,
                        model=model,
                        steps_per_year=ps._steps_per_year(req, model, script, today),
                        device=device,
                        rng=req.rng.value,
                        control_variate=req.control_variate,
                        antithetic=req.antithetic,
                        importance_sampling=req.importance_sampling,
                        second_order=second and greeks == "aad",
                        terms_as_parameters=True,
                        historical_fixings=fixings,
                        **ps._multilevel(req, model),
                        # the page's step under local vol (#725): its own
                        # kernels (the IR's Milstein region)
                        **(ps._step_scheme(req, model) if n == 1 else {}),
                    )
                    integrated = fuzzy and model in t.preintegrated_models
                    if integrated:
                        # that model's greeks run integrates the thresholds
                        # instead (pricing_service._preintegrated_greeks)
                        kw.update(fuzzy=False, preintegration=True)
                    run = script
                    if integrated and t.parts and model in (t.parts_models or (model,)):
                        # priced as parts there: the greeks of its knock-out
                        run = next(
                            part
                            for _, part in product_templates.render_parts(
                                slug,
                                sheets[which].get("terms", {}),
                                today,
                                maturity=sheets[which].get("maturity"),
                                expiry=sheets[which].get("expiry"),
                                start=today,
                            )
                            if "knockOut" in part
                        )
                    if n > 1:
                        kw.update(
                            spots=[spot] * n,
                            dividends=[div] * n,
                            vols=[vol + 0.05 * i for i in range(n)],
                            correlation=[
                                1.0 if i == j else 0.5
                                for i in range(n)
                                for j in range(n)
                            ],
                        )
                        if model == "local_vol":
                            # one grid per asset, as pricing_service sends
                            # them; their sizes are data
                            kw.update(
                                K_grids=[strikes] * n,
                                T_grids=[tenors] * n,
                                sigma_loc_flats=[sigma] * n,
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
                        if greeks == "aad":
                            # as the page's (#888); a live GPU then also builds the
                            # QE price kernels its bumps run
                            kw.update(
                                ps._risk_run_steps(req, model, kw["steps_per_year"])
                            )
                    if model == "rough_bergomi":
                        kw.update(
                            rough_bergomi={"H": 0.1, "eta": 1.9, "rho": -0.7},
                            xi_times=[0.25, 1.0],
                            xi_values=[0.04, 0.045],
                            # as the page's: it does not condition its step
                            knock_outs_as_thresholds=True,
                        )
                    if curve and n == 1 and model in ps.CURVE_MODELS:
                        kw.update(_synthetic_curve(spot, rate, div))
                    variant = (
                        greeks
                        + (" second order" if second else "")
                        + (
                            " preintegrated"
                            if integrated
                            else f" smoothed at {t.eps:g}" if fuzzy else ""
                        )
                    )
                    default = (greeks, second, fuzzy) in page
                    rank = (0 if model in AUTO_MODELS else 1) if default else 2
                    ranked.append(
                        (
                            rank,
                            f"library {slug} {model} {variant}"
                            + (", template defaults" if which else ""),
                            lambda script=run, kw=kw: q.price_script(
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


#: Paths of the CPU stand-in run of compile_page: a result of the right
#: shape for the service to go on with, its numbers dropped.
STAND_IN_PATHS = 256


#: Heston parameters of stand_in_calibration, SPY's fit of 2026-12-04 rounded.
STAND_IN_HESTON = {"v0": 0.04, "kappa": 4.5, "theta": 0.054, "xi": 1.6, "rho": -0.75}


def stand_in_calibration(market):
    """A stochastic-vol calibration of the right shape for `market`, for a
    kernel to compile when the day's own is refused: a kernel depends on the
    model's kind, the numbers are data. Its leverage is 1."""
    from .stochastic_vol import SLV_PDE_STEPS_PER_YEAR, StochasticVol

    h = STAND_IN_HESTON
    return StochasticVol(
        ticker=market.ticker,
        snapshot=market.valuation_date,
        heston=dict(h),
        iv_rmse=0.0,
        iv_worst=0.0,
        n_quotes=0,
        n_maturities=0,
        feller=2.0 * h["kappa"] * h["theta"] >= h["xi"] ** 2,
        leverage_flat=(1.0,) * (len(market.K_grid) * len(market.T_grid)),
        leverage_K_grid=tuple(market.K_grid),
        leverage_T_grid=tuple(market.T_grid),
        leverage_min=1.0,
        leverage_max=1.0,
        leverage_clamped_share=0.0,
        leverage_clamped_mass=0.0,
        leverage_method="stand_in",
        leverage_steps_per_year=SLV_PDE_STEPS_PER_YEAR,
        seconds=0.0,
    )


def compile_page() -> dict:
    """The Pricing page's own requests (page_requests.json) through
    pricing_service on the real market, in this compile-only process: every
    kernel they read is compiled into QM_KERNEL_CACHE_DIR and none is
    launched. What the known set cannot reach from synthetic inputs -- the
    service's own rewriting of a request (a product's signed parts, a
    smoothed price run, a term at 0 folded into the script) -- is covered
    here; the image's kernels (QM_KERNEL_BAKED_DIR) are read, not compiled
    again. scripts/deploy.sh runs it in the new image before the swap
    (issue #560's coverage check: 26 of the page's 219 requests missed the
    baked set, 3 to 5 s each on a visitor's first pricing).

    A run whose kernel is now in the cache raises KernelsCompiledOnly; it is
    priced again on the CPU on STAND_IN_PATHS paths, so that the service
    goes on to the request's next runs (its parts, the Euler risks after a
    QE price) and their kernels compile too.

    When the day's surface has no stochastic-vol calibration (issue #881's
    leverage held at its cap, a poor Heston fit, a failure),
    stand_in_calibration takes its place: the site refuses those prices, but the next surface may not,
    and its kernels must be there (issue #934). Nothing here is served or
    stored. `auto` then compiles SLV's kernels, not those of the model it
    falls back on: the page's requests under that model compile them.

    Returns {"requests", "compiled", "stand_ins": {ticker: reason}, "failed":
    [labels], "seconds"}: `compiled` the runs that reached a kernel (compiled,
    or read from the cache or the image)."""
    import quantmodeling as qm

    from . import pricing_service, stochastic_vol
    from .schemas import ScriptedProductRequest

    if qm.gpu_compile_only_arch() == 0:
        raise RuntimeError(
            "compile_page needs a compile-only process (QM_KERNEL_COMPILE_ONLY "
            "set before quantmodeling is imported) and a CUDA build"
        )
    started = time.perf_counter()
    done = {
        "requests": 0,
        "compiled": 0,
        "stand_ins": {},
        "failed": [],
        "seconds": 0.0,
    }
    real = qm.price_script
    calibrations = {
        name: getattr(stochastic_vol, name) for name in ("calibrate", "calibrate_slv")
    }

    def or_stand_in(calibrate):
        def run(market):
            try:
                return calibrate(market)
            except stochastic_vol.CalibrationUnavailable as exc:
                done["stand_ins"][market.ticker] = str(exc)
                return stand_in_calibration(market)

        return run

    def compile_then_stand_in(*args, **kw):
        try:
            return real(*args, **kw)
        except qm.KernelsCompiledOnly as exc:
            if "no kernel to compile" not in str(exc):
                done["compiled"] += 1
            args = list(args)
            if len(args) > 9:
                args[9] = STAND_IN_PATHS
            else:
                kw["n_paths"] = STAND_IN_PATHS
            kw["device"] = "cpu"
            for k in ("mlmc_eps", "mlmc_rel_eps"):
                if k in kw:
                    kw[k] = 0.0
            return real(*args, **kw)

    _, requests = page_requests()
    qm.price_script = compile_then_stand_in
    for name, calibrate in calibrations.items():
        setattr(stochastic_vol, name, or_stand_in(calibrate))
    try:
        for r in requests:
            if _stop.is_set():
                break
            done["requests"] += 1
            try:
                pricing_service.price_scripted_product(
                    ScriptedProductRequest.model_validate(r["body"])
                )
            except Exception as exc:  # noqa: BLE001 -- reported, the others go on
                done["failed"].append(f"{r['product']} {r['model']}: {exc}")
    finally:
        qm.price_script = real
        for name, calibrate in calibrations.items():
            setattr(stochastic_vol, name, calibrate)
    done["seconds"] = time.perf_counter() - started
    return done


# ── at API start ────────────────────────────────────────────────────────────


#: A cached kernel of an older build that nobody used for this long is removed
#: at start instead of compiled again (issue #786). A script priced after that
#: compiles on its first request, about three seconds a kernel; the Pricing
#: page's are in the image.
MAX_AGE_DAYS = 14


def warm_once() -> dict:
    """The kernels the cache holds from an older build (the scripts users
    wrote, the image's previous kernels) compiled again on the CPU, each
    read from the image's own (QM_KERNEL_BAKED_DIR) when it has it, except
    those unused for MAX_AGE_DAYS, which are removed. Nothing
    is priced and no GPU memory is taken. Returns {"rebuilt": {...},
    "seconds": s}."""
    import quantmodeling as qm

    started = time.perf_counter()
    done = {"rebuilt": {}, "seconds": 0.0}
    if not qm.gpu_devices():
        return done
    done["rebuilt"] = dict(qm.rebuild_script_kernels(max_age_days=MAX_AGE_DAYS))
    done["seconds"] = time.perf_counter() - started
    return done


def _run() -> None:
    try:
        done = warm_once()
        _log.info(
            "kernel warm-up: %s stale kernels rebuilt (%s current, %s failed, "
            "%s unused for %d days removed), "
            "the image's kernels in %s, %.1f s",
            done["rebuilt"].get("rebuilt", 0),
            done["rebuilt"].get("current", 0),
            done["rebuilt"].get("failed", 0),
            done["rebuilt"].get("dropped", 0),
            MAX_AGE_DAYS,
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
    compiles them live); --strict exits 1 on any. `--compile --page`: the
    Pricing page's own requests on the real market instead (compile_page),
    for scripts/deploy.sh before the swap; it always exits 0 (a kernel it
    misses compiles on demand). Without --compile, the start-up warm-up
    (copy the image's kernels, rebuild the stale ones)."""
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
    parser.add_argument(
        "--page",
        action="store_true",
        help="with --compile: the page's requests on the real market",
    )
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
    if args.page:
        import multiprocessing as mp

        # spawned: the module is imported with the variable already set
        os.environ["QM_KERNEL_COMPILE_ONLY"] = str(args.arch)
        with mp.get_context("spawn").Pool(1) as pool:
            done = pool.apply(compile_page)
        for ticker, reason in done["stand_ins"].items():
            print(f"{ticker}: kernels compiled on a stand-in calibration: {reason}")
        for line in done["failed"][:20]:
            print(f"failed: {line}")
        print(
            f"page requests for sm_{args.arch}: {done['requests']} priced, "
            f"{done['compiled']} runs reached their kernel, {len(done['failed'])} "
            f"failed, {done['seconds']:.0f} s"
        )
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
    if done["seeds"] and not done["compiled"]:
        # Every run said it needs no kernel: the compiler did not start (a
        # CPU-only module, or nvJitLink under CUDA_VISIBLE_DEVICES= with a
        # driver installed). An image baked with no kernel would warm on the
        # GPUs again at the first requests: fail the build instead.
        print(f"error: no run reached its kernel; first reason: {done['nothing'][:1]}")
        return 1
    return 1 if args.strict and done["failed"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
