"""Variance, volatility and dispersion swap requests refuse observation dates
outside (0, maturity] with a 422, as the library does in every engine (#540)."""

import pytest
from pydantic import ValidationError

from app.schemas import (
    DispersionSwapRequest,
    VarianceSwapRequest,
    VolatilitySwapRequest,
)

BASE = {
    VarianceSwapRequest: {
        "spot": 100.0,
        "rate": 0.05,
        "vol": 0.2,
        "maturity": 1.0,
        "strike_var": 0.04,
    },
    VolatilitySwapRequest: {
        "spot": 100.0,
        "rate": 0.05,
        "vol": 0.2,
        "maturity": 1.0,
        "strike_vol": 0.2,
    },
    DispersionSwapRequest: {
        "spots": [100.0, 100.0],
        "vols": [0.3, 0.3],
        "maturity": 1.0,
    },
}


@pytest.mark.parametrize("model", list(BASE))
@pytest.mark.parametrize("dates", [[0.0, 0.5, 1.0], [0.5, 1.0, 1.5], [-0.25, 0.5]])
def test_dates_outside_the_window_are_refused(model, dates):
    with pytest.raises(
        ValidationError, match=r"observation dates must lie in \(0, maturity\]"
    ):
        model(**BASE[model], observation_dates=dates)


@pytest.mark.parametrize("model", list(BASE))
def test_dates_inside_the_window_pass(model):
    weeks = [k / 52 for k in range(1, 53)]  # the warm-up's schedule, ends at 52/52
    thirds = [1 / 3, 2 / 3, 3 * (1 / 3)]
    for dates in ([], weeks, thirds):
        assert model(**BASE[model], observation_dates=dates).observation_dates == dates
