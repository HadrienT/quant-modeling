"""The xVA page's figures with the CDS curve of a named bank (#928), against
those with its rating, on DTCC's public files and with no database.

Each large bank is taken as the counterparty, then as the bank itself, on the
page's default netting set, terms, paths and seed. Before: the rating's curve.
After: `QM_XVA_CDS=1` and the bank named. The swap curve, the swaption vols and
the CDS trades are those the store would hold on the day, read with data-ingest's
own sources; the spread of the rating is an argument (the ICE BofA index, in the
store and on the credit page). The history of the short rate and the default
rates are not public files: the first is made up and only moves the risk
measures under the historical measure (EPE, PFE), which are not printed; the
second is replaced by the regulatory floor of the probability of default, so the
KVA is not printed either.

Prints amounts in currency units and ratios, never a spread: DTCC's terms do not
clearly allow publishing its prices.

    PYTHONPATH=. python benchmarks/xva_issuer_curves.py --data-ingest ~/data-ingest \
        --until 2026-12-24 --rating A --rating-spread-bp 80 --days 10
"""

from __future__ import annotations

import argparse
import math
import os
from datetime import date, timedelta
from pathlib import Path
from unittest import mock

import pandas as pd

from api.app import db, xva
from api.app.db import SwaptionTrade
from api.app.xva import issuers
from api.app.xva_schemas import CapitalInput, XvaRequest
from benchmarks.issuer_cds_public_files import read_public_files

#: The probability of default of CRE32.4, in place of the agency's.
PD_FLOOR = 0.0005


def swaption_trades(since: date, until: date):
    """What `db.dtcc_swaption_trades` reads, from the public files."""
    from data_ingest.core.source import Window
    from data_ingest.sources.dtcc_swaptions import DtccSwaptions

    f = DtccSwaptions().fetch(Window(start=since, end=until))
    f = f[
        (f.action_type == "NEWT")
        & (f.event_type == "TRAD")
        & ~f.notional_capped.astype(bool)
        & (f.premium > 0)
        & (f.notional > 0)
        & f.strike.notna()
        & f.expiry.notna()
        & f.underlier_maturity.notna()
    ].sort_values(["report_date", "dissemination_id"])
    return [
        (
            r.underlier,
            SwaptionTrade(
                r.report_date,
                (
                    r.report_date
                    if pd.isna(r.execution_timestamp)
                    else r.execution_timestamp.date()
                ),
                r.option_type,
                r.expiry,
                r.underlier_maturity,
                float(r.strike),
                float(r.notional),
                float(r.premium),
                r.platform,
            ),
        )
        for r in f.itertuples()
    ]


class Store:
    """The database's readers, as they stood on `today`."""

    def __init__(self, messages, swap_rates, swaptions, rating_spread: float):
        self.messages, self.rates, self.swaptions = messages, swap_rates, swaptions
        self.spread = rating_spread
        self.today = date.max

    def patched(self):
        def history(series, since=None):
            days = pd.to_datetime(
                [date(2016, 1, 4) + timedelta(d) for d in range(2600)]
            )
            return pd.Series([4.0 + 0.5 * math.sin(d) for d in range(2600)], index=days)

        return mock.patch.multiple(
            db,
            dtcc_swap_curves=lambda product, since: {
                d: r for d, r in self.rates.items() if since <= d <= self.today
            },
            dtcc_swaption_trades=lambda underlier, since: [
                t
                for u, t in self.swaptions
                if u == underlier and since <= t.report_date <= self.today
            ],
            dtcc_cds_messages=lambda since, until: [
                m for m in self.messages if since <= m.report_date <= until
            ],
            table_last_date=lambda table, column: max(
                m.report_date for m in self.messages if m.report_date <= self.today
            ),
            rates_curve_snapshot=lambda table, ids: (
                self.today,
                {i: 100.0 * self.spread for i in ids},
            ),
            fred_series=history,
        )


def figures(store: Store, day: date, rating: str, portfolio: str, **issuer):
    """The request of the page's default view (web/src/features/xva/state.ts)."""
    store.today = day
    req = XvaRequest(
        portfolio=portfolio,
        counterparty_rating=rating,
        own_rating=rating,
        borrowing_spread=0.005,
        lending_spread=0.005,
        capital=CapitalInput(pd=PD_FLOOR),
        paths=5000,
        seed=42,
        **issuer,
    )
    return xva.compute(req, day)


def main() -> None:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("--data-ingest", type=Path, required=True)
    parser.add_argument("--until", type=date.fromisoformat, required=True)
    parser.add_argument("--rating", default="A", help="given to every bank")
    parser.add_argument("--rating-spread-bp", type=float, required=True)
    parser.add_argument("--days", type=int, default=10, help="weekdays of part 2")
    args = parser.parse_args()
    os.environ["QM_XVA_CDS"] = "1"

    days = [args.until - timedelta(days=n) for n in range(3 * args.days)]
    days = sorted([d for d in days if d.weekday() < 5][: args.days])
    since = days[0] - timedelta(days=issuers.MESSAGE_DAYS)
    messages, rates = read_public_files(
        args.data_ingest.expanduser(), since, args.until
    )
    swaptions = swaption_trades(days[0] - timedelta(days=16), args.until)
    store = Store(messages, rates["USD"], swaptions, args.rating_spread_bp * 1e-4)

    with store.patched():
        print(f"1. {args.until}, the page's default terms, {args.rating} for all")
        for portfolio in ("single_swap", "balanced"):
            flat = figures(store, args.until, args.rating, portfolio).adjustments
            print(f"\n{portfolio}: rating      CVA {flat.cva.value:10,.0f}   "
                  f"DVA {flat.dva.value:10,.0f}   (CVA ± {flat.cva.error:,.0f})")  # fmt: skip
            for key, issuer in issuers.ISSUERS.items():
                a = figures(store, args.until, args.rating, portfolio,
                            counterparty_issuer=key)  # fmt: skip
                b = figures(store, args.until, args.rating, portfolio, own_issuer=key)
                c, d = a.adjustments.cva.value, b.adjustments.dva.value
                party = a.market.counterparty
                print(
                    f"  {issuer.name:18}{party.source:7} CVA {c:10,.0f} "
                    f"({c / flat.cva.value - 1:+5.0%})  as the bank, DVA {d:10,.0f} "
                    f"({d / flat.dva.value - 1:+5.0%})"
                )
                if party.not_cds:
                    print(f"      {party.not_cds}")
        print(f"\n2. CVA against the rating's, single_swap, {days[0]} to {days[-1]}")
        print("   (r: no usable CDS curve that day, the rating's figure)")
        base = [figures(store, d, args.rating, "single_swap") for d in days]
        for key, issuer in issuers.ISSUERS.items():
            if issuer.reference_missing:
                continue
            row = []
            for day, flat in zip(days, base):
                r = figures(store, day, args.rating, "single_swap",
                            counterparty_issuer=key)  # fmt: skip
                change = r.adjustments.cva.value / flat.adjustments.cva.value - 1
                row.append("r" if r.market.counterparty.source == "rating" else f"{change:+.0%}")  # fmt: skip
            print(f"  {issuer.name:18}" + "".join(f"{x:>6}" for x in row))


if __name__ == "__main__":
    main()
