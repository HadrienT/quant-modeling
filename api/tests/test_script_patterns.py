"""The patterns read on a script: what they find, in a time proportional to its
length."""

import time
from datetime import date

import pytest

from api.app import portfolio_scripts, precision, pricing_service, product_templates

LONG = 100_000  # the longest script the parser takes

SCRIPTS = {
    "blank lines": "\n" * LONG,
    "spaces": " " * LONG,
    "lines of a space": " \n" * (LONG // 2),
    "assignment": " a = x" + " " * LONG + "y z",
    "closed form": "# closed-form: call" + " " * LONG + "; units",
    "closed form, no units": "# closed-form: call " + "; " * (LONG // 2),
}


@pytest.mark.parametrize("script", SCRIPTS.values(), ids=SCRIPTS)
def test_the_patterns_are_linear(script):
    started = time.perf_counter()
    pricing_service._script_life(script, date(2026, 1, 2))
    precision._DATE.findall(script)
    product_templates.closed_form_of(script)
    product_templates._assignment("k").findall(script)
    portfolio_scripts._ASSIGN.match(script)
    portfolio_scripts._CONSTANT.match(script)
    assert time.perf_counter() - started < 1.0


def test_the_dates_and_closed_forms_read_as_before():
    script = "\n\n  2027-01-02\n  x = 1\n\n2028-01-02 \n  y = 2\n"
    assert precision._DATE.findall(script) == ["2027-01-02", "2028-01-02"]
    assert pricing_service._script_life(script, date(2027, 1, 2)) == 1.0
    read = product_templates.closed_form_of
    assert read("a\n  # closed-form: call k * s0; units 1/s0 \n") == (
        "call",
        "k * s0",
        "1/s0",
    )
    assert read("# closed-form: stock\n") == ("stock", "0", "1")
    assert read("# closed-form: put 90") == ("put", "90", "1")
    assert read("# closed-form: call 90; per 3") is None
