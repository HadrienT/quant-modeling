"""A library product priced by one run and differentiated by a second,
smoothed one (`separate`, a knock-out under Heston or SLV, the last-step
fallback): the second run is asked for its greeks only (issue #419).

Under Heston and SLV that run used to price by QE with its discretisation
bias (a run at halved steps and one at the steps) before its Euler adjoint
run, and the caller dropped that price. Property: with the flag, the
response is the same, field for field, and the engine runs once less. The
native module prices for real, on the CPU; the database is the synthetic
surface of test_script_model_choice."""

import pytest

from app import pricing_service as ps
from app.schemas import ScriptedProductRequest

from test_script_model_choice import SNAP, store  # noqa: F401 (fixture)


def test_greeks_only_is_the_euler_adjoint_run_alone():
    calls = []

    def run(greeks_method, second_order, scheme, **over):
        calls.append((greeks_method, second_order, scheme, over))
        return {"npv": 1.0, "greeks": {"delta": 0.5}}

    r = ps._qe_price_euler_risks(run, "aad", True, greeks_only=True)
    assert calls == [("aad", True, "euler", {"bias_estimate": False})]
    assert r == {"npv": 1.0, "greeks": {"delta": 0.5}}
    # without greeks the flag changes nothing: one QE run
    calls.clear()
    ps._qe_price_euler_risks(run, "none", False, greeks_only=True)
    assert [c[:3] for c in calls] == [("none", False, "qe")]


#: Risks of a smoothed run that differ between two identical calls on the
#: CPU, before this change as after it (issue #422): left out of the
#: comparison until it is fixed.
UNSTABLE = {"jump_intensity", "jump_mean", "leverage[0,0]", "leverage[0,1]"}


def _price(product: str, model: str):
    r = ps.price_scripted_product(
        ScriptedProductRequest(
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
    )
    return r.model_copy(
        update={"risks": [x for x in r.risks if x.label not in UNSTABLE]}
    )


# What a response says, its timings aside (the second run is shorter).
FIELDS = (
    "npv",
    "mc_std_error",
    "discretisation_bias",
    "discretisation_bias_std_error",
    "greeks",
    "risks",
    "bumped_greeks",
    "second_order_method",
    "warnings",
    "model_choice",
    "diagnostics",
    "device",
)


@pytest.mark.parametrize("model", ["heston", "slv"])
@pytest.mark.parametrize(
    "product",
    [
        "one-touch",  # greeks: separate
        "up-and-out-call",  # greeks: knock-out, smoothed under Heston and SLV
        "digital-call",  # greeks: last-step, its fallback under Heston and SLV
    ],
)
def test_the_greeks_run_skips_its_price_and_changes_nothing(
    store, monkeypatch, product, model  # noqa: F811
):
    engine = ps.qm.price_script
    runs = []

    def counted(*args, **kw):
        runs.append(kw.get("variance_scheme"))
        return engine(*args, **kw)

    monkeypatch.setattr(ps.qm, "price_script", counted)
    now = _price(product, model).model_dump(include=set(FIELDS))
    now_runs = list(runs)

    # As before: the greeks run asked for everything
    original = ps.price_script

    def everything(req, library=False, start_today=False, greeks_only=False):
        return original(req, library=library, start_today=start_today)

    monkeypatch.setattr(ps, "price_script", everything)
    runs.clear()
    before = _price(product, model).model_dump(include=set(FIELDS))

    assert now == before
    # the price run (QE), then the greeks run's adjoint alone (Euler)
    assert now_runs == ["qe", "euler"]
    assert runs == ["qe", "qe", "euler"]
