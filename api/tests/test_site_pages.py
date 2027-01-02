"""The pages an administrator hides from visitors (`site_pages.py`)."""

from __future__ import annotations

import os
import re
from pathlib import Path

os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

import pytest  # noqa: E402
from fastapi.testclient import TestClient  # noqa: E402

from api.app import auth, site_pages  # noqa: E402
from api.app.audit.sinks import (  # noqa: E402
    InMemorySink,
    reset_sink_for_testing,
    set_sink_for_testing,
)
from api.app.main import app  # noqa: E402

PAGES_TS = Path(__file__).resolve().parents[2] / "web/src/shared/config/pages.ts"


@pytest.fixture
def sink():
    s = InMemorySink()
    set_sink_for_testing(s)
    yield s
    reset_sink_for_testing()


@pytest.fixture
def client(sink, monkeypatch):
    monkeypatch.setenv("QM_ADMIN_USERS", "boss")
    return TestClient(app)


def _bearer(username: str) -> dict:
    """A token is only honoured for an account that exists: create it."""
    users = auth._load_users()
    users[username] = auth.UserRecord(username=username, hashed_password="")
    auth._save_users(users)
    return {"Authorization": f"Bearer {auth._create_token(username)}"}


def test_the_hideable_pages_are_the_navigation_of_the_front():
    paths = re.findall(r'path:\s*"([^"]+)"', PAGES_TS.read_text())
    assert tuple(paths) == site_pages.HIDEABLE_PAGES


def test_only_the_pages_not_opened_yet_are_hidden_at_first(client):
    r = client.get("/api/site/pages")
    assert r.status_code == 200 and r.json() == {"hidden": ["/frtb", "/desk"]}


def test_a_page_delivered_after_the_last_change_is_hidden_until_shown(client):
    """The list saved before the page existed says nothing of it: the page
    stays hidden, and what the administrator had chosen is kept."""
    site_pages.get_storage().write_json(
        "site/pages", {"hidden": ["/xva"], "updated_at": None, "updated_by": "boss"}
    )
    assert client.get("/api/site/pages").json() == {
        "hidden": ["/xva", "/frtb", "/desk"]
    }
    headers = _bearer("boss")
    # Another page is shown again: this one, still in the list, stays hidden.
    still = {"hidden": ["/frtb", "/desk"]}
    client.put("/api/admin/pages", json=still, headers=headers)
    assert client.get("/api/site/pages").json() == still
    # A panel opened before the page was delivered does not know it.
    site_pages.get_storage().write_json("site/pages", {"hidden": ["/xva"]})
    old = {"hidden": ["/about"]}
    r = client.put("/api/admin/pages", json=old, headers=headers)
    assert r.json()["hidden"] == ["/frtb", "/desk", "/about"]
    shown = {"hidden": [], "known": list(site_pages.HIDEABLE_PAGES)}
    r = client.put("/api/admin/pages", json=shown, headers=headers)
    assert set(r.json()) == {"hidden", "updated_at", "updated_by"}
    assert client.get("/api/site/pages").json() == {"hidden": []}


def test_only_an_administrator_changes_the_pages(client):
    body = {"hidden": ["/xva"]}
    assert client.put("/api/admin/pages", json=body).status_code == 401
    r = client.put("/api/admin/pages", json=body, headers=_bearer("someone"))
    assert r.status_code == 403
    assert client.get("/api/admin/pages", headers=_bearer("someone")).status_code == 403
    assert client.get("/api/site/pages").json() == {"hidden": ["/frtb", "/desk"]}


def test_an_admin_hides_pages_and_every_visitor_sees_it(client, sink):
    known = {"known": list(site_pages.HIDEABLE_PAGES)}
    r = client.put(
        "/api/admin/pages",
        json={**known, "hidden": ["/xva", "/price", "/xva"]},
        headers=_bearer("boss"),
    )
    assert r.status_code == 200
    # navigation order, no duplicate, and who did it
    assert r.json()["hidden"] == ["/price", "/xva"]
    assert r.json()["updated_by"] == "boss"
    assert client.get("/api/site/pages").json() == {"hidden": ["/price", "/xva"]}
    events = [e for e in sink.events if e.type == "admin.site_pages"]
    assert len(events) == 1
    assert events[0].payload == {"hidden": ["/price", "/xva"]}
    assert events[0].username == "boss"

    client.put(
        "/api/admin/pages", json={**known, "hidden": []}, headers=_bearer("boss")
    )
    assert client.get("/api/site/pages").json() == {"hidden": []}


def test_an_unknown_page_is_refused(client):
    r = client.put(
        "/api/admin/pages",
        json={"hidden": ["/profile", "/nope"]},
        headers=_bearer("boss"),
    )
    assert r.status_code == 422 and "/nope" in r.json()["message"]
    assert client.get("/api/site/pages").json() == {"hidden": ["/frtb", "/desk"]}


def test_me_says_who_is_an_administrator(client):
    assert client.get("/api/auth/me", headers=_bearer("boss")).json()["is_admin"]
    me = client.get("/api/auth/me", headers=_bearer("someone")).json()
    assert me["is_admin"] is False
