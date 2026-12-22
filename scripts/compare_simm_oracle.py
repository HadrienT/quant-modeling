#!/usr/bin/env python3
"""Compare the library's ISDA SIMM with an independent implementation (WP 38).

Usage:
    python scripts/compare_simm_oracle.py ORACLE_DIR [--random 2000] [--seed 38]
                                          [--tolerance 1e-9] [--csv out.csv]

ISDA's test cases are for its members. The check is a second implementation
written from the public document alone, by someone who has not seen this one:
ORACLE_DIR holds its `run_simm.py` and, under portfolios/, the portfolios it
was run on (sensitivities.csv; portfolios.csv gives the calculation currency
of each). Every figure is compared: each product class, risk class and margin
type, the SIMM of each product class, the add-ons, the total.

--random adds books drawn here, with a fixed seed, which that implementation
is run on: sizes on both sides of the concentration thresholds, names shared
between buckets, tenors and product classes.

Exits 1 when a figure differs by more than the tolerance, relative to the
largest of the two and to one cent. A figure left over from terms that cancel
carries their rounding: a gap under 1e-14 of the sum of the book's |AmountUSD|
is counted apart and printed, not held against either implementation.
"""

import argparse
import csv
import os
import random
import subprocess
import sys
import tempfile
from collections import defaultdict
from pathlib import Path

import quantmodeling as qm

VERSION = "2.9+2606"
COLUMNS = (
    "ProductClass RiskType Qualifier Bucket Label1 Label2 Amount AmountCurrency "
    "AmountUSD"
).split()
#: The oracle's names of the risk classes and margin types.
RISK_CLASSES = {
    "Rates": "InterestRate",
    "CreditQ": "CreditQ",
    "CreditNonQ": "CreditNonQ",
    "Equity": "Equity",
    "Commodity": "Commodity",
    "FX": "FX",
}
TYPES = {
    "delta": "Delta",
    "vega": "Vega",
    "curvature": "Curvature",
    "base_correlation": "BaseCorr",
    "total": "All",
}
TENORS = "2w 1m 3m 6m 1y 2y 3y 5y 10y 15y 20y 30y".split()
CREDIT_TENORS = "1y 2y 3y 5y 10y".split()


def read_portfolios(sensitivities: Path) -> dict[str, list[dict]]:
    books: dict[str, list[dict]] = defaultdict(list)
    with open(sensitivities, newline="") as f:
        for line in csv.DictReader(f):
            row: dict = {c: line[c] for c in COLUMNS}
            for c in ("Amount", "AmountUSD"):
                row[c] = float(row[c]) if row[c] else None
            books[line["PortfolioId"]].append(row)
    return books


def ours(rows: list[dict], currency: str) -> dict[tuple[str, str, str], float]:
    m = qm.simm_margin(rows, currency, VERSION)
    out = {}
    for product, p in m["product_classes"].items():
        for risk, r in p["risk_classes"].items():
            for kind, value in r.items():
                out[product, RISK_CLASSES[risk], TYPES[kind]] = value
        out[product, "All", "All"] = p["simm"]
    out["All", "All", "SIMM"] = m["simm"]
    out["All", "All", "Total"] = m["total"]
    return out


def compare(
    label: str,
    books: dict[str, list[dict]],
    currencies: dict[str, str],
    margins: Path,
    tolerance: float,
    differences: list,
) -> None:
    theirs: dict[str, dict] = defaultdict(dict)
    with open(margins, newline="") as f:
        for x in csv.DictReader(f):
            key = (x["ProductClass"], x["RiskClass"], x["MarginType"])
            theirs[x["PortfolioId"]][key] = float(x["MarginUSD"])
    figures, worst, bad, rounding = 0, 0.0, defaultdict(int), []
    covered: dict[tuple[str, str], int] = defaultdict(int)
    for pid, rows in books.items():
        mine = ours(rows, currencies[pid])
        other = theirs[pid]
        gross = sum(abs(r["AmountUSD"]) for r in rows)
        add_on = [other.pop(("All", "All", k), 0.0) for k in ("AddOnFixed", "AddOnNotional", "AddOnMultiplier")]  # fmt: skip
        other[("All", "All", "Additional")] = sum(add_on)
        mine[("All", "All", "Additional")] = mine[("All", "All", "Total")] - mine[("All", "All", "SIMM")]  # fmt: skip
        # A class without a row is absent there and zero here; a figure we do
        # not know the name of would be a hole in this comparison.
        unknown = other.keys() - mine.keys()
        if unknown:
            raise SystemExit(f"{pid}: figures without a counterpart: {unknown}")
        for key, a in mine.items():
            b = other.get(key, 0.0)
            figures += 1
            covered[key[1:]] += a != 0.0
            gap = abs(a - b) / max(abs(a), abs(b), 0.01)
            if gap > tolerance and abs(a - b) <= 1e-14 * gross:
                rounding.append((pid, *key, a, b))
                continue
            worst = max(worst, gap)
            if gap > tolerance:
                bad[key[1:]] += 1
                differences.append((label, pid, *key, a, b))
    print(
        f"{label}: {len(books)} portfolios, {sum(map(len, books.values()))} rows, "
        f"{figures} figures, largest relative gap {worst:.2e}, "
        f"{sum(bad.values())} above {tolerance:g}"
    )
    for r in rounding:
        print("  rounding of terms that cancel: " + " ".join(map(str, r)))
    print("  figures that are not zero: " + ", ".join(f"{r} {t} {n}" for (r, t), n in covered.items() if n))  # fmt: skip
    for (risk, kind), n in bad.items():
        print(f"  DIFFERENT: {risk} {kind}: {n}")


def random_book(rng: random.Random) -> tuple[list[dict], str]:
    """A book over every risk type; each amount is log-uniform, up to several
    times the largest threshold of its class."""
    rates = rng.sample(["USD", "EUR", "GBP", "CHF", "CNY", "SEK", "JPY", "BRL", "ZAR", "CNH"], 4)  # fmt: skip
    fx = rng.sample(["USD", "EUR", "JPY", "BRL", "KRW", "ZAR", "THB", "HUF", "CNH"], 5)
    products = rng.sample(["RatesFX", "Credit", "Equity", "Commodity"], rng.randint(1, 4))  # fmt: skip
    names = [f"N{i}" for i in range(rng.randint(1, 8))]
    sign = rng.choice([None, None, None, 1, -1])  # some books are all one way

    def bucket(n: int, residual: bool) -> str:
        b = rng.randint(1, n + residual)
        return str(b) if b <= n else "Residual"

    curves = ["OIS", "Libor1m", "Libor3m", "Libor6m", "Libor12m"]

    def curve() -> tuple:
        ccy = rng.choice(rates)
        extra = ["Prime", "Municipal"] if ccy == "USD" else []
        return (ccy, "", rng.choice(TENORS), rng.choice(curves + extra))

    def credit(n: int, label2: list[str]) -> tuple:
        return (rng.choice(names), bucket(n, True), rng.choice(CREDIT_TENORS), rng.choice(label2))  # fmt: skip

    pay, group = ["USD", "EUR", "JPY"], ["CMBX", "ABX"]
    # risk type -> (qualifier, bucket, label1, label2), largest amount
    draw = {
        "Risk_IRCurve": (curve, 2e9),
        "Risk_IRVol": (lambda: (rng.choice(rates), "", rng.choice(TENORS), ""), 2e10),
        "Risk_Inflation": (lambda: (rng.choice(rates), "", "", ""), 1e9),
        "Risk_InflationVol": (lambda: (rng.choice(rates), "", rng.choice(TENORS), ""), 1e10),
        "Risk_XCcyBasis": (lambda: (rng.choice(rates), "", "", ""), 1e9),
        "Risk_CreditQ": (lambda: credit(12, pay), 5e6),
        "Risk_CreditVol": (lambda: credit(12, pay), 2e9),
        "Risk_BaseCorr": (lambda: (rng.choice(["CDX IG", "CDX HY", "iTraxx Main"]), "", "", ""), 1e8),
        "Risk_CreditNonQ": (lambda: credit(2, group), 5e6),
        "Risk_CreditVolNonQ": (lambda: credit(2, group), 1e8),
        "Risk_Equity": (lambda: (rng.choice(names), bucket(12, True), "", ""), 5e9),
        "Risk_EquityVol": (lambda: (rng.choice(names), bucket(12, True), rng.choice(TENORS), ""), 1e9),
        "Risk_Commodity": (lambda: (rng.choice(names), bucket(17, False), "", ""), 2e10),
        "Risk_CommodityVol": (lambda: (rng.choice(names), bucket(17, False), rng.choice(TENORS), ""), 1e9),
        "Risk_FX": (lambda: (rng.choice(fx), "", "", ""), 2e10),
        "Risk_FXVol": (lambda: ("".join(rng.sample(fx, 2)), "", rng.choice(TENORS), ""), 1e10),
    }  # fmt: skip
    kinds = rng.sample(list(draw), rng.randint(1, len(draw)))
    rows = []
    for _ in range(rng.randint(1, 200)):
        kind = rng.choice(kinds)
        make, largest = draw[kind]
        amount = largest * 10.0 ** -rng.uniform(0.0, 6.0)
        amount *= sign or rng.choice([-1, 1])
        values = (rng.choice(products), kind, *make(), amount, "USD", amount)
        rows.append(dict(zip(COLUMNS, values)))
    return rows, rng.choice(["USD", "EUR", "JPY", "KRW", "ZAR"])


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("oracle", type=Path)
    parser.add_argument("--random", type=int, default=2000)
    parser.add_argument("--seed", type=int, default=38)
    parser.add_argument("--tolerance", type=float, default=1e-9)
    parser.add_argument("--csv", type=Path, help="write the differences there")
    args = parser.parse_args()
    oracle = args.oracle.resolve()
    python = oracle / ".venv/bin/python"
    python = python if python.exists() else Path(sys.executable)

    def run_oracle(sensitivities: Path, portfolios: Path, margins: Path) -> None:
        subprocess.run(
            [str(python), "run_simm.py", str(sensitivities), str(margins),
             "--portfolios", str(portfolios)],
            cwd=oracle, check=True, env={**os.environ, "PYTHONDONTWRITEBYTECODE": "1"},
        )  # fmt: skip

    differences: list = []
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        source = oracle / "portfolios"
        if (source / "sensitivities.csv").exists():
            with open(source / "portfolios.csv", newline="") as f:
                currencies = {
                    x["PortfolioId"]: x["CalculationCurrency"]
                    for x in csv.DictReader(f)
                }
            run_oracle(
                source / "sensitivities.csv",
                source / "portfolios.csv",
                work / "oracle.csv",
            )
            compare("the oracle's portfolios", read_portfolios(source / "sensitivities.csv"), currencies, work / "oracle.csv", args.tolerance, differences)  # fmt: skip
        else:
            print(f"no portfolios in {source}: that part waits")

        books, currencies = {}, {}
        for i in range(args.random):
            pid = f"R{i:05d}"
            books[pid], currencies[pid] = random_book(random.Random(f"{args.seed}/{i}"))
        with (
            open(work / "s.csv", "w", newline="") as f,
            open(work / "p.csv", "w", newline="") as g,
        ):
            sensitivities, portfolios = csv.writer(f), csv.writer(g)
            sensitivities.writerow(["PortfolioId", *COLUMNS])
            portfolios.writerow(["PortfolioId", "CalculationCurrency"])
            for pid, rows in books.items():
                portfolios.writerow([pid, currencies[pid]])
                for r in rows:
                    sensitivities.writerow([pid, *(r[c] for c in COLUMNS)])
        run_oracle(work / "s.csv", work / "p.csv", work / "m.csv")
        compare(f"random books, seed {args.seed}", books, currencies, work / "m.csv", args.tolerance, differences)  # fmt: skip

    if args.csv:
        with open(args.csv, "w", newline="") as f:
            writer = csv.writer(f)
            writer.writerow(
                "Source PortfolioId ProductClass RiskClass MarginType Library Oracle".split()
            )
            writer.writerows(differences)
    return 1 if differences else 0


if __name__ == "__main__":
    sys.exit(main())
