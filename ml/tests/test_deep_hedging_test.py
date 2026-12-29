"""The statistics of lot M9's verdicts (qmml/deep_hedging_test.py)."""

import math

import pytest
import torch

from qmml.deep_hedging_test import T4, compare, terms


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
