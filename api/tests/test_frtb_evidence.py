"""The FRTB page says how its figures were checked (api/app/frtb_evidence.py):
its counts are those the comparisons themselves assert, so that the page cannot
keep an old one."""

import frtb_eba_trades as eba
import pytest
import test_frtb_default_risk as default_risk
import test_frtb_eba as aggregation
import test_frtb_trades as trades

from api.app import frtb_capital
from api.app.frtb_evidence import (
    AGGREGATION,
    DEFAULT_RISK,
    EVIDENCE,
    TRADES,
    UNEXPLAINED,
)


def test_the_counts_are_those_of_the_comparisons():
    rows = len(aggregation.DATA["rows"])
    assert AGGREGATION == (rows - len(aggregation.GAPS), rows)
    compared = len(trades.SBM)
    assert TRADES == (compared - len(trades.GAPS[("local", "own")]), compared)
    agree, shown = DEFAULT_RISK
    assert shown - agree == len(default_risk.GAPS)


def test_the_number_of_default_charges_compared():
    if not eba.LOCAL_FILE.exists():
        pytest.skip(f"{eba.LOCAL_FILE.name} is not there: closing prices of shares")
    eba.use_local_data(True)
    try:
        assert len(default_risk.compared()) == DEFAULT_RISK[1]
    finally:
        eba.use_local_data(False)


def test_the_gaps_without_a_cause_are_the_ones_named():
    gaps = trades.GAPS[("local", "own")]
    without = [p for p in gaps if "not explained" in trades.CAUSES[p].lower()]
    assert sorted(without) == list(UNEXPLAINED)


def test_every_text_says_where_it_is_and_what_it_was_held_against():
    assert [t.rules for t in EVIDENCE.texts] == list(frtb_capital.RULES)
    # The authority's exercise is under the EU text: no other is compared.
    assert [t.rules for t in EVIDENCE.texts if t.compared] == ["EU", "EU_RELIEF"]
    links = [t.url for t in EVIDENCE.texts] + [c.url for c in EVIDENCE.checks]
    assert all(link.startswith("https://") for link in links)
