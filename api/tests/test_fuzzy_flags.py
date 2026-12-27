"""A flag tested in the `if` that resets it (#743, WP 26 § #743).

Smoothed (fuzzy), `if alive = 1 and spot() >= b then ... alive = 0` removes
min(alive, d) * alive instead of d * alive at a redemption: part of a
redeemed path stays alive and goes on paying, a price bias of the order of
the smoothing width rather than of its square. The library pays its flows
times the flag instead (Savine, Modern Computational Finance, 2018, §6.3:
payoff = alive * payoff), and product_templates refuses a template that
writes the pattern: the C++ analyzer's fact
(ScriptAnalysis::fuzzy_self_referencing_flags, through
product_templates.fuzzy_self_referencing_flags), the one check the Scripting
page's warning uses too (#752, #755).

Why a static check rather than a measured |fuzzy - hard| < k se over the
whole library: at their measured widths the second-order smoothing bias of
several `separate` products is legitimately 4 to 7 page errors under
Black-Scholes (one-touch +0.61, twin-win -1.67, range accrual -0.11, the
worst-of reverse convertible -1.48: WP 26 § #743), the price coming from the
unsmoothed run. A bound loose enough for them (k ~ 8) would be a weak guard;
the pattern itself is syntactic, so it is checked exactly, and the one
product that had it is measured below.
"""

from datetime import date

import pytest
import quantmodeling as qm

from app import product_templates as pt
from app.assistant.prompt import EXAMPLES

V = date(2026, 6, 1)

#: The athena as it was before #743: its second and third dates under
#: `if alive = 1`.
_ATHENA_BEFORE = [
    (
        """    if spot() >= autocall * s0 then
        pays alive * notional * (1 + 2 * coupon)
        alive = 0
    endIf""",
        """    if alive = 1 and spot() >= autocall * s0 then
        pays notional * (1 + 2 * coupon)
        alive = 0
    endIf""",
    ),
    (
        """    if spot() >= autocall * s0 then
        pays alive * notional * (1 + 3 * coupon)
    else
        if spot() < protection * s0 then pays alive * notional * spot() / s0 else pays alive * notional endIf
    endIf""",
        """    if alive = 1 then
        if spot() >= autocall * s0 then
            pays notional * (1 + 3 * coupon)
        else
            if spot() < protection * s0 then pays notional * spot() / s0 else pays notional endIf
        endIf
    endIf""",
    ),
]


def _athena_before(script):
    for new, old in _ATHENA_BEFORE:
        assert new in script
        script = script.replace(new, old)
    return script


def _price(script, fuzzy=False, eps=1.0, seed=1, model="black_scholes", **kw):
    return qm.price_script(
        script,
        100.0,
        0.03,
        0.01,
        0.25,
        V.isoformat(),
        fuzzy=fuzzy,
        default_eps=eps,
        n_paths=50_000,
        seed=seed,
        model=model,
        **kw,
    )


def _flags(script):
    return pt.fuzzy_self_referencing_flags(script, V)


def test_no_library_script_tests_a_flag_in_the_if_that_resets_it():
    for slug in pt.templates():
        scripts = [pt.render(slug, {}, V)]
        scripts += [part for _, part in pt.render_parts(slug, {}, V)]
        for script in scripts:
            assert _flags(script) == [], slug


def test_the_check_finds_the_pattern_and_nothing_else():
    script = pt.render("athena-autocall", {}, V)
    assert _flags(_athena_before(script)) == ["alive"]
    # nested: the flag tested by an outer `if`, reset by an inner one
    assert _flags(
        "2026-07-01\n    ki = 0\n"
        "2026-12-01\n    if ki = 0 then\n        if spot() < 70 then ki = 1 endIf\n"
        "    endIf\n"
        "2027-06-01\n    if ki = 1 then pays spot() endIf\n"
    ) == ["ki"]
    # comments ignored
    assert (
        _flags(
            "2026-07-01\n    a = 1\n    # if a = 1 then a = 0 endIf\n"
            "2026-12-01\n    if spot() > 100 then a = 0 endIf\n"
            "2027-06-01\n    if a = 1 then pays 1 endIf\n"
        )
        == []
    )
    # a running maximum is no flag: smoothed, it is a smoothed max, whose
    # bias is of the width's square
    assert (
        _flags(
            "2026-07-01\n    best = spot()\n"
            "2026-12-01\n    if spot() > best then best = spot() endIf\n"
            "2027-06-01\n    pays best\n"
        )
        == []
    )
    # the flag reset under the spot's test alone, tested elsewhere: fine
    assert _flags(script) == []


def test_a_template_with_the_pattern_is_refused():
    text = pt.get("athena-autocall").text
    for new, old in _ATHENA_BEFORE:
        text = text.replace(new, old)
    with pytest.raises(ValueError, match="flag 'alive' is tested"):
        pt.parse("athena-autocall", text)


def test_the_assistants_examples_reset_no_flag_inside_its_own_test():
    # The issuer-callable note's `called` is set under call(), a crisp
    # decision in fuzzy mode too (FuzzyEvaluator::push_condition): it never
    # takes an interior value, so its `if called = 0` blends nothing, and
    # the analyzer does not report it.
    for title, script in EXAMPLES.items():
        assert _flags(script) == [], title


@pytest.mark.parametrize(
    "model,kw",
    [
        ("black_scholes", {}),
        (
            "heston",
            {
                "heston": {
                    "v0": 0.06,
                    "kappa": 1.5,
                    "theta": 0.06,
                    "xi": 0.5,
                    "rho": -0.7,
                }
            },
        ),
    ],
)
def test_the_athena_rewrite_leaves_the_hard_price_unchanged(model, kw):
    script = pt.render("athena-autocall", {}, V)
    before = _athena_before(script)
    for seed in (1, 2):
        new = _price(script, seed=seed, model=model, **kw)
        old = _price(before, seed=seed, model=model, **kw)
        assert new["npv"] == old["npv"], seed  # to the bit


def test_the_athenas_smoothed_price_has_no_first_order_bias():
    # Black-Scholes, spot 100, vol 25 %, 50,000 paths a run, 8 seeds paired
    # (hard and smoothed on the same draws). At a 1 % width the old writing
    # priced +2.81 +- 0.03 above the hard price (23 page errors of 0.12),
    # the rewrite +0.02 +- 0.02: within one page error, the issue's
    # acceptance. The bound is the hard run's own standard error at the
    # page's 50,000 paths, plus three errors of the paired mean.
    script = pt.render("athena-autocall", {}, V)
    before = _athena_before(script)
    new, old, se = [], [], []
    for seed in range(1, 9):
        hard = _price(script, seed=seed)
        se.append(hard["mc_std_error"])
        new.append(_price(script, fuzzy=True, eps=1.0, seed=seed)["npv"] - hard["npv"])
        old.append(_price(before, fuzzy=True, eps=1.0, seed=seed)["npv"] - hard["npv"])
    n = len(new)
    mean = sum(new) / n
    sd = (sum((x - mean) ** 2 for x in new) / (n - 1) / n) ** 0.5
    page_se = sum(se) / n
    assert abs(mean) < page_se + 3 * sd
    assert sum(old) / n > 10 * page_se
