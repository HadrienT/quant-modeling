"""The privacy page and the account export against the code (issue #835).

The texts promised less than the platform keeps: 12 months where a month
holding a trading event stays 60, no mention of the backtests, and "no link"
from the trial ledger to a deleted account. What this repository can check of
them is checked here; quant-platform's side (its `AUDIT_RETENTION_MONTHS` of 12
and the 60 months of `trading.%` in its migration `0007_retention_policy.sql`,
read on 2026-12-23) is only restated.

Run from the repo root:  pytest api/tests/test_privacy_claims.py
"""

from __future__ import annotations

import os
import re
from pathlib import Path

os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

import pytest

from api.app import account
from api.app.audit import sinks
from api.app.logging_utils import LOG_RETENTION_DAYS

LEGAL = Path(__file__).resolve().parents[2] / "web/src/features/legal"

#: Each type of audit event, as the privacy page names it. A new type fails
#: `test_every_audit_event_is_named` until the page says it is recorded.
NAMED = {
    "auth.": "sign-ins (successful or not), account creation and deletion",
    "http.access": "each request to the API",
    "pricing.valuation": "each pricing",
    "xva.valuation": "each xVA run (with the trades of the portfolio it is run on)",
    "frtb.capital": "each market risk capital",
    "backtest.run": "each backtest (with its script)",
    "assistant.chat": "a line for each assistant conversation",
    "data.fallback": "missing market data",
    "admin.site_pages": "changes made by an administrator",
    "backtest.trial": "each entry of the trial ledger: its fingerprint, its date, whether the run failed and, when it did not, its research family (without your username, but the record of that backtest holds both)",
    "backtest.promotion": "each request to promote a strategy, with its research family and the verdict",
}


def _rows() -> dict[str, dict[str, str]]:
    """The rows of the page's table, by the first words of their first cell."""
    text = (LEGAL / "ProcessingTable.tsx").read_text()
    found = re.findall(r'^\t\t(what|why|basis|kept): "(.*)",$', text, re.M)
    assert len(found) % 4 == 0
    rows = [dict(found[i : i + 4]) for i in range(0, len(found), 4)]
    return {re.split(r"[:,]", row["what"])[0]: row for row in rows}


def test_every_audit_event_is_named():
    assert NAMED.keys() == sinks._TOPIC_BY_TYPE.keys() | {"auth."}
    what = _rows()["Audit trail"]["what"]
    for event, words in NAMED.items():
        assert words in what, event


@pytest.mark.parametrize(
    "text",
    [
        pytest.param(lambda: _rows()["Audit trail"]["kept"], id="page"),
        pytest.param(lambda: " ".join(account._NOT_INCLUDED), id="export"),
    ],
)
def test_the_audit_trail_is_said_to_last_up_to_60_months(text):
    said = text()
    assert "12 months after the month ends" in said
    assert "60 months" in said and "paper-trading" in said


def test_a_month_with_a_trading_record_is_said_to_be_kept_whole():
    kept = _rows()["Audit trail"]["kept"]
    assert "a month that holds one is kept whole for 60 months" in kept


def test_a_failed_sign_in_is_said_to_hold_the_username():
    """`auth.login_failed` records the name typed, with nobody signed in."""
    what = _rows()["Audit trail"]["what"]
    assert "holds the username typed, even when it fails" in what
    assert "Each entry holds your username" not in what


def test_the_free_text_of_a_family_is_said_to_stay():
    """`forget_owner` deletes the key, not the `families` rows."""
    kept = _rows()["Research families you open for backtests"]["kept"]
    assert "names and questions of your families" in kept


def test_the_ledger_s_link_to_a_deleted_account_is_stated():
    """`backtest.run` holds the username, the family and the rows together."""
    kept = _rows()["Research families you open for backtests"]["kept"]
    assert "One link remains" in kept and "any link" not in kept
    assert "also after the account is deleted" in " ".join(account._NOT_INCLUDED)


def test_the_logs_last_what_the_page_says():
    kept = _rows()["Web server logs"]["kept"]
    assert kept.startswith(f"{LOG_RETENTION_DAYS} days.")
    assert any(
        f"logs ({LOG_RETENTION_DAYS} days)" in line for line in account._NOT_INCLUDED
    )


def test_the_assistants_provider_is_named():
    """`assistant/llm.py` sends the conversation to the Anthropic API."""
    row = _rows()["Messages to the scripting and strategy assistants"]
    assert "sent to Anthropic" in row["kept"]
    assert "same server" not in row["kept"]
    assert "Anthropic" in (LEGAL / "PrivacyPage.tsx").read_text()


def test_the_backups_last_what_the_page_says():
    """What a user deletes stays in the archives of `scripts/backup_data.sh`."""
    script = (LEGAL.parents[3] / "scripts" / "backup_data.sh").read_text()
    days = re.search(r"QM_BACKUP_KEEP_DAYS:-(\d+)", script)[1]
    said = f"in the nightly backups, normally for up to {days} days"
    rows = _rows()
    assert said in rows["Account"]["kept"]
    assert said in rows["Portfolios saved to your account"]["kept"]
    page = " ".join((LEGAL / "PrivacyPage.tsx").read_text().split())
    assert said in page
