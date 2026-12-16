"""The `joint` smoothing mode's price bias, in the error the page shows
(#676, WP 26 §5).

A library product in `# greeks: joint` prices and differentiates one run
smoothed at its `# eps:`; `separate` takes the price from an unsmoothed run.
`joint` is allowed only where smoothing moves the price by less than half
the error the page reports at its default settings, under every model the
page offers. Batch 13 found that rule checked against the wrong error: the
bench divided the bias by the sd of one hard 2^16-point run, about ten
times the page's error under local vol, and the down-and-in put went joint
at +3.3 page errors.

This test checks every product the headers put in `joint` (so that a mode
change is caught) against its unsmoothed oracle, the price `separate` would
show: the same request with greeks_method='none'. Paired seeds, the page's
50,000 paths, on the CPU (the CI has no GPU), under Black-Scholes on typed
inputs, where the pair shares its draws: the paired mean's own noise is
about 0.05 page error over four seeds. The rule is applied to the point
estimate, as WP 26 §5 applies it (the runs are deterministic).

Local vol, Heston and SLV are measured on the GPU, where the page runs
them (WP 26 §5, #676): on the CPU the joint local-vol run is the plain
engine and its oracle the multilevel one, a pair too loosely coupled
(0.4 page error of noise over four seeds) for a cheap check.

Measured through price_scripted_product on 2026-12-16, 16 paired seeds, in
page errors (BS / LV / Heston / SLV, flat market): corridor variance swap
-0.15 / -0.19 / -0.01 / -0.01, reverse convertible 0 everywhere; of the
products switched to `separate`: bonus certificate -1.0 / -0.64 / parts /
-0.09, barrier reverse convertible -0.55 / -0.40 / -0.09 / -0.12, ladder
call 0.00 / +0.09 / +0.54 / +0.53. Here under BS (four seeds, CPU): bonus
certificate -1.06 and barrier reverse convertible -0.52 fail, the corridor
variance swap passes at -0.13.
"""

import math
import statistics
from datetime import date

import pytest

from app import pricing_service as ps
from app import product_templates as pt
from app.schemas import ScriptedProductRequest

V = date(2027, 1, 4)
SEEDS = range(1, 5)

JOINT = sorted(
    slug
    for slug, t in pt.templates().items()
    if t.greeks == "joint" and t.eps is not None and t.underlyings == 1
)


def _request(slug, seed, **kw):
    base = dict(
        product=slug,
        valuation_date=V,
        maturity=1,
        model="black_scholes",
        spot=100.0,
        vol=0.2,
        rate=0.03,
        dividend=0.01,
        n_paths=50_000,
        seed=seed,
        greeks_method="aad",
        device="cpu",
    )
    return ScriptedProductRequest(**{**base, **kw})


def test_the_joint_products_are_the_measured_ones():
    # the split of WP 26 §5 after #676: a product moved to `joint` must pass
    # the check below and the GPU measurement under every model first
    assert JOINT == ["corridor-variance-swap", "reverse-convertible"]


@pytest.mark.parametrize("slug", JOINT)
def test_a_joint_products_price_moves_by_less_than_half_a_page_error(slug):
    diffs, errors = [], []
    for seed in SEEDS:
        joint = ps.price_scripted_product(_request(slug, seed))
        assert "price and greeks smoothed" in joint.diagnostics
        plain = ps.price_scripted_product(_request(slug, seed, greeks_method="none"))
        diffs.append(joint.npv - plain.npv)
        errors.append(joint.mc_std_error)
    page_error = statistics.mean(errors)
    bias = statistics.mean(diffs)
    noise = statistics.stdev(diffs) / math.sqrt(len(diffs))
    assert abs(bias) < 0.5 * page_error, (bias, noise, page_error)
