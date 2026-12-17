"""A user's script priced fuzzy that tests a flag in the `if` resetting it
(#752, WP 26 § #743).

Smoothed, `if alive = 1 and spot() >= b then ... alive = 0` removes
min(alive, d) * alive instead of d * alive at a redemption: a redeemed path
stays partly alive and goes on paying, a price bias of the order of the
smoothing width rather than of its square. The C++ analyzer reports such
flags (ScriptAnalysis::fuzzy_self_referencing_flags, by name in
validate_script's analysis), and the pricing response carries a
`fuzzy_self_referencing_flag` warning when the request runs fuzzy.
"""

from datetime import date

import quantmodeling as qm

from app import pricing_service as ps
from app import product_templates as pt
from app.assistant.prompt import EXAMPLES
from app.schemas import ScriptRequest

V = date(2026, 6, 1)

#: The athena's writing before #743: the flag tested and reset by one `if`.
SELF_RESETTING = (
    "2026-07-01\n"
    "    alive = 1\n"
    "2026-12-01  2027-06-01\n"
    "    if alive = 1 and spot() >= 100 then\n"
    "        pays 105\n"
    "        alive = 0\n"
    "    endIf\n"
    "2027-12-01\n"
    "    if alive = 1 then pays spot() endIf\n"
)
#: The same product as Savine's smoothed barrier (Modern Computational
#: Finance, 2018, 6.3): the flows paid times the flag.
TIMES_THE_FLAG = (
    "2026-07-01\n"
    "    alive = 1\n"
    "2026-12-01  2027-06-01\n"
    "    if spot() >= 100 then\n"
    "        pays alive * 105\n"
    "        alive = 0\n"
    "    endIf\n"
    "2027-12-01\n"
    "    pays alive * spot()\n"
)
CODE = "fuzzy_self_referencing_flag"

#: Library products and assistant examples that #721 (worst-of autocall,
#: branch batch16/721-multi-asset-smoothed-greeks) and #743 (athena and the
#: memory-coupon example, branch batch16/743-athena-fuzzy-flag) rewrite:
#: until they are merged they still have the pattern. On #743's tree the
#: analysis finds none in the 63 library scripts and 19 examples. Empty both
#: sets once they are merged.
_REWRITTEN_BY_743 = {"athena-autocall", "worst-of-autocall"}
_EXAMPLES_REWRITTEN_BY_743 = {
    "Autocall, 5% memory coupon, notional 1000, knock-in at 60%"
}


def _flags(script, fixings=None):
    return qm.validate_script(
        script, V.isoformat(), "ACT/365F", historical_fixings=fixings or {}
    )["analysis"]["fuzzy_self_referencing_flags"]


def _req(script, **kw):
    base = dict(
        script=script,
        model="black_scholes",
        spot=100.0,
        vol=0.25,
        rate=0.03,
        dividend=0.0,
        valuation_date=V,
        n_paths=4_000,
        seed=1,
        greeks_method="none",
    )
    return ScriptRequest(**{**base, **kw})


def _codes(response):
    return [w.code for w in response.warnings]


def test_the_analysis_names_the_flag():
    assert _flags(SELF_RESETTING) == ["alive"]
    assert _flags(TIMES_THE_FLAG) == []


def test_a_fuzzy_run_of_the_pattern_is_warned():
    r = ps.price_script(_req(SELF_RESETTING, fuzzy=True))
    warning = next(w for w in r.warnings if w.code == CODE)
    assert warning.severity == "warning"
    assert "'alive'" in warning.message


def test_no_warning_without_fuzzy_or_without_the_pattern():
    # The hard price has no smoothing to bias
    assert CODE not in _codes(ps.price_script(_req(SELF_RESETTING)))
    assert CODE not in _codes(ps.price_script(_req(TIMES_THE_FLAG, fuzzy=True)))


def test_the_multi_asset_route_warns_too():
    script = SELF_RESETTING.replace("spot()", "spot(0)").replace(
        "spot(0) >= 100", "spot(0) / spot(1) >= 1"
    )
    r = ps.price_script(
        _req(
            script,
            fuzzy=True,
            spot=None,
            vol=None,
            underlyings=[
                {"spot": 100.0, "vol": 0.25, "dividend": 0.0},
                {"spot": 100.0, "vol": 0.25, "dividend": 0.0},
            ],
            correlation=[[1.0, 0.5], [0.5, 1.0]],
        )
    )
    assert CODE in _codes(r)


def test_the_library_scripts_have_no_self_referencing_flag():
    for slug, t in pt.templates().items():
        if slug in _REWRITTEN_BY_743:
            continue
        # dated a week ahead, as the library prices them: no past date
        scripts = [pt.render(slug, {}, V)]
        scripts += [part for _, part in pt.render_parts(slug, {}, V)]
        for script in scripts:
            assert _flags(script) == [], slug


def test_the_assistants_examples_have_none_call_decided_flag_included():
    # The issuer-callable note's `called` is set under call() alone, a crisp
    # decision in fuzzy mode (FuzzyEvaluator::push_condition): its
    # `if called = 0` blends nothing, and it is not reported.
    for title, script in EXAMPLES.items():
        if title in _EXAMPLES_REWRITTEN_BY_743:
            continue
        assert _flags(script) == [], title
    assert (
        "called = 1"
        in EXAMPLES["Issuer-callable note, 6% annual coupon, capital at risk below 70%"]
    )
