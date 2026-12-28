"""A rates script of the library held in a portfolio's netting set (#173,
"rate scripts in the ledger"): booked with portfolio_scripts.book, valued in
the netting set's xVA by the engine's regression (lot X4b, decision D4).

Properties: the library's SOFR swap written as a script is worth today what
the same swap booked as a rate trade is worth; it is valued by regression,
its capital by the internal model; it nets with the netting set's swaps;
next to a second factor (a second currency, a share) the trades valued by
regression are left out and said, and the rest of the netting set is still
valued.

The scripted swap's exposure profile against the rate trade's is checked in
test_portfolio_xva_library_rates.py (#803).
"""

from __future__ import annotations

import pytest

from api.app import portfolio_scripts as ps
from api.app.portfolio_schemas import RateFxSpec, add_years
from api.tests.test_portfolio_xva import (  # noqa: F401 — fixture `shares`
    _option,
    _pf,
    _swap,
    ledger,
    risks,
    shares,
)
from api.tests.test_xva import AS_OF, store  # noqa: F401 — fixture

K = 0.045


def _script_swap(rate: float = K):
    """The library's SOFR payer swap, five years, booked on the valuation
    date: its first date falls on the Monday after (2026-10-05)."""
    return ps.book("interest-rate-swap", {"fixed_rate": rate}, AS_OF)


def _forward() -> RateFxSpec:
    return RateFxSpec(
        product="fx_forward",
        currency="EUR",
        notional=9_000_000.0,
        payer=True,
        start=AS_OF,
        maturity=add_years(AS_OF, 2),
        fixed_rate=1.20,
    )


def test_a_rates_script_of_the_ledger_is_valued_by_regression():
    script = _script_swap()
    body = ledger(_pf(script))
    (trade,) = body["trades"]
    assert trade["kind"] == "script"
    # Each period is fixed at its reset and paid at its end (#803).
    assert "fixing = 1 / df(" in trade["script"]
    assert body["pilot_paths"] > 0
    assert not any("left out" in w for w in body["warnings"])
    # A script has no supervisory description: the internal model's EAD.
    assert body["capital"]["method"] == "internal_model"
    # Today it is the swap booked as a rate trade on the same dates (the
    # script's ACT/365F against the engine's whole years: a few basis points).
    native = ledger(_pf(_swap(K, years=5, start=script.start)))
    assert body["value_today"] == pytest.approx(native["value_today"], rel=0.01)
    assert body["adjustments"]["cva"]["value"] < 0


def test_a_rates_script_nets_with_the_swaps_of_its_netting_set():
    script = _script_swap()
    receiver = _swap(K, years=5, start=script.start, payer=False)
    alone = ledger(_pf(script))
    both = ledger(_pf(script, receiver))
    assert [t["kind"] for t in both["trades"]] == ["script", "swap"]
    # The receiver swap takes back most of the payer script's value.
    assert abs(both["value_today"]) < 0.05 * abs(alone["value_today"])
    assert both["exposure"]["epe"] < alone["exposure"]["epe"]


def test_next_to_a_second_currency_the_script_is_left_out_and_said():
    body = ledger(_pf(_script_swap(), _forward()))
    assert [t["kind"] for t in body["trades"]] == ["fx_forward"]
    assert any(
        "a Bermudan swaption or a script" in w
        and "second currency" in w
        and "Left out" in w
        for w in body["warnings"]
    )


def test_next_to_a_share_the_script_is_left_out_and_said():
    body = ledger(_pf(_script_swap(), _option(100.0)))
    assert [t["kind"] for t in body["trades"]] == ["equity_option"]
    assert any("a share" in w and "Left out" in w for w in body["warnings"])


def test_next_to_a_second_currency_a_bermudan_is_left_out_too():
    bermudan = RateFxSpec(
        product="bermudan",
        currency="USD",
        notional=10_000_000.0,
        payer=True,
        start=add_years(AS_OF, 1),
        maturity=add_years(AS_OF, 10),
        fixed_rate=0.048,
    )
    body = ledger(_pf(bermudan, _forward()))
    assert [t["kind"] for t in body["trades"]] == ["fx_forward"]
    assert any("a Bermudan swaption or a script" in w for w in body["warnings"])


def test_a_script_is_left_out_of_the_sensitivities_and_said():
    swap = _swap(0.047)
    alone = risks(_pf(swap)).json()
    mixed = risks(_pf(swap, _script_swap())).json()
    for key in ("adjustments", "swap_rates", "swaption_vols", "sa_cva"):
        assert mixed[key] == alone[key], key
    assert any(
        "a script" in w and "Left out of these sensitivities" in w
        for w in mixed["warnings"]
    )
    # Alone, there is nothing to differentiate.
    r = risks(_pf(_script_swap()))
    assert r.status_code == 422 and "not differentiated" in r.text
