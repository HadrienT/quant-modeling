"""The up-and-out call, its hedges and its dynamic programme (WP 25, M10)."""

import dataclasses
import math

import pytest
import torch

from qmml import paths, risk
from qmml.barrier import EveryOther, TableBand, UntilKnockOut, UpAndOutCall, table
from qmml.classical_hedges import Call
from qmml.deep_hedging_test import compare, terms
from qmml.hedging import replay
from qmml.learned_barrier_hedge import BarrierBandPolicy
from qmml.learned_hedge import TrainingSettings, batch_cvar, train
from qmml.optimal_barrier_hedge import solve_barrier
from qmml.optimal_hedge import solve

STEPS = 16
OPTION = UpAndOutCall(100.0, 115.0, 0.25, 0.2)
CALL = Call(100.0, 0.25, 0.2)
S0 = torch.tensor([100.0], dtype=torch.float64)
START = torch.tensor(0.0, dtype=torch.float64)


@pytest.fixture(scope="module")
def market():
    return paths.black_scholes(40_000, STEPS, 7, 100.0, 0.2, 0.25)


def run(market, policy, cost=0.0, option=OPTION):
    stopped = UntilKnockOut(policy, option.barrier)
    return replay(market, option.payoff(market.spots), stopped, cost)


def price_of(option, steps=STEPS):
    t = table(option, steps)
    return t.read(t.prices, START, S0).item()


def test_payoff_watches_every_date_but_the_first():
    spots = torch.tensor(
        [[116.0, 110.0, 110.0], [100.0, 115.0, 110.0], [100.0, 110.0, 115.0]],
        dtype=torch.float64,
    )
    assert OPTION.payoff(spots).tolist() == [10.0, 0.0, 0.0]


def test_price_against_simulation_and_far_barrier(market):
    payoff = OPTION.payoff(market.spots)
    error = payoff.std().item() / math.sqrt(len(payoff))
    assert abs(price_of(OPTION) - payoff.mean().item()) < 4 * error
    far = dataclasses.replace(OPTION, barrier=400.0)
    assert price_of(far) == pytest.approx(CALL.price(START, S0).item(), abs=1e-4)
    prices = [price_of(dataclasses.replace(OPTION, barrier=b)) for b in (110, 115, 120)]
    assert prices == sorted(prices)
    t, fine = table(OPTION, STEPS), table(OPTION, STEPS, 2401, 96)
    spots = torch.linspace(80.0, 114.9, 50, dtype=torch.float64)
    for k in (0.0, 0.125, 0.25 * 15 / 16):
        time = torch.tensor(k, dtype=torch.float64)
        a, b = (x.read(x.deltas, time, spots) for x in (t, fine))
        assert (a - b).abs().max() < 2e-3


def test_delta_hedge_is_a_martingale_and_reduces_the_risk(market):
    done = run(market, TableBand(table(OPTION, STEPS)))
    error = done.pnl.std().item() / math.sqrt(len(done.pnl))
    assert abs(done.pnl.mean().item() + price_of(OPTION)) < 4 * error
    assert done.pnl.std() < 0.6 * OPTION.payoff(market.spots).std()


def test_position_is_sold_at_the_barrier_at_its_cost():
    spots = torch.tensor([[100.0, 110.0, 120.0, 90.0]], dtype=torch.float64)
    times = torch.linspace(0.0, 0.25, 4, dtype=torch.float64)
    c = 0.01

    def short(times, spots, held):
        return torch.full_like(held, -2.0)

    done = run(paths.Paths(times, spots), short, c)
    assert done.positions.tolist() == [[-2.0, -2.0, 0.0]]
    assert done.costs.item() == pytest.approx(c * 2 * (100 + 120))
    assert done.pnl.item() == pytest.approx(-2 * 20 - c * 2 * 220)


def test_every_other_date_still_watches_the_barrier():
    spots = torch.tensor([[100.0, 120.0, 100.0, 90.0]], dtype=torch.float64)
    times = torch.linspace(0.0, 0.25, 4, dtype=torch.float64)

    def date(times, spots, held):
        return torch.full_like(held, float(times.shape[0]))

    done = run(paths.Paths(times, spots), EveryOther(date, 2))
    assert done.positions.tolist() == [[1.0, 0.0, 0.0]]
    calm = paths.Paths(times, torch.full((1, 4), 100.0, dtype=torch.float64))
    assert run(calm, EveryOther(date, 2)).positions.tolist() == [[1.0, 1.0, 3.0]]


def test_dynamic_programme_with_a_far_barrier_is_the_calls():
    far = dataclasses.replace(OPTION, barrier=300.0)
    for cost in (0.0, 0.01):
        ours = solve_barrier(far, 100.0, STEPS, cost, 1.0, 601, 301, 32, (-0.5, 1.5))
        # The call's solver interpolates linearly: its price is a little high.
        assert ours.price == pytest.approx(
            solve(CALL, 100.0, STEPS, cost, 1.0).price, abs=5e-3
        )


@pytest.mark.parametrize("cost", [0.0, 0.002, 0.01])
def test_dynamic_programme_is_what_its_policy_realises_and_the_lowest(market, cost):
    a = 0.3
    best = solve_barrier(OPTION, 100.0, STEPS, cost, a)
    pnl = run(market, best, cost).pnl
    value, parts = terms(pnl, "entropic0.3")
    assert abs(value - best.price) < 4 * parts.std().item() / 200 + 2e-3
    rivals = [
        TableBand(table(dataclasses.replace(OPTION, barrier=b), STEPS), cost, y)
        for b in (115.0, 117.0, 121.0)
        for y in (0.3, 3.0)
    ]
    for shift in (-0.05, 0.05):
        moved = dataclasses.replace(best, low=best.low + shift, high=best.high + shift)
        rivals.append(moved)
    rivals.append(dataclasses.replace(best, low=best.low - 0.1, high=best.high + 0.1))
    for rival in rivals:
        other = terms(run(market, rival, cost).pnl, "entropic0.3")
        gap = compare([other] * 5, (value, parts))
        assert gap["mean"] > -2 * gap["monte_carlo_error"]


@pytest.mark.parametrize("aware", [False, True])
def test_policy_is_flat_after_the_barrier_and_sees_no_future(market, aware):
    torch.manual_seed(1)
    policy = BarrierBandPolicy(OPTION, 8, aware, 118.0)
    policy.start(3)
    few = paths.Paths(market.times, market.spots[:4000])
    with torch.no_grad():
        done = replay(few, OPTION.payoff(few.spots), policy.plan(few), 0.002)
        out = (few.spots.cummax(1).values >= OPTION.barrier)[:, :-1]
        assert out.any() and (done.positions[out] == 0).all()
        later = few.spots.clone()
        later[:, 9:] *= 0.97
        changed = paths.Paths(few.times, later)
        again = replay(changed, OPTION.payoff(later), policy.plan(changed), 0.002)
    assert torch.equal(done.positions[:, :9], again.positions[:, :9])
    assert not torch.equal(done.positions[:, 9:], again.positions[:, 9:])


def test_only_the_aware_policy_depends_on_the_gains():
    """Two paths that meet: the same spot and position, other gains."""
    spots = [[100.0, 90.0, 100.0, 100.0], [100.0, 104.0, 100.0, 100.0]]
    times = torch.linspace(0.0, 0.25, 4, dtype=torch.float64)
    market = paths.Paths(times, torch.tensor(spots, dtype=torch.float64))
    held = torch.zeros(2, dtype=torch.float64)
    for aware in (False, True):
        policy = BarrierBandPolicy(OPTION, 8, aware, 118.0)
        policy.start(3)
        follow = policy.plan(market)
        with torch.no_grad():
            for k, position in enumerate((held, held + 1.0, held)):
                target = follow(times[: k + 1], market.spots[:, : k + 1], position)
        assert (target[0] == target[1]).item() is not aware


def test_training_improves_on_the_delta_it_starts_from():
    policy = BarrierBandPolicy(OPTION, 8, False, 115.0)
    cost, measure = 0.01, batch_cvar(0.9)

    def draw(count, seed):
        return paths.black_scholes(count, STEPS, seed, 100.0, 0.2, 0.25)

    train(draw, OPTION.payoff, policy, cost, measure, TrainingSettings(150, 512, 0.02))
    fresh = draw(20_000, 11)
    with torch.no_grad():
        learned = replay(fresh, OPTION.payoff(fresh.spots), policy.plan(fresh), cost)
    delta = run(fresh, TableBand(table(OPTION, STEPS)), cost)
    assert risk.cvar(learned.pnl, 0.9).value < risk.cvar(delta.pnl, 0.9).value - 0.5
