"""The two figures of lot M10, from the results of `deep_hedging_bench`:

    python -m qmml.deep_hedging_figures studies/m10/test.json --out studies/m10

Needs matplotlib, which nothing else here does.
"""

from __future__ import annotations

import argparse
import json
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

BLUE, ORANGE, INK, MUTED, GRID = "#257de0", "#f47230", "#191919", "#666666", "#e4e4e4"
COST = "0.002"
DATES = {"56": "8 trading days before expiry", "62": "2 trading days before expiry"}
HEDGES = {
    "Whalley-Wilmott": "Best classical rule (Whalley-Wilmott, barrier shifted to 128)",
    "Hodges-Neuberger": "Hodges-Neuberger, tuned",
    "network": "Network",
    "network, P&L seen": "Network that sees its P&L (one seed of five badly trained)",
}


def clean(axes) -> None:
    axes.spines[["top", "right", "left"]].set_visible(False)
    axes.spines["bottom"].set_color(MUTED)
    axes.tick_params(colors=MUTED, length=0, labelsize=9)
    axes.set_axisbelow(True)


def near_the_barrier(report: dict, out: Path) -> None:
    profile = report["profile"]
    figure, panels = plt.subplots(1, 2, figsize=(9.6, 4.6), sharey=True)
    for axes, (date, title) in zip(panels, DATES.items()):
        spots, row = profile["spots"], profile[date]
        axes.fill_between(
            spots, *row["dynamic programme"], color="#c9c9c9", lw=0, label="Exact band"
        )
        for i, edge in enumerate(row["network"]):
            label = "Network's band, both edges" if i == 0 else None
            axes.plot(spots, edge, color=BLUE, lw=2, label=label)
        axes.plot(spots, row["delta"], color=ORANGE, lw=2, label="Model delta")
        axes.set_title(title, loc="left", fontsize=10.5, color=INK)
        axes.set_xlim(105, 120)
        axes.set_ylim(-6, 1.8)
        axes.grid(axis="y", color=GRID, lw=0.8)
        axes.set_xlabel("Spot (the barrier is at 120)", color=MUTED, fontsize=9)
        clean(axes)
    panels[0].set_ylabel("Shares held", color=MUTED, fontsize=9)
    handles, labels = panels[0].get_legend_handles_labels()
    figure.legend(
        handles,
        labels,
        loc="lower left",
        bbox_to_anchor=(0.055, 0.0),
        ncols=3,
        frameon=False,
        fontsize=9,
        labelcolor=INK,
    )
    figure.suptitle(
        "Near the barrier the network, like the exact optimum, sells later than the model delta",
        x=0.065,
        ha="left",
        fontsize=12.5,
        color=INK,
    )
    figure.tight_layout(rect=(0, 0.06, 1, 1))
    figure.savefig(out / "near_the_barrier.png", dpi=170)


def distributions(report: dict, out: Path) -> None:
    rows, bins = report["costs"][COST]["rows"], report["bins"]
    figure, panels = plt.subplots(4, 1, figsize=(8.4, 7.6), sharex=True, sharey=True)
    middle = [(a + b) / 2 for a, b in zip(bins, bins[1:])]
    for axes, (name, title) in zip(panels, HEDGES.items()):
        row = rows[name]
        share = [100 * n / report["paths"] for n in row["histogram"]]
        # The first and last bins also hold what lies beyond them.
        axes.bar(middle[1:-1], share[1:-1], width=0.22, color=BLUE)
        axes.axvline(-row["cvar95"], color=ORANGE, lw=2)
        axes.annotate(
            f"mean of the worst 5 %: {-row['cvar95']:.2f}",
            (-row["cvar95"], 21),
            xytext=(-6, 0),
            textcoords="offset points",
            ha="right",
            fontsize=9,
            color=INK,
        )
        axes.set_title(title, loc="left", fontsize=10, color=INK)
        axes.grid(axis="y", color=GRID, lw=0.8)
        axes.set_xlim(-6, 6)
        axes.set_ylabel("% of paths", color=MUTED, fontsize=9)
        clean(axes)
    panels[-1].set_xlabel(
        "P&L of the seller, premium of 2.88 received, cost 0.2 % per trade "
        "(gains above 6 not shown)",
        color=MUTED,
        fontsize=9,
    )
    figure.tight_layout()
    figure.savefig(out / "pnl_distributions.png", dpi=170)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("results", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    report = json.loads(args.results.read_text())
    near_the_barrier(report, args.out)
    distributions(report, args.out)


if __name__ == "__main__":
    main()
