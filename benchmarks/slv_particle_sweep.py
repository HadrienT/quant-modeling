"""The SLV leverage calibration's error against its particle count (issue #454).

Summarises a sweep of the two SLV benchmarks over the particle count
(50k / 200k / 1M) and the calibration seed (cseed 1..8), next to the forward
PDE calibration (WP 33 P4, #456) at its default (80 steps a year) and at 200.
Every run shares its pricing draws, so what moves from one row to another is
the calibration alone:

  seed sd    the standard deviation across calibration seeds: the noise a
             production calibration (one fixed seed) carries.
  mean       the mean over seeds: the bias, what more seeds cannot remove. Its
             standard error is sd / sqrt(seeds), plus the pricing's own error
             (the same for every row, since the draws are shared).

How the inputs were produced (build-cuda with QM_BUILD_CLI=ON; production's
step 1/504 for the calibration and the pricing; the GPU calibrates the
particles, the PDE runs on the CPU):

    # exotics against Heston, leverage 1 in theory (case spy)
    qm_slv_heston_exotics case=spy paths=131072 seeds=4 particles=N cseed=S
    qm_slv_heston_exotics case=spy paths=131072 seeds=4 calibrator=pde pde_steps=80|200
    # vanillas against the surface, SPY 2026-12-04 and the flat 25 % case
    qm_slv_repricing case=benchmarks/data/slv_spy_2026-12-04.txt|flat \\
        max_dt=1/504 price_dt=1/504 paths=1048576 cdevice=gpu particles=N cseed=S lv=0 csv=...
    qm_slv_repricing ... calibrator=pde pde_steps=80|200 pde_power=2 [lv=1 once: the LV baseline]

    python benchmarks/slv_particle_sweep.py <exotics dir> <repricing dir>

The exotics directory holds p<N>_c<S>.txt and pde<steps>.txt; the repricing
one <case>_p<N>_c<S>.csv and <case>_pde<steps>.csv, <case>_pde80 carrying
the LV columns.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

import numpy as np
import pandas as pd

PRODUCTS = ("call", "uo-call", "di-put", "fwd-start", "cliquet")
REPRICING_COLUMNS = [
    "market",
    "particles",
    "cseed",
    "max_dt",
    "price_dt",
    "kernel",
    "estimator",
    "tau",
    "T",
    "z",
    "k",
    "iv",
    "lv_bp",
    "cal_bp",
    "cal_se",
    "tot_bp",
    "clamped",
]


def md(df: pd.DataFrame, fmt: str = "{:+.3f}") -> str:
    df = df.reset_index()
    rows = [[str(c) for c in df.columns]]
    for r in df.itertuples(index=False):
        rows.append(
            [
                (
                    "–"
                    if isinstance(v, float) and np.isnan(v)
                    else fmt.format(v) if isinstance(v, float) else str(v)
                )
                for v in r
            ]
        )
    out = ["| " + " | ".join(r) + " |" for r in rows]
    out.insert(1, "|" + "---|" * len(df.columns))
    return "\n".join(out)


def calibrator(name: str) -> tuple[str, int]:
    m = re.match(r"(?:\w+_)?p(\d+)_c(\d+)$", name)
    if m:
        return f"particles {int(m.group(1)) // 1000}k", int(m.group(2))
    m = re.match(r"(?:\w+_)?pde(\d+)$", name)
    return f"PDE {m.group(1)} steps/y", 0


def exotics(folder: Path) -> None:
    rows = []
    for f in sorted(folder.glob("*.txt")):
        text = f.read_text()
        cal, seed = calibrator(f.stem)
        lev = re.search(r"leverage ([\d.]+) s", text)
        for line in text.splitlines():
            parts = line.split()
            if parts and parts[0] in PRODUCTS and len(parts) == 7:
                rows.append(
                    {
                        "calibrator": cal,
                        "cseed": seed,
                        "product": parts[0],
                        "heston": float(parts[1]),
                        "diff": float(parts[3]),
                        "se": float(parts[4]),
                        "rel_pct": float(parts[5]),
                        "seconds": float(lev.group(1)) if lev else np.nan,
                    }
                )
    d = pd.DataFrame(rows)
    order = sorted(d.calibrator.unique(), key=_order)
    g = d.groupby(["calibrator", "product"])
    s = pd.DataFrame(
        {
            "seeds": g.size(),
            "mean %": g.rel_pct.mean(),
            "seed sd %": g.rel_pct.std(ddof=1),
            "se of mean %": g.rel_pct.std(ddof=1) / np.sqrt(g.size()),
            "min %": g.rel_pct.min(),
            "max %": g.rel_pct.max(),
            "pricing se %": (100 * g.se.mean() / g.heston.mean()),
        }
    )
    print("## Exotics, SLV minus Heston (case spy), % of the Heston price\n")
    for p in PRODUCTS:
        t = s.xs(p, level="product").reindex(order)
        print(f"### {p}\n")
        print(md(t))
        print()
    # the ATM call in implied-vol bp: Black vega of a one-year ATM call, s0 100,
    # at the SPY Heston's mean variance over the year
    call = d[d["product"] == "call"]
    d1 = 0.5 * np.sqrt(_mean_var())
    vega = 100 * np.exp(-0.5 * d1 * d1) / np.sqrt(2 * np.pi)
    print(
        f"ATM call in implied-vol bp (vega {vega / 100:.3f} a vol point): "
        + ", ".join(
            f"{c}: mean {1e4 * g["diff"].mean() / vega:+.1f}, seed sd "
            f"{1e4 * g["diff"].std(ddof=1) / vega if len(g) > 1 else 0:.1f}"
            for c, g in sorted(call.groupby("calibrator"), key=lambda x: _order(x[0]))
        )
    )
    print()


def _mean_var() -> float:
    v0, kappa, theta = 0.04060732078531336, 4.025486144774295, 0.05394477227831586
    return theta + (v0 - theta) * (1 - np.exp(-kappa)) / kappa


def _order(c: str) -> tuple[int, int]:
    if c.startswith("particles"):
        return (0, int(c.split()[1][:-1]))
    return (1, int(c.split()[1]))


def read_repricing_csv(path: Path) -> pd.DataFrame:
    """slv_repricing's rows; the flat market's name holds a comma."""
    rows = []
    for line in path.read_text().splitlines():
        cells = line.split(",")
        extra = len(cells) - len(REPRICING_COLUMNS)
        cells = [",".join(cells[: extra + 1])] + cells[extra + 1 :]
        rows.append(cells)
    d = pd.DataFrame(rows, columns=REPRICING_COLUMNS)
    for c in REPRICING_COLUMNS:
        if c not in ("market", "estimator"):
            d[c] = pd.to_numeric(d[c].str.strip(), errors="coerce")
    return d


def repricing(folder: Path, case: str) -> None:
    frames = []
    for f in sorted(folder.glob(f"{case}_*.csv")):
        d = read_repricing_csv(f)
        cal, seed = calibrator(f.stem)
        frames.append(d.assign(calibrator=cal, cseed=seed))
    if not frames:
        return
    d = pd.concat(frames)
    lv = (
        d[d.lv_bp.notna()]
        .drop_duplicates(["T", "z"])
        .set_index(["T", "z"])[["lv_bp", "cal_se"]]
    )
    # cal_se of the run that priced LV: the pricing's standard error of
    # SLV - LV, shared by every calibrator (same draws)
    d = d.join(lv, on=["T", "z"], rsuffix="_base")
    d["slv_lv"] = d.tot_bp - d.lv_bp_base  # the calibration's error, bp
    order = sorted(d.calibrator.unique(), key=_order)
    per_opt = d.groupby(["calibrator", "T", "z"]).agg(
        mean=("slv_lv", "mean"), sd=("slv_lv", "std"), n=("slv_lv", "size")
    )
    name = d.market.iloc[0]
    print(
        f"## Vanillas, {name}: SLV minus LV (the calibration's error), implied-vol bp\n"
    )
    print(
        "Per calibrator, over the options: `rms of mean` is the bias left after "
        "averaging the seeds, `mean |mean|` its size per option, `mean signed` its "
        "direction, `rms seed sd` the seed-to-seed noise of one calibration, "
        "`rms one seed` what a single calibration shows (bias and noise), "
        "`rms pricing se` the Monte Carlo's own error on SLV - LV, the same draws "
        "for every row.\n"
    )
    buckets = [(0, 0.5), (0.5, 1.1), (1.1, 99)]
    rows = []
    for cal in order:
        po = per_opt.loc[cal]
        for lo, hi in buckets + [(0, 99)]:
            sel = po[
                (po.index.get_level_values("T") > lo)
                & (po.index.get_level_values("T") <= hi)
            ]
            sub = d[(d.calibrator == cal) & (d["T"] > lo) & (d["T"] <= hi)]
            rows.append(
                {
                    "calibrator": cal,
                    "T": (
                        "all"
                        if hi == 99 and lo == 0
                        else f"({lo}, {hi if hi < 99 else '∞'}]"
                    ),
                    "options": len(sel),
                    "mean signed": sel["mean"].mean(),
                    "mean |mean|": sel["mean"].abs().mean(),
                    "rms of mean": np.sqrt((sel["mean"] ** 2).mean()),
                    "rms seed sd": (
                        np.sqrt((sel["sd"] ** 2).mean())
                        if sel["n"].max() > 1
                        else np.nan
                    ),
                    "rms one seed": sub.groupby("cseed")
                    .slv_lv.apply(lambda x: np.sqrt((x**2).mean()))
                    .mean(),
                    "rms pricing se": np.sqrt((sub.cal_se_base**2).mean()),
                }
            )
    t = pd.DataFrame(rows).set_index(["calibrator", "T"])
    print(md(t, "{:.1f}"))
    print()
    # one-year options, per strike: where #380 saw the particles' bias
    one_year = sorted(d["T"].unique(), key=lambda x: abs(x - 1.0))[0]
    po = per_opt.reset_index()
    po = po[po["T"] == one_year]
    w = po.pivot_table(index="z", columns="calibrator", values="mean")[order]
    sd = po.pivot_table(
        index="z", columns="calibrator", values="sd", dropna=False
    ).reindex(columns=order)
    print(
        f"T = {one_year:.3f}, SLV minus LV per strike, mean over seeds (seed sd), bp:\n"
    )
    cells = w.map(lambda v: f"{v:+.1f}").astype(str)
    for c in order:
        if sd[c].notna().any():
            cells[c] = [f"{m:+.1f} ({s:.1f})" for m, s in zip(w[c], sd[c])]
    print(md(cells, "{}"))
    print()


def main() -> None:
    exo, rep = Path(sys.argv[1]), Path(sys.argv[2])
    if any(exo.glob("*.txt")):
        exotics(exo)
    for case in ("spy", "flat"):
        repricing(rep, case)


if __name__ == "__main__":
    main()
