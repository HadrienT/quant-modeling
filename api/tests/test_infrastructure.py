"""GET /api/site/infrastructure (issue #404): the datasets behind the site and
the live aggregates it is safe to show publicly. Every figure comes from a
query (here a fake store), degrades to None when its source is down, and the
payload carries no ticker, user, IP, hostname, port or credential."""

from __future__ import annotations

import json
import os
import re
from datetime import date

os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

import pytest
from fastapi.testclient import TestClient

from api.app import db, infrastructure
from api.app.audit import store as audit_store
from api.app.main import app

TABLES = {d.table: 1000 + i for i, d in enumerate(infrastructure.DATASETS)}


class FakeAudit:
    def count_events(self, event_type):
        assert event_type == "pricing.valuation"
        return 4321


@pytest.fixture
def client(monkeypatch):
    infrastructure.clear_cache()
    monkeypatch.setattr(db, "table_statistics", lambda schemas: dict(TABLES))
    monkeypatch.setattr(db, "table_last_date", lambda t, c: date(2026, 11, 30))
    monkeypatch.setattr(db, "registry_tickers", lambda r: 11)
    monkeypatch.setattr(audit_store, "get_store", lambda: FakeAudit())
    import quantmodeling as qm

    monkeypatch.setattr(qm, "gpu_devices", lambda: ["Tesla V100-PCIE-16GB"] * 2)
    yield TestClient(app)
    infrastructure.clear_cache()


def test_every_dataset_with_its_live_figures(client):
    body = client.get("/api/site/infrastructure").json()
    assert len(body["datasets"]) == len(infrastructure.DATASETS)
    iv = next(d for d in body["datasets"] if d["source"] == "options-chain-iv")
    assert iv["dag"] == "ingest_options_chain_iv"
    assert iv["table"] == "options.chain_iv" and iv["tickers"] == 11
    assert iv["last_date"] == "2026-11-30" and iv["rows_estimate"] > 0
    assert body["audited_valuations"] == 4321
    assert body["gpus"] == 2 and body["gpu_name"] == "Tesla V100-PCIE-16GB"
    assert body["undescribed"] == []


def test_a_table_no_dataset_describes_is_reported(client, monkeypatch):
    monkeypatch.setattr(
        db, "table_statistics", lambda s: {**TABLES, "prices.new_source": 5}
    )
    body = client.get("/api/site/infrastructure").json()
    assert body["undescribed"] == ["prices.new_source"]


def test_figures_degrade_to_none_when_their_source_is_down(client, monkeypatch):
    def down(*args):
        raise db.StoreUnavailable("down")

    class DownAudit:
        def count_events(self, t):
            raise audit_store.AuditStoreUnavailable("down")

    monkeypatch.setattr(db, "table_statistics", down)
    monkeypatch.setattr(audit_store, "get_store", lambda: DownAudit())
    import quantmodeling as qm

    monkeypatch.setattr(qm, "gpu_devices", down)
    r = client.get("/api/site/infrastructure")
    assert r.status_code == 200
    body = r.json()
    assert all(
        d["last_date"] is None and d["rows_estimate"] is None and d["tickers"] is None
        for d in body["datasets"]
    )
    assert body["audited_valuations"] is None and body["gpus"] is None
    # The description itself never depends on the store.
    assert len(body["datasets"]) == len(infrastructure.DATASETS)


def test_a_figure_that_fails_alone_leaves_the_others(client, monkeypatch):
    def no_date(table, column):
        if table == "prices.splits":
            raise db.StoreUnavailable("timeout")
        return date(2026, 11, 30)

    monkeypatch.setattr(db, "table_last_date", no_date)
    body = client.get("/api/site/infrastructure").json()
    by = {d["source"]: d for d in body["datasets"]}
    assert by["equity-splits"]["last_date"] is None
    assert by["sp500-prices"]["last_date"] == "2026-11-30"


def test_the_payload_exposes_no_personal_or_internal_data(client, monkeypatch):
    monkeypatch.setenv("PGHOST", "data-ingest-postgres")
    monkeypatch.setenv("PGPASSWORD", "s3cret-pw")
    text = client.get("/api/site/infrastructure").text
    body = json.loads(text)
    for forbidden in ("data-ingest-postgres", "s3cret-pw", "qm-audit", "5432", "SPY"):
        assert forbidden not in text
    assert not re.search(r"\b\d{1,3}(\.\d{1,3}){3}\b", text)  # no IP address
    assert not re.search(r"@[a-z0-9.-]+\.[a-z]{2,}", text)  # no e-mail
    # Aggregates only: counts and dates, never a list of tickers or users.
    for d in body["datasets"]:
        assert isinstance(d["tickers"], (int, type(None)))


def test_the_live_read_is_cached(client, monkeypatch):
    calls = []
    monkeypatch.setattr(
        db, "table_statistics", lambda s: calls.append(1) or dict(TABLES)
    )
    client.get("/api/site/infrastructure")
    client.get("/api/site/infrastructure")
    assert len(calls) == 1


def test_every_described_table_is_in_a_market_data_schema():
    for d in infrastructure.DATASETS:
        assert d.table.split(".")[0] in infrastructure.SCHEMAS
        assert re.fullmatch(r"[a-z0-9-]+", d.source)
        assert all(":" in c for c in d.consumers), d.source  # "Page: detail"
