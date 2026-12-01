"""Equity markets — `/market/markets`, `/market/tickers?market=`, and the
currency on `/market/prices/history`, with the database replaced by a fake."""

from __future__ import annotations

import os
from datetime import date

os.environ.setdefault("JWT_SECRET", "test-only-secret-not-for-deployment")

import pytest
from fastapi.testclient import TestClient

from api.app import db
from api.app.main import app
from api.app.routers import market_price_tape as tape

AS_OF = date(2026, 9, 24)
MEMBERS = {
    "CAC40": [
        db.MarketMember("^FCHI", "CAC 40", "index", "EUR"),
        db.MarketMember("MC.PA", "LVMH", "equity", "EUR"),
    ],
    "FTSE100": [
        db.MarketMember("^FTSE", "FTSE 100", "index", "GBP"),
        db.MarketMember("AZN.L", "AstraZeneca", "equity", "GBP"),
    ],
    "SP500": [db.MarketMember("AAPL", None, "equity", "USD")],
}


@pytest.fixture
def client(monkeypatch):
    monkeypatch.setattr(
        db,
        "equity_markets",
        lambda: [(m, len(v) - 1, AS_OF) for m, v in MEMBERS.items()],
    )
    monkeypatch.setattr(db, "market_members", lambda m: MEMBERS.get(m, []))
    monkeypatch.setattr(db, "sp500_tickers", lambda: ["AAPL"])
    monkeypatch.setattr(
        db,
        "price_history",
        lambda t, since: [(date(2026, 9, 23), 124.0), (AS_OF, 124.36)],
    )
    currencies = {"AZN.L": "GBP", "MC.PA": "EUR"}
    monkeypatch.setattr(db, "ticker_currency", lambda t: currencies.get(t))
    for cache in (tape._MARKETS_CACHE, tape._TICKERS_CACHE, tape._HISTORY_CACHE):
        monkeypatch.setattr(
            tape, _name_of(cache), type(cache)(max_size=16, ttl_seconds=60)
        )
    return TestClient(app)


def _name_of(cache) -> str:
    return next(k for k, v in vars(tape).items() if v is cache)


def test_markets_say_which_have_option_data(client):
    markets = {m["id"]: m for m in client.get("/market/markets").json()["markets"]}
    assert markets["SP500"]["has_options"] is True
    assert markets["CAC40"]["has_options"] is False
    assert "US listings only" in markets["FTSE100"]["note"]
    assert "pence" in markets["FTSE100"]["note"]
    assert markets["CAC40"]["currency"] == "EUR" and markets["CAC40"]["members"] == 1


def test_a_market_lists_its_index_first_with_names_and_currency(client):
    body = client.get("/market/tickers?market=CAC40").json()
    assert body["tickers"] == ["^FCHI", "MC.PA"]
    assert body["members"][0] == {
        "ticker": "^FCHI",
        "name": "CAC 40",
        "kind": "index",
        "currency": "EUR",
    }


def test_sp500_keeps_its_index_etfs(client):
    tickers = client.get("/market/tickers?market=SP500").json()["tickers"]
    assert "AAPL" in tickers and "SPY" in tickers


def test_the_market_less_list_is_unchanged(client):
    body = client.get("/market/tickers").json()
    assert body["members"] == [] and "AAPL" in body["tickers"]


def test_an_unknown_market_is_rejected(client):
    assert client.get("/market/tickers?market=MARS").status_code == 422


def test_history_carries_the_currency_never_converted(client):
    body = client.get("/market/prices/history?ticker=AZN.L&range=1M").json()
    assert body["currency"] == "GBP" and body["points"][-1]["close"] == 124.36
    # Outside the universe (an index ETF): a US listing.
    assert (
        client.get("/market/prices/history?ticker=SPY&range=1M").json()["currency"]
        == "USD"
    )


# ── ?with_options=true: what the Pricing page offers (issue #401) ────────────


@pytest.fixture
def option_client(client, monkeypatch):
    seen = {}

    def snapshot_tickers(since):
        seen["legacy"] = since
        return ["AAPL", "SPY", "^SPX"]

    def iv_tickers(since):
        seen["chain_iv"] = since
        return ["SPY", "QQQ"]

    monkeypatch.setattr(db, "options_chain_tickers", snapshot_tickers)
    monkeypatch.setattr(db, "options_chain_iv_tickers", iv_tickers)
    client.seen = seen
    return client


def test_legacy_source_offers_members_with_a_snapshot(option_client, monkeypatch):
    monkeypatch.setenv("QM_OPTION_DATA", "legacy")
    body = option_client.get("/market/tickers?market=SP500&with_options=true").json()
    # ^SPX has a chain but is no member (no stored close): left out; DIA and
    # QQQ have no snapshot under this source.
    assert body["tickers"] == ["AAPL", "SPY"]
    assert body["members"][1]["name"] == "SPY (index ETF)"
    assert set(option_client.seen) == {"legacy"}


def test_chain_iv_source_reads_its_own_registry(option_client, monkeypatch):
    monkeypatch.setenv("QM_OPTION_DATA", "chain_iv")
    body = option_client.get("/market/tickers?market=SP500&with_options=true").json()
    assert body["tickers"] == ["SPY", "QQQ"]
    assert set(option_client.seen) == {"chain_iv"}
    assert (date.today() - option_client.seen["chain_iv"]).days == 7


def test_the_sources_do_not_share_a_cache_entry(option_client, monkeypatch):
    url = "/market/tickers?market=SP500&with_options=true"
    monkeypatch.setenv("QM_OPTION_DATA", "legacy")
    assert "AAPL" in option_client.get(url).json()["tickers"]
    monkeypatch.setenv("QM_OPTION_DATA", "chain_iv")
    assert "AAPL" not in option_client.get(url).json()["tickers"]


def test_a_market_without_options_lists_nothing(option_client):
    body = option_client.get("/market/tickers?market=CAC40&with_options=true").json()
    assert body == {"tickers": [], "members": []}


def test_without_the_flag_every_member_stays(option_client):
    tickers = option_client.get("/market/tickers?market=SP500").json()["tickers"]
    assert {"AAPL", "SPY", "QQQ", "IWM", "DIA"} <= set(tickers)


def test_a_store_outage_is_a_503(option_client, monkeypatch):
    def down(since):
        raise db.StoreUnavailable("down")

    monkeypatch.setattr(db, "options_chain_tickers", down)
    monkeypatch.setenv("QM_OPTION_DATA", "legacy")
    r = option_client.get("/market/tickers?market=SP500&with_options=true")
    assert r.status_code == 503


def test_an_index_etf_the_universe_lists_is_not_repeated(client, monkeypatch):
    members = MEMBERS["SP500"] + [
        db.MarketMember("SPY", "SPDR S&P 500", "equity", "USD")
    ]
    monkeypatch.setattr(db, "market_members", lambda m: members)
    tickers = client.get("/market/tickers?market=SP500").json()["tickers"]
    assert tickers.count("SPY") == 1 and "QQQ" in tickers
