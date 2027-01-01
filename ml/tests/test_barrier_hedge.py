"""The up-and-out call, its hedges and its dynamic programme (WP 25, M10)."""

import dataclasses
import math

import numpy as np
import pytest
import torch

from qmml import paths, risk
from qmml.barrier import EveryOther, TableBand, UntilKnockOut, UpAndOutCall, table
from qmml.barrier_tail_bench import two_groups
from qmml.classical_hedges import Call
from qmml.deep_hedging_test import compare, terms
from qmml.hedging import replay
from qmml.learned_barrier_hedge import BarrierBandPolicy
from qmml.learned_hedge import TrainingSettings, batch_cvar, batch_mix, train
from qmml.optimal_barrier_hedge import knocked_out, solve_barrier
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


# -- Each of these fails for a mistake the tests above let through ----------


def step(spots, option, dt, nodes=60):
    """Next spots and probabilities, Gauss-Legendre on each side of the strike
    and of the barrier: (spots, nodes)."""
    deviation = option.vol * math.sqrt(dt)
    x, w = (torch.as_tensor(v) for v in np.polynomial.legendre.leggauss(nodes))
    levels = torch.tensor([option.strike, option.barrier], dtype=torch.float64)
    cuts = torch.log(levels / spots[:, None]) / deviation + 0.5 * deviation
    ends = torch.full((len(spots), 1), 8.0, dtype=torch.float64)
    edges = torch.cat([-ends, cuts.clamp(-8.0, 8.0), ends], dim=1)
    half = 0.5 * edges.diff(dim=1)[:, :, None]
    z = (edges[:, :-1, None] + half * (x + 1.0)).flatten(1)
    weights = (half * w).flatten(1) * torch.exp(-0.5 * z * z) / math.sqrt(2 * math.pi)
    return spots[:, None] * torch.exp(deviation * z - 0.5 * deviation**2), weights


def brute_force(option, cost, aversion, x):
    """Two dates: the lowest risk over the first position and, for each next
    spot, over the second, all tried on the grid `x`."""
    dt = option.expiry / 2
    start = torch.tensor([100.0], dtype=torch.float64)
    first, w = (v[0] for v in step(start, option, dt))
    last, v = step(first, option, dt)
    owed = torch.clamp(last - option.strike, min=0.0) * (last < option.barrier)
    e = aversion * (owed[:, :, None] - (last - first[:, None])[:, :, None] * x)
    q = torch.logsumexp(e + torch.log(v)[:, :, None], 1) / aversion
    trade = cost * first[:, None, None] * (x[None, :, None] - x[None, None, :]).abs()
    alive = (q[:, :, None] + trade).amin(1)
    sale = cost * first[:, None] * x.abs()
    ahead = torch.where((first < option.barrier)[:, None], alive, sale)
    e = aversion * (ahead - (first[:, None] - 100.0) * x)
    now = torch.logsumexp(e + torch.log(w)[:, None], 0) / aversion
    return (now + cost * 100.0 * x.abs()).min().item()


@pytest.mark.parametrize(
    "strike, cost, aversion", [(100, 0.0, 1.0), (100, 0.01, 1.0), (80, 0.005, 0.05)]
)
def test_dynamic_programme_against_brute_force_on_two_dates(strike, cost, aversion):
    option = UpAndOutCall(float(strike), 112.0, 0.25, 0.2)
    grid = torch.linspace(-1.5, 1.5, 301, dtype=torch.float64)
    expected = brute_force(option, cost, aversion, grid)
    found = solve_barrier(option, 100.0, 2, cost, aversion, 601, 301, 48, (-1.5, 1.5))
    assert found.price == pytest.approx(expected, abs=3e-4)


def test_knocked_out_part_pays_the_sale():
    """Against a plain sum on a fine grid."""
    spot, deviation, a = 112.0, 0.05, 0.05
    xs = np.array([-2.0, 0.0, 1.0])
    for cost in (0.0, 0.03):
        found = knocked_out(
            OPTION, np.array([math.log(spot)]), deviation, cost, a, xs, 48
        )[0]
        z = np.linspace(-8.0, 8.0, 400_001)
        ahead = spot * np.exp(deviation * z - 0.5 * deviation**2)
        density = np.exp(-0.5 * z * z) / math.sqrt(2 * math.pi) * (z[1] - z[0])
        for x, value in zip(xs, found):
            e = np.exp(a * (cost * ahead * abs(x) - x * (ahead - spot)))
            expected = (e * density)[ahead >= OPTION.barrier].sum()
            assert math.exp(value) == pytest.approx(expected, rel=1e-4)


def test_closing_at_expiry_is_free_on_both_sides_of_the_barrier():
    """One date: no cost but the first trade, whatever happens at expiry."""
    option = dataclasses.replace(OPTION, strike=80.0, barrier=112.0)
    c, a = 0.005, 0.05
    grid = torch.linspace(-4.0, 1.5, 1101, dtype=torch.float64)
    last, v = step(torch.tensor([100.0], dtype=torch.float64), option, option.expiry)
    owed = torch.clamp(last - option.strike, min=0.0) * (last < option.barrier)
    e = a * (owed[0][:, None] - (last[0] - 100.0)[:, None] * grid)
    risk_of = torch.logsumexp(e + torch.log(v[0])[:, None], 0) / a
    expected = (risk_of + c * 100.0 * grid.abs()).min().item()
    found = solve_barrier(option, 100.0, 1, c, a, 601, 1101, 48, (-4.0, 1.5))
    assert found.price == pytest.approx(expected, abs=3e-4)


def test_table_reads_the_same_delta_along_paths_and_its_gamma():
    t = table(OPTION, STEPS)
    market = paths.black_scholes(200, STEPS, 5, 100.0, 0.2, 0.25)
    spots = market.spots[:, :-1].clamp(max=114.0)
    along = t.every_delta(spots)
    for k in range(STEPS):
        one = t.read(t.deltas, market.times[k], spots[:, k])
        assert torch.allclose(along[:, k], one, atol=1e-12)
    time = market.times[8]
    s = torch.linspace(90.0, 113.0, 40, dtype=torch.float64)
    bump = 0.05
    up, down = (t.read(t.deltas, time, s + b) for b in (bump, -bump))
    gamma = t.read(t.gammas, time, s)
    assert torch.allclose((up - down) / (2 * bump), gamma, atol=1e-3)


def test_aware_policy_without_its_weight_on_the_gains_is_the_blind_one(market):
    blind = BarrierBandPolicy(OPTION, 8, False, 118.0)
    blind.start(3)
    aware = BarrierBandPolicy(OPTION, 8, True, 118.0)
    state = blind.state_dict()
    for name, value in aware.state_dict().items():
        if value.shape != state[name].shape:
            padded = value.clone() if value.ndim == 1 else torch.zeros_like(value)
            padded[..., :-1] = state[name]
            state[name] = padded
    aware.load_state_dict(state)
    few = paths.Paths(market.times, market.spots[:2000])
    with torch.no_grad():
        a, b = (
            replay(few, OPTION.payoff(few.spots), p.plan(few), 0.01).positions
            for p in (blind, aware)
        )
    assert torch.allclose(a, b, atol=1e-12)


def losses_with(settings, late=None, aware=False):
    policy = BarrierBandPolicy(OPTION, 8, aware, 124.0)
    found = train(
        lambda count, seed: paths.black_scholes(count, 16, seed, 100.0, 0.2, 0.25),
        OPTION.payoff,
        policy,
        0.01,
        batch_cvar(0.95),
        settings,
        late=late,
    )
    return found, policy


def test_warm_up_makes_the_first_steps_small():
    plain, fast = losses_with(TrainingSettings(1, 256, 0.02))
    _, slow = losses_with(TrainingSettings(1, 256, 0.02, warmup=9))
    start = BarrierBandPolicy(OPTION, 8, False, 124.0)
    start.start(0)
    for a, b, c in zip(start.parameters(), fast.parameters(), slow.parameters()):
        assert torch.allclose(c - a, 0.1 * (b - a), rtol=1e-6, atol=1e-12)


def test_warm_up_leaves_the_schedule_as_it_was_afterwards(monkeypatch):
    rates = []
    step = torch.optim.Adam.step

    def spy(self, *args, **kwargs):
        rates.append(self.param_groups[0]["lr"])
        return step(self, *args, **kwargs)

    monkeypatch.setattr(torch.optim.Adam, "step", spy)
    losses_with(TrainingSettings(8, 64, 0.02))
    losses_with(TrainingSettings(8, 64, 0.02, warmup=3))
    plain, warm = rates[:8], rates[8:]
    assert warm[3:] == pytest.approx(plain[3:], rel=1e-12)
    assert warm[:3] == pytest.approx([r * k / 4 for k, r in enumerate(plain[:3], 1)])


def test_clip_bounds_the_gradient_adam_sees(monkeypatch):
    norms = []
    step = torch.optim.Adam.step

    def spy(self, *args, **kwargs):
        grads = [p.grad for g in self.param_groups for p in g["params"]]
        norms.append(torch.cat([g.flatten() for g in grads]).norm().item())
        return step(self, *args, **kwargs)

    monkeypatch.setattr(torch.optim.Adam, "step", spy)
    losses_with(TrainingSettings(3, 256, 0.02))
    assert min(norms) > 0.5
    norms.clear()
    losses_with(TrainingSettings(3, 256, 0.02, clip=0.5))
    assert norms == pytest.approx([0.5] * 3, rel=1e-4)


def test_late_risk_comes_in_over_the_second_third():
    # With nothing learned, the loss is the blend of the two risks.
    settings = TrainingSettings(9, 256, 0.0, final_lr=0.0)
    first, _ = losses_with(settings)
    blended, _ = losses_with(settings, late=lambda pnl: batch_cvar(0.95)(pnl) + 6.0)
    extra = [b - a for a, b in zip(first, blended)]
    assert extra == pytest.approx([0, 0, 0, 2, 4, 6, 6, 6, 6], abs=1e-9)


def test_mixed_risk_is_the_same_in_training_and_in_the_test(market):
    pnl = -OPTION.payoff(market.spots)[:10_000]
    by_hand = 0.5 * (risk.cvar(pnl, 0.95).value + risk.cvar(pnl, 0.99).value)
    value, parts = terms(pnl, "mix")
    assert value == pytest.approx(by_hand, rel=1e-12)
    assert parts.mean().item() == pytest.approx(by_hand, rel=1e-12)
    assert batch_mix(0.95, 0.99, 0.5)(pnl).item() == pytest.approx(by_hand, rel=1e-12)
    # A tail of a thousandth is read from its name.
    assert terms(pnl, "cvar99.9")[0] == pytest.approx(risk.cvar(pnl, 0.999).value)


def test_two_groups_of_networks_count_the_spread_of_both():
    noise = torch.zeros(1000, dtype=torch.float64)
    steady = [(1.0 + d, noise) for d in (-0.02, -0.01, 0.0, 0.01, 0.02)]
    spread = [(2.0 + d, noise) for d in (-0.2, -0.1, 0.0, 0.1, 0.2)]
    a, b = two_groups(steady, spread), two_groups(spread, steady)
    assert a["mean"] == pytest.approx(-1.0) and b["mean"] == pytest.approx(1.0)
    assert a["half_width"] == pytest.approx(b["half_width"], rel=1e-9)
    assert a["half_width"] == pytest.approx(
        2.7764451 * math.sqrt(0.02525 / 5), rel=1e-5
    )
    assert a["p_not_better"] < 0.001 < 0.999 < b["p_not_better"]
