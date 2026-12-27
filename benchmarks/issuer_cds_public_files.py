"""Issuer hazard curves on DTCC's public files, with no database.

Downloads the single-name CDS file and the swap file of each day with
data-ingest's own sources (its checkout is an argument: the parsing is not
written twice), and runs `api/app/issuer_credit.py` on them as the API would on
the stored rows. Prints counts and differences in basis points, never a level:
DTCC's terms do not clearly allow publishing its prices.

1. `converter`: on the trades that publish a spread and an upfront, the spread
   read off the upfront against the published one.
2. `side`: the same trades with their spread hidden, one issuer at a time: how
   often the neighbours settle on which side of the coupon a trade lies, and
   how often they are right. Then the trades that publish no spread, against
   those that do.
3. `curves`: for every issuer, on every weekday of the last weeks, whether a
   curve exists and how well it gives its inputs back.

    PYTHONPATH=. python benchmarks/issuer_cds_public_files.py \
        --data-ingest ~/data-ingest --since 2026-11-02 --until 2026-12-25

It needs the packages of both repositories: `quantmodeling`, and pandas,
requests and psycopg for data-ingest.
"""

from __future__ import annotations

import argparse
import statistics
import sys
from collections import Counter, defaultdict
from dataclasses import replace
from datetime import date, timedelta
from pathlib import Path

from api.app import issuer_credit as ic
from api.app.db import CDS_MESSAGE_COLUMNS, CdsMessage, SwapRate

SWAPS = {"USD": "NA/Swap OIS USD", "EUR": "NA/Swap OIS EUR"}
#: RED entity code -> bank, the note issuers of data-ingest's docs/sources.md.
BANKS = {
    "0G655D": "Bank of America",
    "189BFD": "Citigroup",
    "3B955H": "Goldman Sachs",
    "4C933G": "JPMorgan Chase",
    "678B8A": "Morgan Stanley",
    "9DDGBA": "Wells Fargo",
    "GG8839": "Barclays PLC",
    "HL629G": "UBS Group",
    "4E46A8": "HSBC Holdings",
    "05ABBF": "BNP Paribas",
    "8B69AP": "Societe Generale",
    "FH49GG": "Credit Agricole",
    "2H6677": "Deutsche Bank",
}

#: An assumed level for a large bank's senior CDS, to try `reference` with.
BANK_REFERENCE = 0.006


def read_public_files(checkout: Path, since: date, until: date):
    """(messages, {currency: {day: [SwapRate]}}) from DTCC's public files."""
    sys.path.insert(0, str(checkout / "src"))
    from data_ingest.core.source import Window
    from data_ingest.sources.dtcc_cds_trades import DtccCdsTrades
    from data_ingest.sources.dtcc_swap_rates import DtccSwapRates

    window = Window(start=since, end=until)
    frame = DtccCdsTrades().fetch(window)
    messages = [
        CdsMessage(*row)
        for row in frame[list(CDS_MESSAGE_COLUMNS)].itertuples(index=False, name=None)
    ]
    source = DtccSwapRates()
    source.products = tuple(SWAPS.values())
    rates = {currency: defaultdict(list) for currency in SWAPS}
    for row in source.fetch(window).itertuples():
        rates[row.currency][row.date].append(
            SwapRate(row.tenor_years, row.rate, row.trades)
        )
    return messages, rates


def percentiles(values) -> str:
    q = statistics.quantiles(values, n=20, method="inclusive")
    return f"median {q[9]:.3f}, 95 % under {q[18]:.3f}, largest {max(values):.3f}"


def converter(trades, curves) -> None:
    gaps, disagree = [], 0
    for t in trades:
        if t.platform != "GSBS" or t.spread is None or not t.upfront:
            continue
        kept, rejected = ic.quote_trades([t], curves)
        disagree += rejected.get("published spread and upfront disagree", 0)
        if not kept:
            continue
        q = kept[0]
        r = ic._readings(t, q.trade_date, q.coupon, curves.on(curves.day(q.trade_date)))
        gaps.append(
            min(abs(s - t.spread) * 1e4 for s in (r.above, r.below) if s is not None)
        )
    print(
        "\n1. published spread against the one its upfront gives, senior corporate USD"
    )
    print(f"   {len(gaps)} trades agree, |difference| in bp: {percentiles(gaps)}")
    print(f"   {disagree} trades do not agree, and are left out")


def side(book, curves) -> None:
    """Hides the published spread of each trade in turn."""
    outcome = Counter()
    for issuer in book.issuers("USD"):
        own = book.senior(issuer, "USD", date.min)
        for i, t in enumerate(own):
            if t.platform != "GSBS" or t.spread is None or not t.upfront:
                continue
            truth, _ = ic.quote_trades([t], curves)
            if not truth:
                continue
            day = truth[0].trade_date
            # Its twins of the day at the same maturity would give it away.
            others = [
                o
                for j, o in enumerate(own)
                if j != i
                and abs((o.executed_at.date() - day).days) <= ic.NEAR_TRADE_DAYS
                and not (o.executed_at.date() == day and o.maturity == t.maturity)
            ]
            hidden = replace(t, spread=None, coupon=truth[0].coupon, package=False)
            quotes, _ = ic.quote_trades([*others, hidden], curves, baskets=book.baskets)
            found = [
                q for q in quotes if q.trade_date == day and q.maturity == t.maturity
            ]
            if not found:
                outcome["left out"] += 1
            elif abs(found[0].spread / t.spread - 1.0) < 0.1:
                outcome[f"right ({found[0].settled_by})"] += 1
            else:
                outcome[f"wrong ({found[0].settled_by})"] += 1
    print("\n2. the same trades with their spread hidden")
    for what, n in outcome.most_common():
        print(f"   {what:<24}{n:>6}")


def against_published(book, curves) -> None:
    """Every trade read off its amount alone, against the median spread published
    for the same issuer and maturity within five days: what an error of the
    rules, whatever its cause, does to a quote."""
    gaps = []
    for issuer in book.issuers("USD"):
        own = book.senior(issuer, "USD", date.min)
        quotes, _ = ic.quote_trades(own, curves, baskets=book.baskets)
        published = [q for q in quotes if q.settled_by == "published"]
        for q in quotes:
            near = [
                p.spread
                for p in published
                if p.maturity == q.maturity
                and abs((p.trade_date - q.trade_date).days) <= 5
            ]
            if q.settled_by != "published" and near:
                gaps.append(abs(q.spread / statistics.median(near) - 1.0))
    print("   amounts without a spread, against those published within five days:")
    print(
        f"      {len(gaps)} trades, {sum(g > 0.1 for g in gaps)} off by more than "
        f"10 %, {sum(g > 0.25 for g in gaps)} by more than 25 %"
    )


def banks_by_reference(trades, curves) -> None:
    """The banks' trades, each alone with a reference: what the caller's spread
    says of the side, against the published one."""
    outcome = Counter()
    for t in trades:
        if t.red_entity not in BANKS:
            continue
        if t.platform != "GSBS" or t.spread is None or not t.upfront:
            continue
        truth, _ = ic.quote_trades([t], curves)
        if truth:
            hidden = replace(t, spread=None, coupon=truth[0].coupon, package=False)
            found, _ = ic.quote_trades([hidden], curves, reference=BANK_REFERENCE)
            if not found:
                outcome["left out"] += 1
            elif abs(found[0].spread / t.spread - 1.0) < 0.1:
                outcome["right"] += 1
            else:
                outcome["wrong"] += 1
    print(f"   banks alone, with a reference of {BANK_REFERENCE * 1e4:.0f} bp:")
    print(f"      {dict(outcome)}")


def curve_table(books, rates) -> None:
    for currency in SWAPS:
        curves = ic.SwapCurves(rates[currency])
        issuers = set().union(*(b.issuers(currency) for b in books))
        print(f"\n3. {currency}: {len(issuers)} issuers, {len(books)} weekdays")
        for min_trades, reference in (
            (ic.MIN_TRADES, None),
            (1, None),
            (2, BANK_REFERENCE),
        ):
            built, errors, pillars, why = Counter(), [], [], Counter()
            for book in books:
                for entity in issuers if reference is None else BANKS:
                    try:
                        c = ic.issuer_curve(
                            book,
                            curves,
                            entity,
                            currency,
                            reference=reference,
                            min_trades=min_trades,
                        )
                    except ic.IssuerCurveUnavailable as exc:
                        text = str(exc)
                        if "traded from" in text:
                            why["no trade"] += 1
                        elif "No maturity" in text:
                            why["too few usable trades"] += 1
                        else:
                            why["refused by the bootstrap"] += 1
                        continue
                    built[entity] += 1
                    errors.append(c.max_repricing_error_bp)
                    pillars.append(len(c.quotes))
            print(
                f"   at least {min_trades} trade(s) per maturity"
                + (
                    f", banks only, reference {reference * 1e4:.0f} bp"
                    if reference
                    else ""
                )
            )
            print(
                f"      {len(built)} issuers with a curve, {len(errors)} curves on "
                f"{sum(pillars)} contracts, largest repricing error "
                f"{max(errors, default=0.0):.1e} bp"
            )
            print(f"      maturities per curve: {sorted(Counter(pillars).items())}")
            print(f"      no curve: {dict(why)}")
            banks = [f"{bank} {built[red]}" for red, bank in BANKS.items()]
            print(f"      days with a curve: {', '.join(banks)}")


def main() -> None:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("--data-ingest", type=Path, required=True)
    parser.add_argument("--since", type=date.fromisoformat, required=True)
    parser.add_argument("--until", type=date.fromisoformat, required=True)
    parser.add_argument("--days", type=int, default=10, help="weekdays of part 3")
    args = parser.parse_args()

    messages, rates = read_public_files(
        args.data_ingest.expanduser(), args.since, args.until
    )
    book = ic.TradeBook(messages, args.until)
    curves = ic.SwapCurves(rates["USD"])
    senior = [t for e in book.issuers("USD") for t in book.senior(e, "USD", date.min)]
    print(
        f"{len(messages)} messages, {len(ic.standing_trades(messages))} trades still "
        f"standing, {len(book.baskets)} senior ones in a basket"
    )
    converter(senior, curves)
    side(book, curves)
    against_published(book, curves)
    banks_by_reference(senior, curves)
    days = [args.until - timedelta(days=n) for n in range(3 * args.days)]
    weekdays = sorted([d for d in days if d.weekday() < 5][: args.days])
    curve_table([ic.TradeBook(messages, day) for day in weekdays], rates)


if __name__ == "__main__":
    main()
