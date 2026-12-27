"""Time to reach a relative standard error, for every Monte-Carlo route.

blueprint/wp/26-performance.md, lot P0 (issue #206). Runs against the
``quantmodeling`` wheel: what the site runs.

    .venv/bin/python benchmarks/perf_matrix.py [--target 1e-3] [--budget 90]
        [--only barrier] [--config "CPU PCG32"] [--no-gpu]
        [--out benchmarks/results] [--module-dir DIR] [--compare DIR]

For each product, the hand-written engine where one is left (the registry's
Monte-Carlo route: the vanilla, since WP 36 lot 6) and the generic script
engine in four configurations: CPU pseudo-random (PCG32, antithetic), CPU Sobol + bridge
(16 replicates), GPU Philox, GPU Sobol.

Time to error:
- pseudo-random: a pilot run gives the per-path dispersion; the timed run uses
  the number of paths that reaches the target (variance ∝ 1/N);
- Sobol: no such law, so the path count doubles (powers of two) until the
  target is reached; the achieved error is reported, often below the target;
- a run projected (time ∝ paths) beyond the budget is not executed: its
  projected time is reported and flagged.
The timed run is repeated three times, the median is kept.

Every CPU run is single-threaded: no Monte-Carlo pricing of the wheel uses
more than one thread today.

Which module (#643): the venv's scikit-build-core editable install puts a
finder first in ``sys.meta_path`` that loads the main tree's module whatever
``PYTHONPATH`` says (and may rebuild it on import). ``--module-dir DIR`` drops
that finder and imports ``quantmodeling`` from DIR, and fails if the module
loaded is not DIR's. The JSON's ``meta`` records the module file and its
``build_sha()`` in every mode.

Comparing two builds (#643, the method of WP 26 §29): ``--compare DIR`` times
the same route with the same path count on the base build (``--module-dir``,
else the default import) and on DIR's, in separate processes, interleaved
A B A B ..., ``--reps`` times each, and reports min(B) / min(A) per route. On
the shared server one build gives 0.156 s or 0.286 s from one process to the
next, so a median of three cannot see a 10 % change; the minimum of several
interleaved runs can. The path count is the time-to-error count found on A.
``--cpu N`` pins every timed process to core N.
"""

from __future__ import annotations

import argparse
import datetime as dt
import json
import math
import os
import statistics
import subprocess
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable, Optional

#: The quantmodeling module, imported by load_quantmodeling() once the
#: arguments say from where.
q = None

VALUATION = dt.date(2026, 1, 1)
S0, K, R, Q, VOL = 100.0, 100.0, 0.03, 0.0, 0.2
WEEKS = [VALUATION + dt.timedelta(days=7 * k) for k in range(1, 53)]
MAX_PATHS = 1 << 24

# A smooth local-volatility grid: 20 % at the money, a skew, a term structure.
LV_K = [40.0 + 10.0 * i for i in range(17)]  # 40 .. 200
LV_T = [0.1, 0.25, 0.5, 0.75, 1.0, 1.5, 2.0]
LV_SIGMA = [
    max(0.08, 0.2 - 0.12 * math.log(k / S0) + 0.01 * t) for k in LV_K for t in LV_T
]  # row-major K x T


# ── Runs ─────────────────────────────────────────────────────────────────────

# A run prices with n paths and returns (npv, std error, diagnostics).
Run = Callable[[int], tuple]


def hand(fn: str, make) -> Run:
    # fn is the module's function name, looked up at run time: the module is
    # imported after the arguments are read.
    def run(n: int):
        res = getattr(q, fn)(make(n))
        return res["npv"], res["mc_std_error"], res.get("diagnostics", "")

    return run


def script(text: str, **kwargs) -> Callable[[str, str, str], Run]:
    def config(sampler: str, rng: str, device: str) -> Run:
        def run(n: int):
            res = q.price_script(
                text,
                S0,
                R,
                Q,
                VOL,
                VALUATION.isoformat(),
                n_paths=n,
                seed=1,
                sampler=sampler,
                rng=rng,
                device=device,
                **kwargs,
            )
            return res["npv"], res["mc_std_error"], res.get("diagnostics", "")

        return run

    return config


def dates(ds) -> str:
    return "  ".join(d.isoformat() for d in ds)


def weekly_barrier_script() -> str:
    check = "    if spot() >= 130 then alive = 0 endIf\n"
    return (
        f"{WEEKS[0].isoformat()}\n    alive = 1\n{check}\n"
        f"{dates(WEEKS[1:-1])}\n{check}\n"
        f"{WEEKS[-1].isoformat()}\n{check}"
        "    if alive = 1 then pays max(spot() - 100, 0) endIf\n"
    )


def weekly_lookback_script() -> str:
    return (
        f"{WEEKS[0].isoformat()}\n    m = max(100, spot())\n\n"
        f"{dates(WEEKS[1:-1])}\n    m = max(m, spot())\n\n"
        f"{WEEKS[-1].isoformat()}\n    m = max(m, spot())\n"
        "    pays max(m - 100, 0)\n"
    )


ONE_YEAR = (VALUATION + dt.timedelta(days=365)).isoformat()
DAILY_ASIAN = (
    "2026-01-02\n    acc = spot()\n    n = 1\n\n"
    "schedule(2026-01-05, 2026-12-31, 1D, TARGET, F)\n    acc = acc + spot()\n    n = n + 1\n\n"
    f"{ONE_YEAR}\n    acc = acc + spot()\n    n = n + 1\n"
    "    pays max(acc / n - 100, 0)\n"
)
THREE = dict(
    spots=[100.0, 100.0, 100.0],
    dividends=[0.0, 0.0, 0.0],
    vols=[0.2, 0.25, 0.3],
    correlation=[1, 0.5, 0.5, 0.5, 1, 0.5, 0.5, 0.5, 1],
)
CORR3 = [[1, 0.5, 0.5], [0.5, 1, 0.5], [0.5, 0.5, 1]]
LV_KW = dict(
    model="local_vol",
    K_grid=LV_K,
    T_grid=LV_T,
    sigma_loc_flat=LV_SIGMA,
    steps_per_year=52,
)


# ── Products ─────────────────────────────────────────────────────────────────


def vanilla(n):
    i = q.VanillaBSInput()
    i.spot, i.strike, i.maturity, i.rate, i.dividend, i.vol, i.is_call = (
        S0,
        K,
        1.0,
        R,
        Q,
        VOL,
        True,
    )
    i.n_paths, i.seed = n, 1
    return i


QUARTERS = [0.25, 0.5, 0.75, 1.0]


@dataclass
class Product:
    key: str
    label: str
    hand: Optional[Run]
    hand_note: str
    script: Optional[Callable[[str, str, str], Run]] = None
    script_note: str = ""
    extra_hand: list = field(default_factory=list)  # (label, run, note)


def products() -> list[Product]:
    # Since WP 36 lot 6 the vanilla is the only product left with a
    # hand-written Monte-Carlo route; the others are the generic script
    # engine only (the site prices the product library's templates).
    return [
        Product(
            "vanilla",
            "Vanilla call (BS)",
            hand("price_vanilla_bs_mc", vanilla),
            "with pathwise Greeks",
            script(f"{ONE_YEAR}\n    pays max(spot() - 100, 0)\n"),
        ),
        Product(
            "asian_bs",
            "Arithmetic Asian, daily fixings (BS)",
            None,
            "",
            script(DAILY_ASIAN),
            "daily TARGET dates (~256)",
        ),
        Product(
            "asian_lv",
            "Arithmetic Asian, daily fixings (local vol)",
            None,
            "",
            script(DAILY_ASIAN, **LV_KW),
            "daily TARGET dates (~256)",
        ),
        Product(
            "barrier_bs",
            "Up-and-out call, 52 weekly dates (BS)",
            None,
            "",
            script(weekly_barrier_script()),
        ),
        Product(
            "barrier_lv",
            "Up-and-out call, 52 weekly dates (local vol)",
            None,
            "",
            script(weekly_barrier_script(), **LV_KW),
        ),
        Product(
            "lookback_bs",
            "Fixed-strike lookback call, 52 weekly dates (BS)",
            None,
            "",
            script(weekly_lookback_script()),
        ),
        Product(
            "lookback_lv",
            "Fixed-strike lookback call, 52 weekly dates (local vol)",
            None,
            "",
            script(weekly_lookback_script(), **LV_KW),
        ),
        Product(
            "basket",
            "Basket call, 3 assets (BS)",
            None,
            "",
            script(
                f"{ONE_YEAR}\n    pays max((spot(0) + spot(1) + spot(2)) / 3 - 100, 0)\n",
                **THREE,
            ),
        ),
        Product(
            "worst_of",
            "Worst-of call, 3 assets (BS)",
            None,
            "",
            script(
                f"{ONE_YEAR}\n    pays 100 * max(min(spot(0) / 100, min(spot(1) / 100, spot(2) / 100)) - 1, 0)\n",
                **THREE,
            ),
        ),
    ]


SCRIPT_CONFIGS = [
    ("script CPU PCG32", "pseudo", "pcg32", "cpu"),
    ("script CPU Sobol", "sobol", "pcg32", "cpu"),
    ("script GPU Philox", "pseudo", "philox", "gpu"),
    ("script GPU Sobol", "sobol", "pcg32", "gpu"),
]

# ── Time to error ────────────────────────────────────────────────────────────


def timed(run: Run, n: int):
    t0 = time.perf_counter()
    npv, se, diag = run(n)
    return time.perf_counter() - t0, npv, se, diag


def time_to_error(run: Run, target: float, budget: float, quasi: bool) -> dict:
    run(1 << 10)  # warm-up (CUDA context, caches)
    n = 1 << 14
    while True:
        secs, npv, se, diag = timed(run, n)
        rel = se / abs(npv) if npv else math.inf
        if rel <= target:
            break
        if quasi:
            n_next = n * 2
        else:
            n_next = max(n + 1, math.ceil(n * (rel / target) ** 2 * 1.02))
            if n_next % 2:
                n_next += 1  # antithetic pairs
        projected = secs * n_next / n
        if n_next > MAX_PATHS or projected > budget:
            return dict(
                status="projected",
                seconds=projected if not quasi else None,
                paths=n_next,
                npv=npv,
                rel_se=rel,
                at_paths=n,
                at_seconds=secs,
                diagnostics=diag,
            )
        n = n_next
    times = [secs] + [timed(run, n)[0] for _ in range(2)]
    return dict(
        status="measured",
        seconds=statistics.median(times),
        paths=n,
        npv=npv,
        rel_se=rel,
        diagnostics=diag,
    )


# ── Which module ─────────────────────────────────────────────────────────────


def load_quantmodeling(module_dir: Optional[str]):
    """Import quantmodeling, from module_dir when given (#643)."""
    global q
    if module_dir:
        where = Path(module_dir).resolve()
        if not where.is_dir():
            raise SystemExit(f"--module-dir {module_dir}: not a directory")
        # scikit-build-core's editable finder (_editable_skbc_quantmodeling,
        # installed by a .pth) answers before sys.path is searched.
        sys.meta_path[:] = [
            f for f in sys.meta_path if not type(f).__module__.startswith("_editable_")
        ]
        sys.path.insert(0, str(where))
    try:
        import quantmodeling
    except ImportError as e:
        if not module_dir:
            raise
        raise SystemExit(f"--module-dir {module_dir}: {e}") from e

    q = quantmodeling
    if module_dir:
        loaded = Path(q.__file__).resolve()
        if where not in loaded.parents:
            raise SystemExit(
                f"--module-dir {module_dir}: imported {loaded} instead of the "
                "directory's module"
            )
    return q


def module_stamp() -> dict:
    """The module file and the commit it was built from."""
    sha = q.build_sha() if hasattr(q, "build_sha") else "unknown"
    return dict(module=str(Path(q.__file__).resolve()), build_sha=sha)


# ── Routes ───────────────────────────────────────────────────────────────────


def routes(only: str, config: str, no_gpu: bool) -> list[tuple]:
    """(product, configuration label, run, note, quasi) for every route kept
    by the filters."""
    out = []
    for p in products():
        if only and only not in p.key:
            continue
        configs = [("hand-written", p.hand, p.hand_note, False)] if p.hand else []
        configs += [(lbl, run, note, False) for lbl, run, note in p.extra_hand]
        if p.script:
            for lbl, sampler, rng, device in SCRIPT_CONFIGS:
                if device == "gpu" and no_gpu:
                    continue
                configs.append(
                    (
                        lbl,
                        p.script(sampler, rng, device),
                        p.script_note,
                        sampler == "sobol",
                    )
                )
        out += [(p, *c) for c in configs if not config or config in c[0]]
    return out


def find_route(product: str, config: str) -> tuple:
    for r in routes(product, "", False):
        if r[0].key == product and r[1] == config:
            return r
    raise SystemExit(f"no route {product} / {config}")


# ── Interleaved comparison of two builds (#643) ──────────────────────────────


def child(spec: dict) -> dict:
    """One process's work for --compare: the time-to-error path count of a
    route (op 'paths') or one timed run at a given path count (op 'time')."""
    if spec.get("cpu") is not None:
        os.sched_setaffinity(0, {spec["cpu"]})
    load_quantmodeling(spec.get("module_dir"))
    p, lbl, run, note, quasi = find_route(spec["product"], spec["config"])
    if spec["op"] == "paths":
        r = time_to_error(run, spec["target"], spec["budget"], quasi)
    else:
        run(1 << 10)  # warm-up, as time_to_error does
        secs, npv, se, _ = timed(run, spec["paths"])
        r = dict(seconds=secs, npv=npv, se=se)
    r.update(module_stamp())
    return r


def run_child(spec: dict) -> dict:
    cmd = [sys.executable]
    if spec.get("module_dir"):
        cmd.append("-S")  # no site: no editable finder, no .pth at all
    cmd += [str(Path(__file__).resolve()), "--child", json.dumps(spec)]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError(proc.stderr.strip().splitlines()[-1:] or proc.returncode)
    return json.loads(proc.stdout.strip().splitlines()[-1])


def compare(args) -> int:
    builds = {"A": args.module_dir, "B": args.compare}
    stamps: dict = {}
    rows = []
    for p, lbl, _run, note, _quasi in routes(args.only, args.config, args.no_gpu):
        base = dict(product=p.key, config=lbl, cpu=args.cpu)
        row = dict(product=p.key, label=p.label, config=lbl, note=note)
        try:
            sizing = run_child(
                dict(
                    base,
                    op="paths",
                    module_dir=builds["A"],
                    target=args.target,
                    budget=args.budget,
                )
            )
            if sizing["status"] != "measured":
                raise RuntimeError(f"A: {sizing['status']} at the budget")
            n = sizing["paths"]
            times: dict = {"A": [], "B": []}
            npv: dict = {}
            for _ in range(args.reps):
                for b in ("A", "B"):
                    r = run_child(dict(base, op="time", module_dir=builds[b], paths=n))
                    times[b].append(r["seconds"])
                    npv[b] = r["npv"]
                    stamps[b] = dict(module=r["module"], build_sha=r["build_sha"])
            a, bb = min(times["A"]), min(times["B"])
            row.update(
                paths=n,
                a_seconds=times["A"],
                b_seconds=times["B"],
                a_min=a,
                b_min=bb,
                ratio=bb / a,
                npv_a=npv["A"],
                npv_b=npv["B"],
                same_npv=npv["A"] == npv["B"],
            )
            print(
                f"{p.key:12s} {lbl:32s} {n:>10,} paths  A {a:.4f} s  B {bb:.4f} s  "
                f"B/A {bb / a:.3f}{'' if npv['A'] == npv['B'] else '  (npv differs)'}",
                flush=True,
            )
        except Exception as e:  # a route that fails is reported, not hidden
            row.update(status="error", error=str(e)[:200])
            print(f"{p.key:12s} {lbl:32s} error: {row['error']}", flush=True)
        rows.append(row)

    meta = dict(
        date=dt.datetime.now().isoformat(timespec="seconds"),
        sha=git_sha(),
        mode="compare",
        reps=args.reps,
        cpu=args.cpu,
        target=args.target,
        budget=args.budget,
        python=sys.version.split()[0],
        a=stamps.get("A", {}),
        b=stamps.get("B", {}),
    )
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    tag = f"{meta['a'].get('build_sha', 'A')}-vs-{meta['b'].get('build_sha', 'B')}"
    path = out / f"{dt.date.today().isoformat()}-compare-{tag}.json"
    path.write_text(json.dumps(dict(meta=meta, rows=rows), indent=1))
    print(f"\nA = {meta['a']}\nB = {meta['b']}\nwritten {path}")

    print(
        f"\n| Product | Configuration | Paths | min A | min B | B / A (min of {args.reps}) |"
    )
    print("|---|---|---|---|---|---|")
    for r in rows:
        if "ratio" in r:
            print(
                f"| {r['label']} | {r['config']} | {r['paths']:,} | {r['a_min']:.4f} s "
                f"| {r['b_min']:.4f} s | {r['ratio']:.3f} |"
            )
        else:
            print(f"| {r['label']} | {r['config']} | error | | | |")
    return 0


def git_sha() -> str:
    try:
        return subprocess.check_output(
            ["git", "rev-parse", "--short", "HEAD"], text=True
        ).strip()
    except Exception:
        return "unknown"


def fmt(r: dict) -> str:
    if r.get("status") == "error":
        return "error"
    s = r["seconds"]
    if r["status"] == "projected":
        return f"~{s:.0f} s (proj.)" if s else f"> budget at {r['at_paths']:,} paths"
    return f"{s:.3f} s" if s < 10 else f"{s:.1f} s"


def main() -> int:
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument("--target", type=float, default=1e-3)
    ap.add_argument(
        "--budget", type=float, default=90.0, help="seconds a single run may take"
    )
    ap.add_argument("--only", default="", help="products whose key contains this")
    ap.add_argument(
        "--config", default="", help="configurations whose label contains this"
    )
    ap.add_argument("--no-gpu", action="store_true")
    ap.add_argument("--out", default="benchmarks/results")
    ap.add_argument(
        "--module-dir",
        help="import quantmodeling from this directory, not the venv's editable install",
    )
    ap.add_argument(
        "--compare",
        metavar="DIR",
        help="time the module in DIR against the base one, interleaved, min of --reps",
    )
    ap.add_argument(
        "--reps", type=int, default=7, help="--compare: timed runs per build"
    )
    ap.add_argument(
        "--cpu", type=int, help="--compare: pin every timed process to this core"
    )
    ap.add_argument("--child", help=argparse.SUPPRESS)
    args = ap.parse_args()

    if args.child:
        print(json.dumps(child(json.loads(args.child))))
        return 0
    if args.compare:
        return compare(args)

    load_quantmodeling(args.module_dir)
    rows = []
    for p, lbl, run, note, quasi in routes(args.only, args.config, args.no_gpu):
        try:
            r = time_to_error(run, args.target, args.budget, quasi)
        except Exception as e:  # a route that fails is reported, not hidden
            r = dict(status="error", error=str(e)[:200])
        r.update(product=p.key, label=p.label, config=lbl, note=note)
        rows.append(r)
        print(
            f"{p.key:12s} {lbl:32s} {fmt(r):>18s}  "
            f"npv {r.get('npv', float('nan')):.5g}  rel se {r.get('rel_se', float('nan')):.2e}  "
            f"paths {r.get('paths', 0):,}  {r.get('error', '')}",
            flush=True,
        )

    meta = dict(
        date=dt.datetime.now().isoformat(timespec="seconds"),
        sha=git_sha(),
        target=args.target,
        budget=args.budget,
        python=sys.version.split()[0],
        **module_stamp(),
    )
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    path = out / f"{dt.date.today().isoformat()}-{meta['sha']}.json"
    path.write_text(json.dumps(dict(meta=meta, rows=rows), indent=1))
    print(f"\nwritten {path}")

    print(
        f"\n| Product | Configuration | Time to rel. std error {args.target:g} | Paths | Note |"
    )
    print("|---|---|---|---|---|")
    for r in rows:
        print(
            f"| {r['label']} | {r['config']} | {fmt(r)} | {r.get('paths', 0):,} | {r['note']} |"
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
