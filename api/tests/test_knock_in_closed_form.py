"""The knock-ins' closed-form route under Heston (#380): the down-and-in put
and the bonus certificate priced as a closed-form European part plus or
minus a knock-out by Monte Carlo, under Heston only.

Every comparison with a Monte Carlo allows z standard errors at the Student t
quantile of the run's Sobol batches (16 on the CPU): a standard error
estimated from B batches makes error / SE a t(B - 1), not a Gaussian
(L'Ecuyer and Lemieux, Recent Advances in Randomized Quasi-Monte Carlo
Methods, 2002, §3; measured on this engine in #494). z = 4 Gaussian
standard errors, two-sided, is the t(15) quantile 5.48 below.

The native module prices for real; the database is the synthetic surface of
test_script_model_choice, with a forward curve added so that the pillar
risks are compared too."""

import math

import pytest
from scipy.stats import norm, t as student

from app import market_snapshot, pricing_service, product_templates
from app.chain_iv import MarketCurve
from app.schemas import ScriptedProductRequest, ScriptRequest

from test_script_model_choice import SNAP, _market, store  # noqa: F401

BATCHES = 16
Z = float(student.ppf(1.0 - norm.sf(4.0), BATCHES - 1))

#: Feller holds (2 kappa theta = 0.096 > xi^2 = 0.0625), so the Monte Carlo
#: reports the variance-parameter risks the closed form must match too.
FELLER = {"v0": 0.04, "kappa": 1.2, "theta": 0.04, "xi": 0.25, "rho": -0.6}


@pytest.fixture
def curved(store, monkeypatch):  # noqa: F811
    """The synthetic surface on a forward curve: a dividend yield of 1 % and a
    rate of 3 % on four pillars."""
    times = (0.25, 0.5, 1.0, 2.0)
    m = _market()
    m.curve = MarketCurve(
        times,
        tuple(100.0 * math.exp(0.02 * t) for t in times),
        tuple(math.exp(-0.03 * t) for t in times),
        (),
    )
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a, **k: m)
    return m


def _product(product, model="heston", heston=FELLER, **kw):
    base = dict(
        product=product,
        model=model,
        ticker="TEST",
        rate=0.03,
        valuation_date=SNAP,
        n_paths=8192,
        seed=3,
        device="cpu",
        greeks_method="aad",
        maturity=0.5,
        **({"model_overrides": {"heston": heston}} if heston else {}),
    )
    return pricing_service.price_scripted_product(
        ScriptedProductRequest(**{**base, **kw})
    )


def _close(a, b, sa, sb, what):
    err = math.hypot(sa, sb)
    assert abs(a - b) <= Z * err + 1e-9 * (1 + abs(b)), (what, a, b, err)


def test_the_parts_run_under_heston_only(curved):
    assert product_templates.get("down-and-in-put").parts_models == ("heston",)
    under = _product("down-and-in-put")
    assert under.diagnostics.startswith("signed parts")
    assert "Heston closed form" in under.diagnostics
    for model in ("local_vol", "black_scholes"):
        other = _product("down-and-in-put", model=model, heston=None)
        assert not other.diagnostics.startswith("signed parts")


def _european(part, steps, seed):
    return pricing_service.price_script(
        ScriptRequest(
            script=part,
            model="heston",
            model_overrides={"heston": FELLER},
            ticker="TEST",
            rate=0.03,
            valuation_date=SNAP,
            n_paths=65536,
            seed=seed,
            device="cpu",
            greeks_method="aad",
            steps_per_year=steps,
        ),
        library=True,
        start_today=True,
    )


@pytest.mark.parametrize("product", ["down-and-in-put", "bonus-certificate"])
def test_the_closed_form_part_is_its_scripts_monte_carlo(curved, product):
    """The closed form against the Monte Carlo of the very script it stands
    for: the price and every risk, label by label (the pillars included).

    The Monte Carlo's risks come from an Euler run, weak order one: its bias
    halves with the step (measured here on v0: +0.18, +0.08, +0.004 at 126,
    252 and 504 steps a year), so the risks are compared after Richardson's
    extrapolation 2 R(h/2) - R(h) over 252 and 504 steps (Talay and Tubaro,
    Expansion of the global error for numerical schemes solving stochastic
    differential equations, Stoch. Anal. Appl. 8, 1990), its error that of
    two independent runs, sqrt(4 se(h/2)^2 + se(h)^2). The price is the QE
    run's, unbiased at the steps within its error."""
    r = _product(product)
    part = r.script.split("# part: ")[1].split("\n", 1)[1]
    assert product_templates.closed_form_of(part) is not None
    fine, coarse = _european(part, 504, 11), _european(part, 252, 12)
    closed = pricing_service._closed_form_part(
        part,
        {
            "model": "heston",
            "model_overrides": {"heston": FELLER},
            "ticker": "TEST",
            "rate": 0.03,
            "valuation_date": SNAP,
        },
        fine,
    )
    assert closed.mc_std_error == 0.0
    _close(closed.npv, fine.npv, 0.0, fine.mc_std_error, "price")
    labels = {e.label for e in fine.risks}
    assert {"spot", "rate", "div", "v0", "kappa", "theta", "xi", "rho"} <= labels
    assert any(lab.startswith("div_yield[") for lab in labels)
    for c, f, k in zip(closed.risks, fine.risks, coarse.risks):
        assert c.label == f.label == k.label
        extrapolated = 2.0 * f.value - k.value
        se = math.sqrt(4.0 * f.std_error**2 + k.std_error**2)
        _close(c.value, extrapolated, 0.0, se, c.label)


@pytest.mark.parametrize("product", ["down-and-in-put", "bonus-certificate"])
def test_the_parts_agree_with_the_hard_script(curved, product):
    """The new route and the hard script it replaces, one product: the
    price and every risk the two report."""
    new = _product(product)
    t = product_templates.get(product)
    old = pricing_service.price_script(
        ScriptRequest(
            script=product_templates.render(
                product, {}, SNAP, maturity=0.5, start=None
            ),
            model="heston",
            model_overrides={"heston": FELLER},
            ticker="TEST",
            rate=0.03,
            valuation_date=SNAP,
            n_paths=65536,
            seed=13,
            device="cpu",
            greeks_method="aad",
            fuzzy=True,
            # in units of the spot: the bare 0.003 % of it was a width almost
            # no path falls in, so the run missed the jumps (zero[1] of the
            # put -0.0087, -0.0120 +- 0.0003 by bumping the hard price, #747)
            default_eps=product_templates.width(t.eps, curved.spot),
        ),
        library=True,
        start_today=True,
    )
    _close(new.npv, old.npv, new.mc_std_error, old.mc_std_error, "price")
    _close(
        new.greeks.delta,
        old.greeks.delta,
        new.greeks.delta_std_error,
        old.greeks.delta_std_error,
        "delta",
    )
    assert [e.label for e in new.risks] == [e.label for e in old.risks]
    for a, b in zip(new.risks, old.risks):
        _close(a.value, b.value, a.std_error, b.std_error, a.label)


def test_in_plus_out_is_the_closed_form(curved):
    """The down-and-in put plus its knock-out part is the closed-form put,
    to rounding: the Monte Carlo's error is the knock-out's alone."""
    new = _product("down-and-in-put")
    cf, ko = new.diagnostics.split(" || ")[1:3]
    assert cf.startswith("part +: Heston closed form")
    assert ko.startswith("part -:")
    parts = product_templates.render_parts("down-and-in-put", {}, SNAP, maturity=0.5)
    (_, put), (_, out) = parts
    knock_out = pricing_service._knock_out_library(
        ScriptedProductRequest(
            product="down-and-in-put",
            model="heston",
            model_overrides={"heston": FELLER},
            ticker="TEST",
            rate=0.03,
            valuation_date=SNAP,
            n_paths=8192,
            seed=4,
            device="cpu",
            greeks_method="aad",
            maturity=0.5,
        ),
        product_templates.get("down-and-in-put"),
        out,
        {
            "model": "heston",
            "model_overrides": {"heston": FELLER},
            "ticker": "TEST",
            "rate": 0.03,
            "valuation_date": SNAP,
            "n_paths": 8192,
            "seed": 4,
            "device": "cpu",
            "greeks_method": "aad",
        },
        True,
        False,
    )
    like = knock_out
    closed = pricing_service._closed_form_part(
        put,
        {
            "model": "heston",
            "model_overrides": {"heston": FELLER},
            "ticker": "TEST",
            "rate": 0.03,
            "valuation_date": SNAP,
        },
        like,
    )
    assert new.npv + knock_out.npv == pytest.approx(closed.npv, rel=1e-12, abs=1e-12)
    assert new.mc_std_error == pytest.approx(knock_out.mc_std_error, rel=1e-12)


def test_a_risk_the_closed_form_cannot_give_is_an_error(curved):
    mc = _product("down-and-in-put")
    bad = mc.model_copy(
        update={
            "risks": list(mc.risks)
            + [mc.risks[0].model_copy(update={"label": "lvol[0,0]"})]
        }
    )
    part = product_templates.render_parts("down-and-in-put", {}, SNAP, maturity=0.5)[0][
        1
    ]
    with pytest.raises(ValueError, match="no risk lvol"):
        pricing_service._closed_form_part(
            part,
            {"model": "heston", "ticker": "TEST", "rate": 0.03, "valuation_date": SNAP},
            bad,
        )
    with pytest.raises(ValueError, match="Heston only"):
        pricing_service._closed_form_part(
            part,
            {"model": "slv", "ticker": "TEST", "rate": 0.03, "valuation_date": SNAP},
            mc,
        )


@pytest.mark.parametrize(
    "product,model",
    [
        ("down-and-in-put", "heston"),
        ("bonus-certificate", "heston"),
        ("shark-fin", "heston"),
        ("shark-fin", "local_vol"),
    ],
)
def test_the_response_shows_the_parts_as_priced(curved, monkeypatch, product, model):
    """#706: the response's script is each part with the dates it was priced
    on (moved onto the valuation date by _fix_past), not as rendered
    LEAD_DAYS ahead. Every product of parts, the closed-form part included."""
    import re

    priced = []
    fix_past = pricing_service._fix_past

    def spy(*args, **kwargs):
        out = fix_past(*args, **kwargs)
        priced.append(out[0])
        return out

    monkeypatch.setattr(pricing_service, "_fix_past", spy)
    r = _product(product, model, heston=FELLER if model == "heston" else None)
    assert r.diagnostics.startswith("signed parts")
    shown = [p.split("\n", 1)[1] for p in r.script.split("# part: ")[1:]]
    assert len(shown) == len(product_templates.get(product).parts)
    for part in shown:
        assert part.strip("\n") in [s.strip("\n") for s in priced], part
        dates = re.findall(r"\b\d{4}-\d{2}-\d{2}\b", part)
        assert min(dates) == SNAP.isoformat()
