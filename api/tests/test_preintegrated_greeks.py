"""The library's greeks by analytic preintegration (issue #747, WP 26 § #747):
`# greeks-preintegrated:` in a product's header takes them, model by model,
from a run that integrates its thresholds instead of smoothing them. Ten
products have it: each changes the figures the site shows for it, which the
maintainer decided on the table of WP 26. The native module prices for real, on the synthetic
surface of test_script_model_choice."""

import dataclasses
import re
from datetime import timedelta

import pytest
import quantmodeling as qm

from app import kernel_warmup, pricing_service, product_templates
from app.schemas import ScriptedProductRequest

from test_script_model_choice import SNAP, store  # noqa: F401 (fixture)

NOTE = "integrates the thresholds"


def _price(product: str, model: str, **kw):
    base = dict(
        product=product,
        model=model,
        ticker="TEST",
        rate=0.03,
        valuation_date=SNAP,
        n_paths=4000,
        seed=3,
        device="cpu",
        greeks_method="aad",
        maturity=0.5,
    )
    return pricing_service.price_scripted_product(
        ScriptedProductRequest(**{**base, **kw})
    )


def _turn_on(monkeypatch, slug: str, *models: str):
    known = dict(product_templates.templates())
    known[slug] = dataclasses.replace(known[slug], preintegrated_models=models)
    monkeypatch.setattr(product_templates, "templates", lambda: known)


def _turn_off(monkeypatch):
    known = {
        slug: dataclasses.replace(t, preintegrated_models=())
        for slug, t in product_templates.templates().items()
    }
    monkeypatch.setattr(product_templates, "templates", lambda: known)


def test_the_products_that_have_it_on():
    # the maintainer's choice of 2026-12-29: another one is another decision
    knock_outs = (
        "up-and-out-call",
        "double-barrier-call",
        "double-no-touch",
        "shark-fin",
    )
    heston = (
        "digital-call",
        "digital-put",
        "bonus-certificate",
        "down-and-in-put",
        "phoenix-autocall",
        "athena-autocall",
    )
    assert {
        slug: t.preintegrated_models
        for slug, t in product_templates.templates().items()
        if t.preintegrated_models
    } == {
        **{slug: ("heston", "slv") for slug in knock_outs},
        **{slug: ("heston",) for slug in heston},
    }


@pytest.mark.parametrize(
    "product, model",
    [
        (slug, model)
        for slug, t in product_templates.templates().items()
        for model in t.preintegrated_models
    ],
)
def test_the_engine_takes_what_the_library_turns_on(
    store, product, model  # noqa: F811
):
    # a refusal is silent (the term sheet is smoothed): not on the page's own
    r = _price(product, model, maturity=None, n_paths=1024)
    assert NOTE in r.diagnostics
    assert "smoothed" not in r.diagnostics
    assert r.greeks.delta is not None and r.risks


# One product per route of the greeks run: last-step, knock-out,
# knock-out-separate, separate.
@pytest.mark.parametrize(
    "product, model, maturity",
    [
        ("digital-call", "heston", 0.5),
        ("digital-call", "slv", 0.5),
        ("up-and-out-call", "slv", 0.5),
        ("phoenix-autocall", "heston", 0.5),
        # At half a year its 5 % width alone is worth a quarter of the delta
        # (1.54 smoothed, 1.98 +- 0.07 here, 2.08 +- 0.04 by bumping the price).
        ("athena-autocall", "slv", 2.0),
    ],
)
def test_on_it_changes_the_greeks_and_not_the_price(
    store, monkeypatch, product, model, maturity  # noqa: F811
):
    _turn_off(monkeypatch)
    before = _price(product, model, maturity=maturity)
    assert NOTE not in before.diagnostics
    _turn_on(monkeypatch, product, model)
    after = _price(product, model, maturity=maturity)
    assert NOTE in after.diagnostics
    assert (after.npv, after.mc_std_error) == (before.npv, before.mc_std_error)
    a, b = after.greeks, before.greeks
    assert a.delta_std_error < b.delta_std_error
    assert [r.label for r in after.risks] == [r.label for r in before.risks]
    # the smoothing width's own bias stays under a few of these errors
    error = (a.delta_std_error**2 + b.delta_std_error**2) ** 0.5
    assert abs(a.delta - b.delta) < 4 * error
    codes = {w.code for w in after.warnings}
    assert not codes & {"greeks_hard_threshold", "last_step_digital_greeks_withheld"}


def test_another_model_keeps_its_own_greeks(store, monkeypatch):  # noqa: F811
    before = _price("digital-call", "local_vol")
    _turn_on(monkeypatch, "digital-call", "heston", "slv")
    after = _price("digital-call", "local_vol")
    assert after.greeks == before.greeks


def test_a_product_the_engine_refuses_is_smoothed_as_before(
    store, monkeypatch  # noqa: F811
):
    # one-touch: a comparison on each of its dates, more roots than it takes
    before = _price("one-touch", "slv")
    _turn_on(monkeypatch, "one-touch", "slv")
    after = _price("one-touch", "slv")
    assert after.greeks == before.greeks and after.risks == before.risks
    assert NOTE not in after.diagnostics


@pytest.mark.parametrize(
    "product, model",
    [("up-and-out-call", "heston"), ("up-and-out-call", "slv")]
    + [(p, "heston") for p in ("digital-call", "athena-autocall")],
)
def test_a_product_that_starts_later_is_smoothed(store, product, model):  # noqa: F811
    # its levels are not known today: the engine refuses to integrate them
    r = _price(product, model, start=SNAP + timedelta(days=30))
    assert NOTE not in r.diagnostics and "smoothed at" in r.diagnostics
    assert r.greeks.delta is not None


def test_a_run_that_fails_is_smoothed_and_says_so(store, monkeypatch):  # noqa: F811
    _turn_off(monkeypatch)
    before = _price("digital-call", "heston")
    _turn_on(monkeypatch, "digital-call", "heston")
    real = qm.price_script

    def failing(*args, **kw):
        if kw.get("preintegration"):
            raise qm.InvalidInput("GPU: no kernel")
        return real(*args, **kw)

    monkeypatch.setattr(qm, "price_script", failing)
    after = _price("digital-call", "heston")
    assert after.greeks == before.greeks
    assert "could not be integrated (GPU: no kernel)" in after.diagnostics


DIGITAL = "2027-01-01\n    if spot() > 100 then pays 1 endIf\n"


def _native(script=DIGITAL, model="heston", **kw):
    return qm.price_script(
        script,
        100.0,
        0.03,
        0.01,
        0.2,
        "2026-01-01",
        model=model,
        heston=dict(v0=0.04, kappa=2.0, theta=0.04, xi=0.5, rho=-0.7),
        n_paths=4096,
        steps_per_year=52,
        **{"greeks_method": "aad", "preintegration": True, **kw},
    )


def test_the_binding_refuses_what_it_does_not_integrate():
    delta = _native()["greeks"]
    assert delta["delta"] > 10 * delta["delta_std_error"]
    with pytest.raises(qm.PreintegrationRefused, match="fuzzy"):
        _native(fuzzy=True)
    with pytest.raises(qm.PreintegrationRefused, match="roots a path"):
        _native(
            "schedule(2026-01-08, 2026-12-31, 1W, US, F)\n" + DIGITAL[10:] + DIGITAL
        )
    with pytest.raises(qm.InvalidInput, match="adjoint"):
        _native(greeks_method="none")


@pytest.mark.parametrize(
    "header, slug",
    [
        ("local_vol", "digital-call"),  # not a model it applies to
        ("slv", "reverse-convertible"),  # greeks: joint, no second run
        ("slv", "worst-of-autocall"),  # several underlyings
    ],
)
def test_the_header_is_checked(header, slug):
    text = (product_templates.LIBRARY / f"{slug}.qms").read_text(encoding="utf-8")
    text = re.sub(r"# greeks-preintegrated: .*\n", "", text)
    tagged = text.replace(
        "\n# greeks: ", f"\n# greeks-preintegrated: {header}\n# greeks: ", 1
    )
    assert tagged != text
    with pytest.raises(ValueError, match="greeks-preintegrated"):
        product_templates.parse(slug, tagged)


def test_the_warm_up_builds_the_kernels_of_what_is_on(monkeypatch):
    def seeds():
        return [
            (label, price)
            for label, price in kernel_warmup._library_seeds(qm, SNAP)
            if "preintegrated" in label
        ]

    assert {label.split(" preintegrated")[0] for label, _ in seeds()} == {
        f"library {slug} {model} aad"
        for slug, t in product_templates.templates().items()
        for model in t.preintegrated_models
    }
    _turn_off(monkeypatch)
    assert not seeds()
    # a product of one script, and one the page prices as parts under Heston
    _turn_on(monkeypatch, "digital-call", "slv")
    _turn_on(monkeypatch, "shark-fin", "heston")
    # what the seeds run, on the CPU and on few paths: refused, they raise
    real = qm.price_script
    ran = []

    def small(*args, **kw):
        kw.update(n_paths=256, device="cpu", second_order=False)
        ran.append(real(*args, **kw)["diagnostics"])

    monkeypatch.setattr(qm, "price_script", small)
    on = seeds()
    for _, price in on:
        price()
    assert {label.split(" preintegrated")[0] for label, _ in on} == {
        "library digital-call slv aad",
        "library shark-fin heston aad",
    }
    assert ran and all("preintegration" in d for d in ran)


@pytest.mark.parametrize("product", ["shark-fin", "bonus-certificate"])
def test_a_product_priced_as_parts(store, monkeypatch, product):  # noqa: F811
    _turn_off(monkeypatch)
    before = _price(product, "heston")
    _turn_on(monkeypatch, product, "heston")
    after = _price(product, "heston")
    assert (after.npv, after.mc_std_error) == (before.npv, before.mc_std_error)
    assert after.greeks.delta_std_error < before.greeks.delta_std_error
    error = (after.greeks.delta_std_error**2 + before.greeks.delta_std_error**2) ** 0.5
    assert abs(after.greeks.delta - before.greeks.delta) < 4 * error
