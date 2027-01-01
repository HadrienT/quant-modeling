"""Simulated markets with moving vol (`stochastic_vol`) and the hedges that
read the day's implied vol (`vol_aware_hedge`)."""

import numpy as np
import pytest
import torch

from qmml import historical_hedge
from qmml.hedging import replay
from qmml.classical_hedges import Call, Delta, WhalleyWilmott, leland as old_leland
from qmml.learned_hedge import TrainingSettings, batch_cvar
from qmml.paths import black_scholes
from qmml.stochastic_vol import (
    Surface,
    VolPaths,
    World,
    bank,
    draw_world,
    put_prices,
    simulate,
    surface,
)
from qmml.vol_aware_hedge import (
    VolBand,
    delta,
    edges,
    fit,
    leland,
    premium,
    scaled_pnl,
    size,
    whalley_wilmott,
)

COST, LIFE = 0.002, 0.25


def flat(paths: int = 2000, vol: float = 0.2) -> VolPaths:
    market = black_scholes(paths, 63, 5, 1.0, vol, LIFE)
    vols = torch.full((paths, 63), vol, dtype=torch.float64)
    return VolPaths(market.times, market.spots, vols)


def test_heston_prices_match_fang_and_oosterlee():
    # Fang & Oosterlee (2008), tables 4 and 5: S = K = 100, zero rates; no jump.
    w = World(1.5768, 0.0398, 0.5751, -0.5711, 0.0, 0.0, 0.01, 1.5768, 0.0, 0.01)
    at_the_money = np.zeros((2, 1, 1))  # a put is worth the call: F = K
    tau = np.array([1.0, 10.0])
    prices = put_prices(w, np.array([0.0175]), tau, at_the_money, 1024)
    assert 100 * prices[:, 0, 0] == pytest.approx([5.785155450, 22.318945791], abs=2e-4)


def test_the_model_prices_what_it_simulates():
    drawn = draw_world(np.random.default_rng(3))
    w = World(
        drawn.kappa_q,
        drawn.kappa * drawn.theta / drawn.kappa_q,
        drawn.xi,
        drawn.rho,
        drawn.jumps,
        drawn.mu_q,
        drawn.delta_q,
        drawn.kappa_q,
        drawn.mu_q,
        drawn.delta_q,
    )  # the pricing measure as the real one
    rng = np.random.default_rng(4)
    f, vols = simulate(w, surface(w, 21), 40_000, 21, rng)
    market = VolPaths(torch.arange(22) / 252.0, torch.tensor(f), torch.tensor(vols))
    payoff = torch.clamp(market.spots[:, -1] - 1.0, min=0.0)
    # The forward is the control: its own mean is 0 less 1.
    gap = payoff - premium(market) - 0.5 * (market.spots[:, -1] - market.spots[:, 0])
    assert abs(gap.mean()) < 4 * gap.std() / 200
    drift = f[:, -1] / f[:, 0] - 1
    assert abs(drift.mean()) < 4 * drift.std() / 200


def test_the_bank_does_not_depend_on_the_workers():
    one = bank(7, 2, 50, sessions=5)
    two = bank(7, 2, 50, sessions=5, workers=2)
    assert all(torch.equal(a, b) for a, b in zip(one, two))
    assert not torch.equal(one[0][:50], one[0][50:])


def test_a_surface_gives_back_its_grid():
    root_v, z = np.linspace(0.1, 0.5, 5), np.linspace(-1, 1, 3)
    w = draw_world(np.random.default_rng(0))
    vols = np.random.default_rng(1).uniform(0.1, 0.5, (2, 5, 3))
    s = Surface(w, root_v, z, vols)
    from qmml.stochastic_vol import expected_variance

    left = np.array([2, 1])
    v = np.full((1, 2), root_v[3] ** 2)
    k = z[2] * np.sqrt(expected_variance(w, v, left / 252) * left / 252)
    assert s(left, v, k)[0] == pytest.approx([vols[1, 3, 2], vols[0, 3, 2]])


def test_at_a_constant_vol_the_rules_are_those_of_m8():
    market, call = flat(), Call(1.0, LIFE, 0.2)
    unit = size(market)
    aversion = 3.0
    pairs = [
        (delta, Delta(call)),
        (leland(COST, 1 / 252), old_leland(call, COST, LIFE / 63)),
        (
            whalley_wilmott(COST, -np.log(aversion) / 3),
            WhalleyWilmott(call, COST, aversion / unit[0].item()),
        ),
    ]
    for new, old in pairs:
        expected = replay(market, call.payoff(market.spots), old, COST).pnl
        expected = (expected + premium(market)) / unit
        assert torch.allclose(scaled_pnl(new, market, COST), expected, atol=1e-10)


def test_a_band_reads_neither_the_future_nor_the_day_before():
    market, net = flat(50), VolBand(COST, LIFE)
    net.start(1)
    low, _ = edges(net, market)
    spots, vols = market.spots.clone(), market.vols.clone()
    spots[:, 31:], vols[:, 31:] = 1.7, 0.9
    after, _ = edges(net, VolPaths(market.times, spots, vols))
    assert torch.equal(low[:, :31], after[:, :31])
    assert not torch.equal(low[:, 31:], after[:, 31:])


def test_training_lowers_the_risk_and_is_reproducible():
    market, settings = flat(4000), TrainingSettings(60, 512, 0.02, clip=1.0)
    runs = []
    for _ in range(2):
        net = VolBand(COST, LIFE, hidden=8)
        fit(net, market, COST, batch_cvar(0.9), settings)
        runs.append(scaled_pnl(net, market, COST).detach())
    untrained = VolBand(COST, LIFE, hidden=8)
    untrained.start(0)
    before = batch_cvar(0.9)(scaled_pnl(untrained, market, COST))
    assert torch.equal(*runs)
    assert batch_cvar(0.9)(runs[0]) < before


def test_vols_must_be_positive_and_one_per_date():
    market = flat(3)
    with pytest.raises(ValueError, match="column"):
        VolPaths(market.times, market.spots, market.vols[:, :-1])
    with pytest.raises(ValueError, match="positive"):
        VolPaths(market.times, market.spots, 0 * market.vols)


def test_a_dated_cost_is_the_one_of_a_future_of_that_year(monkeypatch):
    """Three expiries, April to June 2010, held at a constant half: one trade of
    half a unit, and a roll except in June."""
    monkeypatch.setattr(historical_hedge, "MONTHS", 3)
    market = flat(3, vol=0.32)
    half = lambda left, f, vol: (torch.full_like(f, 0.5),) * 2
    paid = historical_hedge.dated_pnl(half, market) - scaled_pnl(half, market, 0.0)
    trade = 0.5 * (0.25 + 0.045)  # a spread of two ticks at 32 %
    roll = 0.5 * (0.025 + 0.09)
    expected = -torch.tensor([trade + roll, trade + roll, trade]) / 1140
    assert torch.allclose(paid * size(market), expected.double(), atol=1e-12)
