"""GPU script kernels made ready before anyone asks (WP 27, lot L1b).

A catalogue product priced on the GPU runs a kernel compiled for its *shape*
(the product's statements, the model, the sampler); its terms and dates are
data. The compiled kernels are kept on disk (QM_KERNEL_CACHE_DIR) and read
back by the next process, so a restart compiles nothing. What is left is the
first use of a shape, and a deployment that changes the kernel every script
links against, which makes every stored kernel stale. A background thread
handles both at API start:

1. the kernels the cache holds from an older build are compiled again from
   the source stored with them (catalogue shapes and users' scripts alike);
2. the catalogue's usual shapes are priced once on a few paths, which
   compiles those the cache has never seen (an empty cache: the first start);
3. so is every product of the script library (product_library/*.qms), under
   each model the pricing page offers it with, with the request the page
   sends (pricing_service decides the device, so a run the CPU takes needs
   no kernel). Its numbers are terms, read as data (price_script's
   `library`): one kernel serves every term sheet, and only scripts a user
   writes are compiled live.

0. before all of them (issue #403), the Pricing page's own requests: every
   product at its default inputs under each model the page offers
   (page_requests.json, built by the page's pricingBody and checked by a
   front-end test), priced through pricing_service on the market of the
   page's default ticker, then of every ticker with an option chain. A
   kernel depends on the market's layout (the forward curve and its number
   of pillars, WP 32), which changes with each day's chain: only the page's
   real requests on the real market compile what a visitor's first pricing
   reads, and they are priced again whenever a ticker's snapshot changes.

Nothing here is required: a kernel that is not ready is compiled by the
request that needs it (a few seconds a kernel). Enabled by QM_KERNEL_WARMUP=1
(the compose files set it); a CPU-only server does nothing. scripts/deploy.sh
runs the page's part in the new image before it replaces the running one
(`python -m api.app.kernel_warmup --page`), so that a deployment changing the
kernels is warm before it takes traffic.
"""

from __future__ import annotations

import json
import logging
import math
import os
import threading
import time
from datetime import date, timedelta
from pathlib import Path
from typing import Callable, Dict, List, Optional, Tuple

from . import gpu_pool
from .logging_utils import LOGGER_NAME

_log = logging.getLogger(LOGGER_NAME)
_stop = threading.Event()
_thread: Optional[threading.Thread] = None

#: Paths of a seed pricing: enough to launch the kernel, no more.
SEED_PATHS = 4096

#: The Pricing page's requests (web/src/features/pricing/pageRequests.test.ts
#: writes it from the page's own request builder).
PAGE_REQUESTS = Path(__file__).with_name("page_requests.json")
#: How often the store is checked for a ticker's new snapshot.
REFRESH_SECONDS = 30 * 60
#: A ticker with an option chain this recent is warmed (as the calibration
#: warm-up's TRACKED_WITHIN_DAYS).
TRACKED_WITHIN_DAYS = 7


def page_requests() -> Tuple[str, List[dict]]:
    """(the page's default product, its requests: product, model, default,
    body), in the page's order."""
    data = json.loads(PAGE_REQUESTS.read_text())
    return data["default_product"], data["requests"]


def _single_ticker(body: dict) -> bool:
    return "ticker" in body and "underlyings" not in body


def page_plan(tickers: List[str]) -> List[Tuple[int, str, dict]]:
    """(rank, label, request body) of the page's requests to warm: rank 0
    the page as it opens (its default ticker, the default model, the
    default product first), 1 the other models on that ticker, 2 the
    default model on every other ticker with an option chain (a product on
    one underlying; several read the page's default tickers, rank 0 or 1).
    `tickers`: the tickers to warm, the page's default first."""
    default_product, requests = page_requests()
    plan: List[Tuple[int, str, dict]] = []
    for r in requests:
        rank = 0 if r["default"] else 1
        plan.append((rank, f"page {r['product']} {r['model']}", r["body"]))
    default_ticker = next(
        (r["body"]["ticker"] for r in requests if _single_ticker(r["body"])), None
    )
    for ticker in tickers:
        if ticker == default_ticker:
            continue
        for r in requests:
            if r["default"] and _single_ticker(r["body"]):
                plan.append(
                    (
                        2,
                        f"page {r['product']} {r['model']} on {ticker}",
                        {**r["body"], "ticker": ticker},
                    )
                )
    # stable: the page's order within a rank, its default product first
    plan.sort(key=lambda p: (p[0], f"page {default_product} " not in p[1] + " "))
    return plan


def _price_page(body: dict):
    """One page request, through the page's own code path."""
    from . import pricing_service
    from .schemas import ScriptedProductRequest

    return pricing_service.price_scripted_product(
        ScriptedProductRequest.model_validate(body)
    )


def _page_tickers(today: date) -> List[str]:
    """The page's default ticker first, then every ticker with a recent
    option chain (the Pricing page offers no other, issue #401)."""
    from . import db, market_snapshot

    _, requests = page_requests()
    default = next(r["body"]["ticker"] for r in requests if _single_ticker(r["body"]))
    since = today - timedelta(days=TRACKED_WITHIN_DAYS)
    try:
        if market_snapshot.option_data() == "chain_iv":
            tracked = db.options_chain_iv_tickers(since)
        else:
            tracked = db.options_chain_tickers(since)
    except Exception:  # noqa: BLE001 -- the store down: the default ticker only
        tracked = []
    return [default] + [t for t in tracked if t != default]


def warm_page(ranks=(0, 1, 2), tickers: Optional[List[str]] = None) -> dict:
    """Price the page's requests of `ranks` (page_plan). Returns {"planned",
    "ready", "compiled", "failed": [labels], "seconds"}: `ready` the shapes
    priced, so compiled or already in the cache."""
    import quantmodeling as qm

    started = time.perf_counter()
    done = {"planned": 0, "ready": 0, "compiled": 0, "failed": [], "seconds": 0.0}
    if not qm.gpu_devices():
        return done
    plan = [
        p for p in page_plan(tickers or _page_tickers(date.today())) if p[0] in ranks
    ]
    done["planned"] = len(plan)
    for _, label, body in plan:
        if _stop.is_set():
            break
        try:
            with gpu_pool.busy():
                response = _price_page(body)
        except Exception as exc:  # noqa: BLE001 -- warms nothing, no more
            done["failed"].append(f"{label}: {exc}")
            continue
        done["ready"] += 1
        if "compiled in" in (response.diagnostics or ""):
            done["compiled"] += 1
    done["seconds"] = time.perf_counter() - started
    return done


def _log_page(done: dict, what: str) -> None:
    _log.info(
        "kernel warm-up, %s: %s of %s page shapes ready (%s compiled), %s failed, %.1f s",
        what,
        done["ready"],
        done["planned"],
        done["compiled"],
        len(done["failed"]),
        done["seconds"],
    )
    for failure in done["failed"][:20]:
        _log.warning("kernel warm-up page request failed: %s", failure)


def _seeds(q) -> List[Tuple[str, Callable[[], object]]]:
    """The catalogue's usual shapes: (label, a pricing that compiles it).

    The numbers are placeholders (terms and dates are data); what matters is
    the structure each choice gives the script: call or put, the barrier's
    kind, the average's kind, the lookback's style, the number of assets.
    """
    spot, rate, div, vol = 100.0, 0.03, 0.01, 0.2
    strikes = [40.0 + 10.0 * i for i in range(17)]
    tenors = [0.1, 0.25, 0.5, 0.75, 1.0, 1.5, 2.0]

    def surface():
        s = q.LocalVolSurface()
        s.K_grid, s.T_grid = strikes, tenors
        s.sigma_loc_flat = [
            max(0.08, 0.2 - 0.12 * math.log(k / spot) + 0.01 * t)
            for k in strikes
            for t in tenors
        ]
        return s

    def common(i, lv: bool):
        i.spot, i.strike, i.maturity, i.rate, i.dividend = spot, 100.0, 1.0, rate, div
        if lv:
            i.surface = surface()
        else:
            i.vol = vol
        i.n_paths, i.seed = SEED_PATHS, 1
        return i

    three = dict(spots=[100.0] * 3, vols=[0.2, 0.25, 0.3], dividends=[0.0] * 3)
    corr = [[1, 0.5, 0.5], [0.5, 1, 0.5], [0.5, 0.5, 1]]
    weeks = [k / 52 for k in range(1, 53)]
    out: List[Tuple[str, Callable[[], object]]] = []

    def add(label: str, fn, make) -> None:
        out.append((label, lambda: fn(make())))

    for lv in (False, True):
        tag = "lv" if lv else "bs"
        for call in (True, False):
            side = "call" if call else "put"
            if lv:

                def vanilla(call=call):
                    i = q.LocalVolInput()
                    i.spot, i.strike, i.maturity, i.rate, i.dividend = (
                        spot,
                        100.0,
                        1.0,
                        rate,
                        div,
                    )
                    i.is_call, i.K_grid, i.T_grid = call, strikes, tenors
                    i.sigma_loc_flat = surface().sigma_loc_flat
                    i.n_paths, i.seed = SEED_PATHS, 1
                    return i

                add(f"vanilla {side} lv", q.price_local_vol_mc, vanilla)
            for average in (
                q.AsianAverageType.Arithmetic,
                q.AsianAverageType.Geometric,
            ):

                def asian(call=call, average=average, lv=lv):
                    i = common(q.AsianLocalVolInput() if lv else q.AsianBSInput(), lv)
                    i.is_call, i.average_type = call, average
                    return i

                add(
                    f"asian {average.name.lower()} {side} {tag}",
                    q.price_asian_lv_mc if lv else q.price_asian_bs_mc,
                    asian,
                )
            for kind in (
                q.BarrierType.UpAndOut,
                q.BarrierType.UpAndIn,
                q.BarrierType.DownAndOut,
                q.BarrierType.DownAndIn,
            ):

                def barrier(call=call, kind=kind, lv=lv):
                    i = common(
                        q.BarrierLocalVolInput() if lv else q.BarrierBSInput(), lv
                    )
                    up = kind in (q.BarrierType.UpAndOut, q.BarrierType.UpAndIn)
                    i.is_call, i.barrier_type = call, kind
                    i.barrier_level, i.rebate = (130.0 if up else 70.0), 0.0
                    i.n_steps, i.brownian_bridge, i.compute_greeks = 52, False, False
                    return i

                add(
                    f"barrier {kind.name} {side} {tag}",
                    q.price_barrier_lv_mc if lv else q.price_barrier_bs_mc,
                    barrier,
                )
            for style in (q.LookbackStyle.FixedStrike, q.LookbackStyle.FloatingStrike):

                def lookback(call=call, style=style, lv=lv):
                    i = common(
                        q.LookbackLocalVolInput() if lv else q.LookbackBSInput(), lv
                    )
                    i.is_call, i.style = call, style
                    i.extremum = (
                        q.LookbackExtremum.Maximum
                        if call
                        else q.LookbackExtremum.Minimum
                    )
                    i.n_steps = 52
                    return i

                add(
                    f"lookback {style.name} {side} {tag}",
                    q.price_lookback_lv_mc if lv else q.price_lookback_bs_mc,
                    lookback,
                )

    for call in (True, False):
        side = "call" if call else "put"

        def basket(call=call):
            i = q.BasketBSInput()
            i.spots, i.vols, i.dividends = (
                three["spots"],
                three["vols"],
                three["dividends"],
            )
            i.weights, i.correlations = [1 / 3] * 3, corr
            i.strike, i.maturity, i.rate, i.is_call = 100.0, 1.0, rate, call
            i.n_paths, i.seed = SEED_PATHS, 1
            return i

        add(f"basket {side}", q.price_basket_bs_mc, basket)

        def rainbow(call=call):
            i = q.RainbowBSInput()
            i.spots, i.vols, i.dividends = (
                three["spots"],
                three["vols"],
                three["dividends"],
            )
            i.correlations, i.strike, i.maturity = corr, 1.0, 1.0
            i.rate, i.is_call, i.notional = rate, call, 100.0
            i.n_paths, i.seed = SEED_PATHS, 1
            return i

        add(f"worst-of {side}", q.price_worst_of_bs_mc, rainbow)
        add(f"best-of {side}", q.price_best_of_bs_mc, rainbow)

        def mountain(call=call):
            i = q.MountainBSInput()
            i.spots, i.vols, i.dividends = (
                three["spots"],
                three["vols"],
                three["dividends"],
            )
            i.correlations, i.observation_dates = corr, [1 / 3, 2 / 3, 1.0]
            i.strike, i.rate, i.is_call, i.notional = 0.0, rate, call, 100.0
            i.n_paths, i.seed = SEED_PATHS, 1
            return i

        add(f"mountain {side}", q.price_mountain_bs_mc, mountain)

    for memory in (True, False):

        def autocall(memory=memory):
            i = q.AutocallBSInput()
            i.spot, i.rate, i.dividend, i.vol, i.notional = spot, rate, div, vol, 100.0
            i.observation_dates = [0.25, 0.5, 0.75, 1.0]
            i.autocall_barrier, i.coupon_barrier, i.put_barrier = 1.0, 0.8, 0.6
            i.coupon_rate, i.memory_coupon, i.ki_continuous = 0.02, memory, False
            i.n_paths, i.seed = SEED_PATHS, 1
            return i

        add(
            f"autocall {'memory' if memory else 'plain'}",
            q.price_autocall_bs_mc,
            autocall,
        )

    def dispersion():
        i = q.DispersionBSInput()
        i.spots, i.vols, i.dividends = three["spots"], three["vols"], three["dividends"]
        i.correlations, i.weights = corr, [1 / 3] * 3
        i.maturity, i.rate, i.notional, i.strike_spread = 1.0, rate, 100.0, 0.0
        i.observation_dates, i.n_paths, i.seed = weeks, SEED_PATHS, 1
        return i

    add("dispersion swap", q.price_dispersion_bs_mc, dispersion)

    def variance_swap():
        i = q.VarianceSwapBSInput()
        i.spot, i.maturity, i.rate, i.dividend, i.vol = spot, 1.0, rate, div, vol
        i.notional, i.strike_var = 100.0, 0.03
        i.observation_dates, i.n_paths, i.seed = weeks, SEED_PATHS, 1
        return i

    add("variance swap", q.price_variance_swap_bs_mc, variance_swap)

    def volatility_swap():
        i = q.VolatilitySwapBSInput()
        i.spot, i.maturity, i.rate, i.dividend, i.vol = spot, 1.0, rate, div, vol
        i.notional, i.strike_vol = 100.0, 0.15
        i.observation_dates, i.n_paths, i.seed = weeks, SEED_PATHS, 1
        return i

    add("volatility swap", q.price_volatility_swap_bs_mc, volatility_swap)
    return out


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


def _library_seeds(q, today=None) -> List[Tuple[str, Callable[[], object]]]:
    """Every library product, at its default terms, under each model and
    each request of LIBRARY_VARIANTS that pricing_service sends to the GPU:
    the same arguments as pricing_service.price_script, on synthetic market
    inputs (a kernel depends on the script, the model's kind, the number of
    assets and the sampler; the market's numbers are data)."""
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
    ranked: List[Tuple[int, str, Callable[[], object]]] = []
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


def warm_once() -> dict:
    """The page's requests first, then rebuild the stale kernels and price
    the synthetic seeds. Returns what was done: {"page": {...}, "rebuilt":
    {...}, "seeds": n, "compiled": n, "failed": [labels], "seconds": s}."""
    import quantmodeling as qm

    started = time.perf_counter()
    done = {
        "page": {},
        "rebuilt": {},
        "seeds": 0,
        "compiled": 0,
        "failed": [],
        "seconds": 0.0,
    }
    if not qm.gpu_devices():
        return done
    done["page"] = warm_page()
    _log_page(done["page"], "at start")
    if _stop.is_set():
        return done
    done["rebuilt"] = dict(qm.rebuild_script_kernels())
    for label, price in _seeds(qm) + _library_seeds(qm):
        if _stop.is_set():
            break
        try:
            # Marked like a pricing route's computation, so that the pools
            # are trimmed once the warm-up is over: unmarked, its seeds left
            # 8.2 GB in GPU 0's pool until the first pricing, which the idle
            # watcher waits for (8,560 MiB held against 306 after a trim,
            # one V100, 2026-11-24; issue #357).
            with gpu_pool.busy():
                result = price()
        except (
            Exception
        ) as exc:  # noqa: BLE001 -- a seed that fails warms nothing, no more
            done["failed"].append(f"{label}: {exc}")
            continue
        done["seeds"] += 1
        if "compiled in" in str(result.get("diagnostics", "")):
            done["compiled"] += 1
    done["seconds"] = time.perf_counter() - started
    return done


def _snapshots(tickers: List[str], today: date) -> Dict[str, Optional[date]]:
    """Each ticker's latest snapshot: a new one changes its market's layout
    (the forward curve's pillars), and so the kernels its requests read."""
    from . import market_snapshot

    out: Dict[str, Optional[date]] = {}
    for t in tickers:
        try:
            out[t] = market_snapshot.snapshot_date(t, today)
        except Exception:  # noqa: BLE001 -- no snapshot: nothing to warm
            out[t] = None
    return out


def _refresh_loop() -> None:
    """Price the page's requests again for every ticker whose snapshot
    changed (data-ingest adds one a day, after the close)."""
    seen = _snapshots(_page_tickers(date.today()), date.today())
    while not _stop.wait(REFRESH_SECONDS):
        try:
            today = date.today()
            tickers = _page_tickers(today)
            now = _snapshots(tickers, today)
            changed = [t for t in tickers if now.get(t) and now.get(t) != seen.get(t)]
            if not changed:
                continue
            seen = now
            ranks = (0, 1, 2) if changed[0] == tickers[0] else (2,)
            done = warm_page(
                ranks, [tickers[0]] + [t for t in changed if t != tickers[0]]
            )
            _log_page(done, f"new snapshot of {', '.join(changed)}")
        except Exception:  # noqa: BLE001
            _log.exception("kernel warm-up refresh failed")


def _run() -> None:
    try:
        done = warm_once()
        _log.info(
            "kernel warm-up: %s stale kernels rebuilt (%s current), %s seeds priced of which %s "
            "compiled, %s failed, %.1f s",
            done["rebuilt"].get("rebuilt", 0),
            done["rebuilt"].get("current", 0),
            done["seeds"],
            done["compiled"],
            len(done["failed"]),
            done["seconds"],
        )
        for failure in done["failed"]:
            _log.warning("kernel warm-up seed failed: %s", failure)
    except Exception:  # noqa: BLE001
        _log.exception("kernel warm-up failed")
    if done_gpu():
        _refresh_loop()


def done_gpu() -> bool:
    try:
        import quantmodeling as qm

        return bool(qm.gpu_devices())
    except Exception:  # noqa: BLE001
        return False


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
    """`python -m api.app.kernel_warmup --page`: the page as it opens and
    its models on the default ticker (ranks 0 and 1), for scripts/deploy.sh
    to run in the new image before it takes traffic. Always exits 0: a
    request that fails warms nothing, and the API compiles it on demand."""
    import argparse
    import sys

    parser = argparse.ArgumentParser(description=main.__doc__)
    parser.add_argument("--page", action="store_true", help="the page's ranks 0 and 1")
    args = parser.parse_args(argv)
    logging.basicConfig(level=logging.INFO, stream=sys.stdout)
    if args.page:
        done = warm_page((0, 1), _page_tickers(date.today())[:1])
        _log_page(done, "before the swap")
        print(
            f"page shapes: {done['ready']} of {done['planned']} ready "
            f"({done['compiled']} compiled), {len(done['failed'])} failed, "
            f"{done['seconds']:.0f} s"
        )
    else:
        _run()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
