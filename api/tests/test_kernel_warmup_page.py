"""Issue #403: after a deployment, every product of the Pricing page, at its
default inputs and under each model the page offers, runs on a kernel the
warm-up already compiled. No GPU here: the warm-up's requests are compared
with the page's (page_requests.json, written from the page's own request
builder and checked by web/src/features/pricing/pageRequests.test.ts), and
the warm-up is checked to price them through the page's code path -- the
one that reads the market's layout (WP 32's forward curve), so a layout
change is warmed without touching the warm-up."""

import json

import pytest

from app import kernel_warmup, pricing_service, product_templates
from app.schemas import ScriptedProductRequest

DEFAULT_PRODUCT, REQUESTS = kernel_warmup.page_requests()
#: Products the page lists without a pricing (scripted.ts UNAVAILABLE).
UNAVAILABLE = {"quanto-call"}


def test_every_library_product_the_page_prices_has_its_requests():
    # A product added to the library without regenerating the file fails
    # here (and the front-end test fails if the page changed).
    priced = {
        slug
        for slug, t in product_templates.templates().items()
        if t.market != "rates" and slug not in UNAVAILABLE
    }
    assert {r["product"] for r in REQUESTS} == priced


def test_every_model_the_page_offers_is_there():
    by_product = {}
    for r in REQUESTS:
        by_product.setdefault(r["product"], []).append(r["model"])
    for slug, models in by_product.items():
        n = product_templates.get(slug).underlyings
        expected = (
            ["auto", "black_scholes", "local_vol", "heston", "slv"]
            if n == 1
            else ["auto", "black_scholes"]
        )
        assert models == expected, slug


def test_each_request_is_one_the_api_accepts():
    for r in REQUESTS:
        req = ScriptedProductRequest.model_validate(r["body"])
        assert req.model == r["model"] and req.product == r["product"]
        assert req.greeks_method == "aad" and req.device == "auto"


def test_the_plan_covers_the_page_on_its_default_ticker_first():
    plan = kernel_warmup.page_plan(["SPY", "AAPL"])
    ranks = [rank for rank, _, _ in plan]
    assert ranks == sorted(ranks)
    # The page as it opens is the first request warmed.
    first = plan[0][2]
    assert first["product"] == DEFAULT_PRODUCT and first["model"] == "auto"
    assert first["ticker"] == "SPY"
    # Every request of the page, as the page sends it, is in ranks 0 and 1.
    early = [json.dumps(b, sort_keys=True) for rank, _, b in plan if rank < 2]
    for r in REQUESTS:
        assert json.dumps(r["body"], sort_keys=True) in early, r["product"]
    # Rank 2: the default model on the other tickers, one underlying only.
    other = [b for rank, _, b in plan if rank == 2]
    assert other and all(b["ticker"] == "AAPL" and b["model"] == "auto" for b in other)


def test_the_warm_up_prices_through_the_pages_code_path(monkeypatch):
    seen = []

    class Priced:
        diagnostics = "compiled script (NVRTC, compiled in 3000 ms)"

    def price(req):
        seen.append(req)
        return Priced()

    import quantmodeling as qm

    monkeypatch.setattr(qm, "gpu_devices", lambda: [0])
    monkeypatch.setattr(pricing_service, "price_scripted_product", price)
    done = kernel_warmup.warm_page((0, 1), ["SPY"])
    assert done["planned"] == len(REQUESTS) == done["ready"] == done["compiled"]
    assert not done["failed"]
    # Each request the page sends, validated as the router validates it.
    expected = [
        ScriptedProductRequest.model_validate(b).model_dump(mode="json")
        for rank, _, b in kernel_warmup.page_plan(["SPY"])
        if rank < 2
    ]
    assert [r.model_dump(mode="json") for r in seen] == expected
    assert seen[0].product == DEFAULT_PRODUCT and seen[0].ticker == "SPY"


def test_a_failing_request_is_reported_and_the_rest_still_warm(monkeypatch):
    import quantmodeling as qm

    def price(req):
        if req.model == "heston":
            raise ValueError("no calibration")
        return type("R", (), {"diagnostics": ""})()

    monkeypatch.setattr(qm, "gpu_devices", lambda: [0])
    monkeypatch.setattr(pricing_service, "price_scripted_product", price)
    done = kernel_warmup.warm_page((0, 1), ["SPY"])
    heston = sum(r["model"] == "heston" for r in REQUESTS)
    assert len(done["failed"]) == heston
    assert done["ready"] == len(REQUESTS) - heston and done["compiled"] == 0


def test_a_cpu_only_server_warms_nothing(monkeypatch):
    import quantmodeling as qm

    monkeypatch.setattr(qm, "gpu_devices", lambda: [])
    assert kernel_warmup.warm_page()["planned"] == 0


@pytest.mark.parametrize("option_data", ["chain_iv", "legacy"])
def test_the_tickers_are_the_default_then_those_with_a_chain(monkeypatch, option_data):
    from datetime import date

    from app import db

    monkeypatch.setenv("QM_OPTION_DATA", option_data)
    monkeypatch.setattr(db, "options_chain_iv_tickers", lambda since: ["AAPL", "SPY"])
    monkeypatch.setattr(db, "options_chain_tickers", lambda since: ["QQQ", "SPY"])
    tickers = kernel_warmup._page_tickers(date(2026, 12, 1))
    assert tickers == (["SPY", "AAPL"] if option_data == "chain_iv" else ["SPY", "QQQ"])
