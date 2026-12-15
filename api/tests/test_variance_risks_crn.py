"""Heston's variance-parameter risks below Feller (#311): the adjoint's
pathwise estimator of the risks to v0, kappa, theta, xi and rho has infinite
variance there, so they come from central differences with common random
numbers, said in an info warning; above Feller nothing changes. The native
module prices for real."""

import quantmodeling as qm

VANILLA = "2027-09-11\n    pays max(spot() - 100, 0)\n"
BELOW = dict(v0=0.04, kappa=1.5, theta=0.05, xi=0.6, rho=-0.7)  # ratio 0.42
ABOVE = dict(v0=0.04, kappa=1.5, theta=0.05, xi=0.3, rho=-0.7)  # ratio 1.67
VARIANCE = {"v0", "kappa", "theta", "xi", "rho"}


def _price(heston, **kw):
    return qm.price_script(
        VANILLA,
        100.0,
        0.03,
        0.0,
        0.2,
        "2026-09-11",
        n_paths=4096,
        seed=3,
        model="heston",
        heston=heston,
        steps_per_year=52,
        device="cpu",
        threads=2,
        **kw,
    )


def _risks(r):
    return {e["label"]: e for e in r["risks"]}


def test_below_feller_the_variance_risks_are_finite_differences():
    r = _price(BELOW, greeks_method="aad")
    risks = _risks(r)
    assert VARIANCE <= set(risks), r["diagnostics"]
    codes = {w["code"] for w in r["warnings"]}
    assert "variance_parameter_risks_by_finite_differences" in codes
    assert "variance_parameter_risks_withheld" not in codes
    assert "10 pricings on the cpu" in r["diagnostics"]
    # A one-year ATM call gains value with its variance.
    for name in ("v0", "theta"):
        assert risks[name]["value"] > 3 * risks[name]["std_error"] > 0


def test_above_feller_the_adjoint_risks_stay():
    r = _price(ABOVE, greeks_method="aad")
    assert VARIANCE <= set(_risks(r))
    codes = {w["code"] for w in r["warnings"]}
    assert "variance_parameter_risks_by_finite_differences" not in codes
    assert "by bumping" not in r["diagnostics"]
