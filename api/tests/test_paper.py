"""The paper portfolios of quant-trading (`paper.py`, issue #1075)."""

from __future__ import annotations

import json
import os

os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

import pytest  # noqa: E402
from fastapi.testclient import TestClient  # noqa: E402

from api.app import auth, paper  # noqa: E402
from api.app.main import app  # noqa: E402

# As quant-trading's `day/tracking.py` writes it: amounts are decimal strings.
FILE = {
    "format": "quant-trading.portfolios.v1",
    "written_at": "2027-01-05T14:55:00+00:00",
    "marked_at": "2027-01-05T14:55:00+00:00",
    "currency": "USD",
    "trading_stopped": False,
    "gaps": [],
    "by_hand": {},
    "portfolios": [
        {
            "name": "trend",
            "capital": "100000",
            "value": "100495.26",
            "day_start": "100200",
            "peak": "100600",
            "max_daily_loss": "1000",
            "max_drawdown": "3000",
            "positions": [
                {"contract": "FUT:X", "quantity": 2, "mark": "6000.25"},
                {"contract": "FUT:Y", "quantity": -1, "mark": None},
            ],
            "suspended": None,
            "backtest": {"checked_on": "2027-01-05", "gap": "none", "detail": "x"},
            "closes": [{"date": "2027-01-04", "value": "100200"}],
        }
    ],
}


@pytest.fixture
def client(monkeypatch, tmp_path):
    monkeypatch.setenv("QM_ADMIN_USERS", "boss")
    monkeypatch.setenv("QM_PAPER_FILE", str(tmp_path / "portfolios.json"))
    return TestClient(app)


def _bearer(username: str) -> dict:
    users = auth._load_users()
    users[username] = auth.UserRecord(username=username, hashed_password="")
    auth._save_users(users)
    return {"Authorization": f"Bearer {auth._create_token(username)}"}


def test_only_an_administrator_reads_the_portfolios(client):
    paper.path().write_text(json.dumps(FILE))
    assert client.get("/api/admin/paper").status_code == 401
    assert client.get("/api/admin/paper", headers=_bearer("visitor")).status_code == 403


def test_the_file_is_served_as_numbers(client):
    paper.path().write_text(json.dumps(FILE))
    r = client.get("/api/admin/paper", headers=_bearer("boss"))
    assert r.status_code == 200, r.text
    one = r.json()["portfolios"][0]
    assert one["value"] == 100495.26
    assert one["positions"][1]["mark"] is None


@pytest.mark.parametrize(
    ("text", "why"),
    [
        (None, "has written no portfolio yet"),
        ("{", "not the expected format"),
        (json.dumps({**FILE, "format": "other.v2"}), "format"),
        (json.dumps({k: v for k, v in FILE.items() if k != "gaps"}), "gaps"),
    ],
)
def test_a_file_that_says_nothing_is_an_error(client, text, why):
    if text is not None:
        paper.path().write_text(text)
    r = client.get("/api/admin/paper", headers=_bearer("boss"))
    assert r.status_code == 503 and why in r.json()["message"]
