"""Hedging simulator, CVaR and classical hedges (WP 25, lot M8)."""

import math

import pytest
import torch

from qmml import paths, risk
from qmml.classical_hedges import Call, Delta, WhalleyWilmott, leland, leland_vol
from qmml.hedging import replay
from qmml.learned_hedge import (
    BandPolicy,
    DirectPolicy,
    TrainingSettings,
    batch_cvar,
    train,
)
from qmml.optimal_hedge import solve

SPOT, VOL, EXPIRY = 100.0, 0.2, 0.25
CALL = Call(strike=100.0, expiry=EXPIRY, vol=VOL)
ZERO = torch.tensor(0.0, dtype=torch.float64)
S0 = torch.tensor([SPOT], dtype=torch.float64)
STEPS = 256


@pytest.fixture(scope="module")
def market():
    return paths.black_scholes(20_000, STEPS, 7, SPOT, VOL, EXPIRY)


def run(market, policy, cost=0.0, **options):
    return replay(market, CALL.payoff(market.spots), policy, cost, **options)


def standard_error(x):
    return x.std().item() / math.sqrt(x.shape[0])


# -- The simulator ----------------------------------------------------------


def test_constant_position_pays_one_trade(market):
    """The gains telescope: buy h at the start, hold it to expiry."""
    h, c = 0.4, 0.003
    first, last = market.spots[:, 0], market.spots[:, -1]

    def hold(times, spots, held):
        return torch.full_like(held, h)

    free = run(market, hold, c)
    closed = run(market, hold, c, cost_at_expiry=True)
    expected = h * (last - first) - CALL.payoff(market.spots) - c * h * first
    assert torch.allclose(free.pnl, expected, rtol=0, atol=1e-10)
    assert torch.allclose(closed.pnl, expected - c * h * last, rtol=0, atol=1e-10)


def test_costs_are_paid_on_sales_too():
    m = paths.Paths(
        torch.tensor([0.0, 1.0, 2.0], dtype=torch.float64),
        torch.tensor([[100.0, 110.0, 90.0]], dtype=torch.float64),
    )

    def flip(times, spots, held):
        return torch.full_like(held, 1.0 if len(times) == 1 else -1.0)

    hedge = replay(m, torch.zeros(1, dtype=torch.float64), flip, 0.01)
    assert hedge.costs.item() == pytest.approx(0.01 * (100 + 2 * 110))
    assert hedge.pnl.item() == pytest.approx(10 + 20 - 3.2)


def test_the_future_does_not_change_a_position(market):
    cut = 100
    spots = market.spots.clone()
    spots[:, cut + 1 :] *= 1.3
    other = paths.Paths(market.times, spots)
    policy = WhalleyWilmott(CALL, 0.002, 1.0)
    a, b = run(market, policy, 0.002), run(other, policy, 0.002)
    assert torch.equal(a.positions[:, : cut + 1], b.positions[:, : cut + 1])
    assert not torch.equal(a.positions[:, cut + 1 :], b.positions[:, cut + 1 :])


def test_gradient_goes_through_every_date():
    """What the learned policy needs: checked against a central difference."""
    m = paths.black_scholes(500, 10, 3, SPOT, VOL, EXPIRY)

    def loss(scale):
        def policy(times, spots, held):
            return 0.5 * held + scale * CALL.delta(times[-1], spots[:, -1])

        return replay(m, CALL.payoff(m.spots), policy, 0.002).pnl.square().mean()

    x = torch.tensor(0.45, dtype=torch.float64, requires_grad=True)
    (slope,) = torch.autograd.grad(loss(x), x)
    h = 1e-5
    bump = (loss(x.detach() + h) - loss(x.detach() - h)) / (2 * h)
    assert slope.item() == pytest.approx(bump.item(), rel=1e-5)


# -- Paths ------------------------------------------------------------------


def test_paths_are_a_martingale_with_the_right_variance(market):
    last = market.spots[:, -1]
    assert abs(last.mean().item() - SPOT) < 4 * standard_error(last)
    logs = torch.log(last / SPOT)
    total = VOL * math.sqrt(EXPIRY)
    assert logs.std().item() == pytest.approx(total, rel=4 / math.sqrt(2 * 20_000))


def test_every_keeps_each_spot_on_its_date(market):
    sparse = market.every(4)
    columns = torch.arange(0, STEPS + 1, 4)
    assert torch.equal(sparse.times, market.times[columns])
    assert torch.equal(sparse.spots, market.spots[:, columns])


def test_bad_paths_are_refused():
    t = torch.tensor([0.0, 1.0], dtype=torch.float64)
    with pytest.raises(ValueError):
        paths.Paths(t, torch.tensor([[1.0, math.nan]], dtype=torch.float64))
    with pytest.raises(ValueError):
        paths.Paths(t.flip(0), torch.ones(1, 2, dtype=torch.float64))
    with pytest.raises(ValueError):
        paths.black_scholes(4, 10, 1, SPOT, VOL, EXPIRY).every(3)


def test_paths_of_the_cpp_engine():
    """Skipped without the quantmodeling module, as in the CI's pytest-ml job."""
    qm = pytest.importorskip("quantmodeling")
    m = paths.from_engine(
        qm.simulate_black_scholes_paths(SPOT, 0.0, 0.0, VOL, EXPIRY, 64, 20_000, 5)
    )
    assert m.spots.shape == (20_000, 65)
    pnl = run(m, Delta(CALL)).pnl
    price = CALL.price(ZERO, S0).item()
    assert abs(pnl.mean().item() + price) < 4 * standard_error(pnl)


# -- CVaR -------------------------------------------------------------------


@pytest.mark.parametrize("alpha", [0.0, 0.5, 0.95, 0.99])
def test_cvar_of_a_normal(alpha):
    """Closed form for N(m, s): -m + s phi(z) / (1 - alpha), z the quantile."""
    m, s = 0.3, 2.0
    generator = torch.Generator().manual_seed(11)
    x = m + s * torch.randn(400_000, generator=generator, dtype=torch.float64)
    z = torch.special.ndtri(torch.tensor(alpha, dtype=torch.float64)).item()
    density = math.exp(-0.5 * z * z) / math.sqrt(2 * math.pi) if alpha else 0.0
    result = risk.cvar(x, alpha)
    assert abs(result.value - (-m + s * density / (1 - alpha))) < 4 * result.error


def test_cvar_is_the_mean_of_the_tail_and_the_minimum():
    generator = torch.Generator().manual_seed(2)
    x = torch.randn(1_000, generator=generator, dtype=torch.float64)
    result = risk.cvar(x, 0.95)
    assert result.value == pytest.approx(-x.sort().values[:50].mean().item())
    for w in torch.linspace(-3, 3, 61, dtype=torch.float64):
        assert risk.objective(x, w, 0.95).item() >= result.value - 1e-12


def test_cvar_error_is_the_spread_of_repeated_estimates():
    generator = torch.Generator().manual_seed(4)
    draws = torch.randn(400, 5_000, generator=generator, dtype=torch.float64)
    results = [risk.cvar(row, 0.95) for row in draws]
    spread = torch.tensor([r.value for r in results]).std().item()
    mean_error = sum(r.error for r in results) / len(results)
    assert mean_error == pytest.approx(spread, rel=0.15)  # 4 / sqrt(2 * 400)


# -- Classical hedges -------------------------------------------------------


def test_greeks_are_the_derivatives_of_the_price():
    t = torch.tensor(0.1, dtype=torch.float64)
    s = torch.tensor([80.0, 100.0, 125.0], dtype=torch.float64, requires_grad=True)
    (delta,) = torch.autograd.grad(CALL.price(t, s).sum(), s, create_graph=True)
    (gamma,) = torch.autograd.grad(delta.sum(), s)
    assert torch.allclose(delta, CALL.delta(t, s), rtol=1e-10)
    assert torch.allclose(gamma, CALL.gamma(t, s), rtol=1e-8)


def test_delta_hedge_error_falls_as_one_over_root_n(market):
    """Without costs, and its size is sqrt(pi / 4) vega sigma / sqrt(n) for an
    option at the money (Derman & Kamal 1999)."""
    strides = [32, 16, 8, 4, 2, 1]
    stds = [run(market.every(s), Delta(CALL)).pnl.std().item() for s in strides]
    x = torch.tensor([math.log(STEPS / s) for s in strides], dtype=torch.float64)
    y = torch.log(torch.tensor(stds, dtype=torch.float64))
    slope = ((x - x.mean()) * (y - y.mean())).sum() / (x - x.mean()).square().sum()
    assert slope.item() == pytest.approx(-0.5, abs=0.03)
    vega = SPOT**2 * CALL.gamma(ZERO, S0).item() * VOL * EXPIRY
    expected = math.sqrt(math.pi / 4) * vega * VOL / math.sqrt(STEPS)
    assert stds[-1] == pytest.approx(expected, rel=0.05)


def test_costs_grow_with_the_frequency(market):
    means = [
        run(market.every(s), Delta(CALL), 0.002).costs.mean().item()
        for s in [64, 16, 4, 1]
    ]
    assert means == sorted(means)
    # Rebalancing costs double when dates are four times as many; the first
    # purchase is paid once.
    first = 0.002 * SPOT * CALL.delta(ZERO, S0).item()
    assert (means[-1] - first) / (means[-2] - first) == pytest.approx(2.0, rel=0.05)


def test_leland_is_the_delta_without_cost(market):
    dt = EXPIRY / STEPS
    assert leland_vol(VOL, 0.0, dt) == VOL
    exact = run(market, Delta(CALL)).positions
    gaps = [
        (run(market, leland(CALL, c, dt)).positions - exact).abs().max().item()
        for c in [1e-3, 1e-5, 1e-7]
    ]
    assert gaps[0] > gaps[1] > gaps[2]
    assert gaps[2] < 1e-4


def test_leland_premium_pays_the_rebalancing(market):
    """His theorem: the price at the modified volatility covers the payoff and
    the costs on average. It leaves out the first purchase. Reading his round
    trip k as a one-way cost would halve the premium and fail here."""
    c, dt = 0.002, EXPIRY / STEPS
    hedge = run(market, leland(CALL, c, dt), c)
    modified = Call(CALL.strike, EXPIRY, leland_vol(VOL, c, dt))
    premium = modified.price(ZERO, S0).item() - CALL.price(ZERO, S0).item()
    first = c * SPOT * hedge.positions[0, 0].item()
    assert hedge.costs.mean().item() - first == pytest.approx(premium, rel=0.03)


def test_whalley_wilmott_stays_in_its_band(market):
    c = 0.002
    policy = WhalleyWilmott(CALL, c, 1.0)
    hedge = run(market, policy, c)
    before = torch.cat([torch.zeros(20_000, 1), hedge.positions[:, :-1]], dim=1)
    moved = 0
    for k in range(0, STEPS, 5):
        s, t = market.spots[:, k], market.times[k]
        gap = (hedge.positions[:, k] - CALL.delta(t, s)).abs()
        width = policy.half_width(t, s)
        assert bool((gap <= width + 1e-12).all())
        traded = hedge.positions[:, k] != before[:, k]
        # A trade stops at the edge, never at the delta.
        assert torch.allclose(gap[traded], width[traded], rtol=0, atol=1e-12)
        moved += int(traded.sum())
    assert moved > 0


def test_whalley_wilmott_band_against_the_paper():
    """Section 4's formula at one point, and its cube-root scale."""
    policy = WhalleyWilmott(CALL, 0.002, 0.5)
    gamma = CALL.gamma(ZERO, S0).item()
    by_hand = (3 * SPOT * 0.002 / (2 * 0.5)) ** (1 / 3) * gamma ** (2 / 3)
    assert policy.half_width(ZERO, S0).item() == pytest.approx(by_hand, rel=1e-12)
    wider = WhalleyWilmott(CALL, 0.016, 0.5).half_width(ZERO, S0).item()
    assert wider == pytest.approx(2 * by_hand, rel=1e-12)
    free = run(paths.black_scholes(50, 8, 1, SPOT, VOL, EXPIRY), Delta(CALL))
    none = run(
        paths.black_scholes(50, 8, 1, SPOT, VOL, EXPIRY), WhalleyWilmott(CALL, 0.0, 1.0)
    )
    assert torch.allclose(free.positions, none.positions, atol=1e-14)


def test_whalley_wilmott_gradient_far_from_the_strike():
    """Gamma^2 underflows on such a path: the gradient must stay finite."""
    a = torch.tensor(1.0, dtype=torch.float64, requires_grad=True)
    time = torch.tensor(EXPIRY * 255 / 256, dtype=torch.float64)
    spots = torch.tensor([60.0, 100.0], dtype=torch.float64)
    assert CALL.gamma(time, spots)[0].item() ** 2 == 0.0
    width = WhalleyWilmott(CALL, 0.002, a).half_width(time, spots)
    (slope,) = torch.autograd.grad(width.sum(), a)
    assert slope.item() == pytest.approx(-width.sum().item() / 3)


def test_whalley_wilmott_wins_on_its_own_criterion(market):
    """Exponential utility with its aversion: the band beats the daily delta,
    and bands three times narrower or wider."""
    c, aversion = 0.002, 1.0

    def risk_of(policy):
        pnl = run(market, policy, c, cost_at_expiry=True).pnl
        return torch.logsumexp(-aversion * pnl, 0).item() / aversion

    best = risk_of(WhalleyWilmott(CALL, c, aversion))
    assert best < risk_of(Delta(CALL))
    assert best < risk_of(WhalleyWilmott(CALL, c, aversion * 27))
    assert best < risk_of(WhalleyWilmott(CALL, c, aversion / 27))


# -- The exact optimum and the learned policies -----------------------------


def test_dynamic_programme_is_the_optimum_replay_simulates():
    """Its price is the entropic risk its own policy realises on paths, and
    no classical rule does better."""
    m = paths.black_scholes(40_000, 16, 9, SPOT, VOL, EXPIRY)
    for c in (0.0, 0.01):
        best = solve(CALL, SPOT, 16, c, 1.0, 301, 201)
        pnl = run(m, best, c).pnl
        weights = torch.exp(-(pnl - pnl.mean()))
        error = standard_error(weights) / weights.mean().item()
        assert abs(risk.entropic(pnl, 1.0).item() - best.price) < 4 * error + 1e-3
        for rule in (Delta(CALL), WhalleyWilmott(CALL, c, 1.0)):
            assert risk.entropic(run(m, rule, c).pnl, 1.0).item() > best.price - error


def test_dynamic_programme_converges_and_grows_with_the_cost():
    prices = [solve(CALL, SPOT, 16, c, 1.0, 301, 201).price for c in (0, 0.002, 0.01)]
    assert CALL.price(ZERO, S0).item() < prices[0] < prices[1] < prices[2]
    fine = solve(CALL, SPOT, 16, 0.002, 1.0, 601, 401, 32).price
    assert prices[1] == pytest.approx(fine, abs=1e-3)


def test_band_policy_is_its_plan():
    """Training computes the band of all dates at once: same positions."""
    m = paths.black_scholes(200, 8, 5, SPOT, VOL, EXPIRY)
    policy = BandPolicy(100.0, EXPIRY, 0.1, 8)
    policy.start(3)
    with torch.no_grad():
        a = run(m, policy, 0.002).positions
        b = run(m, policy.plan(m), 0.002).positions
    assert torch.allclose(a, b, rtol=0, atol=1e-13)


@pytest.mark.parametrize("kind", [BandPolicy, DirectPolicy])
def test_training_is_deterministic_and_learns(kind):
    def fitted():
        policy = kind(100.0, EXPIRY, 0.1, 8)
        losses = train(
            lambda n, s: paths.black_scholes(n, 8, s, SPOT, VOL, EXPIRY),
            CALL.payoff,
            policy,
            0.002,
            batch_cvar(0.5),
            TrainingSettings(iterations=150, batch_paths=256, lr=2e-2),
        )
        return policy, losses

    policy, losses = fitted()
    assert losses == fitted()[1]
    m = paths.black_scholes(20_000, 8, 6, SPOT, VOL, EXPIRY)
    with torch.no_grad():
        learned = risk.cvar(run(m, policy, 0.002).pnl, 0.5).value
    naked = risk.cvar(-CALL.payoff(m.spots), 0.5).value
    assert learned < 0.75 * naked


def test_training_draws_new_paths_at_every_iteration():
    seeds = []

    def draw(count, seed):
        seeds.append(seed)
        return paths.black_scholes(count, 4, seed, SPOT, VOL, EXPIRY)

    for seed in (0, 1):
        policy = BandPolicy(100.0, 0.25, 0.1, 4)
        settings = TrainingSettings(iterations=3, batch_paths=64, seed=seed)
        train(draw, CALL.payoff, policy, 0.0, batch_cvar(0.5), settings)
    assert len(set(seeds)) == 6
