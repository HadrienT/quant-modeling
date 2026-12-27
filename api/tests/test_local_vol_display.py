"""The displayed surfaces stop at the lowest quoted strike (issue #880): eSSVI's
local-vol grid goes on below it for the prices, not for the charts."""

import pytest

from app import market_snapshot
from app.routers import local_vol_pricing

from test_market_vega import _market  # noqa: E402 (tests dir on sys.path)


@pytest.mark.parametrize("model", ["svi", "essvi"])
def test_the_displayed_surfaces_start_at_the_lowest_quote(monkeypatch, model):
    m = _market(model=model)
    stages = "raw liquidity moneyness calendar_arbitrage butterfly_arbitrage".split()
    m.cleaning_stats = {f"after_{s}": 1 for s in stages}
    m.cleaning_stats.update(raw_count=1, final_count=1)
    monkeypatch.setattr(market_snapshot, "local_vol_market", lambda *a: m)
    below = m.n_strikes - market_snapshot.N_STRIKES
    # 30 % of the spot is further than the quoted range is wide here.
    assert below == (0 if model == "svi" else market_snapshot.N_STRIKES - 1)

    shown = local_vol_pricing._local_vol_surface("TEST", 0.05)
    assert len(shown.strikes) == market_snapshot.N_STRIKES
    assert shown.strikes[0] == pytest.approx(m.K_grid[below], abs=0.01)
    assert all(len(row) == len(shown.strikes) for row in shown.values)
    nT = len(m.T_grid)
    assert shown.values[1][0] == pytest.approx(m.sigma_loc_flat[below * nT + 1], 1e-5)
    assert shown.values[-1][-1] == pytest.approx(m.sigma_loc_flat[-1], abs=1e-6)

    iv = local_vol_pricing._cleaned_iv_surface("TEST", 0.05)
    assert iv.strikes[0] == pytest.approx(shown.strikes[0], rel=0.02)
