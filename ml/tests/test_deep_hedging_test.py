"""The statistics of lot M9's verdicts (qmml/deep_hedging_test.py)."""

import math

import pytest
import torch

from qmml.deep_hedging_test import (
    T4,
    best_classical,
    compare,
    holm_passed,
    terms,
    within,
)


def test_student_closed_form():
    """p is the lower tail of a t with 4 degrees of freedom: at -T4, 2.5 %."""
    n = 5
    spread = torch.tensor([-2.0, -1.0, 0.0, 1.0, 2.0], dtype=torch.float64)
    target = -T4 * spread.std().item() / math.sqrt(n)
    flat = torch.zeros(10, dtype=torch.float64)
    result = compare([(target + s.item(), flat) for s in spread], (0.0, flat))
    assert result["p_not_better"] == pytest.approx(0.025, abs=1e-6)
    assert result["mean"] + result["half_width"] == pytest.approx(0.0, abs=1e-6)


@pytest.mark.parametrize("measure", ["cvar95", "cvar50", "entropic1"])
def test_paired_error_is_the_spread_of_repeated_differences(measure):
    generator = torch.Generator().manual_seed(8)
    gaps, errors = [], []
    for _ in range(400):
        x = torch.randn(4_000, generator=generator, dtype=torch.float64)
        y = 0.9 * x + 0.3 * torch.randn(4_000, generator=generator, dtype=torch.float64)
        (a, ta), (b, tb) = terms(x, measure), terms(y, measure)
        gaps.append(a - b)
        errors.append((ta - tb).std().item() / math.sqrt(4_000))
    spread = torch.tensor(gaps).std().item()
    assert sum(errors) / len(errors) == pytest.approx(spread, rel=0.15)


def test_verdict_rules():
    assert holm_passed({1: 0.008, 2: 0.012, 3: 0.024}) == {1: True, 2: True, 3: True}
    # 0.013 > 0.025 / 2 fails, and so does everything after it.
    assert holm_passed({1: 0.024, 2: 0.013, 3: 0.001}) == {
        3: True,
        2: False,
        1: False,
    }
    assert holm_passed({1: 0.009, 2: 0.009}) == {1: True, 2: True}
    assert not any(holm_passed({1: 0.009, 2: 0.009, 3: 0.009}).values())
    assert within({"mean": 0.01, "half_width": 0.009}, 0.02)
    assert not within({"mean": 0.01, "half_width": 0.011}, 0.02)
    names = ["Leland|1 d|1.60", "Whalley|a = 32|1.70", "Hodges-Neuberger|a = 4|1.40"]
    assert best_classical(names) == "Leland|1 d|1.60"


def test_monte_carlo_error_enters_the_comparison():
    x = torch.randn(1_000, generator=torch.Generator().manual_seed(3)).double()
    zero = (0.0, torch.zeros(1_000, dtype=torch.float64))
    result = compare([(0.1, x)] * 5, zero)
    assert result["seed_error"] == 0.0
    expected = T4 * x.std().item() / math.sqrt(1_000)
    assert result["half_width"] == pytest.approx(expected)
