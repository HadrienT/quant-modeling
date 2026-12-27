"""An American under Heston and SLV: the exercise rule is fitted once, by the
QE price run, and the Euler adjoint run prices under it (WP 16 §16). The
native module runs for real, on the CPU, over the synthetic surface of
test_script_model_choice."""

import pytest

from app import pricing_service as ps
from app.schemas import ScriptedProductRequest

from test_script_model_choice import SNAP, store  # noqa: F401 (fixture)


def _price(model: str, greeks: str = "aad"):
    return ps.price_scripted_product(
        ScriptedProductRequest(
            product="american-put",
            model=model,
            ticker="TEST",
            rate=0.03,
            valuation_date=SNAP,
            n_paths=2000,
            seed=3,
            device="cpu",
            greeks_method=greeks,
            maturity=0.1,
        )
    )


@pytest.mark.parametrize("model", ["heston", "slv"])
def test_price_and_greeks_hold_the_same_rule(store, monkeypatch, model):  # noqa: F811
    engine = ps.qm.price_script
    calls = []

    def spy(*args, **kw):
        out = engine(*args, **kw)
        calls.append((args, kw, out))
        return out

    monkeypatch.setattr(ps.qm, "price_script", spy)
    both = _price(model)
    (_, price_kw, _), (_, greeks_kw, greeks_out) = calls
    assert price_kw["return_exercise_rule"]
    assert isinstance(greeks_kw["exercise_rule"], ps.qm.ExerciseRule)
    assert "shared with the price run" in greeks_out["diagnostics"]

    # the price is the price run's own, to the bit
    alone = _price(model, "none")
    assert (both.npv, both.mc_std_error) == (alone.npv, alone.mc_std_error)

    # with no price run to take it from, the same rule is fitted again
    two_runs = ps._qe_price_euler_risks
    monkeypatch.setattr(
        ps,
        "_qe_price_euler_risks",
        lambda run, greeks, second, greeks_only=False, risk_steps=None: two_runs(
            run, greeks, second, greeks_only=True, risk_steps=risk_steps
        ),
    )
    calls.clear()
    only = _price(model)
    assert len(calls) == 1
    assert only.greeks == both.greeks and only.risks == both.risks

    # and it is not the rule the Euler run would fit: the test can fail
    args, kw, _ = calls[0]
    own = engine(*args, **{**kw, "exercise_variance_scheme": ""})
    assert own["greeks"]["delta"] != both.greeks.delta


@pytest.mark.parametrize("model", ["heston", "slv"])
def test_the_greeks_errors_count_the_rules_own_noise(
    store, monkeypatch, model  # noqa: F811
):
    """#790: the same values, each pathwise error at least what it was with the
    rule held fixed, and the delta's larger."""
    engine = ps.qm.price_script
    shown = _price(model)
    assert "errors include the rule's own" in "".join(
        _greeks_diagnostics(engine, monkeypatch, model)
    )
    monkeypatch.setattr(
        ps.qm,
        "price_script",
        lambda *args, **kw: engine(*args, **{**kw, "exercise_rule_error": False}),
    )
    held = _price(model)
    assert (shown.npv, shown.mc_std_error) == (held.npv, held.mc_std_error)
    assert [(r.label, r.value) for r in shown.risks] == [
        (r.label, r.value) for r in held.risks
    ]
    for with_rule, without in zip(shown.risks, held.risks):
        assert with_rule.std_error >= without.std_error
    assert shown.greeks.delta_std_error > held.greeks.delta_std_error


def _greeks_diagnostics(engine, monkeypatch, model):
    seen = []

    def spy(*args, **kw):
        out = engine(*args, **kw)
        seen.append(out["diagnostics"])
        return out

    with monkeypatch.context() as patch:
        patch.setattr(ps.qm, "price_script", spy)
        _price(model)
    return seen


def test_an_unknown_scheme_for_the_rule_is_refused():
    with pytest.raises(Exception, match="exercise_variance_scheme"):
        ps.qm.price_script(
            "2027-12-15\n    pays max(spot() - 100, 0)\n",
            100.0,
            0.03,
            0.0,
            0.2,
            "2026-12-15",
            exercise_variance_scheme="milstein",
        )
