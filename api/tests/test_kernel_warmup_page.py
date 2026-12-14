"""Issues #403 and #560: after a deployment, every product of the Pricing
page, at its default inputs and under each model the page offers, runs on a
kernel the image was built with. No GPU here: the page's requests
(page_requests.json, written from the page's own request builder and checked
by web/src/features/pricing/pageRequests.test.ts) are compared with the
known set the image's build compiles (kernel_warmup._library_seeds), which
needs no market: a kernel depends on the product, the model and the
library's build, the market's numbers and its forward curve's pillars being
data (#560)."""

import json

import pytest

import quantmodeling as qm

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


def _gpu_runs(r) -> bool:
    """Whether pricing_service sends a page request to the GPU anywhere."""
    req = ScriptedProductRequest.model_validate(r["body"])
    t = product_templates.get(r["product"])
    if t.market == "rates" or "exercise(" in t.script or "call(" in t.script:
        return False  # Hull-White on the curve, Longstaff-Schwartz: the CPU
    models = (
        (kernel_warmup.AUTO_MODELS if t.underlyings == 1 else ("black_scholes",))
        if req.model == "auto"
        else (req.model,)
    )
    return any(pricing_service._device(req, m) != "cpu" for m in models)


def test_the_known_set_covers_every_page_request_the_gpu_runs():
    # Each request of the page that reaches the GPU -- under the models
    # `auto` picks for it on a market with a smile -- has its product and
    # model among the runs the image's build compiles.
    seeded = {
        tuple(label.split()[1:3]) for label, _ in kernel_warmup._library_seeds(qm)
    }
    gpu = [r for r in REQUESTS if _gpu_runs(r)]
    assert gpu
    for r in gpu:
        t = product_templates.get(r["product"])
        models = (
            (kernel_warmup.AUTO_MODELS if t.underlyings == 1 else ("black_scholes",))
            if r["model"] == "auto"
            else (r["model"],)
        )
        for m in models:
            req = ScriptedProductRequest.model_validate(r["body"])
            if pricing_service._device(req, m) == "cpu":
                continue
            assert (r["product"], m) in seeded, (r["product"], m)


def test_the_known_set_steps_on_a_forward_curve_as_the_market_does(monkeypatch):
    # Production prices a product on one underlying on the market's forward
    # curve (QM_OPTION_DATA=chain_iv, pricing_service.CURVE_MODELS): its
    # kernels are the curve's, so the seeds carry one. Several underlyings
    # keep the flat carry.
    calls = []
    monkeypatch.setattr(
        qm, "price_script", lambda *a, **kw: calls.append(kw) or {"npv": 0.0}
    )
    for _, price in kernel_warmup._library_seeds(qm):
        price()
    single = [kw for kw in calls if "spots" not in kw]
    assert single and all(len(kw["forward_times"]) > 3 for kw in single)
    assert all("forward_times" not in kw for kw in calls if "spots" in kw)
    calls.clear()
    for _, price in kernel_warmup._library_seeds(qm, curve=False):
        price()
    assert all("forward_times" not in kw for kw in calls)
