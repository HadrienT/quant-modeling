"""Issuer hazard curves from DTCC's CDS trades: `issuer_credit.py`, on the real
C++ library and made-up messages.

Trades are generated from a known hazard curve: each publishes what the ISDA
standard contract costs on it, the way DTCC does (an amount without its sign,
accrued coupon included). The curve built from them must give the contracts
back, and the hazard rates with them; what no field settles must be left out
and said.
"""

from __future__ import annotations

import os
from contextlib import contextmanager
from dataclasses import replace
from datetime import date, datetime, timedelta, timezone
from itertools import count

os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

import pytest

import quantmodeling as qm
from api.app import db, issuer_credit as ic
from api.app.db import CdsMessage, SwapRate

DAY = date(2026, 11, 18)  # a Wednesday, 58 days into the coupon period
BANK = "3X9999"
OTHER = "7Y8888"
SWAPS = {
    DAY: [SwapRate(t, 0.036 + 0.0002 * t, 50) for t in (1, 2, 3, 5, 7, 10, 20, 30)]
}
CURVES = ic.SwapCurves(SWAPS)
DISCOUNT = CURVES.on(DAY)
M2, M3, M4, M5, M6, M7 = (date(2026 + n, 12, 20) for n in range(2, 8))
_ids = count(1)


def true_curve(hazards=(0.006, 0.009, 0.012, 0.014), maturities=(M3, M4, M5, M6)):
    """Hazard rates with a step at the end of each contract's protection."""
    return [(m - DAY).days / 365.0 for m in maturities], list(hazards)


BANK_CURVE = true_curve()


def contract(maturity, coupon, curve=BANK_CURVE, currency="USD", recovery=0.4):
    return qm.value_standard_cds(
        DAY.isoformat(),
        maturity.isoformat(),
        coupon,
        *curve,
        *DISCOUNT,
        recovery,
        currency,
    )


def quoted(maturity, coupon=0.01, curve=BANK_CURVE):
    points = contract(maturity, coupon, curve)["points_upfront"]
    return qm.standard_cds_quoted_spread(
        DAY.isoformat(), maturity.isoformat(), coupon, points, *DISCOUNT
    )


def message(**fields) -> CdsMessage:
    n = next(_ids)
    base = CdsMessage(
        dissemination_id=f"{n:06d}",
        original_dissemination_id=None,
        report_date=DAY,
        action_type="NEWT",
        event_type="TRAD",
        executed_at=datetime(2026, 11, 18, 15, 0, tzinfo=timezone.utc)
        + timedelta(seconds=n),
        product="NA/CDS Corp SN Sr",
        upi="QZBANK",
        red_entity=BANK,
        effective_date=DAY + timedelta(days=1),
        maturity=M5,
        notional=5_000_000.0,
        currency="USD",
        coupon=0.01,
        spread=None,
        spread_notation=None,
        upfront=None,
        upfront_currency="USD",
        platform="BILT",
        non_standard=False,
    )
    return replace(base, **fields)


def traded(maturity, coupon=0.01, curve=BANK_CURVE, **fields) -> CdsMessage:
    """A trade that publishes its coupon and its amount, without the sign."""
    cash = contract(maturity, coupon, curve)["cash"]
    return message(
        maturity=maturity, coupon=coupon, upfront=abs(cash) * 5_000_000.0, **fields
    )


def published(maturity, curve=BANK_CURVE, **fields) -> CdsMessage:
    """A GSBS row: a spread, an amount, no coupon."""
    row = traded(maturity, curve=curve, **fields)
    return replace(
        row,
        coupon=None,
        spread=quoted(maturity, curve=curve),
        spread_notation="3",
        platform="GSBS",
    )


def curve_of(messages, entity=BANK, as_of=DAY, **options) -> ic.IssuerCurve:
    return ic.issuer_curve(ic.TradeBook(messages, as_of), CURVES, entity, **options)


def bank_trades():
    """One published spread, at five years. It settles the side of the trades at
    four and six years, and those at four years settle the ones at three."""
    return [
        published(M5),
        *(traded(m) for m in (M3, M4, M5, M6) for _ in range(2)),
    ]


# ── The converter ────────────────────────────────────────────────────────────


def test_the_cash_amount_is_the_clean_points_less_the_accrued_coupon():
    v = contract(M5, 0.01)
    assert v["cash"] == pytest.approx(v["points_upfront"] - v["accrued"], abs=1e-15)
    # 21 September to 18 November, both included.
    assert v["accrued"] == pytest.approx(0.01 * 59 / 360, abs=1e-15)


@pytest.mark.parametrize("currency", ["USD", "EUR"])
@pytest.mark.parametrize("coupon,spread", [(0.01, 0.0065), (0.01, 0.03), (0.05, 0.03)])
def test_quoted_spread_and_points_upfront_are_inverse(currency, coupon, spread):
    terms = (DAY.isoformat(), M5.isoformat(), coupon)
    points = qm.standard_cds_points_upfront(*terms, spread, *DISCOUNT, 0.4, currency)
    assert (points > 0) == (spread > coupon)
    back = qm.standard_cds_quoted_spread(*terms, points, *DISCOUNT, 0.4, currency)
    assert back == pytest.approx(spread, abs=1e-11)


def test_a_currency_without_written_conventions_is_refused():
    with pytest.raises(RuntimeError, match="JPY"):
        contract(M5, 0.01, currency="JPY")


# ── From trades to the curve ─────────────────────────────────────────────────


def test_the_curve_gives_back_the_contracts_and_the_hazard_rates():
    curve = curve_of(bank_trades())
    assert [q.maturity for q in curve.quotes] == [M3, M4, M5, M6]
    assert [q.trades for q in curve.quotes] == [2, 2, 3, 2]
    for q in curve.quotes:
        assert q.quoted_spread == pytest.approx(quoted(q.maturity), abs=1e-9)
        again = contract(q.maturity, q.coupon, curve.pillars())
        assert again["points_upfront"] == pytest.approx(q.points_upfront, abs=1e-10)
    assert curve.max_repricing_error_bp < 1e-6
    # Traded on the curve's own day, the generating curve itself comes back.
    assert curve.times == pytest.approx(BANK_CURVE[0], abs=1e-12)
    assert curve.hazards == pytest.approx(BANK_CURVE[1], abs=1e-8)
    assert curve.quotes[2].settled_by == {"published": 1, "near trades": 2}
    assert curve.rejected == {}


def test_another_recovery_keeps_the_contracts_and_moves_the_hazard_rates():
    standard, lower = curve_of(bank_trades()), curve_of(bank_trades(), recovery=0.2)
    for a, b in zip(standard.quotes, lower.quotes):
        assert a.points_upfront == pytest.approx(b.points_upfront, abs=1e-12)
    ratio = lower.hazards[0] / standard.hazards[0]
    assert ratio == pytest.approx(0.6 / 0.8, rel=0.01)
    assert lower.max_repricing_error_bp < 1e-6


def test_a_side_of_the_coupon_that_nothing_settles_is_not_guessed():
    trades = [traded(M5), traded(M5)]
    with pytest.raises(ic.IssuerCurveUnavailable, match="2 above or below the coupon"):
        curve_of(trades)
    # The caller's own spread settles it, and the curve says so.
    curve = curve_of(trades, reference=0.005)
    assert curve.quotes[0].quoted_spread == pytest.approx(quoted(M5), abs=1e-9)
    assert curve.quotes[0].settled_by == {"reference": 2}
    assert curve.reference == 0.005
    # A reference in the middle of the two readings says nothing.
    reading = ic._readings(trades[0], DAY, 0.01, DISCOUNT)
    middle = (reading.above * reading.below) ** 0.5
    with pytest.raises(ic.IssuerCurveUnavailable, match="nothing says which"):
        curve_of(trades, reference=1.1 * middle)


def test_a_trade_of_another_maturity_must_be_near_to_settle_a_side():
    # 5 years settles 7 (a ratio of 1.39) no more than it settles 2.
    trades = [published(M5), published(M5), traded(M7), traded(M7), traded(M2)]
    curve = curve_of(trades, min_trades=1)
    assert [q.maturity for q in curve.quotes] == [M5]
    assert curve.rejected == {"above or below the coupon: nothing says which": 3}


def test_an_amount_no_riskless_issuer_could_cost_has_one_reading():
    risky = true_curve((0.08,) * 4)
    curve = curve_of([traded(M5, curve=risky), traded(M5, curve=risky)])
    assert curve.quotes[0].settled_by == {"only reading": 2}
    assert curve.quotes[0].quoted_spread == pytest.approx(
        quoted(M5, curve=risky), abs=1e-9
    )


def test_a_single_reading_far_from_the_published_spreads_is_a_wrong_amount():
    wrong = replace(traded(M5), upfront=600_000.0)
    curve = curve_of([published(M5), published(M5), wrong])
    assert curve.quotes[0].trades == 2
    assert curve.rejected == {"far from the spreads published around it": 1}


def test_a_published_spread_its_amount_contradicts_is_left_out():
    wrong = replace(published(M5), spread=0.0200)
    curve = curve_of([published(M5), published(M5), wrong])
    assert curve.quotes[0].high == pytest.approx(quoted(M5), abs=1e-9)
    assert curve.rejected == {"published spread and upfront disagree": 1}


def test_a_curve_that_falls_too_steeply_is_an_error():
    steep = [
        replace(published(m), spread=s, coupon=0.01, upfront=None)
        for m, s in ((M3, 0.05), (M5, 0.01))
        for _ in range(2)
    ]
    with pytest.raises(ic.IssuerCurveUnavailable, match="falls too steeply"):
        curve_of(steep)


def test_one_trade_is_not_a_quote_by_default():
    trades = [published(M5), published(M5), traded(M3)]
    assert len(curve_of(trades).quotes) == 1
    with pytest.raises(ic.IssuerCurveUnavailable, match="No maturity"):
        curve_of([published(M5)])


def test_the_median_is_carried_from_the_days_of_the_trades():
    # Traded a week before the curve's date, on that day's swap curve: the
    # quoted spread is what travels, not the amount.
    earlier = DAY - timedelta(days=7)
    curves = ic.SwapCurves({earlier: SWAPS[DAY], DAY: SWAPS[DAY]})
    rows = [
        replace(
            published(M5),
            spread=s,
            coupon=0.01,
            upfront=None,
            effective_date=earlier + timedelta(days=1),
            report_date=earlier,
            executed_at=datetime(2026, 11, 11, 15, k, tzinfo=timezone.utc),
        )
        for k, s in enumerate((0.0060, 0.0062, 0.0090))
    ]
    curve = ic.issuer_curve(ic.TradeBook(rows, DAY), curves, BANK)
    q = curve.quotes[0]
    assert (q.quoted_spread, q.low, q.high) == (0.0062, 0.0060, 0.0090)
    assert q.last_trade == earlier
    assert q.points_upfront == pytest.approx(
        qm.standard_cds_points_upfront(
            DAY.isoformat(), M5.isoformat(), 0.01, 0.0062, *DISCOUNT
        ),
        abs=1e-14,
    )
    # Out of the window, it is not used.
    with pytest.raises(ic.IssuerCurveUnavailable, match="No senior USD CDS"):
        ic.issuer_curve(ic.TradeBook(rows, DAY), curves, BANK, window_days=7)


def test_no_recent_swap_curve_is_an_error():
    old = ic.SwapCurves({DAY - timedelta(days=8): SWAPS[DAY]})
    assert old.day(DAY) is None
    assert old.day(DAY - timedelta(days=9)) is None  # nor a later one
    with pytest.raises(ic.IssuerCurveUnavailable, match="No USD swap curve"):
        ic.issuer_curve(ic.TradeBook(bank_trades(), DAY), old, BANK)
    thin = ic.SwapCurves({DAY: SWAPS[DAY][:4]})
    assert thin.day(DAY) is None


@pytest.mark.parametrize(
    "fields,reason",
    [
        ({"maturity": date(2031, 11, 30)}, "not a standard maturity"),
        ({"maturity": date(2026, 12, 20)}, "too close to maturity"),
        ({"effective_date": DAY + timedelta(days=30)}, "starts later"),
        ({"non_standard": True}, "non-standard terms"),
        ({"coupon": 0.0123}, "not a standard coupon"),
        ({"coupon": None}, "no coupon"),
        ({"upfront": None}, "no price"),
        ({"upfront_currency": "EUR"}, "upfront in another currency"),
        ({"upfront": 6_000_000.0}, "implausible upfront"),
        ({"notional": None}, "no execution time, maturity or notional"),
        (
            {"platform": "GSBS", "spread": 60.0, "spread_notation": "3"},
            "implausible published spread",
        ),
        (
            {"platform": "GSBS", "spread": 0.006, "spread_notation": "4"},
            "implausible published spread",
        ),
    ],
)
def test_a_row_that_is_not_a_price_is_counted_with_its_reason(fields, reason):
    quotes, rejected = ic.quote_trades([replace(traded(M5), **fields)], CURVES)
    assert quotes == []
    assert rejected == {reason: 1}


def test_a_coupon_published_in_percent_is_read_as_one():
    settled = published(M5)
    quotes, _ = ic.quote_trades([settled, replace(traded(M5), coupon=1.0)], CURVES)
    assert quotes[1].coupon == 0.01
    assert quotes[1].spread == pytest.approx(quoted(M5), abs=1e-9)


# ── Messages, issuers, dates ─────────────────────────────────────────────────


def test_corrections_apply_and_cancelled_trades_go():
    first, second, third = traded(M3), traded(M5), traded(M7)
    fixed = replace(
        second,
        dissemination_id="900001",
        original_dissemination_id=second.dissemination_id,
        action_type="CORR",
        event_type=None,
        upfront=1.0,
    )
    again = replace(
        fixed,
        dissemination_id="800002",  # listed before the one it corrects
        original_dissemination_id="900001",
        upfront=2.0,
    )
    cancel = replace(
        third,
        dissemination_id="900003",
        original_dissemination_id=third.dissemination_id,
        action_type="EROR",
        event_type=None,
    )
    amended = replace(
        first,
        dissemination_id="900004",
        original_dissemination_id=first.dissemination_id,
        action_type="MODI",
        upfront=3.0,
    )
    stray = replace(fixed, dissemination_id="900005", original_dissemination_id="0")
    left = ic.standing_trades(
        [cancel, again, first, second, third, fixed, amended, stray]
    )
    assert [(t.maturity, t.upfront) for t in left] == [(M3, first.upfront), (M5, 2.0)]


def test_a_trade_reported_by_both_parties_counts_once():
    one = traded(M5)
    assert len(ic.standing_trades([one, replace(one, dissemination_id="900010")])) == 1


def test_a_upi_names_an_issuer_only_when_its_rows_agree():
    rows = [
        *(replace(t, upi="QZBANK") for t in (published(M5), published(M5))),
        replace(traded(M5), red_entity=None, upi="QZBANK"),
        replace(traded(M5), red_entity=None, upi="QZMANY"),
        replace(traded(M5), upi="QZMANY"),
        replace(traded(M5), red_entity=OTHER, upi="QZMANY"),
    ]
    assert ic.entity_by_upi(rows) == {"QZBANK": BANK}
    book = ic.TradeBook(rows, DAY)
    assert book.issuers("USD") == [BANK, OTHER]
    assert len(book.senior(BANK, "USD", DAY)) == 4


def test_a_curve_only_knows_what_was_published_by_its_date():
    late = replace(published(M5), report_date=DAY + timedelta(days=1))
    with pytest.raises(ic.IssuerCurveUnavailable, match="No maturity"):
        curve_of([published(M5), late])


def test_other_seniorities_currencies_and_issuers_stay_out():
    rows = [
        replace(published(M5), product="NA/CDS Corp SN Sub"),
        replace(published(M5), product="NA/CDS Corp SN"),
        replace(published(M5), currency="EUR"),
        replace(published(M5), red_entity=OTHER),
    ]
    with pytest.raises(ic.IssuerCurveUnavailable, match="No senior USD CDS"):
        curve_of(rows)


def test_the_store_is_read_in_the_order_of_the_message(monkeypatch):
    row = traded(M5)
    seen = {}

    class Cursor:
        def execute(self, query, params):
            seen["query"], seen["params"] = query, params

        def fetchall(self):
            return [tuple(getattr(row, name) for name in CdsMessage.__slots__)]

    @contextmanager
    def cursor():
        yield Cursor()

    monkeypatch.setattr(db, "_cursor", cursor)
    assert db.dtcc_cds_messages(DAY - timedelta(days=20), DAY) == [row]
    assert seen["params"] == (DAY - timedelta(days=20), DAY)
    assert "credit.dtcc_cds_trades" in seen["query"]
    renamed = {"execution_timestamp": "executed_at"}
    assert [renamed.get(c, c) for c in db.CDS_MESSAGE_COLUMNS] == list(
        CdsMessage.__slots__
    )


# ── Used by the CVA ──────────────────────────────────────────────────────────


def cva(hazard):
    swap = {
        "kind": "swap",
        "tenor": 5.0,
        "fixed_rate": 0.037,
        "notional": 1e6,
        "payer": True,
    }
    own = ([5.0], [0.01])
    return qm.xva_netting_set(
        *DISCOUNT, (0.03, 0.009), [swap], hazard, own, paths=2000, seed=7, threads=1
    )["cva"]["value"]


def test_the_curve_is_a_counterparty_of_the_xva_engine():
    curve = curve_of(bank_trades())
    value = cva(curve.pillars())
    assert value < 0.0  # a cost
    assert value == pytest.approx(cva(BANK_CURVE), rel=1e-6)
    riskier = curve_of([published(M5, curve=true_curve((0.03,) * 4)) for _ in "ab"])
    assert cva(riskier.pillars()) < value
