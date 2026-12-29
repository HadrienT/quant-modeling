#!/usr/bin/env python3
"""What two euro curves change in the xVA of the demonstration netting sets
(#154 M6): the option `euro_two_curves` off, then on, on the market of the store.

Off, the Euribor swap curve discounts and projects the euros. On, €STR swaps
discount and Euribor swaps only set the coupons. Every trade is struck at the
market in both cases, as on the page, so the trades themselves move a little: the
forward exchange rate and the fixed euro coupon come from the discount curve.
Same seed on both sides, so the same random draws: the error of a difference is
smaller than the errors printed, which are those of the figures under one curve.

At a past date the curves, the volatilities and the exchange rate are those known
then, but the credit spreads of the ratings are the latest stored, on both sides.

It prints aggregates only: adjustments, their differences and the number of days
each curve is stored. No rate, volatility or exchange rate. Read only; it calls
xva.compute() itself, not the route, so it leaves no audit event. From the
repository root, with the API's environment and the database's PG* variables:

    PYTHONPATH=. nice -n 15 python scripts/xva_euro_curves.py
    PYTHONPATH=. python scripts/xva_euro_curves.py --today 2026-06-30 2026-09-30
"""

from __future__ import annotations

import argparse
from datetime import date, timedelta
from typing import List, Optional, Tuple

from api.app import db, xva, xva_fx
from api.app.xva_schemas import XvaRequest, XvaResponse

#: The netting sets with euros.
PORTFOLIOS = (
    "fx_forward",
    "cross_currency",
    "cross_currency_floating",
    "cross_currency_resets",
    "two_currencies",
)
#: Both funding spreads, so that there is an FVA to compare.
FUNDING_SPREAD = 0.005


def stored_days(since: date) -> None:
    for name, product in (
        ("Euribor swaps", xva_fx.EURIBOR_SWAP),
        ("€STR swaps", xva_fx.ESTR_SWAP),
    ):
        curves = db.dtcc_swap_curves(product, since)
        usable = [d for d, rates in curves.items() if len(rates) >= 5]
        said = f"{min(usable)} to {max(usable)}" if usable else "none"
        print(
            f"{name}: {len(curves)} days, {len(usable)} with five tenors or more ({said})"
        )


def figures(r: XvaResponse) -> List[Tuple[str, float, Optional[float]]]:
    a = r.adjustments
    return [
        ("CVA", a.cva.value, a.cva.error),
        ("DVA", a.dva.value, a.dva.error),
        ("FVA", a.fca + a.fba, a.fva_error),
        ("EPE", r.exposure.epe, r.exposure.epe_error),
        ("peak EE", max(r.exposure.ee), None),
    ]


def compute(portfolio: str, today: date, paths: int, two: bool) -> XvaResponse:
    request = XvaRequest(
        portfolio=portfolio,
        borrowing_spread=FUNDING_SPREAD,
        lending_spread=FUNDING_SPREAD,
        paths=paths,
        device="cpu",
        euro_two_curves=two,
    )
    return xva.compute(request, today)


def compare(today: date, paths: int) -> None:
    for portfolio in PORTFOLIOS:
        try:
            off = compute(portfolio, today, paths, False)
            on = compute(portfolio, today, paths, True)
        except xva.XvaUnavailable as exc:
            print(f"\n{portfolio}, {today}: {exc}")
            continue
        if on.market.curve_as_of != off.market.curve_as_of:
            print(
                f"\n{portfolio}, {today}: not compared, one curve is valued on "
                f"{off.market.curve_as_of} and two on {on.market.curve_as_of}"
            )
            continue
        print(f"\n{portfolio}, curves of {off.market.curve_as_of}, in USD")
        print(f"{'':10}{'one curve':>14}{'error':>9}{'two curves':>14}{'change':>12}")
        for (name, before, error), (_, after, _) in zip(
            figures(off), figures(on), strict=True
        ):
            change = f"{after - before:+12,.0f}"
            if before:
                change += f"  ({(after / before - 1.0) * 100.0:+.1f} %)"
            shown = "" if error is None else f"{error:,.0f}"
            print(f"{name:10}{before:14,.0f}{shown:>9}{after:14,.0f}{change}")
        for warning in on.warnings:
            if warning not in off.warnings:
                print(f"With two curves: {warning}")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument(
        "--today",
        nargs="+",
        type=date.fromisoformat,
        default=[date.today()],
        help="valuation dates; the curves are the latest stored at each",
    )
    parser.add_argument("--paths", type=int, default=20000)
    args = parser.parse_args()
    stored_days(date.today() - timedelta(days=1000))
    for today in args.today:
        compare(today, args.paths)


if __name__ == "__main__":
    main()
