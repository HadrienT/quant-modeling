"""The rates scripts of the product library held in a portfolio's netting
set (issue #803): their exposure is that of the same trade booked as a rate
trade.

A library swap fixes its floating coupon at the reset and pays it at the
end of the period, as the rate trade does, so the exposure engine sees each
flow on its own date and the profile runs to the last payment. Before #803
it paid each period at its reset, discounted: the same price, but on these
paths EPE -17 %, CVA -31 % and the last period without exposure.

The tolerance is that of the /xva page's scripted swap against the native
one (test_xva.test_a_swap_written_as_a_script_is_the_swap, WP 23 §14.12):
6 % on CVA and on the expected exposure, here taken pointwise against the
peak. The script is valued by the engine's regression and the rate trade by
its closed form on the same paths, so what separates them is the
regression's error, largest near the start where the regressors barely
move (measured: 3.6 % of the peak in the first months, EPE +0.8 %, CVA
+0.9 %).
"""

from __future__ import annotations

import re
from datetime import date

import pytest

from api.app import portfolio_scripts, product_templates
from api.app.portfolio_schemas import RateFxSpec, add_years
from api.tests.test_portfolio_xva import NOTIONAL, _pf, ledger, shares  # noqa: F401
from api.tests.test_xva import AS_OF, store  # noqa: F401

RATE = 0.045


def _pair(trade_date: date):
    """The library's five-year payer swap booked on `trade_date`, and the
    same swap as a rate trade. The library rolls a weekend date to the
    Monday and keeps its template's spacing; the rate trade pays on the
    anniversaries of its start. The library's script is moved onto those
    anniversaries, so that both pay on the same days: on the engine's grid,
    which holds every payment date, a flow paid a day apart is a whole
    coupon of exposure apart."""
    spec = portfolio_scripts.book(
        "interest-rate-swap",
        {"fixed_rate": RATE, "notional": NOTIONAL, "side": 1},
        trade_date,
    )
    dates = sorted(set(re.findall(r"\d{4}-\d{2}-\d{2}", spec.script)))
    moved = {d: add_years(spec.start, k).isoformat() for k, d in enumerate(dates)}
    script = spec.model_copy(
        update={
            "script": re.sub(r"\d{4}-\d{2}-\d{2}", lambda m: moved[m[0]], spec.script),
            "expiry": add_years(spec.start, 5),
        }
    )
    rate = RateFxSpec(
        product="swap",
        currency="USD",
        notional=NOTIONAL,
        payer=True,
        start=spec.start,
        maturity=add_years(spec.start, 5),
        fixed_rate=RATE,
    )
    return script, rate


def _near_a_payment(t: float, times, days: float = 3.0) -> bool:
    # the anniversaries of each grid: within a few days, the two trades may
    # sit on either side of a payment (their year fractions differ: ACT/365F
    # for the script, whole years from the start for the rate trade)
    return any(abs(t - p) < days / 365.0 for p in times)


def _payments(spec) -> list:
    return [(add_years(spec.start, k) - AS_OF).days / 365.0 for k in range(1, 6)]


def test_a_library_swap_has_the_exposure_of_the_same_rate_trade():
    script, rate = _pair(AS_OF)
    by_script, by_rate = ledger(_pf(script)), ledger(_pf(rate))
    assert by_script["trades"][0]["kind"] == "script"
    a, b = by_script["exposure"], by_rate["exposure"]
    # the same dates (a leap day apart: ACT/365F against whole years)
    assert a["times"] == pytest.approx(b["times"], abs=3e-3)
    peak = max(b["ee"])
    assert max(abs(x - y) for x, y in zip(a["ee"], b["ee"])) < 0.06 * peak
    # the profile runs to the last payment: exposure in the last period
    last = [x for t, x in zip(a["times"], a["ee"]) if a["times"][-1] - 1.0 < t]
    assert max(last) > 0.1 * peak
    assert a["epe"] == pytest.approx(b["epe"], rel=0.06)
    cva_a = by_script["adjustments"]["cva"]["value"]
    cva_b = by_rate["adjustments"]["cva"]["value"]
    assert cva_a == pytest.approx(cva_b, rel=0.06)
    # The price does not move: within the script's Monte-Carlo error.
    assert by_script["value_today"] == pytest.approx(
        by_rate["value_today"], abs=0.002 * NOTIONAL
    )


def test_a_seasoned_library_swap_carries_its_fixing():
    # Booked a year and a half ago: one coupon paid, the next one fixed on
    # the curve of its reset, a date the exposure engine does not see; the
    # rate trade holds it as a known cash flow.
    script, rate = _pair(date(2025, 3, 31))
    by_script, by_rate = ledger(_pf(script)), ledger(_pf(rate))
    assert by_rate["trades"][0]["kind"] == "cashflow"
    assert by_script["value_today"] == pytest.approx(
        by_rate["value_today"], abs=0.002 * NOTIONAL
    )
    a, b = by_script["exposure"], by_rate["exposure"]
    peak = max(b["ee"])
    pay = _payments(script)
    compared = 0
    for t, x in zip(a["times"], a["ee"]):
        if _near_a_payment(t, pay) or t > pay[-1]:
            continue
        k = min(range(len(b["times"])), key=lambda i: abs(b["times"][i] - t))
        if abs(b["times"][k] - t) < 1e-3:
            assert abs(x - b["ee"][k]) < 0.06 * peak, (t, x, b["ee"][k])
            compared += 1
    assert compared >= 10
    # exposure until the last payment, which the old template paid a year early
    last = [x for t, x in zip(a["times"], a["ee"]) if pay[-2] < t < pay[-1]]
    assert last and max(last) > 0.1 * peak


def _swaption_pair(product: str, trade_date: date = AS_OF):
    """The library's one-year into five-year payer swaption and the same one
    as a rate trade, on the same dates (_pair)."""
    spec = portfolio_scripts.book(
        product, {"strike": RATE, "notional": NOTIONAL, "side": 1}, trade_date
    )
    dates = sorted(set(re.findall(r"\d{4}-\d{2}-\d{2}", spec.script)))
    moved = {d: add_years(spec.start, k).isoformat() for k, d in enumerate(dates)}
    script = spec.model_copy(
        update={
            "script": re.sub(r"\d{4}-\d{2}-\d{2}", lambda m: moved[m[0]], spec.script),
            "expiry": add_years(spec.start, 6),
        }
    )
    rate = RateFxSpec(
        product="swaption" if product == "european-swaption" else "bermudan",
        currency="USD",
        notional=NOTIONAL,
        payer=True,
        start=add_years(spec.start, 1),
        maturity=add_years(spec.start, 6),
        fixed_rate=RATE,
    )
    return script, rate


@pytest.mark.parametrize("product", ["european-swaption", "bermudan-swaption"])
def test_a_library_swaption_has_the_exposure_of_the_same_rate_trade(product):
    # issue #809: physically settled, the swap entered is carried to its end.
    # Measured (European, Bermudan): largest gap 2.3 % and 1.7 % of the peak,
    # EPE -0.8 % and -0.4 %, CVA -0.6 % and -0.3 %; twice that is allowed.
    script, rate = _swaption_pair(product)
    by_script, by_rate = ledger(_pf(script)), ledger(_pf(rate))
    assert by_script["trades"][0]["kind"] == "script"
    assert not any("cash-settled" in w for w in by_script["warnings"])
    a, b = by_script["exposure"], by_rate["exposure"]
    peak = max(b["ee"])
    # The two trades pay about a day apart: the date just before a payment of
    # the script is the payment date of the other one, after the jump.
    pay = _payments(script)
    gap = max(
        abs(x - b["ee"][k])
        for t, x in zip(a["times"], a["ee"])
        if not any(0.0 < p - t < 1.5 / 365.0 for p in pay)
        for k in [min(range(len(b["times"])), key=lambda i: abs(b["times"][i] - t))]
        if abs(b["times"][k] - t) < 3e-3
    )
    cva_a = by_script["adjustments"]["cva"]["value"]
    cva_b = by_rate["adjustments"]["cva"]["value"]
    last = [x for t, x in zip(a["times"], a["ee"]) if a["times"][-1] - 1.0 < t]
    assert max(last) > 0.05 * peak
    assert gap < 0.046 * peak
    assert a["epe"] == pytest.approx(b["epe"], rel=0.017)
    assert cva_a == pytest.approx(cva_b, rel=0.012)
    assert by_script["value_today"] == pytest.approx(
        by_rate["value_today"], abs=0.002 * NOTIONAL
    )


def test_a_swaption_booked_in_cash_still_says_its_exposure_stops():
    # a position booked before #809 keeps its contract, and the warning
    spec, _ = _swaption_pair("european-swaption")
    cash = product_templates.render(
        "european-swaption", {"strike": RATE, "notional": NOTIONAL}, AS_OF, 0
    )
    dates = portfolio_scripts.event_dates(cash, spec.start)
    old = spec.model_copy(update={"script": cash, "expiry": dates[-1]})
    assert portfolio_scripts.cash_settled(old)
    assert not portfolio_scripts.cash_settled(spec)
    body = ledger(_pf(old))
    assert any("cash-settled swaption" in w for w in body["warnings"])
