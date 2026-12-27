"""Issue #494: the scripted Monte Carlo's RQMC standard error over many seeds.

The script engine's Sobol route reports the standard error of B randomised-QMC
batches (``PricingSettings::mc_rqmc_batches``, 16 by default). If the batch
means are independent and close to Gaussian, ``(price - mean) / SE`` follows a
Student t(B - 1), not N(0, 1): the SE is unbiased in variance but noisy, and
"3.5 standard errors" is a t(15) tail of ~0.3 %, not a Gaussian's 0.05 %.

This study prices the exact Heston cases of tests/testHestonLiterature.cpp
(Lewis's formula) on the Pricing page's route -- Heston, variance by QE, 64
steps a year, Sobol, the CPU -- over hundreds of seeds, at B = 16, 32 and 64
batches and the same total paths, and reports for each (case, B):

- the mean error against the exact price and its standard error (the QE
  discretisation bias at 64 steps, if any);
- the seeds' spread of the price (the true standard deviation) against the
  reported SE (mean, and root-mean-square: E[SE^2] should equal Var(price) if
  the SE is unbiased in variance);
- the reported SE's own relative spread against the chi theory,
  1 / sqrt(2 (B - 1));
- the tails of z = (price - exact) / SE and of the centred z (price minus the
  seeds' mean, which removes the discretisation bias): the fraction beyond 2,
  3 and 3.5 against N(0, 1) and t(B - 1), and the Kolmogorov-Smirnov p-values.

    .venv/bin/python benchmarks/rqmc_se_study.py [--seeds 400] [--paths 200000]
        [--batches 16 32 64] [--cases ...] [--jobs 8] [--csv out.csv]
        [--from-csv out.csv]

Needs build/qm_rqmc_se_study (QM_BUILD_CLI=ON, the default preset). Each
process runs at nice 15.
"""

from __future__ import annotations

import argparse
import concurrent.futures as cf
import math
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

import numpy as np
from scipy import stats

ROOT = Path(__file__).resolve().parent.parent
CASES = ["fang_oosterlee_T1", "benchop_S100", "lewis_call_K100", "lewis_put_K80"]


def run_chunk(exe: str, case: str, b: int, paths: int, lo: int, hi: int) -> list[str]:
    out = subprocess.run(
        ["nice", "-n", "15", exe, case, str(b), str(paths), str(lo), str(hi)],
        check=True,
        capture_output=True,
        text=True,
    ).stdout
    return [line for line in out.splitlines() if line.strip()]


def collect(args) -> list[str]:
    tasks = []
    chunk = 25
    for case in args.cases:
        for b in args.batches:
            for lo in range(1, args.seeds + 1, chunk):
                tasks.append((case, b, lo, min(lo + chunk - 1, args.seeds)))
    lines: list[str] = []
    with cf.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        futs = [
            pool.submit(run_chunk, args.exe, c, b, args.paths, lo, hi)
            for c, b, lo, hi in tasks
        ]
        for i, f in enumerate(cf.as_completed(futs), 1):
            lines += f.result()
            print(f"\r{i}/{len(futs)} chunks", end="", file=sys.stderr, flush=True)
    print(file=sys.stderr)
    return lines


def tail(z: np.ndarray, k: float) -> float:
    return float(np.mean(np.abs(z) > k))


def analyse(lines: list[str]) -> None:
    data = defaultdict(list)
    for line in lines:
        case, b, paths, seed, npv, se, exact = line.split(",")
        data[(case, int(b), int(paths))].append((float(npv), float(se), float(exact)))

    print(
        "| Case | B | Seeds | Mean error (± its SE) | Spread of price | Mean SE | RMS SE "
        "| Spread / RMS SE | SE rel. spread (theory) |"
    )
    print("|---|---|---|---|---|---|---|---|---|")
    rows = []
    for (case, b, paths), v in sorted(
        data.items(),
        key=lambda kv: (CASES.index(kv[0][0]) if kv[0][0] in CASES else 99, kv[0][1]),
    ):
        a = np.array(v)
        npv, se, exact = a[:, 0], a[:, 1], a[:, 2][0]
        n = len(npv)
        err = npv - exact
        sd = float(np.std(npv, ddof=1))
        rms_se = float(np.sqrt(np.mean(se**2)))
        rel = float(np.std(se, ddof=1) / np.mean(se))
        theory = 1.0 / math.sqrt(2.0 * (b - 1))
        print(
            f"| {case} | {b} | {n} | {err.mean():+.2e} ± {sd / math.sqrt(n):.1e} | {sd:.3e} "
            f"| {se.mean():.3e} | {rms_se:.3e} | {sd / rms_se:.3f} | {rel:.3f} ({theory:.3f}) |"
        )
        rows.append((case, b, n, err / se, (npv - npv.mean()) / se))

    print()
    print(
        "| Case | B | z | P(|z|>2) | P(|z|>3) | P(|z|>3.5) | KS p, N(0,1) | KS p, t(B-1) |"
    )
    print("|---|---|---|---|---|---|---|---|")
    for case, b, n, z, zc in rows:
        for name, zz in (("exact", z), ("centred", zc)):
            print(
                f"| {case} | {b} | {name} | {tail(zz, 2):.3f} | {tail(zz, 3):.4f} | {tail(zz, 3.5):.4f} "
                f"| {stats.kstest(zz, 'norm').pvalue:.3f} | {stats.kstest(zz, stats.t(b - 1).cdf).pvalue:.3f} |"
            )

    # Pooled over the cases: more tail events per B.
    print()
    print("Pooled over the cases (centred z):")
    print(
        "| B | Seeds | P(|z|>2) | N | t(B-1) | P(|z|>3) | N | t(B-1) | P(|z|>3.5) | N | t(B-1) | KS p, N | KS p, t |"
    )
    print("|---|---|---|---|---|---|---|---|---|---|---|---|---|")
    by_b = defaultdict(list)
    for case, b, n, z, zc in rows:
        by_b[b].append(zc)
    for b in sorted(by_b):
        zc = np.concatenate(by_b[b])
        t = stats.t(b - 1)
        cells = []
        for k in (2.0, 3.0, 3.5):
            cells += [
                f"{tail(zc, k):.4f}",
                f"{2 * stats.norm.sf(k):.4f}",
                f"{2 * t.sf(k):.4f}",
            ]
        print(
            f"| {b} | {len(zc)} | "
            + " | ".join(cells)
            + f" | {stats.kstest(zc, 'norm').pvalue:.3g} | {stats.kstest(zc, t.cdf).pvalue:.3g} |"
        )

    print()
    print("Two-sided quantiles (the multiple of the SE a test needs):")
    print("| B | t(B-1) at 99.95 % | t(B-1) at 99.99 % | N at 99.95 % |")
    print("|---|---|---|---|")
    for b in sorted(by_b):
        t = stats.t(b - 1)
        print(
            f"| {b} | {t.ppf(1 - 0.0005 / 2):.2f} | {t.ppf(1 - 0.0001 / 2):.2f} | {stats.norm.ppf(1 - 0.0005 / 2):.2f} |"
        )


def main() -> int:
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    ap.add_argument("--seeds", type=int, default=400)
    ap.add_argument("--paths", type=int, default=200000)
    ap.add_argument("--batches", type=int, nargs="+", default=[16, 32, 64])
    ap.add_argument("--cases", nargs="+", default=CASES)
    ap.add_argument("--jobs", type=int, default=8)
    ap.add_argument("--exe", default=str(ROOT / "build" / "qm_rqmc_se_study"))
    ap.add_argument("--csv", help="write the raw runs here")
    ap.add_argument(
        "--from-csv", help="analyse a previous run's raw file instead of running"
    )
    args = ap.parse_args()

    if args.from_csv:
        lines = Path(args.from_csv).read_text().splitlines()
    else:
        lines = collect(args)
        if args.csv:
            Path(args.csv).write_text("\n".join(lines) + "\n")
    analyse(lines)
    return 0


if __name__ == "__main__":
    sys.exit(main())
